#include "knot_internal.h"
#include "knot/board_config.h"
#include "knot/prompt.h"
#include "knot/seeds.h"

#include "json/json.h"
#include "text/text.h"

#include <stdlib.h>
#include <string.h>

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

static const char PREFIX_A[] = "{\"model\":\"";
/* Thinking is asked for off. A request that carries tools must pass every
 * earlier turn's chain of thought back with it, and that text is larger than the
 * whole prompt the board can afford: a turn would work and the next would be
 * refused. What the board can keep is the answer, so what it asks for is the
 * answer. `tool_choice` is left out for the same reason it cannot be honoured -
 * a reasoning endpoint refuses it rather than ignoring it, and asking for a call
 * is the loop's job, in words the board can afford. */
static const char PREFIX_B[] = "\",\"stream\":true,\"thinking\":{\"type\":\"disabled\"},\"messages\":[";
static const char MIDDLE[]   = "],\"tools\":";
static const char CLOSE[]    = "}";
static const char TAIL_PLAIN[] = "]}";   /* no table to hang off the messages */

/* A request that carries words of its own instead of the board's: the message
 * array the caller built, and the buffer its answer lands in. `src` empty means
 * the ordinary request, whose prompt is the assembled one and whose answer is
 * the turn's. */
static struct {
    const char *src;
    size_t len;
    char *out;
    size_t cap;
    size_t used;
} g_plain;

/* The display filter for the answer's <say> tag: the delta that reaches the
 * panel and the page is the answer without the tag. Each request's answer is
 * its own sentence, so it is reset where a request begins. */
static knot_text_say_filter_t g_display_say;

/* The rendered tool table. It is idle between turns and it is not a DMA
 * buffer, so a board with external RAM keeps these 12288 bytes there. The
 * internal pool is what the station's receive buffers come from. */
static char g_tools[KNOT_TOOLS_MAX] KNOT_EXT_RAM_BSS;
static size_t g_tools_len;
static size_t g_table_len;
static bool g_table_ready;
static uint16_t g_table_gen;
static bool g_offering_tools;
static uint8_t g_part;
static uint32_t g_pos;

/* The table is rendered again whenever the offered set changes: a pin, a turn
 * boundary, or a registry the board added to. The registry's generation makes
 * that a comparison rather than a re-render on every round, and a table that is
 * not one JSON array is dropped where the reason is still known. */
static void ensure_table(void)
{
    uint16_t gen = knot_tools_select_generation();

    if (g_table_ready && gen == g_table_gen)
        return;

    g_table_ready = true;
    g_table_gen = gen;
    g_table_len = knot_tools_render(g_tools, sizeof g_tools);

    if (g_table_len == 0)
        return;

    if (!knot_tools_table_ok(g_tools, g_table_len)) {
        knot_log(KNOT_LOG_WARN,
                 "prompt: tool table is not one JSON array; tools omitted from request");
        g_table_len = 0;
    }
}

size_t knot_model_tools_len(void)
{
    ensure_table();

    return g_table_len;
}

/* The bytes a request's fixed frame costs apart from the messages and the tool
 * table themselves: the model name, the stream and thinking flags, the message
 * array's brackets and the tool array's brackets (or the plain tail). The loop
 * charges this against the budget, because the budget is a promise about the
 * whole request, not the prompt alone. `with_tools` matches whether the table
 * is actually carried. */
size_t knot_model_envelope_len(bool with_tools)
{
    size_t n = sizeof PREFIX_A - 1 + strlen(knot_core.cfg.model) +
               sizeof PREFIX_B - 1;

    if (with_tools)
        n += sizeof MIDDLE - 1 + sizeof CLOSE - 1;
    else
        n += sizeof TAIL_PLAIN - 1;
    return n;
}

const char *knot_model_tools(uint16_t *len)
{
    ensure_table();

    if (len)
        *len = (uint16_t)g_table_len;

    return g_table_len > 0 ? g_tools : NULL;
}

/* The whole table, selection ignored: the copy `prompt/tools.md` carries. A
 * caller that asks for it makes the next request render its own set again. */
const char *knot_model_tools_full(uint16_t *len)
{
    size_t n = knot_tools_render_full(g_tools, sizeof g_tools);

    g_table_ready = false;
    g_table_len = 0;

    if (n == 0)
        return NULL;

    if (!knot_tools_table_ok(g_tools, n)) {
        knot_log(KNOT_LOG_WARN,
                 "prompt: the full tool table is not one JSON array");
        return NULL;
    }

    if (len)
        *len = (uint16_t)n;

    return g_tools;
}

/* The fields every request resets, whatever the offer. A prompt a caller set is
 * not carried into a turn's request: every request begins by saying which one
 * it is. */
