#include "knot_internal.h"

#include "json/json.h"
#include "knot/seeds.h"
#include "text/text.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Three tables rather than one: the rows an app wrote, which belong to it, the
 * rows the core provides, which no app should have to copy, and the rows a
 * sub-app (the canvas's `screen`) owns for its own page. The app's come first
 * because they are the ones a board adds, and a reader of the table meets the
 * board's own vocabulary before the shared one; the sub-app's come last because
 * the agent never offers them - only the app's own turn does. */
static const knot_tool_t *g_own;
static size_t g_own_count;
static const knot_tool_t *g_shared;
static size_t g_shared_count;
static const knot_tool_t *g_app;
static size_t g_app_count;
static uint8_t g_caps;

/* The rows a turn has asked for by name, and the generation the renderer
 * caches against. Four is more than one turn's calls in ordinary use; the
 * oldest gives way rather than making a fifth pin impossible. */
#define KNOT_TOOL_PINS 4
static char g_pins[KNOT_TOOL_PINS][KNOT_NAME_MAX + 1];
static uint8_t g_pin_count;
static uint16_t g_select_gen;

/* How many rows the last render managed to offer, so a caller can see how much
 * of the table this build can actually carry. `g_loss` makes the entry that did
 * not fit a boot event rather than a line repeated on every request. */
static unsigned g_offered;
static bool g_loss;

/* Whether a tool outside a turn is running, claimed by the cable or the
 * schedule. */
static bool g_claimed;

knot_tool_rc_t knot_reply(char *out, size_t cap, size_t *used,
                          knot_tool_rc_t rc, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(out, cap, fmt, ap);
    va_end(ap);

    if (n < 0)
        n = 0;

    *used = (size_t)n < cap ? (size_t)n : cap - 1;
    return rc;
}

bool knot_tools_claim(void)
{
    if (g_claimed)
        return false;

    g_claimed = true;
    return true;
}

void knot_tools_release(void)
{
    g_claimed = false;
}

void knot_tools_register(const knot_tool_t *tools, size_t count)
{
    g_own = tools;
    g_own_count = tools ? count : 0;
    g_select_gen++;
}

void knot_tools_register_shared(void)
{
    g_shared = knot_rows_shared(&g_shared_count);
    g_select_gen++;
}

void knot_tools_register_app(const knot_tool_t *tools, size_t count)
{
    g_app = tools;
    g_app_count = tools ? count : 0;
    g_select_gen++;
}

/* One table to the code that reads it: the app's rows, the core's, then the
 * sub-app's. */
static size_t row_count(void)
{
    return g_own_count + g_shared_count + g_app_count;
}

static const knot_tool_t *row_at(size_t i)
{
    if (i < g_own_count)
        return &g_own[i];
    i -= g_own_count;
    if (i < g_shared_count)
        return &g_shared[i];
    return &g_app[i - g_shared_count];
}

/* Whether a row is a sub-app's own tool (the canvas's `screen`): the agent's
 * table never carries it, but the app's own turn and the executor still reach
 * it. */
static bool app_row(size_t i)
{
    return i >= g_own_count + g_shared_count;
}

void knot_tools_set_observed(uint8_t caps)
{
    g_caps = caps;
    g_select_gen++;
}

void knot_caps_note(uint8_t cap)
{
    g_caps |= cap;
}

uint8_t knot_caps_observed(void)
{
    return g_caps;
}

/* Whether this build can serve a tool at all. `caps` names the devices that make
 * a row worth offering, and one of them is enough: a board that only hears is
 * still worth a voice row, and the operations it cannot serve are refused per
 * call with their reason. A tool whose capability the board lacks entirely is not
 * merely unadvertised: it is not there to be called by a model that guessed the
 * name or by a person at the cable, so every reader of the table - render, names,
 * find, call - asks this one question. */
static bool offered(const knot_tool_t *t)
{
    return t->caps == 0 || (t->caps & g_caps) != 0;
}

/* What one row costs the rendered array: the frame around it, its name, its
 * summary and its schema. The offer decision needs the size before a byte is
 * written, and this is the same arithmetic the writer charges. */
static size_t row_bytes(const knot_tool_t *t)
{
    return 73u + knot_escape_len(t->name, strlen(t->name)) +
           knot_escape_len(t->summary, strlen(t->summary)) + strlen(t->schema);
}

static size_t table_bytes(void)
{
    size_t n = 2;   /* the brackets */

    for (size_t i = 0; i < row_count(); i++) {
        const knot_tool_t *t = row_at(i);

        if (offered(t) && !app_row(i))
            n += row_bytes(t);
    }
    return n;
}

bool knot_tools_selecting(void)
{
    return table_bytes() > KNOT_TOOLS_OFFER_MAX;
}

uint16_t knot_tools_select_generation(void)
{
    return g_select_gen;
}

void knot_tools_select_reset(void)
{
    /* A turn that pinned nothing leaves the offered set exactly as it was, and
     * bumping the generation would make every turn re-render and re-validate six
     * kilobytes for no change. */
    if (g_pin_count == 0)
        return;

    g_pin_count = 0;
    g_select_gen++;
}

static void pin(const char *name, bool tail_only)
{
    bool found = false;
    bool tail = false;

    if (!name || !name[0] || strlen(name) > KNOT_NAME_MAX)
        return;

    for (size_t i = 0; i < row_count(); i++) {
        const knot_tool_t *t = row_at(i);

        if (!offered(t) || app_row(i) || strcmp(t->name, name) != 0)
            continue;

        found = true;
        tail = i < g_own_count;
        break;
    }

    if (!found || (tail_only && !tail))
        return;

    for (uint8_t i = 0; i < g_pin_count; i++)
        if (strcmp(g_pins[i], name) == 0)
            return;

    if (g_pin_count == KNOT_TOOL_PINS) {
        memmove(g_pins[0], g_pins[1], sizeof g_pins[0] * (KNOT_TOOL_PINS - 1u));
        g_pin_count--;
    }

    snprintf(g_pins[g_pin_count], sizeof g_pins[0], "%s", name);
    g_pin_count++;
    g_select_gen++;
}

void knot_tools_select_pin(const char *name)
{
    pin(name, false);
}

void knot_tools_select_pin_tail(const char *name)
{
    pin(name, true);
}

static bool pinned(const knot_tool_t *t)
{
    for (uint8_t i = 0; i < g_pin_count; i++)
        if (strcmp(g_pins[i], t->name) == 0)
            return true;
    return false;
}

size_t knot_tools_schema(const char *name, char *out, size_t cap)
{
    if (!name || !out || cap == 0)
        return 0;

    for (size_t i = 0; i < row_count(); i++) {
        const knot_tool_t *t = row_at(i);

        if (!offered(t) || app_row(i) || strcmp(t->name, name) != 0)
            continue;

        size_t n = strlen(t->schema);

        if (n >= cap)
            return 0;
        memcpy(out, t->schema, n + 1u);
        return n;
    }

    return 0;
}

const knot_tool_t *knot_tools_find(const char *name, size_t len)
{
    for (size_t i = 0; i < row_count(); i++) {
        const knot_tool_t *t = row_at(i);
        const char *n = t->name;

        if (!offered(t))
            continue;
        if (strlen(n) == len && memcmp(n, name, len) == 0)
            return t;
    }
    return NULL;
}

/* The names this build offers, comma separated, under the same filter the table
 * is rendered with. A model that guessed a name is told what there was to choose
 * from; a refusal that names nothing is a refusal it cannot act on. */
size_t knot_tools_names(char *out, size_t cap)
{
    size_t used = 0;

    if (cap == 0)
        return 0;
    out[0] = '\0';

    for (size_t i = 0; i < row_count(); i++) {
        const knot_tool_t *t = row_at(i);

        if (!offered(t) || app_row(i))
            continue;

        size_t n = strlen(t->name);
        size_t need = n + (used > 0 ? 2u : 0u);

        if (used + need + 1u > cap)
            break;

        if (used > 0) {
            out[used++] = ',';
            out[used++] = ' ';
        }
        memcpy(out + used, t->name, n);
        used += n;
        out[used] = '\0';
    }
    return used;
}

/* The argument names that admit someone. Whole-key comparison without case, so
 * `token` is caught and a count called `tokens` is not. This list is the one
 * place that decides what this board will not say out loud. */
/* The spellings a tool or a model reaches for when it means a secret. Exact
 * matches, compared without case: `key` redacts, `keyboard` does not, which is
 * the difference between a policy and a guess. The hyphenated and underscored
 * forms are here because they are what an OpenAI-shaped argument list calls the
 * same two things. */
static const char *const CREDENTIAL[] = {
    "token", "key", "pass", "passwd", "password", "secret", "auth", "credential",
    "authorization", "api_key", "apikey", "access_token", "refresh_token"
};

static char fold(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static bool is_credential(const char *s, size_t len)
{
    for (size_t i = 0; i < sizeof CREDENTIAL / sizeof CREDENTIAL[0]; i++) {
        const char *name = CREDENTIAL[i];
        size_t n = strlen(name);

        if (n != len)
            continue;

        size_t k = 0;

        while (k < n && fold(s[k]) == name[k])
            k++;
        if (k == n)
            return true;
    }
    return false;
}

/* The closing quote of the string opening at `at`, or 0 when it never closes. */
static size_t string_end(const char *json, size_t len, size_t at)
{
    for (size_t i = at + 1; i < len; i++) {
        if (json[i] == '\\') {
            i++;
            continue;
        }
        if (json[i] == '"')
            return i;
    }
    return 0;
}

/* Where the value starting at `at` ends: a string at its own quote, a container
 * after its matching bracket, and anything else at the next separator.
 *
 * The container arm is not an optimisation. A credential written as an object or
 * an array must be replaced whole - stopping at the first comma or brace inside
 * leaves the rest of it in the line, and the line stops being the valid object a
 * reader parses. */
static size_t value_end(const char *json, size_t len, size_t at)
{
    if (at >= len)
        return len;

    if (json[at] == '"') {
        size_t end = string_end(json, len, at);

        return end ? end + 1 : len;
    }

    if (json[at] == '{' || json[at] == '[') {
        int depth = 0;

        for (size_t i = at; i < len; i++) {
            const char c = json[i];

            if (c == '"') {
                size_t end = string_end(json, len, i);

                if (!end)
                    return len;
                i = end;
            } else if (c == '{' || c == '[') {
                depth++;
            } else if (c == '}' || c == ']') {
                if (--depth == 0)
                    return i + 1;
            }
        }
        return len;
    }

    while (at < len && json[at] != ',' && json[at] != '}' && json[at] != ']')
        at++;
    return at;
}

static void emit(char *out, size_t cap, size_t *n, const char *src, size_t len)
{
    for (size_t i = 0; i < len && *n + 1 < cap; i++)
        out[(*n)++] = src[i];
}

size_t knot_tools_redact(const char *json, size_t len, char *out, size_t cap)
{
    size_t n = 0;
    size_t i = 0;

    if (!cap)
        return 0;

    while (i < len && n + 1 < cap) {
        if (json[i] != '"') {
            out[n++] = json[i++];
            continue;
        }

        size_t end = string_end(json, len, i);

        if (!end) {                 /* unterminated: nothing here is a key */
            emit(out, cap, &n, json + i, len - i);
            break;
        }

        size_t after = end + 1;
        size_t j = after;

        while (j < len && (json[j] == ' ' || json[j] == '\t'))
            j++;

        if (j < len && json[j] == ':' &&
            is_credential(json + i + 1, end - i - 1)) {
            size_t value = j + 1;

            while (value < len && (json[value] == ' ' || json[value] == '\t'))
                value++;

            /* The key, its colon and whatever spacing followed are kept, so the
             * published line reads like the one the model wrote with only the
             * value changed. */
            emit(out, cap, &n, json + i, value - i);
            emit(out, cap, &n, "\"***\"", 5);
            i = value_end(json, len, value);
            continue;
        }

        emit(out, cap, &n, json + i, after - i);
        i = after;
    }

    out[n] = '\0';
    return n;
}

typedef struct {
    char *out;
    size_t cap;
    size_t n;
    bool over;
} writer_t;

static void put(writer_t *w, const char *s, size_t len)
{
    if (w->n + len > w->cap) {
        w->over = true;
        return;
    }
    memcpy(w->out + w->n, s, len);
    w->n += len;
}

static void put_str(writer_t *w, const char *s)
{
    put(w, s, strlen(s));
}

static void put_escaped(writer_t *w, const char *s)
{
    size_t len = strlen(s);
    size_t room = w->cap - w->n;      /* one byte stays spare to detect overflow */
    size_t n = room > 0 ? knot_escape(w->out + w->n, room - 1, s, len) : room;

    if (n + 1 >= room && len > 0) {
        w->over = true;
        return;
    }
    w->n += n;
}

/* One row into the array. An entry that does not fit takes none of the table
 * with it: the row is rolled back and the caller moves on, so a single wide
 * schema cannot hide the vocabulary behind it. Said once, because a row that
 * never reaches the model is a capability this build lost, and the person who
 * lost it is not reading every request. */
static void render_row(writer_t *w, bool *first, const knot_tool_t *t)
{
    size_t mark = w->n;

    if (!*first)
        put_str(w, ",");

    put_str(w, "{\"type\":\"function\",\"function\":{\"name\":\"");
    put_escaped(w, t->name);
    put_str(w, "\",\"description\":\"");
    put_escaped(w, t->summary);
    put_str(w, "\",\"parameters\":");
    put_str(w, t->schema);
    put_str(w, "}}");

    if (w->over) {
        w->n = mark;
        w->over = false;

        if (!g_loss) {
            g_loss = true;
            knot_log(KNOT_LOG_ERROR,
                     "tool: table full: %s is not offered%s", t->name,
                     knot_tools_selecting() ? "; call `tool` for the rest" : "");
        }
        return;
    }

    g_offered++;
    *first = false;
}

/* One pass over the rows the request may carry. `core_only` is the first pass
 * (the shared rows every request offers); the second adds the pinned long tail.
 * What is core is where a row lives, not a flag on it: the core registered the
 * shared rows, and everything the app added is the tail that grows. */
static void render_rows(writer_t *w, bool *first, bool core_only)
{
    for (size_t i = 0; i < row_count(); i++) {
        const knot_tool_t *t = row_at(i);
        const bool core = i >= g_own_count && !app_row(i);

        /* A sub-app's own tool (`screen` on the canvas) is not part of the
         * agent's table: the app offers it whole on its own prompt, so the
         * agent neither sees it nor pins it. */
        if (!offered(t) || app_row(i))
            continue;

        if (knot_tools_selecting()) {
            if (core_only) {
                if (pinned(t) || !core)
                    continue;
            } else if (!pinned(t)) {
                continue;
            }
        } else if (!core_only) {
            return;
        }

        render_row(w, first, t);
    }
}

size_t knot_tools_render(char *out, size_t cap)
{
    if (cap > KNOT_TOOLS_OFFER_MAX)
        cap = KNOT_TOOLS_OFFER_MAX;

    writer_t w = { out, cap, 0, false };
    bool first = true;

    g_offered = 0;
    put_str(&w, "[");

    /* A pinned row comes first: it is the row the turn asked for, and a table
     * that drops it is a discovery round spent to learn nothing. The core
     * vocabulary follows, and the meta that lists the rest sits at its head. */
    if (knot_tools_selecting())
        render_rows(&w, &first, false);

    render_rows(&w, &first, true);

    put_str(&w, "]");

    if (w.over)
        return 0;

    return w.n;
}

/* One tool's table: the canvas page offers `screen` and nothing else, and this
 * is the same writer with a name filter rather than the selection. `name` NULL
 * renders an empty table, which is an offer that means "no tools", not a
 * failure. */
size_t knot_tools_render_named(const char *name, char *out, size_t cap)
{
    if (cap > KNOT_TOOLS_OFFER_MAX)
        cap = KNOT_TOOLS_OFFER_MAX;

    writer_t w = { out, cap, 0, false };
    bool first = true;

    g_offered = 0;
    put_str(&w, "[");

    for (size_t i = 0; i < row_count(); i++) {
        const knot_tool_t *t = row_at(i);

        if (!offered(t))
            continue;
        if (!name || strcmp(t->name, name) != 0)
            continue;
        render_row(&w, &first, t);
    }

    put_str(&w, "]");

    if (w.over)
        return 0;

    return w.n;
}

/* The whole table, selection ignored: what `prompt/tools.md` carries and what a
 * person reads. A table wider than this buffer is cut rather than refused. */
size_t knot_tools_render_full(char *out, size_t cap)
{
    writer_t w = { out, cap, 0, false };
    bool first = true;

    g_offered = 0;
    put_str(&w, "[");

    for (size_t i = 0; i < row_count(); i++) {
        const knot_tool_t *t = row_at(i);

        if (offered(t))
            render_row(&w, &first, t);
    }

    put_str(&w, "]");

    if (w.over)
        return 0;

    return w.n;
}

unsigned knot_tools_offered(void)
{
    return g_offered;
}

size_t knot_tools_payload_skip(const char *file, size_t len)
{
    size_t hdr = knot_embed_tools_header_len();

    if (len == 0)
        return 0;
    if (file[0] == '[')
        return 0;
    if (hdr == 0 || len <= hdr)
        return 0;

    return hdr;
}

bool knot_tools_payload_valid(const char *file, size_t len)
{
    size_t skip = knot_tools_payload_skip(file, len);
    knot_json_t j;

    if (len <= skip)
        return false;

    file += skip;
    len -= skip;

    knot_json_init(&j, file, len);
    if (knot_json_next(&j) != KNOT_JSON_ARRAY_BEGIN)
        return false;

    for (;;) {
        knot_json_tok_t t = knot_json_next(&j);

        if (t == KNOT_JSON_ARRAY_END)
            break;
        if (t == KNOT_JSON_END)
            return false;
        knot_json_skip(&j);
    }

    while (j.p < j.end) {
        char c = *j.p;

        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            j.p++;
        else
            return false;
    }

    return true;
}

/* The table as the request will carry it, held by the model in the buffer it
 * renders into: the check reads that buffer where it lies. A copy would put the
 * whole table on the stack of whoever asked - 5,888 B of a 10,240 B loop stack,
 * once per turn - to prove that a renderer emitted what it emitted. */
bool knot_tools_table_ok(const char *json, size_t len)
{
    if (!json || len == 0)
        return false;

    return knot_tools_payload_valid(json, len);
}

/* Where a tool's words go. The loop points this at the call record it is on; a
 * console call points it at a buffer of its own. One writer, so the two lanes
 * cannot interleave, and a tool never learns which one asked it. */
static struct {
    char *result;
    size_t cap;
    uint16_t *len;
    bool *truncated;
    const char *turn;      /* NULL: a console call, answered as `tool` */
} g_sink;

void knot_tools_sink(char *result, size_t cap, uint16_t *len, bool *truncated,
                     const char *turn)
{
    g_sink.result = result;
    g_sink.cap = cap;
    g_sink.len = len;
    g_sink.truncated = truncated;
    g_sink.turn = turn;
}

void knot_tool_emit(const char *bytes, size_t len)
{
    if (g_sink.result && g_sink.len) {
        /* What fits is kept and what does not is flagged. Dropping the whole
         * answer because its last byte did not fit would tell the model nothing
         * about a file it just read. */
        size_t room = g_sink.cap - *g_sink.len;
        size_t kept = len < room ? len : room;

        if (kept < len && g_sink.truncated)
            *g_sink.truncated = true;  /* the exchange marks the cut */

        memcpy(g_sink.result + *g_sink.len, bytes, kept);
        *g_sink.len = (uint16_t)(*g_sink.len + kept);
        g_sink.result[*g_sink.len] = '\0';
    }

    /* Tool bytes belong on the cable as `tool`, never as answer `delta`: the
     * panel shows only what the model streams and commits, not raw tool output. */
    knot_wire_emit_n("tool", g_sink.turn, bytes, len);
}
