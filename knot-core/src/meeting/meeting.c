#include "knot/meeting.h"

#include "asr/asr.h"
#include "knot/audio.h"
#include "knot/knot.h"
#include "knot/latency.h"
#include "knot/board_config.h"
#include "knot/log.h"
#include "knot/net.h"
#include "voice/voice.h"

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif
#include "knot/app.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/time.h"
#include "knot/transform.h"
#include "knot_internal.h"
#include "text/text.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define MEET_ROOT    "/voice/meet"
#define MEET_STATE   MEET_ROOT "/state"
#define MEET_DIR_CAP 64u

/* The page keeps enough lines to fill its body: a spoken sentence wraps to two
 * or three rows at one cell, so ten lines reach the top of the glass instead of
 * leaving the upper half blank. Each line is long enough for a normal sentence;
 * the folder keeps all of them, one file per line, and has no total of its own:
 * a meeting is as long as the card holds. */
#define GLASS_N   10
#define GLASS_LEN 240

/* The summary a close leaves on the page. One screen of Chinese is a few
 * hundred bytes, and the transcript it is cut from is read whole into a bounded
 * request; a very long meeting keeps its beginning and is marked cut. */
#define SUM_TEXT      1024u
#define SUM_REQ       16384u
#define SUM_LINE      1024u
#define SUM_WAIT_MS   60000u
#define SUM_RETRY_MS  30000u
#define SUM_TRIES     3u
#define SUM_FILES     256u
#define SUM_NAME      24u

static struct {
    bool on;
    bool closing;                    /* the session's last words are still coming */
    bool pausing;                    /* leaving the page paused, not stopped: the
                                      * folder and its state file stay */
    bool waiting;                    /* a take is at the service */
    char dir[MEET_DIR_CAP];          /* /voice/meet/<date>/<clock> */
    char sent[KNOT_MIC_FILE_MAX];    /* the take that is at the service */

    /* A live transcript: the line holds the sentence being said, and each
     * sentence the service settles is written as a line at once. A sentence
     * longer than the buffer is flushed in chunks; a draft that never settled
     * is written when the take ends. A live meeting is one continuous take,
     * not one line per VAD utterance. */
    bool live;
    uint16_t seq;                    /* lines written, for a board without a clock */
    char line[KNOT_ASR_LIVE_TEXT_MAX];
    size_t line_len;
    size_t line_solid;               /* the finished sentences; the draft follows */
    char glass[GLASS_N][GLASS_LEN];
    uint32_t glass_no[GLASS_N];      /* the number each row carries to a page */
    int glass_n;
    uint32_t glass_seq;              /* the newest number, so a page follows */
} g KNOT_EXT_RAM_BSS;

static char g_heard[KNOT_ASR_TEXT_MAX] KNOT_EXT_RAM_BSS;
static int g_rc;

/* The end-of-meeting summary: one request with no turn, no tools and no
 * identity, which reads the transcript, streams a short summary onto the page,
 * and then removes the folder. It yields the wire to a turn, a translation or
 * another meeting, and is retried rather than allowed to block any of them. */
enum { SUM_NONE, SUM_WAIT, SUM_DONE };

static struct {
    uint8_t phase;
    bool ok;                         /* the text is a summary, not a failure note */
    bool done;                       /* the transport finished */
    int status;
    char dir[MEET_DIR_CAP];          /* the folder being summarized */
    char text[SUM_TEXT];
    size_t len;
    char req[SUM_REQ];
    size_t req_len;
    size_t req_at;
    char line[SUM_LINE];
    size_t line_len;
    bool discard;
    uint32_t started;
    uint32_t retry_at;
    unsigned tries;
    knot_net_sink_t sink;
} g_sum KNOT_EXT_RAM_BSS;

static void line_add(const char *text, size_t len);
static void glass_push(const char *text, size_t len);
static void flush_line(void);
static void summary_reset(void);

void knot_meeting_hear(const char *text, size_t n, bool final)
{
    size_t keep;

    if (!g.on || !text || n == 0)
        return;

    if (g.live) {
        knot_latency_dump();
        /* The service sends the current sentence as a snapshot: a later draft
         * replaces it, it does not append. A settled sentence is written as a
         * line of minutes at once. */
        g.line_len = g.line_solid;
        g.line[g.line_len] = '\0';
        if (!final) {
            size_t room = sizeof g.line - 1u - g.line_len;

            /* A snapshot longer than the room beside the finished sentences
             * keeps its newest words on the glass. The final is the whole
             * sentence and is written in chunks, so the card still gets it
             * all; what is here is only the page's window. */
            if (n > room) {
                size_t at = n - room;

                while (at < n && ((unsigned char)text[at] & 0xC0u) == 0x80u)
                    at++;
                text += at;
                n -= at;
            }
            if (n == 0)
                return;
        }
        line_add(text, n);
        if (final) {
            /* The service has settled this sentence and will not change it
             * again, so it is a line of minutes now rather than at stop. */
            flush_line();
        }
        return;
    }

    if (!final)
        return;

    /* A take may finish several sentences; the file's line is the take. */
    keep = strlen(g_heard);
    if (n > sizeof g_heard - 1u - keep) {
        n = knot_text_whole(text, sizeof g_heard - 1u - keep);
        if (n == 0)
            return;
    }
    memcpy(g_heard + keep, text, n);
    g_heard[keep + n] = '\0';
}


void knot_meeting_chunk(const char *text, size_t n)
{
    if (!g.on || !g.live || !text || n == 0)
        return;
    line_add(text, n);
    /* A completed chunk is finished text, not a draft: the next snapshot
     * replaces only what follows it. */
    g.line_solid = g.line_len;
}