static void begin_model(void)
{
    g_plain.src = NULL;
    g_plain.len = 0;
    g_plain.out = NULL;
    g_plain.cap = 0;
    g_plain.used = 0;

    knot_text_say_filter_init(&g_display_say, KNOT_SAY_DISPLAY);

    g_part = 0;
    g_pos = 0;
    knot_core.saw_done = false;
    knot_core.saw_finish = false;
}

void knot_model_begin(bool offer_tools)
{
    static bool reported;

    begin_model();

    g_tools_len = offer_tools ? knot_model_tools_len() : 0;
    g_offering_tools = g_tools_len > 0;
    knot_core.offered_tools = g_offering_tools;

    if (offer_tools && !reported) {
        reported = true;
        knot_log(KNOT_LOG_INFO, "model: tools %u B, %u rows%s", (unsigned)g_tools_len,
                 knot_tools_offered(),
                 knot_tools_selecting()
                     ? " (selection on; `tool` lists the rest)"
                     : "");
    }
}

void knot_model_begin_only(const char *tool_name)
{
    begin_model();

    g_tools_len = knot_tools_render_named(tool_name, g_tools, sizeof g_tools);
    g_offering_tools = g_tools_len > 0;
    knot_core.offered_tools = g_offering_tools;

    /* The named render wrote over the shared table buffer, so the cached full
     * table is gone with it. The next full offer must render the table again:
     * a cached length read over a buffer holding the one-tool table would send
     * the named table's bytes with the full table's length, which the endpoint
     * refuses as not valid JSON. */
    g_table_ready = false;
    g_table_len = 0;
}

/* The table the last begin set, whatever filter it used. A canvas turn's
 * `prompt B` reading charges the one tool it offered, not the whole table. */
size_t knot_model_offered_bytes(void)
{
    return g_tools_len;
}

bool knot_model_begin_prompt(const char *messages, size_t len, char *answer,
                             size_t cap)
{
    if (!messages || len == 0 || !answer || cap == 0)
        return false;

    /* A prefix of a message list is not a shorter one: what parses is not what
     * was meant, and the answer would be to a question nobody asked. */
    if (!knot_json_array_whole(messages, len))
        return false;

    knot_model_begin(false);

    /* The request's prefix already writes `\"messages\":[` and its tail writes
     * the closing `]`. The caller hands over the whole array; the body needs the
     * list inside it, or the request carries `[[...]]` and the endpoint refuses
     * it. */
    if (len >= 2 && messages[0] == '[' && messages[len - 1] == ']') {
        messages++;
        len -= 2;
    }

    g_plain.src = messages;
    g_plain.len = len;
    g_plain.out = answer;
    g_plain.cap = cap;
    g_plain.used = 0;
    answer[0] = '\0';

    return true;
}

/* The caller's fragment, a piece at a time, from the same position `emit`
 * carries: a part is either one constant or one caller's bytes, never both. */
static size_t plain_emit(char *out, size_t cap)
{
    size_t n = 0;

    while (g_pos < g_plain.len && n < cap)
        out[n++] = g_plain.src[g_pos++];

    return n;
}

static size_t emit(const char *s, size_t len, char *out, size_t cap)
{
    size_t n = 0;

    while (g_pos < len && n < cap)
        out[n++] = s[g_pos++];
    return n;
}

static uint8_t source_parts(void)
{
    return g_offering_tools ? 7u : 5u;
}

size_t knot_model_source(void *ctx, char *out, size_t cap)
{
    size_t n = 0;
    const uint8_t parts = source_parts();

    (void)ctx;

    while (n < cap && g_part < parts) {
        if (g_part == 3) {
            size_t moved = g_plain.src ? plain_emit(out + n, cap - n)
                                       : knot_ctx_fill(NULL, out + n, cap - n);

            if (moved > 0) {
                n += moved;
                continue;
            }
            g_part = 4;
            g_pos = 0;
            continue;
        }

        const char *text;
        size_t len;

        switch (g_part) {
        case 0:  text = PREFIX_A;           len = sizeof PREFIX_A - 1; break;
        case 1:  text = knot_core.cfg.model; len = strlen(text);       break;
        case 2:  text = PREFIX_B;           len = sizeof PREFIX_B - 1; break;
        case 4:  text = g_offering_tools ? MIDDLE : TAIL_PLAIN;
                 len = g_offering_tools ? sizeof MIDDLE - 1 : sizeof TAIL_PLAIN - 1;
                 break;
        case 5:  text = g_tools;            len = g_tools_len;          break;
        default:
            text = CLOSE;
            len = sizeof CLOSE - 1;
            break;
        }

        n += emit(text, len, out + n, cap - n);

        if (g_pos >= len) {
            if (g_part == 4 && !g_offering_tools)
                g_part = parts;
            else
                g_part = (uint8_t)(g_part + 1);
            g_pos = 0;
        }
    }

    return n;
}

