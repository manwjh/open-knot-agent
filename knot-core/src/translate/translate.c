#include "knot/translate.h"

#include "asr/asr.h"
#include "knot/app.h"
#include "knot/audio.h"
#include "knot/capture.h"
#include "knot/clue.h"
#include "voice/voice.h"
#include "knot/board_config.h"
#include "knot/config.h"

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif
#include "knot/log.h"
#include "knot/meeting.h"
#include "knot/settings.h"
#include "knot/state.h"
#include "knot/store.h"
#include "knot/time.h"
#include "knot/transform.h"
#include "knot_internal.h"
#include "text/text.h"
#include "voice/ear.h"
#include "voice/intake.h"
#include "voice/owner.h"

#include <stdio.h>
#include <string.h>

/* Two languages on one glass. A (0) is the first language heard, B (1) the
 * second distinct one. A sentence lands in the side its language names and is
 * translated into the other. Four exchanges a side are what a panel can still
 * read. Leaving the page writes them to the card - a dated archive for the
 * agent and a fixed state file the next entry resumes; until then they live
 * here. */
#define TR_N    4
#define TR_LEN  240
#define TR_HEAR 240
#define SIDES   2
#define LANG_CAP 16
/* The one fixed file the next entry reads back, so a leave or a reboot can
 * continue the same record. The dated archive the agent reads lives beside it
 * under `voice/tr/`. */
#define TR_STATE "voice/tr/state"
#define TR_STATE_CAP 4608u

/* The whole of the model's context. The sentence is the user's line and the
 * target is the other side's language. Nothing else is added, by this file or
 * by the request. */
static const char PROMPT[] =
    "Translate the user's text into %s. Answer with the translation "
    "only.";

struct tr_line {
    char src[TR_LEN];
    char dst[TR_LEN];
    uint8_t source;              /* knot_translate_source_t */
    bool fault;                  /* dst is a refusal, not a translation */
    uint16_t seq;                /* the global exchange number */
};

static struct {
    bool on;                     /* the page is up */
    bool listening;              /* the A key opened the ear for one input */
    bool confirming;             /* capture closed; the recognizer is finishing */
    bool queued;                 /* a sentence is waiting for the wire */
    bool asked;                  /* the request has been handed over */
    bool fill;                   /* the last row is waiting for its translation */
    int fill_side;
    uint16_t seq;                /* the next exchange's number, both sides */
    char partial[TR_LEN];        /* settled sentences, then the current draft */
    size_t partial_settled;      /* bytes before the replaceable draft */
    size_t partial_final;        /* last final's bytes, for duplicate finals */
    char queue[TR_HEAR];
    int queue_side;
    char typed[TR_HEAR];         /* a typed sentence waiting for the loop */
    int typed_side;
    bool typed_pending;
    char lang[SIDES][LANG_CAP];
    struct tr_line line[SIDES][TR_N];
    int n[SIDES];
} g KNOT_EXT_RAM_BSS;

/* The resume state, serialized whole. One static buffer both the writer and
 * the reader use, so it is one allocation however many rows a panel holds. */
static char g_state[TR_STATE_CAP] KNOT_EXT_RAM_BSS;

