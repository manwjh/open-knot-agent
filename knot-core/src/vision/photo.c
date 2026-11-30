#include "knot/vision.h"

#include "knot_internal.h"

#include "knot/app.h"
#include "knot/camera.h"
#include "knot/card.h"
#include "knot/knot.h"
#include "knot/log.h"
#include "knot/memory.h"
#include "knot/rtos.h"
#include "knot/store.h"
#include "knot/view.h"

#include "text/text.h"

#include "json/json.h"

#include <stdio.h>
#include <string.h>

/* The photograph half of the eye: one photograph at a time, and the card is
 * where it lives. The paint task only says a press happened; the shutter, the
 * filing and the recognition are the loop's, for the same reason a turn is: a
 * sensor blocks, and the loop is the one task that may spend the wire. */

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

/* Every photograph is a JPEG and a raw RGB565 copy of the panel's picture, both
 * on the card: the JPEG is what vision and a PC read, the raw copy is what a
 * later face can draw without a decoder. Only the newest picture is held in
 * RAM; the rest are files.
 *
 * The index is read to append one line and to answer one search, so it is held
 * whole. Twelve kilobytes is the newest few hundred photographs; older lines
 * fall off the front a line at a time, and the photographs themselves are
 * untouched - what leaves is the board's line about them. */
#define INDEX_BYTES (12u * 1024u)
#define DESC_BYTES  400u
#define PATH_BYTES  96u
#define STAMP_BYTES 24u

static char g_index[INDEX_BYTES] KNOT_EXT_RAM_BSS;
static bool g_pending;
static bool g_deferred_logged;
static unsigned g_seq;
static char g_capture_note[96];   /* the shutter's last refusal, for a caller */

/* The quick actions a photograph can take, offered to the person after a
 * capture. `vision` NULL asks the vision model for its default description; the
 * other two name their own question. `ask` is what the agent answers once the
 * person chooses the option. */
static const knot_vision_option_t OPTIONS[] = {
    { "What is this",
      NULL,
      "What is this?" },
    { "Extract card",
      "Extract the name, phone, and company from this card.",
      "Extract the card information." },
    { "Read text",
      "Read all the text in this image, word for word.",
      "Read the text in this photo." },
};

const knot_vision_option_t *knot_vision_options(unsigned *count)
{
    if (count)
        *count = (unsigned)(sizeof OPTIONS / sizeof OPTIONS[0]);
    return OPTIONS;
}

/* A bare digit or its English word ("1"/"one", ...), case-insensitive. */
static bool number_word(const char *text, size_t len, const char *word)
{
    size_t n = strlen(word);

    if (len != n)
        return false;

    for (size_t i = 0; i < n; i++) {
        char a = text[i], b = word[i];

        if (a >= 'A' && a <= 'Z')
            a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z')
            b = (char)(b - 'A' + 'a');
        if (a != b)
            return false;
    }
    return true;
}

const knot_vision_option_t *knot_vision_option(const char *text, size_t len,
                                               unsigned *number)
{
    static const char *const WORDS[] = {
        "one", "two", "three", "four", "five", "six", "seven", "eight", "nine"
    };

    if (number)
        *number = 0;
    if (!text || len == 0)
        return NULL;

    unsigned idx = 0;

    if (len == 1 && text[0] >= '1' && text[0] <= '9')
        idx = (unsigned)(text[0] - '0');
    else
        for (unsigned i = 0; i < sizeof WORDS / sizeof WORDS[0]; i++)
            if (number_word(text, len, WORDS[i])) {
                idx = i + 1u;
                break;
            }

    if (idx == 0)
        return NULL;

    unsigned count = 0;

    (void)knot_vision_options(&count);
    if (idx > count)
        return NULL;

    if (number)
        *number = idx;
    return &OPTIONS[idx - 1u];
}

static void say(const char *text)
{
    knot_log(KNOT_LOG_WARN, "%s", text);
    knot_view_note(text);
}

/* A capture refusal is said on the note row and kept for the caller - the
 * `look` tool returns it as the tool's answer, the photo key lets the note
 * stand. */
static const char *refuse(const char *text)
{
    say(text);
    snprintf(g_capture_note, sizeof g_capture_note, "%s", text);
    return NULL;
}