/* ---- the stream ---- */

static void answer_append(const char *bytes, size_t len)
{
    knot_core_t *c = &knot_core;

    /* A caller's request answers into the caller's buffer: the turn's answer is
     * not a place a translation or a fold may land, and a buffer it never asked
     * to be written is worse than no answer at all. */
    if (g_plain.out) {
        size_t room = g_plain.cap - 1u - g_plain.used;

        if (len > room)
            len = knot_text_whole(bytes, room);

        memcpy(g_plain.out + g_plain.used, bytes, len);
        g_plain.used += len;
        g_plain.out[g_plain.used] = '\0';
        return;
    }

    size_t room = KNOT_A_MAX - 1u - c->answer_len;

    if (len > room)
        len = knot_text_whole(bytes, room);

    memcpy(c->answer + c->answer_len, bytes, len);
    c->answer_len = (uint16_t)(c->answer_len + len);
    c->answer[c->answer_len] = '\0';
}

static void set_finish(const char *reason)
{
    /* A named finish reason is the peer saying it said what it had to say, even
     * when the `[DONE]` line behind it never arrives. `length` is a special
     * case: the words exist but a call's arguments may have been cut. */
    if (reason[0] != '\0')
        knot_core.saw_finish = true;
    if (strcmp(reason, "length") == 0)
        knot_core.cut_by_length = true;
}

/* The only number this parser reads is a tool call's index, and the value is a
 * model's text: `atoi` on eleven digits is undefined, and a negative index is
 * not one. So the digits are read by hand, and anything that is not a short run
 * of them answers a number `slot` refuses. */
static int token_int(const knot_json_t *j)
{
    int v = 0;

    for (size_t i = 0; i < j->len; i++) {
        if (j->tok[i] < '0' || j->tok[i] > '9')
            return -1;
        if (v < 1000)
            v = v * 10 + (j->tok[i] - '0');
    }

    return v;
}

/* `idx` is an int because the value arrives as a number in a model's JSON: a
 * cast to the slot width before this check would turn index 256 into index 0 and
 * write one call's name over another's. */
static knot_call_t *slot(int idx)
{
    knot_core_t *c = &knot_core;

    if (idx < 0 || idx >= (int)KNOT_CALLS_MAX)
        return NULL;

    /* Every slot below this one is either written this round or must read as
     * unwritten: a stream that names index 0 and index 2 leaves index 1 a gap,
     * and a gap that kept a previous round's name and arguments would be executed
     * as a call the model never made. */
    for (int i = c->n_calls; i <= idx; i++)
        memset(&c->calls[i], 0, sizeof c->calls[i]);

    if (idx >= c->n_calls)
        c->n_calls = (uint8_t)(idx + 1);

    return &c->calls[idx];
}

static void take_name(knot_json_t *j, knot_call_t *call)
{
    if (j->cur == KNOT_JSON_STRING)
        knot_json_copy(j, call->name, sizeof call->name);
}

static void take_args(knot_json_t *j, knot_call_t *call)
{
    if (j->cur != KNOT_JSON_STRING)
        return;

    size_t room = sizeof call->args - call->args_len;
    bool cut = false;
    size_t n = knot_json_copy_checked(j, call->args + call->args_len, room, &cut);

    call->args_len = (uint16_t)(call->args_len + n);
    call->args[call->args_len] = '\0';
    call->args_cut |= cut;
}

static void take_function(knot_json_t *j, knot_call_t *call)
{
    while (knot_json_next(j) == KNOT_JSON_KEY) {
        if (knot_json_equals(j, "name")) {
            knot_json_next(j);
            take_name(j, call);
        } else if (knot_json_equals(j, "arguments")) {
            knot_json_next(j);
            take_args(j, call);
        } else if (knot_json_next(j) != KNOT_JSON_END) {
            knot_json_skip(j);
        }
    }
}

static void take_call(knot_json_t *j, int fallback)
{
    knot_call_t *call = NULL;
    int idx = fallback;

    while (knot_json_next(j) == KNOT_JSON_KEY) {
        if (knot_json_equals(j, "index")) {
            if (knot_json_next(j) == KNOT_JSON_NUMBER)
                idx = token_int(j);
        } else if (knot_json_equals(j, "id")) {
            if (knot_json_next(j) == KNOT_JSON_STRING) {
                call = slot(idx);
                if (call)
                    knot_json_copy(j, call->id, sizeof call->id);
            }
        } else if (knot_json_equals(j, "function")) {
            if (knot_json_next(j) == KNOT_JSON_OBJECT_BEGIN) {
                call = slot(idx);
                if (call)
                    take_function(j, call);
            }
        } else if (knot_json_next(j) != KNOT_JSON_END) {
            knot_json_skip(j);
        }
    }

    /* More calls than the board carries. The next round tells the model, so it
     * does not answer as though every call it made were in the transcript: a
     * dropped call and one that failed are different facts about the world.
     *
     * The index is the call's position in the model's array, so the number past
     * the board's four is everything up to it - one call that arrives in three
     * fragments names the same index three times, and counting fragments would
     * report three dropped calls for one. */
    if (idx >= (int)KNOT_CALLS_MAX) {
        unsigned over = (unsigned)idx + 1u - KNOT_CALLS_MAX;

        if (over > knot_core.calls_dropped)
            knot_core.calls_dropped = (uint8_t)(over > UINT8_MAX ? UINT8_MAX
                                                               : over);
    }
}