static void clip(char *dst, size_t cap, const char *src, size_t len)
{
    size_t n;

    if (!dst || cap == 0)
        return;

    if (!src)
        len = 0;

    n = len;
    if (n >= cap)
        n = knot_text_whole(src, cap - 1u);

    if (n > 0)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

static void partial_clear(void)
{
    g.partial[0] = '\0';
    g.partial_settled = 0;
    g.partial_final = 0;
}

/* A draft replaces only the unsettled suffix. A final settles that suffix and
 * the next sentence appends after it; a repeated final is not a new sentence. */
static void partial_store(const char *text, size_t n, bool final)
{
    if (!text || n == 0) {
        if (strlen(g.partial) != g.partial_settled)
            g.partial_final = 0;
        g.partial[g.partial_settled] = '\0';
        return;
    }

    if (final && n == g.partial_final && g.partial_settled >= n &&
        memcmp(g.partial + g.partial_settled - n, text, n) == 0)
        return;

    if (!final)
        g.partial_final = 0;

    size_t room = sizeof g.partial - 1u - g.partial_settled;

    if (n > room)
        n = knot_text_whole(text, room);
    memcpy(g.partial + g.partial_settled, text, n);
    g.partial[g.partial_settled + n] = '\0';

    if (final) {
        g.partial_settled += n;
        g.partial_final = n;
    }
}

static void push_src(const char *text, size_t len, knot_translate_source_t source,
                     int side)
{
    struct tr_line *lines = g.line[side];
    int *count = &g.n[side];

    if (*count == TR_N) {
        memmove(&lines[0], &lines[1], sizeof lines[0] * (TR_N - 1));
        *count = TR_N - 1;
    }

    clip(lines[*count].src, sizeof lines[*count].src, text, len);
    lines[*count].dst[0] = '\0';
    lines[*count].source = (uint8_t)source;
    lines[*count].fault = false;
    lines[*count].seq = g.seq++;
    (*count)++;
    g.fill = true;
    g.fill_side = side;
}

static void fill_dst(const char *text, bool fault)
{
    int side = g.fill_side;

    if (g.n[side] <= 0)
        return;

    clip(g.line[side][g.n[side] - 1].dst, sizeof g.line[side][g.n[side] - 1].dst,
         text, text ? strlen(text) : 0);
    g.line[side][g.n[side] - 1].fault = fault;
    g.fill = false;

    /* The B key toggled the speaker on, so every answer is spoken back in the
     * other language. `knot_voice_say` speaks through the mouth, so it is a
     * no-op while the switch is off, and the loop's voice poll stops a
     * translation already sounding the moment the switch is toggled off. A
     * refusal or an empty answer has nothing to say. */
    if (!fault && g.line[side][g.n[side] - 1].dst[0] != '\0')
        (void)knot_voice_say(g.line[side][g.n[side] - 1].dst,
                             strlen(g.line[side][g.n[side] - 1].dst));
}

/* The two lines, and no third. False when the sentence does not fit the
 * request a board can hold. */
static bool append_lit(char *out, size_t cap, size_t *at, const char *lit)
{
    size_t n = strlen(lit);

    if (*at + n >= cap)
        return false;

    memcpy(out + *at, lit, n);
    *at += n;
    out[*at] = '\0';
    return true;
}

static bool append_escaped(char *out, size_t cap, size_t *at, const char *text)
{
    size_t room = cap - *at;
    size_t n = knot_escape(out + *at, room, text, strlen(text));

    if (n >= room)
        return false;

    *at += n;
    return true;
}

/* The prompt carries the opposing side's language. When the other language is
 * not known yet there is nothing to translate into, and the request is not
 * built. */
static bool build(const char *text, int side, char *out, size_t cap, size_t *used)
{
    const char *target = g.lang[1 - side];
    char prompt[160];
    size_t at = 0;

    if (!target[0])
        return false;

    snprintf(prompt, sizeof prompt, PROMPT, target);

    out[0] = '\0';

    if (!append_lit(out, cap, &at, "[{\"role\":\"system\",\"content\":\"") ||
        !append_escaped(out, cap, &at, prompt) ||
        !append_lit(out, cap, &at,
                    "\"},{\"role\":\"user\",\"content\":\"") ||
        !append_escaped(out, cap, &at, text) ||
        !append_lit(out, cap, &at, "\"}]"))
        return false;

    *used = at;
    return true;
}

bool knot_translate_on(void)
{
    return g.on;
}

const char *knot_translate_lang_own(void)
{
    return g.lang[KNOT_TRANSLATE_A];
}

const char *knot_translate_lang_other(void)
{
    return g.lang[KNOT_TRANSLATE_B];
}

/* One language name a prompt may carry: letters and spaces, not empty, and
 * within a row's slot. */
static bool lang_ok(const char *name)
{
    size_t n;

    if (!name)
        return false;

    n = strlen(name);
    if (n == 0 || n >= LANG_CAP)
        return false;

    for (size_t i = 0; i < n; i++) {
        const char c = name[i];

        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c == ' ' && i > 0 && i + 1 < n)))
            return false;
    }

    return true;
}

bool knot_translate_lang_own_set(const char *name)
{
    if (!lang_ok(name))
        return false;

    /* The person's own language is a page state, seeded from `owner.lang` at
     * start and named again at runtime; nothing here persists, because the one
     * language the person configured is the owner's. */
    snprintf(g.lang[KNOT_TRANSLATE_A], LANG_CAP, "%s", name);
    knot_log(KNOT_LOG_INFO, "translate: own language is %s",
             g.lang[KNOT_TRANSLATE_A]);
    return true;
}

bool knot_translate_lang_own_request(const char *name)
{
    bool ok;

    if (!lang_ok(name))
        return false;

    /* The name goes on the glass now. This entry point runs on a web handler's
     * stack, so the shared state is taken under the lock the loop reads it
     * under. */
    knot_lock();
    ok = g.on;
    if (ok)
        snprintf(g.lang[KNOT_TRANSLATE_A], LANG_CAP, "%s", name);
    knot_unlock();

    if (ok)
        knot_log(KNOT_LOG_INFO, "translate: own language requested %s", name);
    return ok;
}