size_t knot_vision_photo_record(const char *ask, const char *rel, char *out,
                                size_t cap)
{
    size_t prefix = strlen(KNOT_VISION_PHOTO_DIR) + 1u;

    if (!ask || !ask[0] || !rel || !out || cap == 0)
        return 0;
    if (strncmp(rel, KNOT_VISION_PHOTO_DIR "/", prefix) != 0 || !rel[prefix])
        return 0;

    int n = snprintf(out, cap, "%s\nphoto: %s", ask, rel);

    if (n <= 0 || (size_t)n >= cap)
        return 0;
    return (size_t)n;
}

void knot_vision_photo_request(void)
{
    /* The paint task asks and the loop serves, so the flag is taken under the
     * same lock the panel uses: one task reading it as the other clears it is
     * a press that either never happened or happened twice. */
    knot_lock();
    g_pending = true;
    knot_unlock();
}

bool knot_vision_photo_pending(void)
{
    knot_lock();
    bool pending = g_pending;

    knot_unlock();
    return pending;
}

/* ---- names ---------------------------------------------------------------- */

/* `YYYYMMDD-HHMMSS`, from the clock the board has, or `boot-<n>` when it has no
 * fix: a name that sorts and reads as a time is worth one conversion, and a
 * board that has not heard the hour has no right to invent one. */
static bool stamp_now(char *out, size_t cap)
{
    int64_t epoch;

    if (!knot_time_epoch(&epoch) || epoch <= 0)
        return false;

    char iso[32];
    size_t n = knot_time_iso(epoch, false, 0, iso, sizeof iso);

    if (n == 0 || n >= sizeof iso)
        return false;

    size_t at = 0;

    for (size_t i = 0; i < n && at + 1 < cap; i++) {
        if (iso[i] == '-' || iso[i] == ':')
            continue;
        if (iso[i] == 'T') {
            out[at++] = '-';
            continue;
        }
        if (iso[i] == 'Z')
            break;
        out[at++] = iso[i];
    }

    out[at] = '\0';
    return at > 0;
}

/* A card-relative name that is not taken yet, and the full VFS path the camera
 * writes. The sequence is in the name because two photographs can land in one
 * second, which is exactly what the double press makes possible. */
static bool next_name(char *rel, size_t rel_cap, char *full, size_t full_cap)
{
    const char *root = knot_sd_root();

    if (!root || !root[0])
        return false;

    char stamp[STAMP_BYTES] = "";

    (void)stamp_now(stamp, sizeof stamp);

    for (unsigned tries = 0; tries < 200u; tries++) {
        unsigned seq = ++g_seq;
        int n;

        if (stamp[0])
            n = snprintf(rel, rel_cap, "%s/%s-%u.jpg", KNOT_VISION_PHOTO_DIR,
                         stamp, seq);
        else
            n = snprintf(rel, rel_cap, "%s/boot-%u.jpg", KNOT_VISION_PHOTO_DIR,
                         seq);

        if (n <= 0 || (size_t)n >= rel_cap)
            return false;
        if (!knot_file_exists(rel))
            break;
    }

    size_t root_len = strlen(root);
    int made = snprintf(full, full_cap, "%s%s%s", root,
                        root[root_len - 1u] == '/' ? "" : "/", rel);

    return made > 0 && (size_t)made < full_cap;
}

/* ---- the index ------------------------------------------------------------ */

static size_t index_load(void)
{
    g_index[0] = '\0';

    knot_file_t *f = knot_file_open(KNOT_VISION_PHOTO_INDEX);

    if (!f)
        return 0;

    long size = knot_file_size(f);
    size_t want = size > 0 ? (size_t)size : 0;
    bool tail = false;

    if (want >= INDEX_BYTES) {
        /* The newest lines are the ones worth keeping, so a file that outgrew
         * the buffer is read from its end rather than its beginning. */
        want = INDEX_BYTES - 1u;
        tail = true;
    }

    long start = tail ? size - (long)want : 0;
    long got = want ? knot_file_read(f, start, g_index, want) : 0;

    knot_file_close(f);

    if (got <= 0) {
        g_index[0] = '\0';
        return 0;
    }

    g_index[got] = '\0';

    /* The read took the newest tail when the file outgrew the buffer; the head
     * of a JSON line is not a line, so it goes. */
    if (tail) {
        char *nl = strchr(g_index, '\n');

        if (nl)
            memmove(g_index, nl + 1, strlen(nl + 1) + 1u);
        else
            g_index[0] = '\0';
    }

    return strlen(g_index);
}

