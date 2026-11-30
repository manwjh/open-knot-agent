#include "knot/vision.h"

#include "knot/args.h"
#include "knot/board_config.h"
#include "knot/camera.h"
#include "knot/card.h"
#include "knot/config.h"
#include "knot/log.h"
#include "knot/net.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot_internal.h"
#include "json/json.h"
#include "settings/schema.h"
#include "sse/sse.h"
#include "text/base64.h"
#include "text/text.h"

#include <stdio.h>
#include <string.h>

/* One look, from the shutter to the words.
 *
 * The picture is a JPEG on the volume, not a buffer: the camera writes it, the
 * request reads it back, and the base64 form is produced a slice at a time as
 * the socket asks for bytes. A frame larger than the free heap is therefore
 * still sendable, and the only memory this module owns is the fixed set below.
 *
 * The request is the OpenAI-compatible content-block shape: a text block with
 * the question and an `image_url` block whose URL is a `data:` URL. That is what
 * the shipped model (`deepseek-flash`) reads, and it is what a second vision
 * endpoint would be written against. The answer is an SSE stream; each
 * `data:` line carries a delta of `content`, and the joined text becomes the
 * tool's answer.
 *
 * The network wait is in `poll`, never in `start`: a look inside a turn must let
 * the loop move, and the turn's own deadline is what bounds a peer that stops
 * answering. `start` does the bounded device work - wake, capture, encode - and
 * returns with the request in flight. */

#define HEAD_MAX 1536u
#define TAIL_MAX 128u
#define B64_RAW  768u
#define B64_CAP  ((B64_RAW + 2u) / 3u * 4u + 1u)

#define DEFAULT_QUESTION \
    "Describe what this image shows. If there is text in it, read the text."
#define SYSTEM_TEXT \
    "You are the camera of a small embedded device. Answer the question from " \
    "the image alone, in the language of the question. Be brief and concrete; " \
    "say when the image is unclear."

enum { V_IDLE = 0, V_WAIT, V_DONE, V_FAILED };

/* The request buffers are large and idle between looks. On a board whose board
 * config names an external segment they live there, so the internal RAM stays
 * with the loop's stack and the wire; on any other board the attribute is empty
 * and they are ordinary `.bss`. */
#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

static struct {
    uint8_t phase;
    bool done;
    bool reported;
    int  status;

    char full[96];
    knot_file_t *f;
    uint32_t file_off;

    char head[HEAD_MAX];
    uint16_t head_len;
    char tail[TAIL_MAX];
    uint16_t tail_len;
    uint8_t part;
    uint16_t pos;

    uint8_t raw[B64_RAW];
    char b64[B64_CAP];
    uint16_t b64_len;
    uint16_t b64_pos;

    /* The answer arrives as SSE: one `data:` line per delta, each carrying a
     * piece of the description. Only the line in flight is kept; the pieces are
     * appended to the result, so a long answer costs the result buffer and not
     * the whole stream. The reader feeds bytes and calls back with each payload;
     * the buffer it points at is this module's own. */
    knot_sse_reader_t sse;
    char sse_line[1024];

    char result[KNOT_VISION_TEXT_MAX + 1];
    uint16_t result_len;
    bool quiet;                 /* a page's picture: the caller reads the text */
    bool tool;                  /* the look's request: abandon leaves it alone */
    char rel[96];               /* the look's photograph, filed when words land */
    /* Set when a page asks while a look already holds the wire. The look's
     * result buffer is left intact; the page reads this sentence instead. */
    const char *aside;
    knot_net_sink_t sink;
} g KNOT_EXT_RAM_BSS;

static void close_file(void)
{
    if (g.f) {
        knot_file_close(g.f);
        g.f = NULL;
    }
    g.file_off = 0;
}

/* Start a request and answer what the transport said. The caller has already
 * checked the link and the endpoint, so a refusal here is about this request. */
static const char *start_reason(int rc)
{
    switch (rc) {
    case KNOT_NET_BUSY:      return "another request is open";
    case KNOT_NET_NO_CLOCK:  return "no clock: a certificate cannot be judged";
    case KNOT_NET_NO_LINK:   return "no network address to send from";
    case KNOT_NET_BAD_URL:   return "the vision URL will never become a request";
    case KNOT_NET_NO_SOCKET: return "the socket was refused";
    case KNOT_NET_NO_ROUTE:  return "the vision host does not answer";
    default:                 return "the request did not start";
    }
}