bool knot_translate_lang_other_set(const char *name)
{
    if (!lang_ok(name))
        return false;

    /* The other language is whatever speaker is in the room: a RAM pin, the
     * ear's job to fill, and here only so the bench can name it ahead of a
     * session. */
    snprintf(g.lang[KNOT_TRANSLATE_B], LANG_CAP, "%s", name);
    knot_log(KNOT_LOG_INFO, "translate: other language is %s",
             g.lang[KNOT_TRANSLATE_B]);
    return true;
}

void knot_translate_start(void)
{
    g.on = true;
    g.listening = false;
    g.confirming = false;
    g.queued = false;
    g.asked = false;
    g.fill = false;
    g.fill_side = KNOT_TRANSLATE_A;
    g.seq = 0;
    partial_clear();
    g.queue[0] = '\0';
    g.typed[0] = '\0';
    g.typed_pending = false;
    g.n[0] = 0;
    g.n[1] = 0;
    /* One language is the person's, read from `owner.lang`: the board is the
     * person's, so their own language is the anchor, not whatever is heard
     * first. Unset, the board anchors on Chinese. The other side defaults to
     * English, so a talk in the person's own language translates at once; a
     * speaker of any other language replaces it. */
    {
        const char *own = knot_settings_owner_lang();

        snprintf(g.lang[0], LANG_CAP, "%s", own && own[0] ? own : "Chinese");
    }
    snprintf(g.lang[1], LANG_CAP, "%s",
             strcmp(g.lang[0], "English") == 0 ? "Chinese" : "English");

    /* The page enters with the ear closed: the A key opens it, the same as a
     * meeting enters idle. Nothing here takes the microphone, so an idle page
     * holds no resource. */
    knot_log(KNOT_LOG_INFO, "translate: page on, idle");
}

/* Read the next line from a serialized buffer into `out`, advancing `pp` past
 * its newline. False at the end. A line longer than the buffer is clipped. */
static bool next_line(char **pp, char *out, size_t cap)
{
    char *p = *pp;
    char *nl;
    size_t n;

    if (!p || *p == '\0')
        return false;

    nl = strchr(p, '\n');
    n = nl ? (size_t)(nl - p) : strlen(p);
    if (n >= cap)
        n = cap - 1u;
    memcpy(out, p, n);
    out[n] = '\0';

    *pp = nl ? nl + 1 : p + strlen(p);
    return true;
}

/* Read the resume state back: the language pair and the transcript, oldest
 * first. Anything unreadable is not trusted - a torn or foreign file leaves
 * the fresh page in place. */
static void state_read(void)
{
    knot_file_t *f = knot_file_open(TR_STATE);
    char la[LANG_CAP];
    char lb[LANG_CAP];
    char *p;
    long n;

    if (!f)
        return;

    n = knot_file_read(f, 0, g_state, sizeof g_state - 1u);
    knot_file_close(f);

    if (n <= 0)
        return;

    g_state[n] = '\0';
    p = g_state;

    if (!next_line(&p, la, sizeof la) || !next_line(&p, lb, sizeof lb))
        return;

    /* The record's language pair replaces the fresh defaults, so the other
     * language a speaker named is not reset to English on the way back in. */
    if (lang_ok(la))
        snprintf(g.lang[KNOT_TRANSLATE_A], LANG_CAP, "%s", la);
    if (lang_ok(lb))
        snprintf(g.lang[KNOT_TRANSLATE_B], LANG_CAP, "%s", lb);

    g.n[0] = 0;
    g.n[1] = 0;
    g.seq = 0;
    g.fill_side = KNOT_TRANSLATE_A;

    for (;;) {
        char meta[32];
        char src[TR_LEN];
        char dst[TR_LEN];
        char side_c;
        char src_c;
        int fault;
        int seq;
        int side;

        if (!next_line(&p, meta, sizeof meta))
            break;
        if (sscanf(meta, " %c %c %d %d", &side_c, &src_c, &fault, &seq) != 4)
            break;
        if (!next_line(&p, src, sizeof src))
            break;
        if (!next_line(&p, dst, sizeof dst))
            break;

        side = side_c == 'B' ? KNOT_TRANSLATE_B : KNOT_TRANSLATE_A;
        if (src[0] == '\0' || g.n[side] >= TR_N)
            continue;

        struct tr_line *ln = &g.line[side][g.n[side]];

        snprintf(ln->src, sizeof ln->src, "%s", src);
        snprintf(ln->dst, sizeof ln->dst, "%s", dst);
        ln->source = (uint8_t)(src_c == 't' ? KNOT_TRANSLATE_TEXT
                                            : KNOT_TRANSLATE_VOICE);
        ln->fault = fault != 0;
        ln->seq = (uint16_t)(seq < 0 ? 0 : seq);
        g.n[side]++;

        if (ln->seq >= g.seq)
            g.seq = (uint16_t)(ln->seq + 1u);
        g.fill_side = side;
    }

    knot_log(KNOT_LOG_INFO, "translate: resumed %d rows", g.n[0] + g.n[1]);
}