/* The description is prose the person and the model will read; the line is the
 * board's own. Quotes and backslashes are escaped, and a control byte becomes a
 * space: a newline in a description would end the line that holds it. */
static size_t json_escape(char *out, size_t cap, const char *src)
{
    size_t at = 0;

    for (size_t i = 0; src && src[i]; i++) {
        unsigned char c = (unsigned char)src[i];

        if (at + 8u >= cap)
            break;
        if (c == '"' || c == '\\') {
            out[at++] = '\\';
            out[at++] = (char)c;
        } else if (c < 0x20u) {
            out[at++] = ' ';
        } else {
            out[at++] = (char)c;
        }
    }

    out[at] = '\0';
    return at;
}

int knot_vision_photo_index_add(const char *rel, const char *desc)
{
    if (!rel ||
        strncmp(rel, KNOT_VISION_PHOTO_DIR "/",
                strlen(KNOT_VISION_PHOTO_DIR "/")) != 0)
        return -1;
    if (!knot_sd_ready() || !knot_sd_root())
        return -1;

    (void)knot_file_mkdir(KNOT_VISION_PHOTO_DIR);

    char at[32] = "";
    int64_t epoch;

    if (knot_time_epoch(&epoch) && epoch > 0)
        (void)knot_time_iso(epoch, false, 0, at, sizeof at);

    /* A description is UTF-8 prose; cutting it at a byte would leave half a
     * Chinese character in the index, and the line is read by a model. Half the
     * buffer is pre-cut on a character edge, which leaves room for the
     * escapes. */
    char cut[DESC_BYTES / 2u + 1u];
    size_t dlen = desc ? strlen(desc) : 0;

    if (dlen > DESC_BYTES / 2u)
        dlen = knot_text_whole(desc, DESC_BYTES / 2u);
    if (dlen >= sizeof cut)
        dlen = sizeof cut - 1u;
    if (dlen)
        memcpy(cut, desc, dlen);
    cut[dlen] = '\0';

    char escaped[DESC_BYTES + 1u];

    (void)json_escape(escaped, sizeof escaped, cut);

    char line[DESC_BYTES + 192u];
    int n = snprintf(line, sizeof line,
                     "{\"path\":\"%s\",\"at\":\"%s\",\"desc\":\"%s\"}\n",
                     rel, at, escaped);

    if (n <= 0 || (size_t)n >= sizeof line)
        return -1;

    size_t len = index_load();

    while (len + (size_t)n + 1u > INDEX_BYTES) {
        char *nl = strchr(g_index, '\n');

        if (!nl) {
            len = 0;
            g_index[0] = '\0';
            break;
        }

        size_t drop = (size_t)(nl - g_index) + 1u;

        memmove(g_index, g_index + drop, len - drop + 1u);
        len -= drop;
    }

    memcpy(g_index + len, line, (size_t)n);
    len += (size_t)n;
    g_index[len] = '\0';

    long wrote = knot_file_write(KNOT_VISION_PHOTO_INDEX, g_index, len);

    if (wrote != (long)len) {
        knot_log(KNOT_LOG_WARN, "photo: index write failed");
        return -1;
    }
    return 0;
}

/* The visual memory: one journal turn of its own, apart from the turn the
 * conversation wrote. `q` is the photograph's path, `a` is what the board says
 * it is - a look's classification, or the photo key's answer - so a later
 * `recall` finds "what the board saw" by those words, and the path in `q` hands
 * the original back to `look photo=...`. The kind is a word the search can find:
 * a card's extracted fields do not say "card", so the line names it. */