void knot_meeting_heard(int status, const char *note)
{
    (void)note;

    if (!g.on)
        return;

    if (g.live) {
        /* The take ended. A draft that never settled is still what was heard;
         * an empty line is silence, not a line of minutes. The uplink pool is
         * the microphone's and is not the meeting's to clear. */
        if (g.line_len > 0)
            flush_line();
        return;
    }

    g_rc = status == 0 ? 1 : -1;
}

bool knot_meeting_offer(const char *take)
{
    if (!g.on || g.live || !take || !take[0] || g_rc != 0)
        return false;

    snprintf(g.sent, sizeof g.sent, "%s", take);
    g.waiting = true;
    g_rc = 2;
    g_heard[0] = '\0';
    return true;
}

void knot_meeting_unoffer(void)
{
    if (g_rc != 2)
        return;

    g_rc = 0;
    g.waiting = false;
}

/* The end of a meeting, whichever way its words were carried. */
static void finish(void);

/* The pause tail: the wire is closed, but the folder and state stay. */
static void suspend(void);

static void note(char *out, size_t cap, size_t *used, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (used)
        *used = 0;

    if (!out || cap == 0)
        return;

    va_start(ap, fmt);
    n = vsnprintf(out, cap, fmt, ap);
    va_end(ap);

    if (n < 0)
        return;

    if (used)
        *used = (size_t)n < cap ? (size_t)n : cap - 1u;
}

/* `knot_time_iso` without an offset is "YYYY-MM-DDTHH:MM:SSZ": twenty bytes,
 * the same width for every hour of every year, so the digits sit at fixed
 * places and a folder can be named from them without parsing anything. */
static bool stamp(int64_t epoch, char *date, size_t dcap, char *clock, size_t ccap)
{
    char iso[24];

    if (knot_time_iso(epoch, false, 0, iso, sizeof iso) != 20)
        return false;

    /* `snprintf` answers the length it wanted, not the length it wrote, so a
     * buffer one byte short reports eight and holds seven: the check is against
     * the room, not against the count. */
    int d = snprintf(date, dcap, "%.4s%.2s%.2s", iso, iso + 5, iso + 8);
    int c = snprintf(clock, ccap, "%.2s%.2s%.2s", iso + 11, iso + 14, iso + 17);

    return d == 8 && (size_t)d < dcap && c == 6 && (size_t)c < ccap;
}

static bool socket_url(void)
{
    const char *url = knot_settings_asr_url();

    return url && (strncmp(url, "ws://", 5) == 0 ||
                   strncmp(url, "wss://", 6) == 0);
}

/* The state file, which is the only thing that survives a reboot: the folder
 * name, or nothing when no meeting is open. */
static bool save_state(const char *dir)
{
    const size_t n = dir ? strlen(dir) : 0;

    return knot_file_write(MEET_STATE, dir ? dir : "", n) == (long)n;
}

/* The take's own name without its folder and extension: `/voice/rec/20261112/
 * 103012.wav` answers `103012`, which is the clock the line carries. The
 * recording's name is the time, so no second clock read can disagree with it. */
static bool take_base(const char *take, char *out, size_t cap)
{
    const char *slash = strrchr(take, '/');
    const char *name = slash ? slash + 1 : take;
    const char *dot = strrchr(name, '.');

    size_t n = (dot && dot != name) ? (size_t)(dot - name) : strlen(name);

    if (n == 0 || n + 1u > cap)
        return false;

    memcpy(out, name, n);
    out[n] = '\0';
    return true;
}

/* The page is a window on the folder. A meeting that resumed after a reboot has
 * its minutes on the card and nothing in RAM; the window opens on the newest
 * lines instead of on an empty page. */
typedef struct {
    char name[16];
} meet_backfill_t;

typedef struct {
    meet_backfill_t line[GLASS_N];
    int kept;
    int next;
} meet_files_t;

static bool backfill_name(const char *name, void *user)
{
    meet_files_t *b = user;
    size_t len;

    if (!name)
        return true;

    len = strlen(name);
    if (len <= 4u || len >= sizeof b->line[0].name ||
        strcmp(name + len - 4u, ".txt") != 0)
        return true;

    snprintf(b->line[b->next].name, sizeof b->line[b->next].name, "%s", name);
    b->next = (b->next + 1) % GLASS_N;
    if (b->kept < GLASS_N)
        b->kept++;
    return true;
}

/* The newest lines of a resumed meeting, read back into the glass. The names
 * are kept first and the files read after the walk: the medium is not asked to
 * open a file while it is listing the folder. */
static void glass_backfill(void)
{
    meet_files_t b;
    char path[MEET_DIR_CAP + 32u];
    char line[600];

    memset(&b, 0, sizeof b);

    if (!g.dir[0] || knot_file_each(g.dir, backfill_name, &b) < 0)
        return;

    for (int i = 0; i < b.kept; i++) {
        int slot = (b.next + GLASS_N - b.kept + i) % GLASS_N;
        knot_file_t *f;
        char *sep;
        long n;
        size_t at;
        size_t len;

        snprintf(path, sizeof path, "%s/%s", g.dir, b.line[slot].name);
        f = knot_file_open(path);
        if (!f)
            continue;
        n = knot_file_read(f, 0, line, sizeof line - 1u);
        knot_file_close(f);
        if (n <= 0)
            continue;
        line[n] = '\0';

        /* "HHMMSS  " then the words, then the newline. A lost take's line says
         * "! why" where the words would be; that is not minutes. */
        sep = strstr(line, "  ");
        if (!sep)
            continue;
        at = (size_t)(sep - line) + 2u;
        if (at >= (size_t)n || line[at] == '!')
            continue;

        len = (size_t)n - at;
        while (len > 0 && (line[at + len - 1u] == '\n' ||
                           line[at + len - 1u] == '\r'))
            len--;
        glass_push(line + at, len);
    }
}