void knot_translate_resume(void)
{
    state_read();
}

/* The clock a folder is named by. The same width meeting uses, so a clue can
 * read the hour back out of the path. */
static bool stamp(int64_t epoch, char *date, size_t dcap, char *clock, size_t ccap)
{
    char iso[24];

    if (knot_time_iso(epoch, false, 0, iso, sizeof iso) != 20)
        return false;

    int d = snprintf(date, dcap, "%.4s%.2s%.2s", iso, iso + 5, iso + 8);
    int c = snprintf(clock, ccap, "%.2s%.2s%.2s", iso + 11, iso + 14, iso + 17);

    return d == 8 && (size_t)d < dcap && c == 6 && (size_t)c < ccap;
}

/* The page, as one dated file the agent can read, and its clue. A pair is the
 * sentence and what came back; a refusal is kept, because a blank file would
 * say the words were never offered. Each line is tagged with the side it
 * landed in. */
static void archive(void)
{
    char path[64];
    char day[40];

    path[0] = '\0';
    static char page[2200] KNOT_EXT_RAM_BSS;
    size_t at = 0;
    int64_t epoch = 0;
    bool named = false;

    if (g.n[0] <= 0 && g.n[1] <= 0)
        return;

    (void)knot_file_mkdir("voice");
    (void)knot_file_mkdir("voice/tr");

    if (knot_time_epoch(&epoch)) {
        char date[12];
        char clock[12];

        named = stamp(epoch, date, sizeof date, clock, sizeof clock);

        if (named) {
            snprintf(day, sizeof day, "voice/tr/%s", date);
            (void)knot_file_mkdir(day);

            for (unsigned tries = 1; tries <= 9u; tries++) {
                int n = tries == 1u
                    ? snprintf(path, sizeof path, "/%s/%s.txt", day, clock)
                    : snprintf(path, sizeof path, "/%s/%s-%u.txt", day, clock,
                               tries);

                if (n > 0 && (size_t)n < sizeof path && !knot_file_exists(path))
                    break;
            }
        }
    }

    if (!named) {
        (void)knot_file_mkdir("voice/tr/noclock");
        snprintf(path, sizeof path, "/voice/tr/noclock/%lu.txt",
                 (unsigned long)knot_time_mono_ms());
    }

    char extra[64];

    snprintf(extra, sizeof extra, "A %s / B %s",
             g.lang[0][0] ? g.lang[0] : "?",
             g.lang[1][0] ? g.lang[1] : "?");

    int head = snprintf(page, sizeof page, "%s\n", extra);

    if (head < 0)
        return;

    at = (size_t)head;

    for (int side = 0; side < SIDES; side++) {
        for (int i = 0; i < g.n[side]; i++) {
            const struct tr_line *ln = &g.line[side][i];
            const char *mark = (ln->fault || ln->dst[0] == '\0')
                                   ? "!" : "=";
            const char *dst = ln->dst[0] ? ln->dst : "still waiting";
            int n = snprintf(page + at, sizeof page - at, "%s> %s\n%s %s\n",
                             side ? "B" : "A", ln->src, mark, dst);

            if (n < 0 || (size_t)n >= sizeof page - at) {
                knot_log(KNOT_LOG_WARN, "translate: the page did not fit one file");
                break;
            }

            at += (size_t)n;
        }
    }

    if (path[0] == '\0' || knot_file_write(path, page, at) != (long)at) {
        knot_log(KNOT_LOG_WARN, "translate: the card did not take %s", path);
        return;
    }

    if (!knot_clue_add("Translate", path, g.n[0] + g.n[1], extra))
        knot_log(KNOT_LOG_WARN, "translate: the clue was not kept");

    knot_log(KNOT_LOG_INFO, "translate: kept %s", path);
}

/* The resume state: the language pair and the transcript, lossless, at one
 * fixed path. The next entry reads it back, so a leave or a reboot can
 * continue the same record. Empty means no record: the file is removed. */