void knot_vision_photo_remember(const char *rel, knot_vision_photo_kind_t kind,
                                const char *text)
{
    if (!rel || !text || !text[0])
        return;

    char q[PATH_BYTES + 8];
    int qn = snprintf(q, sizeof q, "photo %s", rel);

    if (qn <= 0 || (size_t)qn >= sizeof q)
        return;

    char a[KNOT_VISION_TEXT_MAX + 16];
    int an;

    switch (kind) {
    case KNOT_VISION_PHOTO_CARD:
        an = snprintf(a, sizeof a, "card %s", text);
        break;
    case KNOT_VISION_PHOTO_SNAP:
        an = snprintf(a, sizeof a, "scene %s", text);
        break;
    default:
        an = snprintf(a, sizeof a, "%s", text);
        break;
    }

    if (an <= 0 || (size_t)an >= sizeof a)
        return;

    (void)knot_memory_turn(q, (uint16_t)qn, a, (uint16_t)an);
    knot_log(KNOT_LOG_INFO, "vision: remembered %s -> %s", q, a);
}

/* ---- search --------------------------------------------------------------- */

static bool icontains(const char *hay, const char *needle)
{
    if (!needle || !needle[0])
        return true;

    size_t n = strlen(needle);

    for (const char *p = hay; *p; p++) {
        size_t i = 0;

        while (i < n) {
            char a = p[i], b = needle[i];

            if (a >= 'A' && a <= 'Z')
                a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z')
                b = (char)(b - 'A' + 'a');
            if (a != b)
                break;
            i++;
        }

        if (i == n)
            return true;
    }
    return false;
}

/* One string field of the board's own JSON line. This is not a parser: the
 * writer is this file, and a line is trusted to hold the three names it wrote. */
static bool field(const char *line, const char *key, char *out, size_t cap)
{
    char pat[16];
    int pn = snprintf(pat, sizeof pat, "\"%s\":\"", key);

    if (pn <= 0 || (size_t)pn >= sizeof pat)
        return false;

    const char *at = strstr(line, pat);

    if (!at)
        return false;

    at += pn;

    size_t o = 0;

    while (*at && *at != '"' && o + 1u < cap) {
        if (*at == '\\' && at[1]) {
            at++;
            out[o++] = *at;
        } else {
            out[o++] = *at;
        }
        at++;
    }

    out[o] = '\0';
    return true;
}

size_t knot_vision_photo_find(const char *q, char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;

    out[0] = '\0';

    if (!knot_sd_ready())
        return (size_t)-1;

    size_t len = index_load();

    if (!len)
        return 0;

    /* Lines are chronological, so the newest is read from the end: a search
     * answers with what was just taken before what was taken last week. The scan
     * walks backwards without an index of its own, because the number of lines
     * is the file's business and a stack table of them is a second bound to keep
     * in step with the cap. */
    char seen[KNOT_VISION_PHOTO_HITS][PATH_BYTES];
    unsigned shown = 0;
    size_t wrote = 0;
    size_t pos = len;

    while (shown < KNOT_VISION_PHOTO_HITS && pos > 0) {
        while (pos > 0 && g_index[pos - 1u] == '\n')
            pos--;
        if (pos == 0)
            break;

        size_t start = pos;

        while (start > 0 && g_index[start - 1u] != '\n')
            start--;

        char save = g_index[pos];
        g_index[pos] = '\0';

        const char *line = g_index + start;
        char path[PATH_BYTES] = "", at[32] = "", desc[DESC_BYTES + 1u] = "";

        bool ok = field(line, "path", path, sizeof path);

        if (ok) {
            (void)field(line, "at", at, sizeof at);
            (void)field(line, "desc", desc, sizeof desc);

            if (q && q[0] && !icontains(desc, q) && !icontains(path, q))
                ok = false;
        }

        for (unsigned s = 0; ok && s < shown; s++) {
            if (strcmp(seen[s], path) == 0)
                ok = false;
        }

        if (ok) {
            int n = snprintf(out + wrote, cap - wrote, "%s  %s%s%s\n", path,
                             at[0] ? at : "-", desc[0] ? "  " : "", desc);

            if (n <= 0 || (size_t)n >= cap - wrote) {
                g_index[pos] = save;
                break;
            }

            wrote += (size_t)n;
            snprintf(seen[shown], sizeof seen[shown], "%s", path);
            shown++;
        }

        g_index[pos] = save;
        pos = start;
    }

    return wrote;
}

/* ---- the shutter ---------------------------------------------------------- */

/* One photograph, whole: wake the sensor, write one JPEG to the card under
 * `photos/`, and file the path in the index. The frame is left in the board's
 * preview buffer for `knot_vision_photo_pin` to draw. Returns the card-relative
 * name, or NULL with the refusal on the note row and in
 * `knot_vision_photo_capture_note`.
 *
 * This is the one shutter the board has: the `look` tool and the photo key both
 * call it, so a picture is always taken into the conversation the same way - on
 * the card, indexed, and inserted. */