/* A refusal is the tool's answer, so it is emitted here rather than left in a
 * buffer `start` cannot return: a failed start never reaches `poll`. */
static void fail(const char *why)
{
    size_t n = strlen(why);

    if (n > KNOT_VISION_TEXT_MAX)
        n = KNOT_VISION_TEXT_MAX;

    memcpy(g.result, why, n);
    g.result[n] = '\0';
    g.phase = V_FAILED;
    g.done = true;
    g.reported = true;

    knot_log(KNOT_LOG_WARN, "vision: %s", g.result);

    /* A tool call's refusal is the tool's answer. A picture the page handed in
     * is not a tool call: the loop reads the sentence and refuses the turn. */
    if (!g.quiet)
        knot_tool_emit(g.result, n);
}

static void append_result(const char *text, size_t n)
{
    size_t room = KNOT_VISION_TEXT_MAX - g.result_len;

    if (n > room)
        n = room;

    if (n == 0)
        return;

    memcpy(g.result + g.result_len, text, n);
    g.result_len = (uint16_t)(g.result_len + n);

    /* A page that is full is cut on a character edge: the next delta may arrive
     * with room 0, and a lead byte whose tail was dropped is not text. */
    if (g.result_len == KNOT_VISION_TEXT_MAX)
        g.result_len = (uint16_t)knot_text_whole(g.result, g.result_len);

    g.result[g.result_len] = '\0';
}

/* One SSE payload: `data: {...}` carries a delta of `content`, `data: [DONE]`
 * ends the answer, and everything else is already stripped by the reader. The
 * content is copied piece by piece, so the result stays a page rather than the
 * size of the stream. */
static void on_sse_data(const char *text, size_t len, bool done, void *user)
{
    (void)user;

    if (done)
        return;

    knot_json_t j;

    knot_json_init(&j, text, len);

    if (!knot_json_seek(&j, "content") || j.cur != KNOT_JSON_STRING)
        return;

    char piece[256];
    size_t n = knot_json_copy(&j, piece, sizeof piece);

    append_result(piece, n);
}

static void on_delta(const char *bytes, size_t len, void *user)
{
    (void)user;

    knot_sse_feed(&g.sse, bytes, len, on_sse_data, NULL);
}

static void on_done(int status, void *user)
{
    (void)user;

    g.status = status;
    g.done = true;
}

/* One encoded slice, or 0 at the end of the file. The raw read is a multiple of
 * three so every slice but the last encodes without padding, which is also why
 * the encoded buffer is exactly the length this chunk needs. */
static size_t next_b64(void)
{
    long got;

    if (!g.f)
        return 0;

    got = knot_file_read(g.f, (long)g.file_off, g.raw, sizeof g.raw);

    if (got <= 0)
        return 0;

    g.file_off += (uint32_t)got;
    g.b64_len = (uint16_t)knot_b64_encode(g.raw, (size_t)got, g.b64,
                                          sizeof g.b64);
    g.b64_pos = 0;
    return g.b64_len;
}

/* Head, then the JPEG as base64, then the closing quotes. The source is called
 * with whatever room the transport has, so a slice of the encoded buffer may be
 * served across two calls; `pos` is what carries the rest. */
static size_t req_source(void *ctx, char *out, size_t cap)
{
    size_t n = 0;

    (void)ctx;

    while (n < cap) {
        if (g.part == 0) {
            if (g.pos >= g.head_len) {
                g.part = 1;
                g.pos = 0;
                continue;
            }
            out[n++] = g.head[g.pos++];
            continue;
        }

        if (g.part == 1) {
            if (g.b64_pos >= g.b64_len) {
                if (next_b64() == 0) {
                    g.part = 2;
                    g.pos = 0;
                    continue;
                }
            }

            size_t want = cap - n;
            size_t left = (size_t)g.b64_len - g.b64_pos;

            if (want > left)
                want = left;

            memcpy(out + n, g.b64 + g.b64_pos, want);
            n += want;
            g.b64_pos = (uint16_t)(g.b64_pos + want);
            continue;
        }

        if (g.part == 2) {
            if (g.pos >= g.tail_len) {
                g.part = 3;
                break;
            }
            out[n++] = g.tail[g.pos++];
            continue;
        }

        break;
    }

    return n;
}

/* Turn the finished transfer into the tool's answer. The status is the first
 * question: a refusal body is not a description, and the endpoint's own words
 * are what a person can act on. */