static void state_write(void)
{
    size_t at;
    int head;
    bool full = false;

    if (g.n[0] + g.n[1] <= 0) {
        (void)knot_file_remove(TR_STATE);
        return;
    }

    (void)knot_file_mkdir("voice");
    (void)knot_file_mkdir("voice/tr");

    head = snprintf(g_state, sizeof g_state, "%s\n%s\n",
                    g.lang[0][0] ? g.lang[0] : "?",
                    g.lang[1][0] ? g.lang[1] : "?");
    if (head < 0 || (size_t)head >= sizeof g_state)
        return;
    at = (size_t)head;

    for (int side = 0; side < SIDES && !full; side++) {
        for (int i = 0; i < g.n[side] && !full; i++) {
            const struct tr_line *ln = &g.line[side][i];
            char meta[32];
            int m = snprintf(meta, sizeof meta, "%c %c %d %u\n",
                             side ? 'B' : 'A',
                             ln->source == (uint8_t)KNOT_TRANSLATE_TEXT ? 't' : 'v',
                             ln->fault ? 1 : 0, (unsigned)ln->seq);
            size_t sl = strlen(ln->src);
            size_t dl = strlen(ln->dst);

            if (m < 0 || (size_t)m >= sizeof meta ||
                at + (size_t)m + sl + 1u + dl + 1u >= sizeof g_state) {
                full = true;
                break;
            }

            memcpy(g_state + at, meta, (size_t)m);
            at += (size_t)m;
            memcpy(g_state + at, ln->src, sl);
            at += sl;
            g_state[at++] = '\n';
            memcpy(g_state + at, ln->dst, dl);
            at += dl;
            g_state[at++] = '\n';
        }
    }

    if (knot_file_write(TR_STATE, g_state, at) != (long)at)
        knot_log(KNOT_LOG_WARN, "translate: the card did not take %s", TR_STATE);
}

/* Leave: archive for the agent, then keep the resume state. */
static void save(void)
{
    archive();
    state_write();
}

void knot_translate_interrupt(void)
{
    if (!g.on)
        return;

    if (!g.asked && !g.queued && !g.fill && !g.typed_pending &&
        !g.confirming && g.partial[0] == '\0')
        return;

    if (g.asked) {
        if (knot_transform_busy())
            knot_transform_cancel();
        g.asked = false;
    }

    if (g.n[g.fill_side] > 0 && (g.queued || g.fill))
        fill_dst("interrupted", true);

    g.queued = false;
    g.fill = false;
    g.confirming = false;
    partial_clear();
    g.queue[0] = '\0';
    g.typed[0] = '\0';
    g.typed_pending = false;

    /* The A key is read on the paint task; the session is closed on the loop. */
    knot_asr_interrupt_async();
    knot_log(KNOT_LOG_INFO, "translate: interrupted");
}

void knot_translate_stop(void)
{
    save();

    if (g.asked && knot_transform_busy())
        knot_transform_cancel();

    g.on = false;
    g.listening = false;
    g.confirming = false;
    g.queued = false;
    g.asked = false;
    g.fill = false;
    partial_clear();
    g.queue[0] = '\0';
    g.typed[0] = '\0';
    g.typed_pending = false;
    g.n[0] = 0;
    g.n[1] = 0;

    /* This runs on the loop, which is the task that owns the session; only the
     * key path (paint) has to defer. */
    knot_asr_interrupt();

    /* Leaving the page gives the microphone back unless another page, a
     * meeting or the cable's ear still wants it. Without this the board keeps
     * recording takes to the card from the agent page after translate was up. */
    if (!knot_meeting_on() && !knot_ear_wants_mic())
        (void)knot_voice_listen(false);

    knot_res_release("translate", KNOT_RES_MIC | KNOT_RES_ASR);
}

/* The B key's long press: close the record. The completed rows are archived
 * first - clearing never throws words away - then the transcript and the
 * resume state are dropped, so the page is ready for a fresh record. */
void knot_translate_clear(void)
{
    if (!g.on)
        return;

    if (g.listening)
        (void)knot_translate_input(false);

    /* Drop the sentence in flight but keep the rows it was joining, then
     * archive them. */
    knot_translate_interrupt();
    archive();

    /* The record is closed: the resume state goes, so the next entry starts a
     * fresh page rather than this one. */
    (void)knot_file_remove(TR_STATE);

    g.n[0] = 0;
    g.n[1] = 0;
    g.seq = 0;
    g.fill_side = KNOT_TRANSLATE_A;

    knot_log(KNOT_LOG_INFO, "translate: record cleared");
}