const char *knot_vision_photo_capture(void)
{
    g_capture_note[0] = '\0';

    if (!knot_camera_present())
        return refuse("photo: this build has no camera");

    /* The card is asked before the sensor is woken: a photograph has to land on
     * the medium a person can pull out, so an empty slot refuses before the
     * board spends the camera's reset and settle time on a picture it would
     * have nowhere to keep. */
    if (!knot_sd_ready() || !knot_sd_root())
        return refuse("photo: no TF card; put one in");

    if (knot_camera_open() != 0)
        return refuse("photo: the camera did not answer");
    if (!knot_file_mkdir(KNOT_VISION_PHOTO_DIR))
        return refuse("photo: card refused folder");

    static char rel[PATH_BYTES];
    char full[PATH_BYTES + 32u];

    if (!next_name(rel, sizeof rel, full, sizeof full))
        return refuse("photo: no name room on card");

    knot_view_note("PHOTO");

    long bytes = knot_camera_capture(full);

    if (bytes <= 0)
        return refuse("photo: the camera wrote no frame");

    /* The picture belongs in the conversation, not over it: a canvas a person
     * left in front would hide the row the key is about to add. Hiding an
     * absent layer is a no-op. */
    knot_view_canvas_hide();

    knot_log(KNOT_LOG_INFO, "photo: %ld B at %s", bytes, rel);
    return rel;
}

const char *knot_vision_photo_capture_note(void)
{
    return g_capture_note;
}

/* Remove a photograph's files - the JPEG and the panel's raw copy beside it. A
 * photograph that was never asked about is temporary, so when the next capture
 * replaces it, both files go rather than accumulating on the card. */
static void discard_photo_files(const char *rel)
{
    size_t n;

    if (!rel || !rel[0])
        return;

    (void)knot_file_remove(rel);

    n = strlen(rel);
    if (n > 4u && strcmp(rel + n - 4u, ".jpg") == 0) {
        char thumb[PATH_BYTES];
        int made = snprintf(thumb, sizeof thumb, "%.*s.thumb.rgb565",
                            (int)(n - 4u), rel);

        if (made > 0 && (size_t)made < sizeof thumb)
            (void)knot_file_remove(thumb);
    }
}

/* Insert the last captured frame into the conversation: the terminal draws the
 * thumbnail from the frame the sensor already has in RAM, and the raw RGB565
 * copy is written beside the JPEG for a later face to draw without a decoder.
 * The photo key calls this to show the picture; the `look` tool inserts it into
 * the turn that is already open. */
void knot_vision_photo_pin(const char *rel)
{
    int w = 0, h = 0;
    const uint16_t *rgb = knot_camera_frame(&w, &h);

    if (!rel || !rgb || w <= 0 || h <= 0)
        return;

    (void)knot_view_photo(rel, rgb, w, h);

    /* The panel's copy is also a file: the JPEG is the picture, and the raw
     * RGB565 is what a later face can show without a decoder. It is the
     * inserted size (panel width by eight rows), so the file has no header -
     * the name and the index say what it is. */
    int pw = 0, ph = 0;

    if (knot_view_photo_pinned(NULL, &pw, &ph)) {
        const uint16_t *px = knot_view_photo_pixels(&pw, &ph);
        char thumb[PATH_BYTES];
        size_t n = strlen(rel);

        if (px && n > 4u && strcmp(rel + n - 4u, ".jpg") == 0) {
            int made = snprintf(thumb, sizeof thumb, "%.*s.thumb.rgb565",
                                (int)(n - 4u), rel);

            if (made > 0 && (size_t)made < sizeof thumb)
                (void)knot_file_write(thumb, px,
                                      (size_t)pw * (size_t)ph * 2u);
        }
    }
}