static void finish(void)
{
    if (g.status < 200 || g.status > 299) {
        char why[160];
        size_t n = knot_net_last_error(why, sizeof why);

        while (n > 0 && (why[n - 1u] == ' ' || why[n - 1u] == '\r' ||
                         why[n - 1u] == '\n'))
            why[--n] = '\0';

        char said[KNOT_VISION_TEXT_MAX + 1];

        snprintf(said, sizeof said, "the vision endpoint refused (HTTP %d)%s%s",
                 g.status, n > 0 ? ": " : "", why);
        fail(said);
        return;
    }

    if (g.result_len == 0) {
        fail("the vision endpoint answered without a description");
        return;
    }

    g.phase = V_DONE;
}

static void reset_request(void)
{
    close_file();
    g.phase = V_IDLE;
    g.done = false;
    g.reported = false;
    /* The reader's buffer is this module's own and never moves, so the pointer
     * and width are re-stated here rather than held by a separate init. */
    g.sse.line = g.sse_line;
    g.sse.cap = sizeof g.sse_line;
    g.sse.len = 0;
    g.sse.discard = false;
    g.result_len = 0;
    g.result[0] = '\0';
    g.tool = false;
    g.file_off = 0;
    g.part = 0;
    g.pos = 0;
    g.head_len = 0;
    g.tail_len = 0;
    g.b64_len = 0;
    g.b64_pos = 0;
}

/* The names this module reads. Anything else would be a path a caller
 * invented, and a description of a file the person did not hand over. */
static bool known_picture(const char *path)
{
    if (!path)
        return false;
    if (strcmp(path, KNOT_VISION_INBOX) == 0)
        return true;

    /* The photo key keeps its pictures on the card and hands this module the
     * name it wrote; only the photograph folder is admitted, never a path a
     * caller invented. */
    size_t n = strlen(path);
    size_t dir = strlen(KNOT_VISION_PHOTO_DIR "/");

    return strncmp(path, KNOT_VISION_PHOTO_DIR "/", dir) == 0 &&
           n > dir + 4u && strcmp(path + n - 4u, ".jpg") == 0 &&
           strstr(path, "..") == NULL && strchr(path + dir, '/') == NULL;
}

/* The account, before a shutter or a file read. The base, model and key are
 * the llm account's, so the empty checks below are a last line of defence, not
 * the path a provisioned board takes. */
static bool prepare(const char **url, const char **name, const char **key)
{
    if (!knot_settings_vision_on()) {
        fail("vision is off; turn it on with `vision on`");
        return false;
    }

    *url = knot_settings_vision_url();
    *name = knot_settings_vision_model();
    *key = knot_settings_vision_key();

    if (!*name || !(*name)[0]) {
        fail("no vision model: set llm.model");
        return false;
    }
    if (!*url || !(*url)[0]) {
        fail("no vision base: set llm.base");
        return false;
    }

    const char *block = knot_net_block(*url);

    if (!knot_net_linked()) {
        fail("no network address to send the photo from");
        return false;
    }
    if (block) {
        fail(block);
        return false;
    }
    return true;
}