/* The one sentence the wire takes, and the side the next sentence lands in.
 * The confirmation step below calls these only after the recognizer has closed. */
static bool queue_final(const char *text, size_t n,
                        knot_translate_source_t source, int side);
static int assign_side(void);

bool knot_translate_listening(void)
{
    return g.on && g.listening;
}

bool knot_translate_settling(void)
{
    return g.on && g.confirming;
}

/* The translate owner's sink: a heard sentence is committed as a translation,
 * not as a question. The A key and the VAD both reach here through the one
 * confirm path in intake. */
static bool translate_commit(bool confirmed)
{
    (void)confirmed;
    if (g.partial[0] == '\0')
        return false;
    return knot_translate_input(false);
}

static const knot_voice_owner_t TRANSLATE_OWNER = {
    .name = "translate",
    .auto_end = true,
    .commit = translate_commit,
};

bool knot_translate_input(bool on)
{
    if (!g.on)
        return false;

    if (on == g.listening)
        return true;

    if (on) {
        /* A page that cannot hear opens no microphone: the same capability the
         * ASR module refuses at its own door, said here where the person's
         * press is, so the panel shows one sentence rather than a silent key. */
        if (!knot_settings_asr_enabled()) {
            knot_log(KNOT_LOG_WARN, "translate: asr.enable is off");
            knot_state_refuse("the ASR service is not configured or unavailable");
            return false;
        }

        /* One input owns the recognizer until its answer has been taken. A new
         * press during that wait must not clear the sentence being settled or
         * offer a second sentence to the one-slot queue. */
        if (g.confirming || g.queued || g.asked || g.fill)
            return false;

        /* Half duplex is inside this one entry: opening the ear stops the
         * answer that is sounding, then opens the microphone. */
        if (!knot_voice_listen(true)) {
            knot_log(KNOT_LOG_WARN, "translate: the microphone will not open");
            knot_state_refuse("MIC DID NOT OPEN");
            return false;
        }
        g.listening = true;
        knot_state_clear();
        partial_clear();
        knot_voice_owner_set(&TRANSLATE_OWNER);
        knot_intake_reset();

        {
            char why[96];

            if (knot_res_claim("translate", KNOT_RES_MIC | KNOT_RES_ASR,
                               why, sizeof why) != 0)
                knot_log(KNOT_LOG_WARN, "translate: %s", why);
        }

        knot_log(KNOT_LOG_INFO, "translate: listening");
        return true;
    }

    /* Confirmation closes capture but keeps the recognizer's destination until
     * its last final has arrived. The poll queues the joined text only after
     * that tail is complete; a sentence already translating is not cut off. */
    g.listening = false;
    g.confirming = true;
    knot_voice_owner_set(NULL);
    if (knot_asr_busy())
        knot_asr_end_async();

    if (!knot_meeting_on() && !knot_ear_wants_mic())
        (void)knot_voice_listen(false);
    knot_res_release("translate", KNOT_RES_MIC | KNOT_RES_ASR);
    knot_log(KNOT_LOG_INFO, "translate: confirming");
    return true;
}

/* The side the glass should badge: the side the last sentence landed in.
 * `fill_side` is left there after the translation fills, so the badge stays on
 * the speaker until the other side speaks. */
int knot_translate_active(void)
{
    return g.fill_side;
}

bool knot_translate_say_toggle(void)
{
    if (!g.on)
        return knot_mouth_speak();

    /* The B key drives the one global speaking switch, the mouth, so the page
     * and the navigation bar's speaker icon agree about whether the board
     * speaks. A board with no synthesis refuses the press instead of showing a
     * "SAY" badge that would never make a sound. */
    if (!knot_mouth_speak() && !knot_settings_tts_enabled()) {
        knot_state_refuse("the TTS service is not configured or unavailable");
        return false;
    }
    knot_mouth_set(knot_mouth_speak() ? 0 : 1);
    return knot_mouth_speak();
}

/* Which side the next sentence lands in. The person's own language is A; any
 * other language the recognizer names is B. A new language replaces the default
 * so the band names what is actually being heard. A sentence with no language
 * is the person's own channel, so the words are never dropped. */
static int assign_side(void)
{
    const char *lang = knot_asr_language();

    if (lang && lang[0] && g.lang[0][0] && strcmp(lang, g.lang[0]) != 0) {
        if (strcmp(lang, g.lang[1]) != 0)
            snprintf(g.lang[1], LANG_CAP, "%s", lang);
        return KNOT_TRANSLATE_B;
    }

    return KNOT_TRANSLATE_A;
}