void knot_vision_photo_poll(void)
{
    knot_lock();
    bool pending = g_pending;

    knot_unlock();

    if (!pending)
        return;

    /* A press on a page that is not the agent's is not kept: the person is
     * not there to receive the picture. */
    if (!knot_app_is_agent()) {
        knot_lock();
        g_pending = false;
        knot_unlock();
        say("photo: the agent page is not up");
        return;
    }

    /* A turn in flight - a fold, a close, the last picture's answer - holds
     * the wire. Keep the press and serve it once the board is idle, instead of
     * dropping a press the person already made. */
    if (knot_turn_busy()) {
        if (!g_deferred_logged) {
            knot_log(KNOT_LOG_DEBUG, "photo: ask deferred, a turn is in flight");
            g_deferred_logged = true;
        }
        return;
    }
    g_deferred_logged = false;

    /* The press is taken now. Clear it before the shutter so a refusal does
     * not try the same frame on every step. */
    knot_lock();
    g_pending = false;
    knot_unlock();

    /* A photograph that was never asked about is temporary, so a new press
     * replaces it: the previous frame's files are removed once the new frame is
     * on the card. The path is copied before the hold overwrites the one the
     * loop keeps. */
    char stale[PATH_BYTES] = "";
    const char *held = knot_loop_photo_pending();

    if (held && held[0])
        snprintf(stale, sizeof stale, "%s", held);

    const char *rel = knot_vision_photo_capture();

    if (!rel)
        return;

    /* The picture is shown, the quick actions are offered, and the loop is told
     * the photograph is the picture the next question will carry. No turn opens
     * here: the person's next words - a bare option number, or their own - bring
     * the photograph to the agent. The rows are for the person alone; the agent
     * reads the picture and the question, never this menu. */
    {
        char line[PATH_BYTES + 32];
        int n = snprintf(line, sizeof line, "take a photo, %s", rel);

        if (n > 0 && (size_t)n < sizeof line)
            knot_view_input(line, (size_t)n);
    }
    knot_vision_photo_pin(rel);

    {
        unsigned count = 0;
        const knot_vision_option_t *opts = knot_vision_options(&count);

        for (unsigned i = 0; i < count; i++) {
            char line[48];
            int n = snprintf(line, sizeof line, "%u) %s", i + 1u,
                             opts[i].label);

            if (n > 0 && (size_t)n < sizeof line)
                knot_view_menu(line, (size_t)n);
        }
    }

    knot_loop_photo_hold(rel);

    if (stale[0])
        discard_photo_files(stale);
}

/* ---- classification ------------------------------------------------------ */

/* The vision answer is one small JSON object; a model that answers in prose is
 * still read, as a snapshot whose prose is its text. */
static knot_vision_photo_kind_t snap_prose(const char *raw, char *text,
                                           size_t cap)
{
    size_t n = strlen(raw);

    if (n == 0)
        return KNOT_VISION_PHOTO_BAD;
    if (n >= cap)
        n = knot_text_whole(raw, cap - 1u);
    if (n >= cap)
        n = cap - 1u;
    memcpy(text, raw, n);
    text[n] = '\0';
    return KNOT_VISION_PHOTO_SNAP;
}

knot_vision_photo_kind_t knot_vision_photo_classify(const char *raw, char *text,
                                                    size_t cap)
{
    if (!text || cap == 0)
        return KNOT_VISION_PHOTO_BAD;
    text[0] = '\0';
    if (!raw)
        return KNOT_VISION_PHOTO_BAD;

    const char *open = strchr(raw, '{');

    if (!open)
        return snap_prose(raw, text, cap);

    knot_json_t j;
    char type[16] = "";

    knot_json_init(&j, open, strlen(open));
    if (knot_json_seek(&j, "type") && j.cur == KNOT_JSON_STRING)
        (void)knot_json_copy(&j, type, sizeof type);

    knot_vision_photo_kind_t kind = KNOT_VISION_PHOTO_SNAP;

    if (type[0] == 'c' || type[0] == 'C')
        kind = KNOT_VISION_PHOTO_CARD;
    else if (type[0] == 'b' || type[0] == 'B')
        kind = KNOT_VISION_PHOTO_BAD;

    knot_json_init(&j, open, strlen(open));
    if (knot_json_seek(&j, "text") && j.cur == KNOT_JSON_STRING) {
        size_t n = knot_json_copy(&j, text, cap);

        if (n > 0)
            return kind;
    }

    /* The object carried a kind but no words: nothing was extracted, so the
     * frame reads as bad rather than as a JSON envelope in the index. */
    return KNOT_VISION_PHOTO_BAD;
}