/* Read the state file and reopen the folder it names. At boot this brings a
 * meeting back that the power cut; on re-entering the page it resumes one that
 * a leave paused. True when a meeting is now open, false when the state file
 * is empty, gone or does not name one of ours. */
bool knot_meeting_resume(void)
{
    char buf[MEET_DIR_CAP + 1u];
    knot_file_t *f;

    /* A meeting is minutes, and minutes are recognizer sentences: a board with
     * the capability off does not bring one back. The page still opens and
     * says why. */
    if (!knot_settings_asr_enabled()) {
        knot_log(KNOT_LOG_WARN, "meeting: asr.enable is off");
        return false;
    }

    f = knot_file_open(MEET_STATE);

    if (!f)
        return false;

    long n = knot_file_read(f, 0, buf, sizeof buf - 1u);

    knot_file_close(f);

    if (n <= 0)
        return false;

    buf[n] = '\0';

    /* A state file is written by this module, but a card is not the board's
     * alone: a name that is not one of ours is not a meeting. That prefix is
     * the guard. Whether the folder is still there is not - a medium with no
     * directories has no name for one - and it needs no guard: a folder that
     * has gone makes every write fail, and the meeting then records nothing
     * rather than recording somewhere else. */
    if (strncmp(buf, MEET_ROOT "/", sizeof MEET_ROOT) != 0)
        return false;

    /* The read is bounded by this buffer already, and the bound is said again:
     * a folder name cut in the middle is a name nothing will ever find. */
    snprintf(g.dir, sizeof g.dir, "%.*s", (int)(sizeof g.dir - 1u), buf);
    g.on = true;
    g.closing = false;
    g.pausing = false;
    /* A resumed meeting is a meeting, not the summary of the one before it. */
    summary_reset();
    /* The page is the card's newest lines, not an empty one: a resumed meeting
     * already holds the minutes before the power went. */
    g.glass_n = 0;
    g.glass_seq = 0;
    glass_backfill();

    /* A meeting records straight through: the recorder is always continuous,
     * so the room is one take on the card whether or not a socket is there to
     * transcribe it. The storage ceiling still splits the file. */
    g.live = socket_url();

    /* Opening a meeting arms the microphone. A meeting that comes back with
     * the power has to do the same, or the page is up and the room is not.
     * Half duplex is inside: the room being heard stops the answer that is
     * sounding, then the microphone opens. */
    (void)knot_voice_listen(true);

    knot_log(KNOT_LOG_INFO, "meeting: resumed %s", g.dir);
    return true;
}

bool knot_meeting_open(char *out, size_t cap, size_t *used)
{
    int64_t epoch;
    char date[12];
    char clock[12];
    /* `MEET_ROOT` and a date, and nothing else: narrowing it here lets the
     * compiler see that the folder below cannot be cut, which the target's
     * `-Wformat-truncation` asks of every `snprintf` and the host's does not. */
    char day[32];

    knot_latency_ts(KNOT_LAT_MEET_OPEN_START);

    if (!knot_settings_asr_enabled()) {
        note(out, cap, used, "the ASR service is not configured or unavailable");
        return false;
    }

    if (g.on) {
        note(out, cap, used, "a meeting is already open: %s", g.dir);
        return false;
    }

    if (!knot_time_epoch(&epoch)) {
        note(out, cap, used, "no wall clock: a folder needs a time to be found by");
        return false;
    }

    if (!stamp(epoch, date, sizeof date, clock, sizeof clock)) {
        note(out, cap, used, "the clock gave no date");
        return false;
    }

    if (!knot_file_mkdir(MEET_ROOT)) {
        note(out, cap, used, "the card will not hold " MEET_ROOT);
        return false;
    }

    snprintf(day, sizeof day, "%s/%s", MEET_ROOT, date);

    if (!knot_file_mkdir(day)) {
        note(out, cap, used, "the card will not hold %s", day);
        return false;
    }

    snprintf(g.dir, sizeof g.dir, "%s/%s", day, clock);

    if (!knot_file_mkdir(g.dir)) {
        note(out, cap, used, "the card will not hold %s", g.dir);
        g.dir[0] = '\0';
        return false;
    }

    if (!save_state(g.dir)) {
        note(out, cap, used, "the card will not take " MEET_STATE);
        g.dir[0] = '\0';
        return false;
    }

    /* A meeting records through the realtime socket; `g.live` says whether the
     * configured URL is one. The session belongs to intake and opens on the
     * next idle step: opening a folder is not opening a socket. */
    g.live = socket_url();

    g.on = true;
    g.closing = false;
    g.line_len = 0;
    g.line_solid = 0;
    g.line[0] = '\0';
    g.seq = 0;
    g.waiting = false;
    /* A new meeting is a new page, not the summary the last one left. */
    summary_reset();
    /* The page is the new meeting's. Rows kept from the meeting that ended are
     * what a stop left readable; a new folder starts under an empty page, or
     * the last hour would sit under the first minute of the next. */
    g.glass_n = 0;
    g.glass_seq = 0;
    g_rc = 0;
    g_heard[0] = '\0';
    g.sent[0] = '\0';

    /* The recorder is the source; a meeting with a closed microphone is a
     * folder nobody will ever write to. It records straight through - one
     * continuous take, split only at the storage ceiling. Half duplex is
     * inside: the room stops the answer that is sounding, then the microphone
     * opens. */
    (void)knot_voice_listen(true);

    knot_latency_ts(KNOT_LAT_MEET_OPEN_DONE);
    note(out, cap, used, "meeting open: %s", g.dir);
    return true;
}