/* The one sentence the wire takes. A sentence offered while one is in flight
 * is refused rather than queued behind it: the page is waiting on the answer
 * to the first, and a translation of whichever finished last is not a
 * conversation. */
static bool queue_final(const char *text, size_t n,
                        knot_translate_source_t source, int side)
{
    if (!g.on || !text || n == 0)
        return false;

    if (g.queued || g.asked || g.fill) {
        knot_log(KNOT_LOG_INFO, "translate: a sentence arrived while one "
                 "was in flight");
        return false;
    }

    clip(g.queue, sizeof g.queue, text, n);

    if (g.queue[0] == '\0')
        return false;

    g.queued = true;
    g.queue_side = side;
    push_src(g.queue, strlen(g.queue), source, side);
    return true;
}

void knot_translate_hear(const char *text, size_t n, bool final)
{
    if (!g.listening && !g.confirming)
        return;

    /* Recognition only maintains the input in hand. Confirmation belongs to
     * this app: an A press always works, and the poll below may opt into VAD. */
    partial_store(text, n, final);
}

bool knot_translate_type(const char *text, size_t n)
{
    bool ok;
    int side;

    if (!text || n == 0)
        return false;

    if (n > (size_t)KNOT_TRANSLATE_TEXT_MAX) {
        knot_log(KNOT_LOG_WARN, "translate: a typed sentence of %u B is over "
                 "the %u B row", (unsigned)n,
                 (unsigned)KNOT_TRANSLATE_TEXT_MAX);
        return false;
    }

    if (!knot_text_valid_utf8(text, n)) {
        knot_log(KNOT_LOG_WARN, "translate: a typed sentence is not UTF-8");
        return false;
    }

    /* Typed text carries no language from the recognizer, so it is the
     * person's own channel: A, translated into whatever is heard. */
    side = KNOT_TRANSLATE_A;

    /* A page is an HTTP task and the rows are the loop's: the sentence waits
     * here and `knot_translate_poll` gives it the row. One slot may wait while
     * a voice input settles; the poll keeps that voice first and takes this
     * sentence once the wire is free. */
    knot_lock();

    ok = g.on && !g.typed_pending && !g.queued && !g.asked && !g.fill;

    if (ok) {
        memcpy(g.typed, text, n);
        g.typed[n] = '\0';
        g.typed_side = side;
        g.typed_pending = true;
    }

    knot_unlock();

    if (!ok) {
        knot_log(KNOT_LOG_INFO, "translate: a typed sentence arrived while "
                 "one was in flight");
    }

    return ok;
}

void knot_translate_poll(void)
{
    if (g.asked && !knot_transform_busy()) {
        char out[KNOT_TRANSFORM_OUT_MAX];
        size_t used = 0;
        int rc = knot_transform_take(out, sizeof out, &used);

        g.asked = false;

        if (rc == 1)
            fill_dst(out, false);
        else
            fill_dst(knot_transform_note(), true);
    }

    /* A sentence from the page takes its row here, on the loop: the HTTP task
     * only left it in the slot. A sentence that had to wait is queued now, and
     * the request below starts in the same step when the wire is free. */
    if (g.typed_pending && !g.listening && !g.confirming &&
        !g.queued && !g.asked && !g.fill) {
        char text[TR_HEAR];
        int side;

        knot_lock();
        memcpy(text, g.typed, sizeof text);
        side = g.typed_side;
        g.typed_pending = false;
        knot_unlock();

        if (text[0] != '\0')
            (void)queue_final(text, strlen(text), KNOT_TRANSLATE_TEXT, side);
    }

    /* Intake keeps routing this session's text here while it settles. Only the
     * closed recognizer proves that no late final can still join the input. */
    if (g.confirming && !knot_asr_busy()) {
        g.confirming = false;
        if (g.on && g.partial[0] != '\0')
            (void)queue_final(g.partial, strlen(g.partial),
                              KNOT_TRANSLATE_VOICE, assign_side());
        partial_clear();
    }

    /* The VAD's silence is no longer translated here: the one confirm path in
     * intake (`maybe_ask`) ends the ear through the translate owner, the same
     * as an A press. The speaker playing (the B key's say-next) keeps the VAD
     * raised, which is correct - a translation being spoken is not a sentence
     * to confirm. */

    if (!g.on || !g.queued || g.asked)
        return;

    if (knot_asr_busy() || knot_voice_busy() || knot_transform_busy())
        return;

    char body[KNOT_TRANSFORM_REQ_MAX];
    size_t body_len = 0;

    if (!build(g.queue, g.queue_side, body, sizeof body, &body_len)) {
        /* The other language is not known yet: there is nothing to translate
         * into. The sentence stays on the glass, and the request waits for the
         * other speaker to name the second language. */
        fill_dst("", false);
        g.queued = false;
        return;
    }

    if (!knot_transform_ask(body, body_len)) {
        const char *why = knot_transform_note();

        fill_dst(why && why[0] ? why : "the translation did not start", true);
        g.queued = false;
        return;
    }

    g.queued = false;
    g.asked = true;

    /* The refusal was why it had not started. While the answer is on the wire
     * the row waits again, and the answer replaces that wait. */
    if (g.n[g.fill_side] > 0) {
        g.line[g.fill_side][g.n[g.fill_side] - 1].dst[0] = '\0';
        g.line[g.fill_side][g.n[g.fill_side] - 1].fault = false;
        g.fill = true;
    }
}