/* The JPEG is already at `rel`. This builds the request and starts it. */
static knot_tool_rc_t send_file(const char *rel, const char *question,
                                const char *detail, const char *url,
                                const char *name, const char *key,
                                const char *label)
{
    char escaped[KNOT_VISION_QUESTION_MAX * 6u + 1u];
    char model[KNOT_MODEL_MAX * 6u + 1u];
    char auth[KNOT_KEY_MAX + sizeof "Bearer "];

    /* The length is checked against the request's own path buffer rather than
     * against a full path on one mount: a photograph may be on the card and a
     * look's frame on internal flash, and both are read through the same
     * routed name. */
    if (!known_picture(rel) || strlen(rel) >= sizeof g.full) {
        fail(known_picture(rel) ? "the volume has no room for a path that long"
                                : "the picture is not one this board keeps");
        return KNOT_TOOL_FAILED;
    }

    g.f = knot_file_open(rel);

    if (!g.f) {
        fail("the frame could not be read back");
        return KNOT_TOOL_FAILED;
    }

    long size = knot_file_size(g.f);

    if (size <= 0 || (unsigned long)size > KNOT_VISION_FRAME_MAX) {
        close_file();
        fail("the frame on the volume is not one look");
        return KNOT_TOOL_FAILED;
    }
    if (size < 512) {
        close_file();
        fail("the frame is too small to be a JPEG");
        return KNOT_TOOL_FAILED;
    }

    size_t e = knot_escape(escaped, sizeof escaped, question, strlen(question));

    if (e >= sizeof escaped) {
        close_file();
        fail("the question would not fit its JSON string");
        return KNOT_TOOL_FAILED;
    }
    escaped[e] = '\0';

    size_t m = knot_escape(model, sizeof model, name, strlen(name));

    if (m >= sizeof model) {
        close_file();
        fail("the vision model name would not fit its JSON string");
        return KNOT_TOOL_FAILED;
    }
    model[m] = '\0';

    int made = snprintf(g.head, sizeof g.head,
                        "{\"model\":\"%s\",\"stream\":true,"
                        "\"thinking\":{\"type\":\"disabled\"},\"max_tokens\":512,"
                        "\"messages\":[{\"role\":\"system\",\"content\":\"%s\"},"
                        "{\"role\":\"user\",\"content\":[{\"type\":\"text\","
                        "\"text\":\"%s\"},{\"type\":\"image_url\","
                        "\"image_url\":{\"url\":\"data:image/jpeg;base64,",
                        model, SYSTEM_TEXT, escaped);

    if (made < 0 || (size_t)made >= sizeof g.head) {
        close_file();
        fail("the vision request head is larger than the board keeps");
        return KNOT_TOOL_FAILED;
    }
    g.head_len = (uint16_t)made;

    made = snprintf(g.tail, sizeof g.tail, "\",\"detail\":\"%s\"}}]}]}", detail);

    if (made < 0 || (size_t)made >= sizeof g.tail) {
        close_file();
        fail("the vision request tail is larger than the board keeps");
        return KNOT_TOOL_FAILED;
    }
    g.tail_len = (uint16_t)made;

    const char *bearer = NULL;

    if (key && key[0]) {
        snprintf(auth, sizeof auth, "Bearer %s", key);
        bearer = auth;
    }

    g.sink.on_delta = on_delta;
    g.sink.on_done = on_done;
    g.sink.user = NULL;
    g.sink.refusals = true;

    int rc = knot_net_post_wait(url, bearer, "application/json", req_source, NULL,
                                &g.sink, KNOT_VISION_WAIT_MS);

    if (rc != KNOT_NET_STARTED) {
        close_file();
        fail(start_reason(rc));
        return KNOT_TOOL_FAILED;
    }

    g.phase = V_WAIT;
    g.done = false;

    knot_log(KNOT_LOG_INFO, "vision: %s %ld B -> %s", label ? label : "file",
             size, url);
    return KNOT_TOOL_RUNNING;
}

/* The model's one way to use the eye: take a photograph, keep it, and read it,
 * in one call. A named `photo` skips the shutter and classifies a photograph
 * the card already holds; without one the shutter runs first - capture to the
 * card and insert - and the frame it left is what gets classified. The
 * classification's prose is the tool's answer. */
knot_tool_rc_t knot_vision_start(const knot_args_t *args, void *ctx)
{
    char photo[96] = "";

    (void)ctx;

    if (g.phase == V_WAIT) {
        knot_tool_emit("a look is already in progress",
                       sizeof "a look is already in progress" - 1u);
        return KNOT_TOOL_FAILED;
    }

    switch (knot_arg_text(args ? args->json : NULL, args ? args->len : 0,
                          "photo", photo, sizeof photo)) {
    case KNOT_ARG_LONG: {
        static const char why[] =
            "the photograph's name is longer than this board keeps";

        knot_tool_emit(why, sizeof why - 1u);
        return KNOT_TOOL_FAILED;
    }
    case KNOT_ARG_ABSENT:
    case KNOT_ARG_OK:
        break;
    }

    /* The account that reads the picture is checked before the shutter, so a
     * text-only model or an eye switched off refuses without wasting a capture. */
    const char *url = NULL;
    const char *name = NULL;
    const char *key = NULL;

    g.aside = NULL;
    g.quiet = true;   /* prepare's refusals are this tool's answer, said once */
    if (!prepare(&url, &name, &key)) {
        const char *why = knot_vision_text();

        if (why && why[0])
            knot_tool_emit(why, strlen(why));
        return KNOT_TOOL_FAILED;
    }

    /* A named file is a look at a photograph the card already holds: no
     * shutter, no second copy. The refusal for a path outside the photograph
     * folder comes from `send_file`, which is the one place that decides which
     * pictures this board will send. */
    const char *rel = photo[0] ? photo : knot_vision_photo_capture();

    if (!rel) {
        const char *why = knot_vision_photo_capture_note();

        if (why && why[0])
            knot_tool_emit(why, strlen(why));
        return KNOT_TOOL_FAILED;
    }

    /* The picture belongs in the conversation this turn is already open for. */
    if (!photo[0])
        knot_vision_photo_pin(rel);

    /* One classified vision call. The request is marked a tool's so
     * `knot_vision_abandon` leaves it alone - a look is a tool mid-turn, not a
     * page's picture to drop. */
    snprintf(g.rel, sizeof g.rel, "%s", rel);

    g.aside = NULL;
    reset_request();
    g.quiet = true;   /* the poll emits the classified words */
    g.tool = true;

    if (send_file(rel, KNOT_VISION_PHOTO_QUESTION, "low", url, name, key,
                  "file") != KNOT_TOOL_RUNNING) {
        const char *why = knot_vision_text();

        if (why && why[0])
            knot_tool_emit(why, strlen(why));
        return KNOT_TOOL_FAILED;
    }

    return KNOT_TOOL_RUNNING;
}