void knot_meeting_close(void)
{
    if (g.closing)
        return;

    /* A paused meeting is also endable: its wire is already closed and its
     * lines are flushed, so ending it is just the summary and the folder, with
     * no session still settling. */
    if (!g.on) {
        if (knot_meeting_paused())
            finish();
        return;
    }

    if (g.live && knot_asr_busy()) {
        /* Enter closing before stopping the source, so intake cannot mistake
         * the microphone shutdown for an interrupted ordinary session. */
        g.closing = true;
        (void)knot_voice_listen(false);
        /* This may not be the loop task; the request is applied by the poll
         * that owns the socket and the sink. */
        if (knot_asr_capturing())
            knot_asr_end_async();
        else if (!knot_asr_ending())
            knot_asr_interrupt_async();
        return;
    }

    (void)knot_voice_listen(false);
    if (g.live)
        flush_line();

    finish();
}

/* Stop the wire but keep the meeting: the folder, its state file and its
 * section count all stay, so re-entering the page resumes it. Only a stop
 * (`knot_meeting_close`) finalizes. A pause is "close the ear now": the live
 * session is interrupted rather than drained, so the ear drops in one step
 * instead of waiting out the uplink's backlog. The poll then takes the suspend
 * path once the session is gone. */
void knot_meeting_pause(void)
{
    if (!g.on || g.closing)
        return;

    if (g.live && knot_asr_busy()) {
        g.closing = true;
        g.pausing = true;
        (void)knot_voice_listen(false);
        knot_asr_interrupt_async();
        return;
    }

    (void)knot_voice_listen(false);
    if (g.live)
        flush_line();

    suspend();
}

/* The clock a line is named by, `HHMMSS`, or the sequence number when the board
 * has no fix: a minute nobody can name is still a minute. */
static void line_stamp(char *out, size_t cap)
{
    int64_t epoch;
    char iso[24];

    if (knot_time_epoch(&epoch) &&
        knot_time_iso(epoch, false, 0, iso, sizeof iso) == 20) {
        snprintf(out, cap, "%.2s%.2s%.2s", iso + 11, iso + 14, iso + 17);
        return;
    }

    snprintf(out, cap, "%04u", (unsigned)++g.seq);
}

/* The line a file holds, handed to the medium in pieces: the stamp, the words
 * and the newline. It is a fill rather than a buffer because a sentence is
 * whatever the service settled, and a line that had to fit a buffer would be a
 * sentence someone cut. */
typedef struct {
    const char *head;
    size_t head_len;
    size_t head_at;
    const char *words;
    size_t words_len;
    size_t words_at;
    bool newline;
} line_write_t;

static size_t line_write(void *user, char *out, size_t cap)
{
    line_write_t *w = user;

    if (cap == 0)
        return 0;

    if (w->head_at < w->head_len) {
        size_t n = w->head_len - w->head_at;

        if (n > cap)
            n = cap;
        memcpy(out, w->head + w->head_at, n);
        w->head_at += n;
        return n;
    }

    if (w->words_at < w->words_len) {
        size_t n = w->words_len - w->words_at;

        if (n > cap)
            n = cap;
        memcpy(out, w->words + w->words_at, n);
        w->words_at += n;
        return n;
    }

    if (!w->newline) {
        w->newline = true;
        out[0] = '\n';
        return 1;
    }

    return 0;
}

/* One file in the meeting: the name, and the line it holds.
 *
 * `unique` is what a name means. A take owns its own file, so a second write for
 * the same take replaces what the first said. A live line is named for a second,
 * and two utterances inside one second are two lines, not one written over the
 * other. */
static bool put_line(const char *base, const char *words, size_t len, bool ok,
                     bool unique)
{
    char path[MEET_DIR_CAP + 40u];
    char name[16];
    char head[160];
    const size_t words_len = ok && words ? len : 0;
    int n;

    if (!g.on || !base || !base[0])
        return false;

    if (ok) {
        n = snprintf(head, sizeof head, "%s  ", base);
    } else {
        const char *why = knot_asr_note();

        n = snprintf(head, sizeof head, "%s  ! %s", base,
                     (why && why[0]) ? why : "nothing was heard");
    }

    if (n < 0)
        return false;

    if ((size_t)n >= sizeof head)
        n = (int)sizeof head - 1;   /* the diagnosis is cut, the minutes are not */

    line_write_t w = {
        .head = head,
        .head_len = (size_t)n,
        .words = ok && words ? words : "",
        .words_len = words_len,
    };
    const long expect = (long)(w.head_len + w.words_len + 1u);

    /* The words go to the medium in chunks instead of into a line-sized
     * buffer. A sentence therefore has no length of its own to be cut at; the
     * only bound left is the card. */
    if (!unique) {
        snprintf(path, sizeof path, "%s/%s.txt", g.dir, base);
        return knot_file_write_stream(path, line_write, &w) == expect;
    }

    for (unsigned tries = 1; tries <= 9u; tries++) {
        if (tries == 1u)
            snprintf(name, sizeof name, "%s", base);
        else
            snprintf(name, sizeof name, "%s-%u", base, tries);

        snprintf(path, sizeof path, "%s/%s.txt", g.dir, name);

        if (!knot_file_exists(path))
            return knot_file_write_stream(path, line_write, &w) == expect;
    }

    return false;
}