/* A side index in the combined transcript, or false when out of range. */
static bool resolve(int i, int *side, int *j)
{
    if (i < 0)
        return false;
    if (i < g.n[0]) {
        *side = 0;
        *j = i;
        return true;
    }
    i -= g.n[0];
    if (i < g.n[1]) {
        *side = 1;
        *j = i;
        return true;
    }
    return false;
}

int knot_translate_side_rows(int side)
{
    if (side < 0 || side >= SIDES)
        return 0;
    return g.n[side];
}

size_t knot_translate_side_row(int side, int from_oldest, char *src,
                               size_t src_cap, char *dst, size_t dst_cap)
{
    if (side < 0 || side >= SIDES || from_oldest < 0 || from_oldest >= g.n[side])
        return 0;

    if (src && src_cap)
        snprintf(src, src_cap, "%s", g.line[side][from_oldest].src);
    if (dst && dst_cap)
        snprintf(dst, dst_cap, "%s", g.line[side][from_oldest].dst);

    return strlen(g.line[side][from_oldest].src);
}

bool knot_translate_side_fault(int side, int from_oldest)
{
    if (side < 0 || side >= SIDES || from_oldest < 0 || from_oldest >= g.n[side])
        return false;

    return g.line[side][from_oldest].fault;
}

knot_translate_source_t knot_translate_side_source(int side, int from_oldest)
{
    if (side < 0 || side >= SIDES || from_oldest < 0 || from_oldest >= g.n[side])
        return KNOT_TRANSLATE_VOICE;

    return g.line[side][from_oldest].source == (uint8_t)KNOT_TRANSLATE_TEXT
               ? KNOT_TRANSLATE_TEXT : KNOT_TRANSLATE_VOICE;
}

int knot_translate_side_seq(int side, int from_oldest)
{
    if (side < 0 || side >= SIDES || from_oldest < 0 || from_oldest >= g.n[side])
        return -1;

    return (int)g.line[side][from_oldest].seq;
}

int knot_translate_rows(void)
{
    return g.n[0] + g.n[1];
}

size_t knot_translate_row(int from_oldest, char *src, size_t src_cap,
                          char *dst, size_t dst_cap)
{
    int side, j;

    if (!resolve(from_oldest, &side, &j))
        return 0;

    return knot_translate_side_row(side, j, src, src_cap, dst, dst_cap);
}

bool knot_translate_fault(int from_oldest)
{
    int side, j;

    if (!resolve(from_oldest, &side, &j))
        return false;

    return knot_translate_side_fault(side, j);
}

knot_translate_source_t knot_translate_source(int from_oldest)
{
    int side, j;

    if (!resolve(from_oldest, &side, &j))
        return KNOT_TRANSLATE_VOICE;

    return knot_translate_side_source(side, j);
}

int knot_translate_side(int from_oldest)
{
    int side, j;

    if (!resolve(from_oldest, &side, &j))
        return KNOT_TRANSLATE_A;

    return side;
}

int knot_translate_seq(int from_oldest)
{
    int side, j;

    if (!resolve(from_oldest, &side, &j))
        return -1;

    return knot_translate_side_seq(side, j);
}

size_t knot_translate_hearing(char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;

    return (size_t)snprintf(out, cap, "%s", g.partial);
}

int knot_translate_hearing_side(void)
{
    const char *lang = knot_asr_language();

    if (lang && lang[0] && g.lang[KNOT_TRANSLATE_A][0] &&
        strcmp(lang, g.lang[KNOT_TRANSLATE_A]) == 0)
        return KNOT_TRANSLATE_A;
    return KNOT_TRANSLATE_B;
}