static void take_calls(knot_json_t *j)
{
    int idx = 0;

    while (knot_json_next(j) == KNOT_JSON_OBJECT_BEGIN) {
        take_call(j, idx);
        idx++;
    }
}

static void take_content(knot_json_t *j)
{
    knot_core_t *c = &knot_core;

    if (j->cur != KNOT_JSON_STRING)
        return;

    char text[512];
    char shown[512 + 1];   /* the stripped delta, at most one byte longer */
    size_t said = 0;
    size_t n;

    while ((n = knot_json_copy_from(j, said, text, sizeof text)) > 0) {
        answer_append(text, n);
        said += n;

        /* A request with no turn behind it says nothing on the link: the cable
         * is carrying the person's own turn, and half a translation arriving
         * where an answer should be is worse than a translation nobody sees. */
        if (c->mode == KNOT_MODE_TURN && !g_plain.src) {
            size_t w = knot_text_say_filter_feed(&g_display_say, text, n,
                                                 shown);

            if (w > 0)
                knot_wire_emit_n("delta", c->turn_id, shown, w);
        }
    }
}

static void take_finish_key(knot_json_t *j)
{
    if (knot_json_next(j) == KNOT_JSON_STRING) {
        char reason[16];

        knot_json_copy(j, reason, sizeof reason);
        set_finish(reason);
    }
}

static void feed_delta(knot_json_t *j)
{
    while (knot_json_next(j) == KNOT_JSON_KEY) {
        if (knot_json_equals(j, "content")) {
            knot_json_next(j);
            take_content(j);
        } else if (knot_json_equals(j, "tool_calls")) {
            if (knot_json_next(j) == KNOT_JSON_ARRAY_BEGIN)
                take_calls(j);
            else
                knot_json_skip(j);
        } else if (knot_json_next(j) != KNOT_JSON_END) {
            knot_json_skip(j);
        }
    }
}

static void feed_choice(knot_json_t *j)
{
    while (knot_json_next(j) == KNOT_JSON_KEY) {
        if (knot_json_equals(j, "delta")) {
            if (knot_json_next(j) == KNOT_JSON_OBJECT_BEGIN)
                feed_delta(j);
        } else if (knot_json_equals(j, "finish_reason")) {
            take_finish_key(j);
        } else if (knot_json_next(j) != KNOT_JSON_END) {
            knot_json_skip(j);
        }
    }
}

/* One data line of the stream. A body that is not a choice is not read as some
 * other dialect: every producer this board talks to - the two ports and the stub -
 * wraps what it says in `choices`, so a payload that does not is not an answer,
 * and the turn ends by saying it got none rather than by inventing one. */
static void chunk(const char *payload, size_t len)
{
    knot_json_t j;

    /* The first data line of the answer is the first byte the peer sent, and the
     * only place that instant is still separate from the words around it: the
     * loop reports it against the turn's clock, so a slow model and a slow board
     * can be told apart in one reading. */
    if (knot_core.first_byte_at == 0)
        knot_core.first_byte_at = knot_time_mono_ms();

    knot_json_init(&j, payload, len);

    while (knot_json_next(&j) != KNOT_JSON_END) {
        if (j.cur != KNOT_JSON_KEY || !knot_json_equals(&j, "choices"))
            continue;

        if (knot_json_next(&j) != KNOT_JSON_ARRAY_BEGIN)
            return;
        if (knot_json_next(&j) != KNOT_JSON_OBJECT_BEGIN)
            return;

        feed_choice(&j);
        return;
    }
}

/* One data payload of the stream. The `[DONE]` sentinel marks the stream's own
 * end; every other payload is a delta to fold into the answer. */
static void on_sse_data(const char *text, size_t len, bool done, void *user)
{
    (void)user;

    if (done) {
        knot_core.saw_done = true;
        return;
    }

    chunk(text, len);
}

void knot_model_sse_feed(const char *bytes, size_t len)
{
    knot_sse_feed(&knot_core.sse, bytes, len, on_sse_data, NULL);
}