bool knot_meeting_keep(const char *take, const char *words, size_t len, bool ok)
{
    char base[32];

    if (!g.on || !take || !take_base(take, base, sizeof base))
        return false;

    if (ok)
        glass_push(words, len);

    return put_line(base, words, len, ok, false);
}

/* ---- a live transcript ---- */

/* A draft is the current sentence as a snapshot: it replaces what came after
 * the last settled sentence. A `finish_text` settles one, so a correction the
 * service made at the end is not lost. */
static void clip_glass(char *dst, size_t cap, const char *src, size_t len)
{
    size_t n = len;

    if (n >= cap)
        n = knot_text_whole(src, cap - 1u);

    if (n > 0)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

static void glass_push(const char *text, size_t len)
{
    if (!text || len == 0)
        return;

    if (g.glass_n == GLASS_N) {
        memmove(g.glass[0], g.glass[1], (GLASS_N - 1) * GLASS_LEN);
        memmove(g.glass_no, g.glass_no + 1, (GLASS_N - 1) * sizeof g.glass_no[0]);
        g.glass_n = GLASS_N - 1;
    }

    clip_glass(g.glass[g.glass_n], GLASS_LEN, text, len);
    g.glass_no[g.glass_n] = ++g.glass_seq;
    g.glass_n++;
}

static void flush_line(void)
{
    if (g.line_len == 0)
        return;

    char base[8];

    line_stamp(base, sizeof base);
    glass_push(g.line, g.line_len);

    (void)put_line(base, g.line, g.line_len, true, true);

    g.line_len = 0;
    g.line_solid = 0;
    g.line[0] = '\0';
}

static void line_add(const char *text, size_t len)
{
    while (len > 0) {
        size_t room = sizeof g.line - 1u - g.line_len;

        if (room == 0) {
            flush_line();
            room = sizeof g.line - 1u;
        }

        size_t n = len < room ? len : room;

        if (n < len) {
            n = knot_text_whole(text, n);
            if (n == 0) {
                if (g.line_len == 0)
                    return;
                flush_line();
                continue;
            }
        }

        memcpy(g.line + g.line_len, text, n);
        g.line_len += n;
        g.line[g.line_len] = '\0';
        text += n;
        len -= n;
    }
}

static bool count_txt(const char *name, void *user)
{
    int *lines = user;
    size_t n = name ? strlen(name) : 0;

    if (n > 4 && strcmp(name + n - 4, ".txt") == 0)
        (*lines)++;

    return true;
}

/* ---- the summary a close leaves on the page ---- */

static bool wire_wanted(void)
{
    /* Translate is the one page that owns the same kind of request. A turn or
     * an open meeting needs the wire now; all of them outrank a summary being
     * written. */
    const char *app = knot_app_name();

    return (app && strcmp(app, "translate") == 0) || knot_turn_busy() ||
           knot_meeting_on() || knot_meeting_settling() ||
           knot_transform_busy();
}

static void summary_reset(void)
{
    g_sum.phase = SUM_NONE;
    g_sum.ok = false;
    g_sum.done = false;
    g_sum.status = 0;
    g_sum.dir[0] = '\0';
    g_sum.len = 0;
    g_sum.text[0] = '\0';
    g_sum.req_len = 0;
    g_sum.req_at = 0;
    g_sum.line_len = 0;
    g_sum.discard = false;
    g_sum.tries = 0;
    g_sum.retry_at = 0;
}

/* Remove the folder and its files. Names are collected first and removed after
 * the walk: both FATFS and LittleFS leave a directory scan halfway when the
 * entry under it goes. */
typedef struct {
    char name[SUM_FILES][SUM_NAME];
    int n;
} sum_remove_t;

static bool sum_collect(const char *name, void *user)
{
    sum_remove_t *c = user;

    if (name && c->n < SUM_FILES) {
        snprintf(c->name[c->n], SUM_NAME, "%s", name);
        c->n++;
    }
    return true;
}

static void dir_remove(const char *dir)
{
    if (!dir || !dir[0])
        return;

    for (;;) {
        sum_remove_t c = { 0 };
        int got = knot_file_each(dir, sum_collect, &c);

        if (got <= 0)
            break;

        for (int i = 0; i < c.n; i++) {
            char path[MEET_DIR_CAP + SUM_NAME + 2u];

            if (snprintf(path, sizeof path, "%s/%s", dir, c.name[i]) > 0)
                (void)knot_file_remove(path);
        }

        if (got <= SUM_FILES)
            break;
    }

    (void)knot_file_remove(dir);
}

static bool append_raw(const char *s, size_t n)
{
    if (g_sum.req_len + n + 1u >= sizeof g_sum.req)
        return false;
    memcpy(g_sum.req + g_sum.req_len, s, n);
    g_sum.req_len += n;
    g_sum.req[g_sum.req_len] = '\0';
    return true;
}

/* One byte of transcript as JSON string content. A newline is a `\n` escape,
 * not a literal one: a JSON string cannot carry a raw line break. */
static bool append_char(char c)
{
    char esc[8];

    if (c == '"' || c == '\\') {
        esc[0] = '\\';
        esc[1] = c;
        return append_raw(esc, 2);
    }
    if (c == '\n')
        return append_raw("\\n", 2);
    if (c == '\t')
        return append_raw("\\t", 2);
    if (c == '\r')
        return true;
    if ((unsigned char)c < 0x20u)
        return append_raw(" ", 1);

    esc[0] = c;
    return append_raw(esc, 1);
}

typedef struct {
    bool full;
} sum_append_t;

static bool sum_append_file(const char *name, void *user)
{
    sum_append_t *ctx = user;
    size_t n = name ? strlen(name) : 0;

    if (n <= 4 || strcmp(name + n - 4, ".txt") != 0)
        return true;

    char path[MEET_DIR_CAP + 32u];
    int made = snprintf(path, sizeof path, "%s/%s", g_sum.dir, name);

    if (made <= 0 || (size_t)made >= sizeof path)
        return true;

    knot_file_t *f = knot_file_open(path);

    if (!f)
        return true;

    char buf[160];

    /* Read from the front, a slice at a time. */
    long size = knot_file_size(f);
    long off = 0;

    while (off < size) {
        long want = size - off;

        if (want > (long)sizeof buf)
            want = (long)sizeof buf;

        long got = knot_file_read(f, off, buf, (size_t)want);

        if (got <= 0)
            break;
        off += got;

        for (long i = 0; i < got; i++) {
            if (!append_char(buf[i])) {
                ctx->full = true;
                break;
            }
        }
        if (ctx->full)
            break;
    }

    knot_file_close(f);
    /* A separator between the lines is JSON's escaped newline, not a raw one:
     * a literal line break inside a string is the 400 the endpoint sends back. */
    (void)append_raw("\\n", 2);
    return !ctx->full;
}

static bool build_request(void)
{
    const char *model = knot_core.cfg.model ? knot_core.cfg.model : "knot";

    g_sum.req_len = 0;
    g_sum.req_at = 0;
    g_sum.req[0] = '\0';

    static const char SYSTEM[] =
        "You write the closing summary of a meeting on a small embedded board. "
        "Read the transcript and answer in the transcript's language. Write a "
        "professional, concise summary: the gist, the decisions, the action "
        "items and the open questions the transcript actually names. Keep it "
        "to a few short lines - about 200 Chinese characters or 120 words - so "
        "it fits one small screen. Plain text, no markdown, no preamble.";

    char head[1024];
    int n = snprintf(head, sizeof head,
                     "{\"model\":\"%s\",\"stream\":true,"
                     "\"thinking\":{\"type\":\"disabled\"},\"max_tokens\":280,"
                     "\"messages\":[{\"role\":\"system\",\"content\":\"%s\"},"
                     "{\"role\":\"user\",\"content\":\"Meeting %s. Transcript:",
                     model, SYSTEM, g_sum.dir);

    if (n <= 0 || (size_t)n >= sizeof head)
        return false;
    if (!append_raw(head, (size_t)n))
        return false;
    if (!append_raw("\\n", 2))
        return false;

    sum_append_t ctx = { .full = false };

    (void)knot_file_each(g_sum.dir, sum_append_file, &ctx);

    if (ctx.full && !append_raw("\\n[transcript cut]\\n", 20))
        return false;

    return append_raw("\"}]}", 4);
}

static size_t req_source(void *user, char *out, size_t cap)
{
    (void)user;

    size_t left = g_sum.req_len - g_sum.req_at;

    if (left == 0)
        return 0;
    if (cap > left)
        cap = left;

    memcpy(out, g_sum.req + g_sum.req_at, cap);
    g_sum.req_at += cap;
    return cap;
}

/* ---- the answer's SSE ---- */

static void put_out(char c)
{
    /* A summary longer than the buffer is cut at a character edge below; a
     * byte-at-a-time cap here would split a Chinese character. The byte is
     * dropped rather than allowed to overflow. */
    if (g_sum.len < SUM_TEXT)
        g_sum.text[g_sum.len++] = c;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static void put_utf8(unsigned cp)
{
    if (cp < 0x80u) {
        put_out((char)cp);
    } else if (cp < 0x800u) {
        put_out((char)(0xC0u | (cp >> 6)));
        put_out((char)(0x80u | (cp & 0x3Fu)));
    } else {
        put_out((char)(0xE0u | (cp >> 12)));
        put_out((char)(0x80u | ((cp >> 6) & 0x3Fu)));
        put_out((char)(0x80u | (cp & 0x3Fu)));
    }
}

/* One `data:` line's `delta.content`. The transport has already cut the stream
 * into lines; this is the one field a summary keeps. */
static void take_content(const char *p)
{
    const char *k = strstr(p, "\"content\":");

    if (!k)
        return;

    k += sizeof "\"content\":" - 1u;
    while (*k == ' ')
        k++;
    if (*k != '"')
        return;
    k++;

    while (*k && *k != '"') {
        char c = *k++;

        if (c == '\\' && *k) {
            char e = *k++;

            switch (e) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            case '/': c = '/'; break;
            case 'u': {
                unsigned cp = 0;
                bool ok = true;

                for (int i = 0; i < 4; i++) {
                    int v = hexval(*k);
                    if (v < 0) {
                        ok = false;
                        break;
                    }
                    cp = (cp << 4) | (unsigned)v;
                    k++;
                }
                if (ok)
                    put_utf8(cp);
                continue;
            }
            default: c = e; break;
            }
        }
        put_out(c);
    }
}

static void handle_line(void)
{
    /* An empty SSE line is normal framing. The buffer still holds the previous
     * line, so it has to be cut here: without this, the blank line after every
     * event re-read that event and appended its delta a second time. */
    g_sum.line[g_sum.line_len] = '\0';

    char *p = g_sum.line;

    if (g_sum.line_len && p[g_sum.line_len - 1u] == '\r')
        p[--g_sum.line_len] = '\0';

    if (strncmp(p, "data:", 5) != 0)
        return;

    p += 5;
    while (*p == ' ')
        p++;
    if (strcmp(p, "[DONE]") == 0)
        return;

    take_content(p);
}

static void on_delta(const char *bytes, size_t len, void *user)
{
    (void)user;

    for (size_t i = 0; i < len; i++) {
        char c = bytes[i];

        if (c == '\n') {
            if (!g_sum.discard)
                handle_line();
            g_sum.line_len = 0;
            g_sum.line[0] = '\0';
            g_sum.discard = false;
            continue;
        }
        if (g_sum.discard)
            continue;

        if (g_sum.line_len + 1u < sizeof g_sum.line) {
            g_sum.line[g_sum.line_len++] = c;
            g_sum.line[g_sum.line_len] = '\0';
        } else {
            g_sum.discard = true;
            g_sum.line_len = 0;
        }
    }
}

static void on_done(int status, void *user)
{
    (void)user;
    g_sum.status = status;
    g_sum.done = true;
}

static void summary_done(bool ok, const char *note)
{
    size_t whole;

    if (note) {
        size_t n = strlen(note);

        if (n >= sizeof g_sum.text)
            n = sizeof g_sum.text - 1u;
        memcpy(g_sum.text, note, n);
        g_sum.text[n] = '\0';
        g_sum.len = n;
    }

    /* A summary cut inside a Chinese character is not one the model wrote; the
     * buffer's byte cap is trimmed back to the last whole character. */
    whole = knot_text_whole(g_sum.text, g_sum.len);
    g_sum.len = whole;
    g_sum.text[g_sum.len] = '\0';
    g_sum.ok = ok;

    dir_remove(g_sum.dir);
    g_sum.dir[0] = '\0';
    g_sum.phase = SUM_DONE;
    knot_log(KNOT_LOG_INFO, "meeting: summary %s (%u B)",
             g_sum.ok ? "ready" : "failed", (unsigned)g_sum.len);
}

static void summary_fail(const char *why)
{
    knot_log(KNOT_LOG_WARN, "meeting: summary failed: %s", why);
    g_sum.phase = SUM_NONE;
    g_sum.done = false;
    g_sum.tries++;

    if (g_sum.tries >= SUM_TRIES) {
        summary_done(false, "summary unavailable");
        return;
    }
    g_sum.retry_at = knot_time_mono_ms() + SUM_RETRY_MS;
}

static void summary_start(void)
{
    int lines = 0;

    /* An empty meeting has nothing to ask about: show the note and remove the
     * folder without spending a request. */
    if (knot_file_each(g_sum.dir, count_txt, &lines) < 0)
        lines = 0;

    if (lines == 0) {
        summary_done(true, "no words were heard");
        return;
    }

    if (!build_request()) {
        summary_fail("the request would not fit");
        return;
    }

    if (!knot_core.cfg.url || !knot_core.cfg.url[0]) {
        summary_fail("no model endpoint");
        return;
    }

    const char *block = knot_net_block(knot_core.cfg.url);

    if (block) {
        summary_fail(block);
        return;
    }

    g_sum.done = false;
    g_sum.status = 0;
    g_sum.len = 0;
    g_sum.text[0] = '\0';
    g_sum.line_len = 0;
    g_sum.discard = false;
    g_sum.req_at = 0;

    g_sum.sink.on_delta = on_delta;
    g_sum.sink.on_done = on_done;
    g_sum.sink.user = NULL;
    g_sum.sink.refusals = false;

    int rc = knot_net_post_wait(knot_core.cfg.url, knot_core.cfg.auth,
                                "application/json", req_source, NULL, &g_sum.sink,
                                SUM_WAIT_MS);

    if (rc != KNOT_NET_STARTED) {
        if (rc == KNOT_NET_BUSY) {
            g_sum.retry_at = knot_time_mono_ms() + 1000u;
            g_sum.phase = SUM_NONE;
            return;
        }
        summary_fail("the transport would not start");
        return;
    }

    g_sum.phase = SUM_WAIT;
    g_sum.started = knot_time_mono_ms();
    g_sum.tries = 0;
    g_sum.retry_at = 0;
    knot_log(KNOT_LOG_INFO, "meeting: summarizing %s", g_sum.dir);
}

static void summary_begin(const char *dir)
{
    summary_reset();

    if (!dir || !dir[0])
        return;

    snprintf(g_sum.dir, sizeof g_sum.dir, "%s", dir);
    /* The request itself starts on the next poll, once the wire is free: a
     * close may land under a turn or a translate page, and neither should have
     * the wire taken from it. */
}

static void summary_poll(void)
{
    if (g_sum.phase == SUM_WAIT) {
        if (wire_wanted()) {
            knot_net_cancel();
            g_sum.phase = SUM_NONE;
            g_sum.done = false;
            g_sum.retry_at = 0;
            return;
        }

        (void)knot_net_poll();

        if (!g_sum.done) {
            if (knot_time_mono_ms() - g_sum.started > SUM_WAIT_MS) {
                knot_net_cancel();
                summary_fail("the wait passed");
            }
            return;
        }

        g_sum.phase = SUM_NONE;

        if (g_sum.status >= 200 && g_sum.status <= 299 && g_sum.len > 0)
            summary_done(true, NULL);
        else
            summary_fail(g_sum.status > 0 ? "the endpoint refused" : "no answer");
        return;
    }

    if (g_sum.phase != SUM_NONE)
        return;

    if (g_sum.retry_at && (int32_t)(knot_time_mono_ms() - g_sum.retry_at) < 0)
        return;

    if (wire_wanted())
        return;

    if (g_sum.dir[0])
        summary_start();
}

static void finish(void)
{
    /* The meeting is named the moment it closes: the model is asked once for a
     * one-screen summary, which the page shows, and the folder is then removed.
     * The summary is not a memory - no clue, no index, nothing stays. */
    summary_begin(g.dir);

    (void)save_state(NULL);

    /* The meeting's take is over: the recorder always closes on the switch,
     * and a take still open is closed and kept, so the last seconds of the
     * meeting are on the card even though no new words will be added. */

    knot_log(KNOT_LOG_INFO, "meeting: closed %s", g.dir);

    /* The glass keeps its rows. Closing the folder is not closing the page: a
     * stop from the cable leaves the page up, and the minutes that were read
     * there must not vanish under the person. The next meeting clears them as
     * it opens. */
    g.on = false;
    g.closing = false;
    g.pausing = false;
    g.waiting = false;
    g_rc = 0;
    g.live = false;
    g.line_len = 0;
    g.line_solid = 0;
    g.line[0] = '\0';
    g.dir[0] = '\0';
    g.sent[0] = '\0';
}

/* A pause is not the end of the meeting. The wire is closed the same way a
 * stop closes it, but the state file keeps naming the folder, so re-entering
 * the page (or a reboot) resumes it. No summary, no clue, no cleared state:
 * the meeting is still open, only its page is gone. */
static void suspend(void)
{
    knot_log(KNOT_LOG_INFO, "meeting: paused %s", g.dir);

    g.on = false;
    g.closing = false;
    g.pausing = false;
    g.waiting = false;
    g_rc = 0;
    g.live = false;
    g.line_len = 0;
    g.line_solid = 0;
    g.line[0] = '\0';
    g.sent[0] = '\0';
    /* `g.dir` stays: the state file holds the folder, so a resume or a reboot
     * reopens the same meeting. */
}

void knot_meeting_poll(void)
{
    /* A summary owed by a meeting that has already closed is between-turn work:
     * it runs even though this meeting is over, and yields to the next one. */
    summary_poll();

    if (!g.on)
        return;

    if (g.live) {
        /* Settled sentences are written as they arrive. A draft that never
         * settled is written from `knot_meeting_heard`; a close waits for that,
         * then releases the socket if no take is open. */
        if (g.closing && knot_asr_busy() && !knot_asr_capturing() &&
            !knot_asr_ending())
            knot_asr_interrupt();
        if (g.closing && !knot_asr_busy()) {
            if (g.pausing)
                suspend();
            else
                finish();
        }
        return;
    }

    if (g_rc == 0 || g_rc == 2)
        return;

    (void)knot_meeting_keep(g.sent, g_heard, strlen(g_heard), g_rc > 0);
    g_rc = 0;
    g.waiting = false;
}

bool knot_meeting_on(void)
{
    return g.on;
}

bool knot_meeting_paused(void)
{
    return !g.on && g.dir[0] != '\0';
}

bool knot_meeting_settling(void)
{
    return g.closing;
}

const char *knot_meeting_where(void)
{
    return g.on ? g.dir : "";
}

int knot_meeting_rows(void)
{
    /* The rows outlive the folder: a stop leaves the page up, and the minutes
     * on it are still what the room said. The next meeting measures its own. */
    return g.glass_n;
}

/* The bytes that fit in `out`, cut on a character. The length is what was
 * stored: a caller that draws `out` for this many bytes stays inside it. */
static size_t copy_fit(char *out, size_t cap, const char *src)
{
    size_t len;
    size_t n;

    if (!out || cap == 0)
        return 0;
    if (!src || !src[0]) {
        out[0] = '\0';
        return 0;
    }

    len = strlen(src);
    n = len < cap ? len : knot_text_whole(src, cap - 1u);
    if (n > 0)
        memcpy(out, src, n);
    out[n] = '\0';
    return n;
}

size_t knot_meeting_row(int from_oldest, char *out, size_t cap)
{
    if (!out || cap == 0 || from_oldest < 0 || from_oldest >= g.glass_n)
        return 0;

    return copy_fit(out, cap, g.glass[from_oldest]);
}

/* The number the row at the same index carries. A page that reads the window
 * more than once uses it to tell a row it has already drawn from the next one,
 * so a transcript can grow on the page past the rows the glass holds. Zero
 * when there is no such row. */
uint32_t knot_meeting_row_seq(int from_oldest)
{
    if (from_oldest < 0 || from_oldest >= g.glass_n)
        return 0;

    return g.glass_no[from_oldest];
}

size_t knot_meeting_live(char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;

    if (!g.on || g.line_len == 0) {
        out[0] = '\0';
        return 0;
    }

    return copy_fit(out, cap, g.line);
}

size_t knot_meeting_status(char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;

    if (!g.on) {
        if (g.dir[0])
            return (size_t)snprintf(out, cap, "paused, %s", g.dir);
        return (size_t)snprintf(out, cap, "off");
    }

    return (size_t)snprintf(out, cap, "on, %s%s", g.dir,
                            g.waiting ? ", waiting for words" : "");
}

bool knot_meeting_summarizing(void)
{
    return g_sum.phase == SUM_WAIT;
}

bool knot_meeting_summary_ready(void)
{
    return g_sum.phase == SUM_DONE;
}

bool knot_meeting_ended(void)
{
    /* The meeting is over and the summary that closes it is owed or shown: the
     * summary folder is still named, or the summary has already landed. This is
     * the page's "ended" state, distinct from idle (never started) and paused
     * (folder kept, nothing to summarize). */
    return !g.on && (g_sum.dir[0] != '\0' || g_sum.phase == SUM_DONE);
}

size_t knot_meeting_summary_text(char *out, size_t cap)
{
    if (g_sum.phase != SUM_DONE)
        return copy_fit(out, cap, "");

    return copy_fit(out, cap, g_sum.text);
}