/* Drive the classification a look opened and hand its words over as the tool's
 * answer. The request is quiet (the photo key reads the same transport), so
 * this classifies the raw result, files it, and emits it. */
knot_tool_rc_t knot_vision_look_poll(void *ctx)
{
    knot_tool_rc_t rc = knot_vision_poll(ctx);

    if (rc == KNOT_TOOL_RUNNING)
        return KNOT_TOOL_RUNNING;

    g.tool = false;   /* the request has settled; abandon may act again */

    if (rc != KNOT_TOOL_DONE)
        return KNOT_TOOL_FAILED;

    char text[KNOT_VISION_TEXT_MAX + 1];
    knot_vision_photo_kind_t kind =
        knot_vision_photo_classify(g.result, text, sizeof text);

    if (kind == KNOT_VISION_PHOTO_BAD && !text[0])
        snprintf(text, sizeof text, "invalid");

    /* The classified words are the handle a later question finds the picture
     * by; the index on the card holds the path and those words, and the journal
     * holds them as a turn of their own - the visual memory a later recall
     * finds. */
    if (g.rel[0]) {
        (void)knot_vision_photo_index_add(g.rel, text);
        knot_vision_photo_remember(g.rel, kind, text);
    }

    if (text[0])
        knot_tool_emit(text, strlen(text));
    return KNOT_TOOL_DONE;
}

knot_tool_rc_t knot_vision_open(const char *path, const char *question)
{
    if (g.phase == V_WAIT) {
        /* Leave the request that is already on the wire alone. The caller reads
         * this sentence from `knot_vision_text` and does not get a tool row. */
        g.aside = "a look is already in progress";
        return KNOT_TOOL_FAILED;
    }

    g.aside = NULL;
    reset_request();
    g.quiet = true;

    if (!question || !question[0])
        question = DEFAULT_QUESTION;

    const char *url = NULL;
    const char *name = NULL;
    const char *key = NULL;

    if (!prepare(&url, &name, &key))
        return KNOT_TOOL_FAILED;

    return send_file(path ? path : KNOT_VISION_INBOX, question, "low",
                     url, name, key, "inbox");
}

const char *knot_vision_text(void)
{
    return g.aside ? g.aside : g.result;
}

void knot_vision_abandon(void)
{
    if (g.tool || g.phase != V_WAIT)
        return;

    reset_request();
    g.quiet = false;
    g.aside = NULL;
}

knot_tool_rc_t knot_vision_poll(void *ctx)
{
    (void)ctx;

    if (g.phase == V_IDLE)
        return KNOT_TOOL_FAILED;

    if (g.phase == V_WAIT) {
        if (!g.done) {
            knot_net_poll();

            if (!g.done)
                return KNOT_TOOL_RUNNING;
        }

        close_file();
        finish();
    }

    if (!g.reported) {
        g.reported = true;

        /* A tool call's description is the tool row. A picture from the page is
         * a prompt segment, and emitting it here would be a tool nobody called. */
        if (!g.quiet && g.result_len > 0)
            knot_tool_emit(g.result, g.result_len);

        knot_log(KNOT_LOG_INFO, "vision: answered %u B",
                 (unsigned)g.result_len);
    }

    return g.phase == V_DONE ? KNOT_TOOL_DONE : KNOT_TOOL_FAILED;
}
