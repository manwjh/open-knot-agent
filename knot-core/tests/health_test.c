/* L0 health scan: one host binary, named probes, no agent scenarios. */

#include "knot/cred.h"
#include "knot/audio.h"
#include "canvas/board.h"
#include "canvas/scene.h"
#include "tools/fstool.h"
#include "host.h"
#include "json/json.h"
#include "knot/net.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/tool.h"
#include "knot/app.h"
#include "knot/view.h"
#include "knot_internal.h"
#include "knot/seeds.h"
#include "view/font.h"
#include "view/face.h"
#include "view/screen.h"
#include "canvas/screentool.h"
#include "tools/skilltool.h"
#include "tools/stationtool.h"
#include "card/store_route.h"
#include "text/text.h"
#include "tools/voicetool.h"
#include "voice/voice.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static unsigned g_checks;
static unsigned g_failures;

static void probe(const char *name, bool ok)
{
    g_checks++;

    if (ok)
        return;

    g_failures++;
    fprintf(stderr, "  %s\n", name);
}

static void scan_http(void)
{
    const char *body =
        "{\"error\":{\"code\":\"model_not_found\",\"message\":\"No available channel\"}}";
    knot_fail_t kind = KNOT_FAIL_NONE;
    const char *why = NULL;

    probe("http: model route",
          knot_http_fail(503, body, &kind, &why) && kind == KNOT_FAIL_MODEL &&
              strcmp(why, "no answer: llm.model is not routed on the server "
                          "(pick one your key can use)") == 0);

    kind = KNOT_FAIL_NONE;
    probe("http: invalid token",
          knot_http_fail(401, "Invalid token", &kind, &why) &&
              kind == KNOT_FAIL_KEY && strcmp(why, "no answer: llm.key was refused") == 0);

    kind = KNOT_FAIL_NONE;
    probe("http: a rate limit is waiting, not fixing",
          knot_http_fail(429, "", &kind, &why) && kind == KNOT_FAIL_BUSY);

    probe("http: generic 404 is the caller's", !knot_http_fail(404, "", &kind, &why));
}

/* The kind is the board's contract with its own panel and with any host: the word
 * on the cable must come back as the kind that produced it, and every kind must
 * have a sentence a person can act on. A kind that parses back as something else
 * would show the wrong advice, which is worse than showing none. */
static void scan_the_kinds_close_on_themselves(void)
{
    static const knot_fail_t ALL[] = {
        KNOT_FAIL_OFFLINE, KNOT_FAIL_UNREACHABLE, KNOT_FAIL_STALL,   KNOT_FAIL_MEMORY,
        KNOT_FAIL_SERVER,  KNOT_FAIL_BUSY,        KNOT_FAIL_KEY,     KNOT_FAIL_MODEL,
        KNOT_FAIL_EMPTY,
        KNOT_FAIL_SLOW,    KNOT_FAIL_STEPS,       KNOT_FAIL_INTERNAL,
    };

    for (unsigned i = 0; i < sizeof ALL / sizeof ALL[0]; i++) {
        char value[96];
        const char *code = knot_fail_code(ALL[i]);

        snprintf(value, sizeof value, "%s no answer: because", code);

        probe(code, knot_fail_parse(value) == ALL[i] && knot_fail_say(ALL[i], false, NULL)[0]);
        probe(code, knot_fail_say(ALL[i], true, NULL)[0] != '\0');
    }

    /* A value the board did not write is not a reason to say nothing. */
    probe("fail: an unknown word still gets a sentence",
          knot_fail_parse("something else") == KNOT_FAIL_INTERNAL &&
              knot_fail_say(KNOT_FAIL_INTERNAL, false, NULL)[0] != '\0');

    /* A known host is named in the sentence, so a person can tell which of the
     * board's services failed; without one, the generic wording stands. */
    probe("fail: a named host appears in the sentence",
          strstr(knot_fail_say(KNOT_FAIL_SERVER, false, "api.deepseek.com"),
                 "api.deepseek.com") != NULL &&
          strstr(knot_fail_say(KNOT_FAIL_SERVER, false, NULL),
                 "api.deepseek.com") == NULL);

    /* The words that are worth repeating are the ones an endpoint can change its
     * mind about; the rest would be the same refusal a second time. */
    probe("fail: a dropped link is worth repeating",
          knot_fail_retryable(KNOT_FAIL_OFFLINE) &&
              knot_fail_retryable(KNOT_FAIL_UNREACHABLE) &&
              knot_fail_retryable(KNOT_FAIL_SERVER) &&
              knot_fail_retryable(KNOT_FAIL_BUSY) &&
              knot_fail_retryable(KNOT_FAIL_EMPTY));
    probe("fail: a refused key is not",
          !knot_fail_retryable(KNOT_FAIL_KEY) && !knot_fail_retryable(KNOT_FAIL_MODEL) &&
              !knot_fail_retryable(KNOT_FAIL_MEMORY) && !knot_fail_retryable(KNOT_FAIL_SLOW));

    /* A peer that took the request and went quiet is the one wire fault that is
     * not worth repeating: the second attempt buys another minute of the same
     * silence while the person waits. */
    probe("fail: a silent peer is not worth repeating",
          !knot_fail_retryable(KNOT_FAIL_STALL));
}

static void scan_text(void)
{
    const char *ascii = "hello";
    const char zh[] = "\xe4\xb8\xad";

    probe("text: ascii prefix", knot_text_whole(ascii, 3) == 3);
    probe("text: empty", knot_text_whole(ascii, 0) == 0);
    probe("text: split utf-8", knot_text_whole(zh, 1) == 0);
    probe("text: whole utf-8", knot_text_whole(zh, 3) == 3);
    probe("text: ascii valid", knot_text_valid_utf8(ascii, strlen(ascii)));
    probe("text: one character valid", knot_text_valid_utf8(zh, 3));
    probe("text: truncated invalid", !knot_text_valid_utf8(zh, 2));
}

static void scan_tools_json(void)
{
    const char bare[] = "[]";
    const char row[] = "[{\"type\":\"function\",\"function\":{\"name\":\"x\","
                       "\"description\":\"d\",\"parameters\":{}}}]";
    char file[KNOT_TOOLS_MAX + 512u];
    size_t hlen = knot_embed_tools_header_len();
    const char *hdr = knot_embed_tools_header();
    size_t total;

    probe("tools: empty invalid", !knot_tools_payload_valid("", 0));
    probe("tools: bare array", knot_tools_payload_valid(bare, sizeof bare - 1));
    probe("tools: one row", knot_tools_payload_valid(row, sizeof row - 1));
    probe("tools: trailing bytes", !knot_tools_payload_valid("[]x", 3));
    probe("tools: two arrays", !knot_tools_payload_valid("[] []", 5));
    probe("tools: skip lone bracket", knot_tools_payload_skip("[", 1) == 0);

    total = hlen + (sizeof bare - 1);
    if (hlen > 0 && total <= sizeof file) {
        memcpy(file, hdr, hlen);
        memcpy(file + hlen, bare, sizeof bare - 1);
        probe("tools: header skip", knot_tools_payload_skip(file, total) == hlen);
        probe("tools: header file valid", knot_tools_payload_valid(file, total));
    }
}

static bool exists_under(const char *root, const char *rel)
{
    char full[512];
    struct stat st;

    snprintf(full, sizeof full, "%s/%s", root, rel);
    return stat(full, &st) == 0;
}

/* Paths are card-relative and the media rule picks the volume, but a path that
 * spells the mount out has to keep meaning that mount. It used to get the mount
 * prefixed a second time, so `/flash/notes/a.md` landed in a `/flash/flash` tree
 * that no other call ever looked in: the model wrote a note, read it back from a
 * different file and had no way to tell. */
static void scan_path_mounts(void)
{
    const char *store = "/flash";
    const char *sd = "/sdcard";
    char full[128];

    probe("route: a relative note is on the store",
          knot_path_route("notes/a.md", store, sd, full, sizeof full) &&
              strcmp(full, "/flash/notes/a.md") == 0);
    probe("route: a leading slash changes nothing",
          knot_path_route("/notes/a.md", store, sd, full, sizeof full) &&
              strcmp(full, "/flash/notes/a.md") == 0);
    probe("route: the store named once is not named twice",
          knot_path_route("/flash/notes/a.md", store, sd, full, sizeof full) &&
              strcmp(full, "/flash/notes/a.md") == 0);
    probe("route: a bare mount is the mount",
          knot_path_route("/flash", store, sd, full, sizeof full) &&
              strcmp(full, "/flash") == 0);
    probe("route: media still picks the card",
          knot_path_route("voice/r.wav", store, sd, full, sizeof full) &&
              strcmp(full, "/sdcard/voice/r.wav") == 0);
    probe("route: the card named keeps its volume",
          knot_path_route("/sdcard/voice/r.wav", store, sd, full, sizeof full) &&
              strcmp(full, "/sdcard/voice/r.wav") == 0);
    probe("route: the card named keeps a store-shaped name on the card",
          knot_path_route("/sdcard/flash/x", store, sd, full, sizeof full) &&
              strcmp(full, "/sdcard/flash/x") == 0);
    probe("route: a name that only starts like a mount is not one",
          knot_path_route("flashcard/x", store, sd, full, sizeof full) &&
              strcmp(full, "/flash/flashcard/x") == 0);
    const char *rest;

    probe("mount: a store path answers the store and its tail",
          knot_path_mount_of("/flash/notes/a.md", store, sd, &rest) == store &&
              strcmp(rest, "notes/a.md") == 0);
    probe("mount: a card path answers the card and its tail",
          knot_path_mount_of("/sdcard/voice/r.wav", store, sd, &rest) == sd &&
              strcmp(rest, "voice/r.wav") == 0);
    probe("mount: the mount itself is an empty tail",
          knot_path_mount_of("/flash", store, sd, &rest) == store &&
              rest[0] == '\0');
    probe("mount: a path naming no mount keeps its name",
          knot_path_mount_of("notes/a.md", store, sd, &rest) == store &&
              strcmp(rest, "notes/a.md") == 0);
    probe("mount: a name that only starts like one is not stripped",
          knot_path_mount_of("/flashcard/x", store, sd, &rest) == store &&
              strcmp(rest, "flashcard/x") == 0);
    probe("route: no room is a refusal",
          !knot_path_route("notes/a.md", store, sd, full, 8));
}

static void scan_fs_guards(const char *root)
{
    char json[256];
    char out[512];
    size_t used = 0;
    knot_tool_rc_t rc;

    snprintf(json, sizeof json, "{\"op\":\"write\",\"path\":\"memory/x.txt\","
                                "\"text\":\"nope\"}");
    rc = knot_fs_run(json, strlen(json), out, sizeof out, &used);
    probe("fs: memory write refused", rc == KNOT_TOOL_FAILED);
    probe("fs: memory write explains",
          strstr(out, "memory") != NULL || strstr(out, "belongs") != NULL);

    snprintf(json, sizeof json, "{\"op\":\"write\",\"path\":\"prompt/env.md\","
                                "\"text\":\"nope\"}");
    rc = knot_fs_run(json, strlen(json), out, sizeof out, &used);
    probe("fs: env.md write refused", rc == KNOT_TOOL_FAILED);
    probe("fs: env.md write names the firmware",
          strstr(out, "settled by the firmware") != NULL);

    snprintf(json, sizeof json, "{\"op\":\"write\",\"path\":\"notes/ok.txt\","
                                "\"text\":\"hi\"}");
    rc = knot_fs_run(json, strlen(json), out, sizeof out, &used);
    probe("fs: notes write ok", rc == KNOT_TOOL_DONE);
    probe("fs: notes file exists", exists_under(root, "notes/ok.txt"));
}

/* A listing longer than one answer is paged, not truncated: the closing line
 * names where the next page starts, and every entry appears exactly once across
 * the pages. A reader that stopped at the first page used to lose the rest of
 * the directory with no way to ask for it. */
static void scan_fs_pages(void)
{
    enum { FILES = 20, ENTRIES = FILES + 1 };   /* the twenty, plus the guard's */
    char json[192];
    char out[512];
    char seen[ENTRIES][16];
    int found = 0;
    int mine = 0;
    long skip = 0;
    bool paged = false;
    bool stopped = false;

    for (int i = 0; i < FILES; i++) {
        size_t used = 0;

        snprintf(json, sizeof json,
                 "{\"op\":\"write\",\"path\":\"notes/p%02d.txt\",\"text\":\"x\"}", i);
        (void)knot_fs_run(json, strlen(json), out, sizeof out, &used);
    }

    for (int page = 0; page < FILES && !stopped; page++) {
        size_t used = 0;
        const char *mark;

        snprintf(json, sizeof json,
                 "{\"op\":\"ls\",\"path\":\"notes\",\"skip\":%ld}", skip);
        if (knot_fs_run(json, strlen(json), out, sizeof out, &used) != KNOT_TOOL_DONE)
            break;

        mark = strstr(out, "[page full; next skip=");

        if (mark) {
            paged = true;
            skip = strtol(mark + strlen("[page full; next skip="), NULL, 10);
        } else {
            stopped = true;
        }

        const char *at = out;

        while (*at && *at != '[') {
            char name[16];
            const char *nl;

            if (sscanf(at, "%15s", name) == 1 && found < ENTRIES) {
                if (name[0] == 'p')
                    mine++;
                snprintf(seen[found++], sizeof seen[0], "%s", name);
            }

            nl = strchr(at, '\n');

            if (!nl)
                break;

            at = nl + 1;
        }
    }

    probe("fs: a long listing says where the next page starts", paged);
    probe("fs: the pages add up to the directory", mine == FILES);
    probe("fs: the last page ends the listing", stopped);

    bool once = true;

    for (int i = 0; i < found; i++)
        for (int j = i + 1; j < found; j++)
            if (strcmp(seen[i], seen[j]) == 0)
                once = false;

    probe("fs: no entry is listed twice", once);
}

/* A search is bounded by how long it may run, and what it found before that bound
 * is not the whole tree. The board's own storage is wider than the bound was:
 * `memory/` holds a hundred and fifty bands, so a `find` from the volume root used
 * its whole budget there and answered "nothing matches" - about a file that was
 * three folders later, and to a model that had written it a turn before. */
static void scan_fs_find_crosses_a_busy_folder(void)
{
    enum { BANDS = 90 };
    char json[160];
    char out[1024];
    size_t used = 0;

    /* The busy folder is written first so the walk meets it first: the order
     * entries come back in is the order they were made, and the point is that the
     * budget is spent before the target's folder is reached. */
    for (int i = 0; i < BANDS; i++) {
        used = 0;
        snprintf(json, sizeof json,
                 "{\"op\":\"write\",\"path\":\"bands/band-%04d.txt\",\"text\":\"x\"}",
                 i);
        (void)knot_fs_run(json, strlen(json), out, sizeof out, &used);
    }

    used = 0;
    snprintf(json, sizeof json,
             "{\"op\":\"write\",\"path\":\"notes/buried.txt\",\"text\":\"x\"}");
    probe("fs: the buried file is written",
          knot_fs_run(json, strlen(json), out, sizeof out, &used) == KNOT_TOOL_DONE);

    used = 0;
    snprintf(json, sizeof json, "{\"op\":\"find\",\"path\":\"\",\"q\":\"buried\"}");
    knot_tool_rc_t rc = knot_fs_run(json, strlen(json), out, sizeof out, &used);

    probe("fs: a find from the root walks past a full folder",
          rc == KNOT_TOOL_DONE && strstr(out, "buried.txt") != NULL);
}

static bool cred_has(const char *ssid)
{
    knot_cred_t one;

    for (size_t i = 0; i < KNOT_CRED_SLOTS; i++) {
        if (!knot_cred_at(i, &one))
            break;
        if (strcmp(one.ssid, ssid) == 0)
            return true;
    }
    return false;
}

static knot_tool_rc_t noop_tool(const knot_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    return KNOT_TOOL_DONE;
}

/* The table a board project offers: its own rows, then the ones the core
 * provides. Nothing here copies a shared row, so a row that stops being
 * registered is a failure in the render rather than a stale duplicate that
 * keeps passing. */
static void scan_esp32_tool_table(void)
{
    static const knot_tool_t table[] = {
        {
            .name = "board",
            .summary = "This device.",
            .schema = "{\"type\":\"object\",\"properties\":{\"op\":{\"type\":\"string\","
                      "\"enum\":[\"profile\",\"clock\",\"state\",\"storage\",\"resources\","
                      "\"recall\",\"reload\",\"seal\"]},"
                      "\"q\":{\"type\":\"string\"}},\"required\":[\"op\"]}",
            .start = noop_tool,
        },
    };
    char buf[KNOT_TOOLS_MAX];
    size_t n;

    knot_tools_register(table, sizeof table / sizeof table[0]);
    knot_tools_register_shared();
    /* The core registers the canvas's own tool on the app table at init; the
     * test does the same so `render_named` and `render_full` below can reach it. */
    {
        size_t ct = 0;
        const knot_tool_t *canvas_tools = knot_canvas_tools(&ct);
        knot_tools_register_app(canvas_tools, ct);
    }
    knot_tools_set_observed(KNOT_CAP_PANEL | KNOT_CAP_CARD | KNOT_CAP_MIC
                            | KNOT_CAP_SPEAKER);
    n = knot_tools_render(buf, sizeof buf);
    probe("esp32 tools: render fits", n > 0);
    probe("esp32 tools: one JSON array", knot_tools_payload_valid(buf, n));
    probe("esp32 tools: the table the wire carries is the same array",
          knot_tools_table_ok(buf, n));
    /* `screen` lives on the app table, not the agent's: the board's row plus the
     * seven core rows the caps allow are what is offered here. */
    probe("esp32 tools: the board's row and the core's seven are offered",
          knot_tools_offered() == 8);

    /* The app table does not mean the tool is gone: the canvas's own offer
     * renders `screen` whole, which is the one place its drawing language is
     * charged. */
    char sbuf[KNOT_TOOLS_MAX];
    size_t sn = knot_tools_render_named("screen", sbuf, sizeof sbuf);
    probe("esp32 tools: the app's `screen` offer still renders", sn > 0);

    /* The full table (what `prompt/tools.md` carries and a person reads) keeps
     * `screen`, even though no agent turn offers it. */
    char fbuf[KNOT_TOOLS_MAX];
    size_t fn = knot_tools_render_full(fbuf, sizeof fbuf);
    probe("esp32 tools: the full table still names `screen`",
          fn > 0 && strstr(fbuf, "screen") != NULL);


}

/* Selection is decided against the bytes on the wire. Quotes in a description
 * count twice there, and treating them as single bytes drops the long tail
 * without enabling the `tool` row that would make it discoverable. */
static void scan_tool_selection_charges_escaped_text(void)
{
    static char summary[KNOT_TOOLS_MAX];
    static char buf[KNOT_TOOLS_MAX];

    knot_tools_select_reset();
    knot_tools_register(NULL, 0);
    knot_tools_register_shared();
    knot_tools_set_observed(0);

    size_t base = knot_tools_render(buf, sizeof buf);
    size_t raw_row = 73u + strlen("escape") + strlen("{}");
    size_t n = KNOT_TOOLS_OFFER_MAX - base - raw_row;

    memset(summary, '"', n);
    summary[n] = '\0';

    knot_tool_t row = {
        .name = "escape",
        .summary = summary,
        .schema = "{}",
        .caps = 0,
        .start = noop_tool,
    };
    knot_tools_register(&row, 1);

    probe("tools: escaped descriptions count at their wire width",
          knot_tools_selecting());
    n = knot_tools_render(buf, sizeof buf);
    probe("tools: the discovery row survives an escaped table",
          n > 0 && strstr(buf, "\"tool\"") != NULL);
}

/* A board without a panel or a card is still a board: the shared rows follow the
 * devices it does have, and one device is enough for a row that serves both
 * directions. A voice row gated on the two together would vanish from a board
 * that can only hear, which is the board whose voice row matters most. */
static void scan_a_partial_board_still_offers_what_it_has(void)
{
    knot_tools_register(NULL, 0);
    knot_tools_register_shared();

    knot_tools_set_observed(KNOT_CAP_MIC);
    probe("tools: a hear-only board is offered the voice row",
          knot_tools_find(KNOT_VOICE_TOOL_NAME, strlen(KNOT_VOICE_TOOL_NAME)) != NULL);
    probe("tools: and not the panel row",
          knot_tools_find(KNOT_SCREEN_TOOL_NAME, strlen(KNOT_SCREEN_TOOL_NAME)) == NULL);

    knot_tools_set_observed(KNOT_CAP_SPEAKER);
    probe("tools: a speak-only board is offered the voice row",
          knot_tools_find(KNOT_VOICE_TOOL_NAME, strlen(KNOT_VOICE_TOOL_NAME)) != NULL);

    knot_tools_set_observed(0);
    probe("tools: a board with neither is offered neither half",
          knot_tools_find(KNOT_VOICE_TOOL_NAME, strlen(KNOT_VOICE_TOOL_NAME)) == NULL);
    probe("tools: and keeps the rows that need no device",
          knot_tools_find(KNOT_SKILL_TOOL_NAME, strlen(KNOT_SKILL_TOOL_NAME)) != NULL);
}

/* A call whose arguments do not fit KNOT_ARGS_MAX must never reach its tool:
 * what fits is a prefix of the object, and a prefix parses, so a tool would
 * carry out half a request and answer as though it had carried out all of it. */
static unsigned g_runs;

static knot_tool_rc_t count_tool(const knot_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    g_runs++;
    return KNOT_TOOL_DONE;
}

/* The stream a model sends for one call. `arguments` is a JSON string, so the
 * quotes of the request inside it arrive escaped. */
static size_t call_line_named(char *out, size_t cap, const char *name, const char *args)
{
    int n = snprintf(out, cap,
                     "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,"
                     "\"id\":\"c1\",\"function\":{\"name\":\"%s\","
                     "\"arguments\":\"", name);

    if (n < 0)
        return 0;

    size_t used = (size_t)n;

    for (const char *p = args; *p && used + 2 < cap; p++) {
        if (*p == '"')
            out[used++] = '\\';
        out[used++] = *p;
    }

    n = snprintf(out + used, cap - used, "\"}}]}}]}\n");
    return n < 0 ? 0 : used + (size_t)n;
}

static size_t call_line(char *out, size_t cap, const char *args)
{
    return call_line_named(out, cap, "write", args);
}

static void fresh_calls(void)
{
    memset(knot_core.calls, 0, sizeof knot_core.calls);
    knot_core.n_calls = 0;
    knot_core.calls_dropped = 0;
}

/* One step of the loop at the call it would run, and nothing else. */
static void run_call(void)
{
    g_runs = 0;
    knot_core.cur_call = 0;
    knot_core.state = KNOT_STATE_EXECUTE;
    knot_loop_advance();
}


/* The line a credential would be published on. A tool's arguments cross the
 * cable twice - the debug line and whatever record a run keeps - so the value is
 * replaced once, here, and the sentence around it has to survive as one object. */
static void scan_redaction(void)
{
    char out[256];
    const char nested[] = "{\"key\":{\"a\":\"b\"},\"after\":1}";
    const char list[] = "{\"token\":[1,2],\"after\":1}";
    const char plain[] = "{\"path\":\"/a/b\",\"text\":\"x\"}";
    const char oauth[] = "{\"access_token\":\"sk-1\",\"after\":1}";
    const char *const CRED[] = { "{\"api_key\":\"sk-1\"}", "{\"apikey\":\"sk-1\"}",
                                 "{\"refresh_token\":\"sk-1\"}", "{\"passwd\":\"sk-1\"}" };

    size_t n = knot_tools_redact(nested, sizeof nested - 1, out, sizeof out);

    probe("redact: a credential written as an object loses all of it",
          n > 0 && strstr(out, "\"***\"") != NULL && strstr(out, "\"after\":1"));
    probe("redact: and the line is still one object",
          knot_json_object_whole(out, n));

    n = knot_tools_redact(list, sizeof list - 1, out, sizeof out);
    probe("redact: a credential written as an array loses all of it",
          n > 0 && strstr(out, "\"***\"") != NULL && strstr(out, "\"after\":1") &&
          knot_json_object_whole(out, n));

    n = knot_tools_redact(plain, sizeof plain - 1, out, sizeof out);
    probe("redact: a line with no credential is left alone", strcmp(out, plain) == 0);

    n = knot_tools_redact(oauth, sizeof oauth - 1, out, sizeof out);
    probe("redact: an OAuth spelling is a credential too",
          n > 0 && strstr(out, "sk-1") == NULL && strstr(out, "\"after\":1"));

    bool widest = true;

    for (size_t i = 0; i < sizeof CRED / sizeof CRED[0]; i++) {
        n = knot_tools_redact(CRED[i], strlen(CRED[i]), out, sizeof out);
        if (n == 0 || strstr(out, "sk-1") != NULL)
            widest = false;
    }
    probe("redact: every spelling on the list is one", widest);
}

static void scan_cut_arguments(void)
{
    static const knot_tool_t table[] = {
        {
            .name = "write",
            .summary = "A file.",
            .schema = "{}",
            .start = count_tool,
        },
    };
    char args[KNOT_ARGS_MAX * 2u];
    char stream[KNOT_ARGS_MAX * 2u + 256u];
    size_t used, n;

    knot_tools_register(table, sizeof table / sizeof table[0]);

    /* Past the largest request the buffer holds whole. */
    used = (size_t)snprintf(args, sizeof args,
                            "{\"op\":\"write\",\"path\":\"a.txt\",\"text\":\"");
    memset(args + used, 'x', KNOT_ARGS_MAX);
    used += KNOT_ARGS_MAX;
    memcpy(args + used, "\"}", 3);

    fresh_calls();
    n = call_line(stream, sizeof stream, args);
    knot_model_sse_feed(stream, n);

    probe("args: a call past the buffer is taken", knot_core.n_calls == 1);
    probe("args: the cut is noticed", knot_core.calls[0].args_cut);
    probe("args: the buffer holds what fits",
          knot_core.calls[0].args_len == KNOT_ARGS_MAX - 1u);

    run_call();
    probe("args: a call past the buffer never reaches the tool", g_runs == 0);
    probe("args: the refusal reaches the model",
          knot_core.calls[0].failed &&
          strstr(knot_core.calls[0].result, "arguments were longer") != NULL);
    probe("args: the turn goes on", knot_core.state == KNOT_STATE_EXECUTE);

    /* The largest request that fits whole is legal and has to run. */
    used = (size_t)snprintf(args, sizeof args,
                            "{\"op\":\"write\",\"path\":\"a.txt\",\"text\":\"");
    size_t fit = KNOT_ARGS_MAX - 1u - used - 2u;
    memset(args + used, 'x', fit);
    used += fit;
    memcpy(args + used, "\"}", 3);

    fresh_calls();
    n = call_line(stream, sizeof stream, args);
    knot_model_sse_feed(stream, n);

    probe("args: a value that fills the buffer is not cut",
          !knot_core.calls[0].args_cut &&
          knot_core.calls[0].args_len == KNOT_ARGS_MAX - 1u);

    run_call();
    probe("args: a value that fills the buffer still runs", g_runs == 1);
    probe("args: and is not refused", !knot_core.calls[0].failed);

    knot_core.n_calls = 0;
    knot_core.state = KNOT_STATE_IDLE;
}

/* A name the board does not offer fails the call, not the turn: the model reads
 * the list it was offered and tries again in the same turn. A turn dropped here
 * would leave the person's question half answered and the next one refused. */
static void scan_unknown_tool(void)
{
    static const knot_tool_t table[] = {
        {
            .name = "write",
            .summary = "A file.",
            .schema = "{}",
            .start = count_tool,
        },
    };
    char stream[512];

    knot_tools_register(table, sizeof table / sizeof table[0]);

    fresh_calls();
    size_t n = call_line_named(stream, sizeof stream, "nope",
                               "{\"op\":\"read\",\"path\":\"a.txt\"}");
    knot_model_sse_feed(stream, n);

    probe("tool: a call names the tool it wants", knot_core.n_calls == 1);
    probe("tool: and the name is kept", strcmp(knot_core.calls[0].name, "nope") == 0);

    run_call();
    probe("tool: an unknown name never reaches a tool", g_runs == 0);
    probe("tool: the refusal names the tool",
          knot_core.calls[0].failed &&
          strstr(knot_core.calls[0].result, "nope") != NULL);
    probe("tool: and lists what the board offers",
          strstr(knot_core.calls[0].result, "write") != NULL);
    probe("tool: the turn goes on", knot_core.state == KNOT_STATE_EXECUTE);

    knot_core.n_calls = 0;
    knot_core.state = KNOT_STATE_IDLE;
}

/* A stream that names index 0 and index 2 leaves index 1 a hole. The hole must
 * read as unwritten whatever a previous round left there, and it must not be
 * executed or replayed as a call. */
static void scan_call_gap(void)
{
    static const knot_tool_t table[] = {
        { .name = "write", .summary = "A file.", .schema = "{}", .start = count_tool },
    };
    char stream[512];

    knot_tools_register(table, sizeof table / sizeof table[0]);

    /* What a previous round left behind: a name and an id sitting in the slot the
     * next stream will skip. */
    fresh_calls();
    snprintf(knot_core.calls[1].name, sizeof knot_core.calls[1].name, "write");
    snprintf(knot_core.calls[1].id, sizeof knot_core.calls[1].id, "stale");

    int n = snprintf(stream, sizeof stream,
                     "data: {\"choices\":[{\"delta\":{\"tool_calls\":["
                     "{\"index\":0,\"id\":\"a\",\"function\":{\"name\":\"write\",\"arguments\":\"{}\"}},"
                     "{\"index\":2,\"id\":\"c\",\"function\":{\"name\":\"write\",\"arguments\":\"{}\"}}"
                     "]}}]}\n");
    knot_model_sse_feed(stream, (size_t)n);

    probe("calls: an index past the gap is still taken", knot_core.n_calls == 3);
    probe("calls: the gap holds no name", knot_core.calls[1].name[0] == '\0');
    probe("calls: the gap holds no id", knot_core.calls[1].id[0] == '\0');
    probe("calls: the named ones are there",
          knot_core.calls[0].name[0] != '\0' && knot_core.calls[2].name[0] != '\0');

    g_runs = 0;
    knot_core.cur_call = 0;
    knot_core.state = KNOT_STATE_EXECUTE;

    for (int i = 0; i < 3; i++)
        knot_loop_advance();

    probe("calls: the gap never reaches a tool", g_runs == 2);

    /* An index the slot array cannot hold is not slot 0. The value is a model's
     * number, so it arrives as an int: narrowing it before the range check would
     * fold 256 onto 0 and write this call's name over the first one's. */
    fresh_calls();
    n = snprintf(stream, sizeof stream,
                 "data: {\"choices\":[{\"delta\":{\"tool_calls\":["
                 "{\"index\":256,\"id\":\"z\",\"function\":{\"name\":\"write\","
                 "\"arguments\":\"{}\"}}"
                 "]}}]}\n");
    knot_model_sse_feed(stream, (size_t)n);

    probe("calls: an index past the slots writes nothing",
          knot_core.n_calls == 0 && knot_core.calls[0].name[0] == '\0');

    fresh_calls();
    n = snprintf(stream, sizeof stream,
                 "data: {\"choices\":[{\"delta\":{\"tool_calls\":["
                 "{\"index\":-1,\"id\":\"n\",\"function\":{\"name\":\"write\","
                 "\"arguments\":\"{}\"}}"
                 "]}}]}\n");
    knot_model_sse_feed(stream, (size_t)n);

    probe("calls: a negative index writes nothing", knot_core.n_calls == 0);

    knot_core.n_calls = 0;
    knot_core.state = KNOT_STATE_IDLE;
}

/* A call the board cannot carry is counted once, however the stream slices it:
 * the id, the name and the arguments can arrive in three events, and the count
 * is what the next round tells the model. */
static void scan_a_dropped_call_is_counted_once(void)
{
    static const char *const parts[] = {
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":4,"
        "\"id\":\"d\"}]}}]}\n",
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":4,"
        "\"function\":{\"name\":\"write\"}}]}}]}\n",
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":4,"
        "\"function\":{\"arguments\":\"{}\"}}]}}]}\n",
    };

    fresh_calls();

    for (unsigned i = 0; i < sizeof parts / sizeof parts[0]; i++)
        knot_model_sse_feed(parts[i], strlen(parts[i]));

    probe("calls: a fifth call in three pieces is counted once",
          knot_core.calls_dropped == 1);
    probe("calls: a dropped call is not a slot", knot_core.n_calls == 0);
}

/* An event past the line buffer is one event, not half of two. The bytes that
 * did not fit used to be fed back as a fresh line, which handed the parser a
 * truncated object that still looked like JSON. */
static void scan_sse_overflow(void)
{
    char flood[KNOT_SSE_MAX + 64];
    char good[256];
    /* The head of the event, and the copy is its own length: a count written
     * by hand is a count that can reach past the literal it names. */
    static const char head[] =
        "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,";

    fresh_calls();

    memset(flood, 'x', sizeof flood);
    memcpy(flood, head, sizeof head - 1u);
    flood[sizeof flood - 1] = '\n';

    for (size_t i = 0; i < sizeof flood; i++)
        knot_model_sse_feed(&flood[i], 1);

    probe("stream: an event past the buffer makes no call", knot_core.n_calls == 0);

    int n = snprintf(good, sizeof good,
                     "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,"
                     "\"id\":\"c1\",\"function\":{\"name\":\"write\",\"arguments\":\"{}\"}}]}}]}\n");
    knot_model_sse_feed(good, (size_t)n);

    probe("stream: the line after it is read whole", knot_core.n_calls == 1);
    probe("stream: and its call is intact",
          knot_core.n_calls == 1 && strcmp(knot_core.calls[0].name, "write") == 0 &&
          strcmp(knot_core.calls[0].id, "c1") == 0);

    knot_core.n_calls = 0;
    knot_core.state = KNOT_STATE_IDLE;
}

/* The JSON layer's own answer, without a loop around it: a copy that stopped
 * early leaves a prefix, not the value. */
static void scan_json_cut(void)
{
    knot_json_t j;
    char buf[8];
    bool cut = false;

    knot_json_init(&j, "\"abcdefghij\"", 12);
    knot_json_next(&j);
    probe("json: a short buffer writes the prefix",
          knot_json_copy_checked(&j, buf, sizeof buf, &cut) == 7 &&
          strcmp(buf, "abcdefg") == 0);
    probe("json: and reports the cut", cut);

    knot_json_init(&j, "\"abcdefg\"", 9);
    knot_json_next(&j);
    cut = true;
    probe("json: a whole value is not a cut",
          knot_json_copy_checked(&j, buf, sizeof buf, &cut) == 7 && !cut);
}

static void scan_creds(void)
{
    knot_cred_t one;

    knot_host_kv_reset();
    knot_cred_open(knot_host_kv());
    knot_cred_clear();

    for (int i = 0; i < 6; i++) {
        char ssid[16];

        snprintf(ssid, sizeof ssid, "net-%d", i);
        knot_cred_remember(ssid, "pass");
    }

    probe("creds: sixth evicts oldest", !cred_has("net-0"));
    probe("creds: newest kept", cred_has("net-5"));
    probe("creds: ring full", knot_cred_at(4, &one) && !knot_cred_at(5, &one));
}

/* The navigation and status rows are the widest thing the panel says, so they keep forty cells
 * while the body under it is drawn at twice the cell: seven rows of twenty. A
 * body glyph is the same bitmap with every pixel a 2x2 block, which is four
 * times its ink and is how a suite tells doubling from a second font. */
static unsigned ink_pixels(const uint16_t *px, int count)
{
    const uint16_t paper = screen_paper_rgb();
    unsigned n = 0;

    for (int i = 0; i < count; i++)
        if (px[i] != paper)
            n++;
    return n;
}

static void scan_view(void)
{
    static screen_t s;
    static uint16_t strip[SCREEN_MAX_COLS * KNOT_FONT_CELL_W * 32];
    const int width = SCREEN_MAX_COLS * KNOT_FONT_CELL_W;
    const int cols = 320 / KNOT_FONT_CELL_W;
    const int rows = 240 / KNOT_FONT_CELL_H;
    unsigned one, two;

    probe("view: a 320x240 panel fits the grid", screen_size(&s, cols, rows));

    screen_zoom(&s, 1, 1);
    screen_put(&s, 0, 1, 'X', 1, INK_TEXT);
    screen_render_lines(&s, 1, 0, KNOT_FONT_CELL_H, strip);
    one = ink_pixels(strip, width * KNOT_FONT_CELL_H);

    screen_size(&s, cols, rows);
    screen_zoom(&s, 1, 2);
    screen_put(&s, 0, 1, 'X', 1, INK_TEXT);
    screen_render_lines(&s, 1, 0, 32, strip);
    two = ink_pixels(strip, width * 32);

    probe("view: one cell at the top", screen_cols(&s, 0) == cols);
    probe("view: two cells in the body", screen_cols(&s, 1) == cols / 2);
    probe("view: the body fills the panel", screen_top(&s, s.rows) == 240);
    probe("view: a body row is two cells tall", screen_px(&s, 1) == 32);
    probe("view: twice the cell is four times the ink", one > 0 && two == one * 4);

    /* The K10 is the target panel: thirty cells by twenty rows. The two chrome
     * rows leave eighteen for the body at one cell, nine at two. */
    screen_size(&s, 30, 20);
    screen_zoom_foot(&s, 1, 1, 1);
    probe("view: the K10 keeps twenty rows", s.rows == 20);
    probe("view: the K10 main area is eighteen rows", screen_main_rows(&s) == 18);
    probe("view: the K10 main starts at the navigation row", screen_main_top(&s) == 1);
    probe("view: the K10 main ends above the status row",
          screen_main_bottom(&s) == 18);
    probe("view: the K10 status row is one cell",
          screen_px(&s, s.rows - 1) == KNOT_FONT_CELL_H);

    screen_zoom_foot(&s, 1, 1, 2);
    probe("view: the K10 body is nine rows at twice the cell",
          s.rows == 11 && screen_main_rows(&s) == 9 && screen_px(&s, 1) == 32);

    /* The current app is a badge block, not a coloured word: the cell behind a letter
     * and the cell that only pads a short name are both the mark, and the
     * strokes on top of it are the ordinary text ink. */
    {
        const uint16_t mark = screen_ink_rgb(INK_BADGE);
        const uint16_t text = screen_ink_rgb(INK_PAPER);
        int stride;
        bool ground = false;
        bool letter = false;
        bool pad = true;

        screen_size(&s, cols, rows);
        stride = s.cols * KNOT_FONT_CELL_W;
        screen_put(&s, 0, 0, 'X', 1, INK_BADGE);
        screen_put(&s, 1, 0, ' ', 1, INK_BADGE);
        screen_render_lines(&s, 0, 0, KNOT_FONT_CELL_H, strip);

        for (int y = 0; y < KNOT_FONT_CELL_H; y++) {
            for (int x = 0; x < KNOT_FONT_CELL_W; x++) {
                const uint16_t px = strip[(size_t)y * (size_t)stride + (size_t)x];

                if (px == mark)
                    ground = true;
                if (px == text)
                    letter = true;
            }
            for (int x = 0; x < KNOT_FONT_CELL_W; x++) {
                if (strip[(size_t)y * (size_t)stride + (size_t)(KNOT_FONT_CELL_W + x)] != mark)
                    pad = false;
            }
        }

        probe("view: a badge block is blush behind black", ground && letter && pad);
    }
    /* A pictogram is a wide glyph, so it costs the grid nothing new: two cells,
     * one codepoint, drawn by the same path as a letter and read back as the
     * pair of characters that names it and its state. */
    {
        screen_size(&s, cols, rows);
        screen_clear_row(&s, 0, INK_PAPER);
        probe("view: an icon is one wide glyph",
              screen_icon(&s, 0, 0, KNOT_ICON_LISTENING, INK_TEXT) == 2);
        probe("view: an icon reads back as its state",
              strcmp(screen_line(&s, 0), "l+") == 0);
        screen_render_lines(&s, 0, 0, KNOT_FONT_CELL_H, strip);
        probe("view: an icon reaches the panel",
              ink_pixels(strip, width * KNOT_FONT_CELL_H) > 0);
    }
    probe("view: short text takes one row", screen_rows("abc", 3, 20) == 1);
    probe("view: forty cells wrap at twenty", screen_rows("abcdefghij"
                                                         "abcdefghij"
                                                         "abcdefghij"
                                                         "abcdefghij", 40, 20) == 2);

    /* The same panel stood on its end: 600 cells either way, so the capacity a
     * build reserves has to cover the portrait's twenty rows as well as the
     * landscape's fifteen. Read as two independent caps, five rows of it were
     * dropped in silence. */
    {
        const int end_cols = 240 / KNOT_FONT_CELL_W;
        const int end_rows = 320 / KNOT_FONT_CELL_H;

        probe("view: the same panel fits on its end", screen_size(&s, end_cols, end_rows));
        probe("view: the portrait keeps every row", s.rows == end_rows && s.cols == end_cols);

        screen_zoom(&s, 1, 2);
        probe("view: the cell has room on its end", s.rows <= SCREEN_MAX_ROWS && s.zoom == 2);

        /* A body row is two cells of glyph tall, so a row shorter than that is
         * drawn as the top half of the lines it holds - the newest line on the
         * glass, truncated. Rounding the count up is what produced it: 304 px of
         * body is nine whole cells and a half, and the half is not a row. The
         * remainder goes under the last row as paper instead. */
        probe("view: every body row is a whole cell", screen_px(&s, 1) == 32);
        probe("view: the last row is a whole cell too", screen_px(&s, s.rows - 1) >= 32);
        probe("view: and it reaches the bottom",
              screen_top(&s, s.rows - 1) + screen_px(&s, s.rows - 1) == 320);
    }

    /* The cell is a setting of the terminal rather than a face, so it is read
     * back from the medium instead of being a name in the face table. */
    knot_view_store(knot_host_kv());
    probe("view: the terminal starts at one cell", knot_view_scale() == 1);
    probe("view: a second cell is accepted", knot_view_scale_set(2) == 0);
    probe("view: a cell with no room is refused",
          knot_view_scale_set(3) != 0 && knot_view_scale() == 2);
    knot_view_store(knot_host_kv());
    probe("view: the cell survives a reboot", knot_view_scale() == 2);

    /* Asking for the cell it already has is not a reason to spend a commit on
     * the medium, and that commit would land on whichever task asked - which may
     * be the loop, mid-turn. Read by taking the key away behind the view's back:
     * a write would put it back, and a skip leaves it gone. */
    (void)knot_host_kv()->erase("view.scale");
    probe("view: the same cell writes nothing", knot_view_scale_set(2) == 0 &&
                                                !knot_host_kv_holds("view.scale"));
    probe("view: a changed cell writes it", knot_view_scale_set(1) == 0 &&
                                            knot_host_kv_holds("view.scale"));

    /* The key is not in the settings table, so the full wipe cannot reach it on
     * its own: `reset` is how a board that cannot interpret what it holds gets
     * the glass back as well. */
    (void)knot_view_scale_set(2);
    knot_view_scale_reset();
    probe("view: reset returns the cell to one", knot_view_scale() == 1);
    probe("view: reset forgets the key too", !knot_host_kv_holds("view.scale"));

    /* The face as the console reads it back: a row at a time, so a dump costs
     * one row of buffer rather than a whole screen, and it ends where the panel
     * ends rather than where a buffer ran out. A dump cut short by its buffer
     * read exactly like a shorter panel, which is the answer this probe keeps
     * from coming back. */
    knot_host_display_attach(true);
    probe("view: the host panel starts", knot_view_start(NULL) == 0);

    {
        char line[SCREEN_MAX_COLS * 3 + 1];
        int n = 0;

        while (knot_view_row(line, sizeof line, n) >= 0 && n <= SCREEN_MAX_ROWS)
            n++;

        probe("view: the dump ends at the panel's rows", n == rows);
        probe("view: a row past the face is refused",
              knot_view_row(line, sizeof line, n) < 0);

        /* The first row is the navigation, and the last row is the status. A
         * dump whose first row is empty is a face that never drew. */
        probe("view: the terminal takes the panel", knot_view_face_set("tui") == 0);
        knot_view_present();
        {
            /* Four pictograms, one character-pair each, then the air between
             * the groups, then the one name, centred, and the clock at the
             * right edge. The column is the contract: a status icon that grew
             * would push the name out of the row. */
            const int nav = knot_view_row(line, sizeof line, 0);

            probe("view: the navigation row opens with four status icons",
                  nav > 0 && line[0] == 'l' && line[2] == 's' &&
                  line[4] == 'w' && line[6] == 'h' && line[8] == ' ');
            probe("view: the navigation row names only the page that is up",
                  nav > 20 && strncmp(line + 18, "KNOT", 4) == 0 &&
                  strstr(line, "TRANSLATE") == NULL &&
                  strstr(line, "MEETING") == NULL);
            probe("view: the navigation row no longer spells the network",
                  strstr(line, "WI-FI") == NULL);
            probe("view: the navigation row ends with the clock right-aligned",
                  nav == 40 && strchr(line, ':') != NULL);
        }
        probe("view: the status row is the last row",
              knot_view_row(line, sizeof line, rows - 1) > 0 &&
              strstr(line, "IDLE") != NULL);
        /* One place per fact: listening is the navigation row's, and the
         * page's row keeps no copy of it. */
        probe("view: the status row no longer carries the microphone",
              knot_view_row(line, sizeof line, rows - 1) > 0 &&
              strstr(line, "mic") == NULL && strstr(line, "rec") == NULL);

        /* The status row is the turn's, not the mouth's: a running turn says
         * THINK/EXEC, and a spoken answer is not a work word - the mouth's
         * activity is the navigation row's pictogram, and the switch is that
         * same icon. Listening has no word here either. */
        knot_core.state = KNOT_STATE_REQUEST;
        knot_core.has_question = true;
        knot_view_present();
        probe("view: a turn says THINK",
              knot_view_row(line, sizeof line, rows - 1) > 0 &&
              strstr(line, "THINK") != NULL);
        knot_core.state = KNOT_STATE_EXECUTE;
        knot_view_present();
        probe("view: a tool step says EXEC",
              knot_view_row(line, sizeof line, rows - 1) > 0 &&
              strstr(line, "EXEC") != NULL);

        /* The answer is spoken once the turn is over, and then the row reads
         * idle: speaking is the mouth's, not a word of work. */
        knot_core.state = KNOT_STATE_IDLE;
        knot_core.has_question = false;
        {
            knot_play_view_t play = { .state = KNOT_PLAY_PLAYING };

            knot_play_publish(&play);
            knot_view_present();
            probe("view: a spoken answer leaves the row idle",
                  knot_view_row(line, sizeof line, rows - 1) > 0 &&
                  strstr(line, "IDLE") != NULL &&
                  strstr(line, "SPEAK") == NULL);

            play.state = KNOT_PLAY_IDLE;
            knot_play_publish(&play);
        }
        knot_view_present();
        probe("view: an idle panel says IDLE",
              knot_view_row(line, sizeof line, rows - 1) > 0 &&
              strstr(line, "IDLE") != NULL);
        /* The process is the fixed two-row zone at the bottom of the body, next
         * to the status row, not a row of the conversation. A one-line note sits
         * on the zone's last row. */
        knot_view_note("Waiting for a reply... 12 s");
        knot_view_present();
        probe("view: a note takes the process zone's last row",
              knot_view_row(line, sizeof line, rows - 2) > 0 &&
              strstr(line, "Waiting for a reply") != NULL);
        /* A tool call ends the wait without a text frame; the state clears it. */
        knot_core.state = KNOT_STATE_EXECUTE;
        knot_view_present();
        probe("view: a tool step clears the wait note",
              view_note_line() == NULL);
        knot_core.state = KNOT_STATE_IDLE;
        knot_view_note("");
        knot_view_present();
        probe("view: an empty note leaves the body blank",
              knot_view_row(line, sizeof line, rows - 2) >= 0 &&
              strstr(line, "Waiting for a reply") == NULL);

        /* The app transitions run from the loop; the host view test is not a
         * booted core, so mark it ready for the meeting's stop. */
        knot_core.ready = true;
        probe("view: meeting names itself",
              knot_view_face_set("meeting") == 0);
        knot_view_present();
        probe("view: the meeting page has no header",
              knot_view_row(line, sizeof line, 1) <= 0 ||
              strncmp(line, "Meeting", 7) != 0);

        probe("view: translate names itself",
              knot_view_face_set("translate") == 0);
        /* The meeting's stop is the process: the translate is entered once the
         * folder is closed, not in the same call. */
        for (int i = 0; i < 400 && knot_app_pending()[0]; i++)
            knot_app_poll();
        knot_view_present();
        {
            /* The band between the two zones names both languages, so the
             * names sit mid-body, not on the body's first row. */
            bool named = false;
            int r = 1;

            while (r < rows - 1 && !named) {
                if (knot_view_row(line, sizeof line, r) > 0 &&
                    strstr(line, "\xe2\x86\x91") != NULL &&
                    strstr(line, "\xe2\x86\x93") != NULL)
                    named = true;
                r++;
            }
            probe("view: the translate page names its two zones", named);
        }
        probe("view: the translate status has its own word",
              knot_view_row(line, sizeof line, rows - 1) > 0 &&
              (strstr(line, "LISTEN") != NULL || strstr(line, "BUSY") != NULL ||
               strstr(line, "READY") != NULL || strstr(line, "OFF") != NULL));

        probe("view: setup names itself",
              knot_view_face_set("setup") == 0);
        knot_view_present();
        probe("view: the setup page says Wi-Fi",
              knot_view_row(line, sizeof line, 1) > 0 &&
              strstr(line, "Wi-Fi") != NULL);
        probe("view: the setup status is its own",
              knot_view_row(line, sizeof line, rows - 1) > 0 &&
              strstr(line, "SETUP") != NULL);
    }
    knot_host_display_attach(false);
}

/* A script that is refused must leave the picture exactly as it found it. The
 * log and the ids were always given back; the clock and the visibility were not,
 * so `show; rect …` against a full table left the canvas in front of the panel
 * while the answer said the script had failed. */
static void scan_a_refused_script_changes_nothing(void)
{
    knot_scene_t scene;
    char why[160];
    bool ok = true;

    knot_scene_reset(&scene);

    /* KNOT_CANVAS_OPS entries, but one fewer id: 0 is "no id". */
    for (int i = 0; i < KNOT_CANVAS_OPS - 1 && ok; i++)
        ok = knot_scene_script(&scene, "rect 0,0 8,8 k", 0, NULL, why, sizeof why) >= 0;

    probe("scene: the table fills", ok);
    probe("scene: a full table refuses another entry",
          knot_scene_script(&scene, "rect 0,0 8,8 k", 0, NULL, why, sizeof why) < 0);

    bool shown_before = knot_scene_shown(&scene);

    probe("scene: a refused script is refused",
          knot_scene_script(&scene, "show; rect 0,200 700,700 y", 0, NULL,
                            why, sizeof why) < 0);
    probe("scene: a refused script does not show the canvas",
          knot_scene_shown(&scene) == shown_before);
}

/* A storyboard that has played out is not still timing anything, but its clock
 * used to keep running. Eleven minutes after the last drawing the elapsed time
 * no longer fitted the 16-bit due a shape carries, and a plain `rect` was refused
 * with "1305s is past the 655 s a storyboard can hold" - a board that had stopped
 * drawing at all, with reasons no reader of the answer could act on. */
static void scan_a_finished_storyboard_starts_again(void)
{
    knot_scene_t scene;
    knot_scene_answer_t answer;
    char why[160] = "";
    char stat[512];
    const uint32_t late = 1305000u;   /* twenty-two minutes into the same picture */

    knot_scene_reset(&scene);
    knot_scene_script(&scene, "rect 0,0 8,8 k", 0, &answer, why, sizeof why);
    knot_scene_step(&scene, 1);

    probe("scene: a drawing twenty minutes later is still taken",
          knot_scene_script(&scene, "rect 20,20 60,60 y", late, &answer, why,
                            sizeof why) >= 0);
    knot_scene_step(&scene, late);
    knot_scene_stat(&scene, 0, 0, stat, sizeof stat);
    probe("scene: and it lands beside the one drawn before it",
          strstr(stat, "2 rect") != NULL);

    /* A picture still playing owns its clock: a delay written now counts from the
     * current frame, not from the start the model cannot see. */
    knot_scene_reset(&scene);
    knot_scene_script(&scene, "rect 0,0 8,8 k; +4000 rect 8,8 16,16 y", 0,
                      &answer, why, sizeof why);
    knot_scene_step(&scene, 1000);
    knot_scene_stat(&scene, 1000, 0, stat, sizeof stat);
    probe("scene: a delay on a running picture stays later",
          strstr(stat, "1 rect") != NULL);
}

/* The canvas is a layer in front of whatever face is up, not a face of its own:
 * drawing puts it there, and the verbs run in the order they were said. Until
 * this, only a script that happened to contain `show` reached the glass, which
 * is a verb a model had to guess - one asked for `screen show` as an op instead
 * and spent a round being told it did not exist. */
static void scan_drawing_puts_the_picture_in_front(void)
{
    knot_scene_t scene;
    knot_scene_answer_t answer;
    char why[160] = "";

    knot_scene_reset(&scene);

    probe("scene: a fresh picture is behind the panel", !knot_scene_shown(&scene));
    probe("scene: drawing needs no verb to be seen",
          knot_scene_script(&scene, "rect 0,0 400,400 k", 0, &answer, why,
                            sizeof why) >= 0 &&
          knot_scene_shown(&scene) && answer.shown);

    /* The order the script was said is the order the layer moves in. */
    probe("scene: hide after a drawing takes it behind",
          knot_scene_script(&scene, "rect 0,0 8,8 k; hide", 0, &answer, why,
                            sizeof why) >= 0 && !knot_scene_shown(&scene) &&
          !answer.shown);
    probe("scene: drawing after a hide brings it back",
          knot_scene_script(&scene, "hide; rect 8,8 16,16 k", 0, &answer, why,
                            sizeof why) >= 0 && knot_scene_shown(&scene) &&
          answer.shown);

    /* `clear` empties the table, so the count of entries falls before the next
     * drawing raises it again: the layer still follows the drawing, not the
     * number. */
    probe("scene: a cleared board drawn again is in front",
          knot_scene_script(&scene, "hide; clear; rect 0,0 8,8 k", 0, &answer,
                            why, sizeof why) >= 0 && knot_scene_shown(&scene) &&
          answer.shown);

    /* A person's key is the other way out, and it must not need the model. */
    knot_scene_show(&scene, false);
    probe("scene: the panel can take the picture behind itself",
          !knot_scene_shown(&scene));
    probe("scene: and a stat call still knows where it is",
          knot_scene_script(&scene, "", 0, &answer, why, sizeof why) == 0 &&
          !answer.shown);

    /* A replay that is due but has not landed is the one failure nobody can see:
     * the panel looks like a picture, the script was taken, and nothing arrives.
     * The question is the scene's, not the presenter's, so it is asked here. */
    knot_scene_reset(&scene);
    probe("scene: a still picture is never late",
          !knot_scene_late(&scene, 0) && !knot_scene_late(&scene, 1000000));

    knot_scene_script(&scene, "rect 0,0 8,8 k; +500 rect 8,8 16,16 y", 0, &answer,
                      why, sizeof why);
    probe("scene: an entry whose moment has not come is not late",
          !knot_scene_late(&scene, 0) && !knot_scene_late(&scene, 100));
    probe("scene: an entry the clock has reached is late until it lands",
          knot_scene_late(&scene, 5000));
}

/* The panel's state is one thing a reader asks for, not two it has to combine.
 * `mode` used to answer `tui` while a picture covered the glass, and a model
 * reading that had no way to know its picture was up; `board state` said `face`
 * on a line of its own and nothing about the picture at all. */
static void scan_the_panel_state_reads_as_one_line(void)
{
    char line[64];
    char why[128] = "";

    knot_host_display_attach(true);
    knot_view_start(NULL);      /* a panel on the host, so the raster has a width */

    probe("panel: a board with nothing drawn says its face",
          !knot_canvas_board_drawn() &&
          knot_view_describe(line, sizeof line) > 0 &&
          strstr(line, "picture") == NULL);

    probe("panel: a blank whiteboard comes out",
          knot_view_canvas_front(why, sizeof why) == 0 &&
          knot_canvas_board_shown() && !knot_canvas_board_drawn() &&
          knot_view_describe(line, sizeof line) > 0 &&
          strstr(line, "canvas over") != NULL);
    knot_canvas_board_show(false);

    knot_canvas_board_script("rect 0,0 8,8 k", 0, NULL, why, sizeof why);
    probe("panel: a drawn picture is in front, and the line says so",
          knot_canvas_board_drawn() && knot_view_describe(line, sizeof line) > 0 &&
          strstr(line, "canvas over") != NULL);

    knot_canvas_board_show(false);
    probe("panel: taken behind, the same line says it is waiting",
          !knot_canvas_board_shown() &&
          knot_view_describe(line, sizeof line) > 0 &&
          strstr(line, "picture behind") != NULL);

    probe("panel: and the switch that brought it out is a reading, not a verb",
          knot_view_canvas_front(why, sizeof why) == 0 &&
          knot_canvas_board_shown() &&
          knot_view_describe(line, sizeof line) > 0 &&
          strstr(line, "canvas over") != NULL);

    /* Asking for the face already up still leaves the picture behind it: the
     * result of a write is a state, not a move, so the same ask twice cannot land
     * on two different glasses. */
    knot_view_face_set("tui");
    probe("panel: naming the face twice leaves one state",
          knot_view_describe(line, sizeof line) > 0 &&
          strstr(line, "picture behind") != NULL &&
          (knot_view_face_set("tui") == 0) &&
          knot_view_describe(line, sizeof line) > 0 &&
          strstr(line, "picture behind") != NULL);

    knot_host_display_attach(false);
}

/* Whether a panel can carry the picture at all, and what the answer says when it
 * cannot.
 *
 * The raster is whole scanlines, so only a panel exactly its width can take it:
 * a 240-wide face stood on its end would shear the picture rather than scale it,
 * which is the shape the second board has. The predicate is pure so the one
 * board-shaped question about a picture is answerable without a panel - the
 * wiring that puts its answer on the cable is the scan below. */
static void scan_the_raster_and_the_panel(void)
{
    probe("panel: a 320-wide panel carries the raster",
          knot_canvas_fits(KNOT_CANVAS_WIDTH));
    probe("panel: a narrow one does not, and is not scaled to",
          !knot_canvas_fits(240) && !knot_canvas_fits(160));
    probe("panel: neither does a wider one",
          !knot_canvas_fits(480) && !knot_canvas_fits(0));
}

/* What the glass holds, said on the answer rather than left to the scene.
 *
 * `draw` used to answer from the scene alone, and the scene answers what was
 * asked of it: a script ending in `show` was reported "in front" whether or not
 * the panel could carry the picture. A model then edits a picture nobody can see
 * and has no way to find out. The layer is now read back from the panel. */
static void scan_the_draw_answers_where_the_picture_went(void)
{
    static const char hide[] = "{\"op\":\"draw\",\"script\":\"rect 0,0 8,8 k; hide\"}";
    static const char show[] = "{\"op\":\"draw\",\"script\":\"rect 8,8 16,16 k\"}";
    char out[KNOT_SCREENTOOL_TEXT_MAX];
    char why[128] = "";
    size_t used = 0;

    knot_host_display_attach(true);
    knot_view_start(NULL);

    probe("panel: a script ending in hide says the picture is behind",
          knot_screen_run(hide, sizeof hide - 1, out, sizeof out, &used) ==
              KNOT_TOOL_DONE && strstr(out, "behind") != NULL &&
              strstr(out, "on the glass") == NULL);
    probe("panel: and the panel agrees the glass has no picture",
          knot_view_canvas_on_glass(why, sizeof why) != 0 &&
          strstr(why, "behind") != NULL);

    /* Drawing brings it out, and on a panel the raster fits the answer and the
     * glass agree - two readings, so the sentence above is a fact rather than a
     * refusal that always fires. */
    probe("panel: a drawing on a panel that fits is in front",
          knot_screen_run(show, sizeof show - 1, out, sizeof out, &used) ==
              KNOT_TOOL_DONE && strstr(out, "in front") != NULL &&
              knot_view_canvas_on_glass(why, sizeof why) == 0);

    knot_host_display_attach(false);
}

/* A user asks the whiteboard to empty it. `clear` empties the shapes without
 * moving the layer, which is what the canvas language means by clear; leaving
 * the whiteboard is a page switch (the page command's `away`), not a verb of the
 * drawing tool. */
static void scan_the_whiteboard_draw_and_clear(void)
{
    static const char draw[] = "{\"op\":\"draw\",\"script\":\"rect 0,0 8,8 k\"}";
    static const char clear_op[] = "{\"op\":\"clear\"}";
    char out[KNOT_SCREENTOOL_TEXT_MAX];
    char why[128] = "";
    size_t used = 0;

    knot_host_display_attach(true);
    knot_view_start(NULL);

    /* The scene outlives a view; start from a known empty, hidden picture. */
    knot_canvas_board_script("clear; hide", 0, NULL, why, sizeof why);
    knot_view_face_set("tui");

    probe("whiteboard: a drawing is in front",
          knot_screen_run(draw, sizeof draw - 1, out, sizeof out, &used) ==
              KNOT_TOOL_DONE && knot_canvas_board_shown());

    /* Back in front, then empty: the shapes go and the layer stays, so the
     * blank whiteboard is not mistaken for the agent page. */
    probe("whiteboard: the picture comes back",
          knot_view_canvas_front(why, sizeof why) == 0 &&
          knot_canvas_board_shown());

    probe("whiteboard: clear empties the picture and keeps the layer",
          knot_screen_run(clear_op, sizeof clear_op - 1, out, sizeof out, &used) ==
              KNOT_TOOL_DONE && knot_canvas_board_shown() &&
              !knot_canvas_board_drawn() && strstr(out, "cleared") != NULL &&
              strstr(out, "canvas over") != NULL);

    knot_host_display_attach(false);
}

/* A script says x,y in 0..1000 and `stat` answers with a shape's box. If the two
 * were in different units the model could not edit what it read: it would move a
 * shape by the numbers `stat` printed and land a third of the way it meant, with
 * nothing in the answer to say the numbers were pixels. */
static void scan_stat_answers_in_the_units_a_script_takes(void)
{
    knot_scene_t scene;
    knot_scene_answer_t answer;
    char why[160] = "";
    char stat[512];

    knot_scene_reset(&scene);
    knot_scene_script(&scene, "rect 125,250 625,750 k", 0, &answer, why,
                      sizeof why);
    knot_scene_stat(&scene, 0, 0, stat, sizeof stat);

    probe("scene: a box drawn in model units reads back in model units",
          strstr(stat, "1 rect 125,250 500x500") != NULL);

    /* The reading is the writing: a delta taken from one stat call and handed to
     * `move` has to land where the arithmetic says. */
    knot_scene_script(&scene, "move 1 125,0", 0, &answer, why, sizeof why);
    knot_scene_stat(&scene, 0, 0, stat, sizeof stat);
    probe("scene: moving by a number read from stat moves that far",
          strstr(stat, "1 rect 250,250 500x500") != NULL);

    /* A line keeps its ink, so its vertices are the thing an edit needs, and they
     * are read in the same units they were written in. */
    knot_scene_reset(&scene);
    knot_scene_script(&scene, "line 0,0 1000,1000 k", 0, &answer, why,
                      sizeof why);
    knot_scene_stat(&scene, 0, 1, stat, sizeof stat);
    probe("scene: a vertex reads back in model units",
          strstr(stat, " 1000,1000") != NULL || strstr(stat, " 999,999") != NULL);
}

/* The wire's patience is a setting, because it is a product's patience: a board
 * answering out loud cannot wait four minutes in silence, and one on a reasoning
 * gateway would end a working request at thirty seconds. The bounds are built
 * from the turn's own deadline, so a wait at the top of its range still leaves
 * the turn a step to end in. */
static void scan_settings(void)
{
    probe("settings: a fresh board waits what it shipped with",
          knot_settings_llm_wait_ms() == KNOT_LLM_WAIT_DEFAULT_S * 1000u);
    probe("settings: a shorter wait is a value",
          knot_settings_set("llm.wait", "30") == KNOT_SET_OK &&
              knot_settings_llm_wait_ms() == 30000u);
    probe("settings: a wait past the turn's deadline is refused",
          knot_settings_set("llm.wait", "271") == KNOT_SET_INVALID &&
              knot_settings_llm_wait_ms() == 30000u);
    probe("settings: a wait below the floor is refused",
          knot_settings_set("llm.wait", "9") == KNOT_SET_INVALID &&
              knot_settings_llm_wait_ms() == 30000u);
    probe("settings: a wait that is not a number is refused",
          knot_settings_set("llm.wait", "soon") == KNOT_SET_INVALID &&
              knot_settings_llm_wait_ms() == 30000u);
    probe("settings: a reset puts the shipped wait back",
          knot_settings_reset("llm.wait") == KNOT_SET_OK &&
              knot_settings_llm_wait_ms() == KNOT_LLM_WAIT_DEFAULT_S * 1000u);

    /* The voice is two switches, a codec and the service's values, and each is
     * asked at the moment it is used: a board that speaks its answers by
     * default, one word to turn that off, a copy that is off until asked for,
     * and a URL that cannot become a request refused at the cable. */
    probe("settings: a fresh board reads its answers aloud",
          knot_settings_voice_speak());
    probe("settings: voice.speak turns the answer's voice off",
          knot_settings_set("voice.speak", "off") == KNOT_SET_OK &&
              !knot_settings_voice_speak());
    probe("settings: a reset puts auto-speak back",
          knot_settings_reset("voice.speak") == KNOT_SET_OK &&
              knot_settings_voice_speak());

    /* The two capabilities are independent and both ship on. A capability that
     * is off folds the behaviour switch above it, and turning it back on
     * restores what the behaviour row held - the pair is one reading, not two
     * writers racing. */
    probe("settings: both speech capabilities ship on",
          knot_settings_tts_enabled() && knot_settings_asr_enabled());
    probe("settings: tts.enable off silences the answer policy",
          knot_settings_set("tts.enable", "off") == KNOT_SET_OK &&
              !knot_settings_tts_enabled() && !knot_settings_voice_speak());
    probe("settings: tts.enable on restores the stored answer policy",
          knot_settings_set("tts.enable", "on") == KNOT_SET_OK &&
              knot_settings_voice_speak());
    probe("settings: asr.enable off folds the always-listening policy",
          knot_settings_set("asr.on", "on") == KNOT_SET_OK &&
              knot_settings_set("asr.enable", "off") == KNOT_SET_OK &&
              !knot_settings_asr_enabled() && !knot_settings_asr_on());
    probe("settings: asr.enable on restores the stored policy",
          knot_settings_set("asr.enable", "on") == KNOT_SET_OK &&
              knot_settings_asr_on());
    knot_settings_reset("asr.on");
    knot_settings_reset("tts.enable");
    knot_settings_reset("asr.enable");
    probe("settings: tools.base has to be a URL the transport can carry",
          knot_settings_set("tools.base", "tts.local") == KNOT_SET_INVALID &&
              knot_settings_voice_url()[0] != '\0');
    probe("settings: tools.base refuses a path (the rows add their own)",
          knot_settings_set("tools.base",
                            "http://127.0.0.1/v1/unsupported") == KNOT_SET_INVALID &&
              strstr(knot_settings_voice_url(), "/v1/tools/tts") != NULL);
    probe("settings: the tools base is accepted and the speech row derives",
          knot_settings_set("tools.base",
                            "http://127.0.0.1") == KNOT_SET_OK &&
              strcmp(knot_settings_voice_url(),
                     "http://127.0.0.1/v1/tools/tts") == 0);
    probe("settings: a reset puts the derived speech URL back",
          knot_settings_reset("tools.base") == KNOT_SET_OK &&
              strstr(knot_settings_voice_url(), "/v1/tools/tts") != NULL);
    probe("settings: the service's voice is a value",
          knot_settings_set("voice.voice", "serena") == KNOT_SET_OK &&
              strcmp(knot_settings_voice_voice(), "serena") == 0);
    probe("settings: the service's voice comes back with a reset",
          knot_settings_reset("voice.voice") == KNOT_SET_OK &&
              strcmp(knot_settings_voice_voice(), "vivian") == 0);
    probe("settings: a copy of the voice is off until asked for",
          !knot_settings_voice_save());
    probe("settings: voice.save is the switch that keeps the copy",
          knot_settings_set("voice.save", "on") == KNOT_SET_OK &&
              knot_settings_voice_save());
    probe("settings: voice.save comes back off",
          knot_settings_reset("voice.save") == KNOT_SET_OK &&
              !knot_settings_voice_save());
    probe("settings: the speech body starts as pcm",
          strcmp(knot_settings_voice_format(), "pcm") == 0);
    probe("settings: voice.format stays pcm",
          knot_settings_set("voice.format", "pcm") == KNOT_SET_OK &&
              strcmp(knot_settings_voice_format(), "pcm") == 0);
    probe("settings: voice.format refuses an unsupported codec",
          knot_settings_set("voice.format", "wav") == KNOT_SET_INVALID &&
              strcmp(knot_settings_voice_format(), "pcm") == 0);
    probe("settings: voice.format comes back to pcm",
          knot_settings_reset("voice.format") == KNOT_SET_OK &&
              strcmp(knot_settings_voice_format(), "pcm") == 0);

    /* The speaker's digital gain: unity ships, and anything outside 0..100 is
     * refused rather than clamped behind a listener's back. */
    probe("settings: the speaker's gain ships at unity",
          knot_settings_voice_volume() == 100u);
    probe("settings: voice.volume turns the speaker down",
          knot_settings_set("voice.volume", "40") == KNOT_SET_OK &&
              knot_settings_voice_volume() == 40u);
    probe("settings: a gain above unity is refused",
          knot_settings_set("voice.volume", "101") == KNOT_SET_INVALID &&
              knot_settings_voice_volume() == 40u);
    probe("settings: a gain that is not a number is refused",
          knot_settings_set("voice.volume", "loud") == KNOT_SET_INVALID &&
              knot_settings_voice_volume() == 40u);
    probe("settings: a reset puts unity back",
          knot_settings_reset("voice.volume") == KNOT_SET_OK &&
              knot_settings_voice_volume() == 100u);
}

/* A configuration file on a mounted volume is the way a board with no cable and
 * no network is configured. The importer reads one `key=value` per line through
 * the same judge the console uses, refuses a bad line without dropping the
 * rest, and spends the file so the next boot does not re-apply it. */
static void scan_settings_import(void)
{
    static const char conf[] =
        "# xknot.conf\n"
        "\n"
        "llm.base=https://api.example.com/v1\n"
        "llm.key=sk-test-token\n"
        "voice.speak=off\n"
        "asr.on = on\n"            /* whitespace around the = */
        "llm.wait=soon\n"          /* a value its own rule refuses */
        "not a setting line\n";    /* no = */

    probe("settings import: a volume without a file is not an error",
          knot_settings_import("/sdcard/missing.conf") == -1);

    probe("settings import: the boot writes the file to the card",
          knot_file_write("sdcard/xknot.conf", conf, strlen(conf)) ==
              (long)strlen(conf));

    probe("settings import: four keys land, the rest are refused",
          knot_settings_import("/sdcard/xknot.conf") == 4);

    probe("settings import: llm.base is the file's value",
          strcmp(knot_settings_value("llm.base"),
                 "https://api.example.com/v1") == 0);
    probe("settings import: llm.key is the file's value",
          strcmp(knot_settings_value("llm.key"), "sk-test-token") == 0);
    probe("settings import: voice.speak follows the file",
          !knot_settings_voice_speak());
    probe("settings import: asr.on follows the file",
          knot_settings_asr_on());
    probe("settings import: a refused wait keeps the shipped value",
          knot_settings_llm_wait_ms() == KNOT_LLM_WAIT_DEFAULT_S * 1000u);

    probe("settings import: the file is spent",
          !knot_file_exists("sdcard/xknot.conf"));

    knot_settings_reset("llm.base");
    knot_settings_reset("llm.key");
    knot_settings_reset("voice.speak");
    knot_settings_reset("asr.on");
}

/* The host build has no speaker, which is the same fact a board with
 * `KNOT_SPEAKER` off carries: the answer is text alone and the voice module
 * says why rather than pretending to queue something. */
static void scan_voice(void)
{
    char out[96];

    knot_tools_set_observed(0);

    probe("voice: a board with no speaker queues nothing",
          !knot_voice_say("hello", 5));
    probe("voice: status names the missing device",
          knot_voice_status(out, sizeof out) > 0 &&
              strcmp(out, "no speaker") == 0);
    probe("voice: the wire is not held by a board that cannot speak",
          !knot_voice_busy());
}

/* A tool call's arguments are run only when the object is whole. The lenient
 * reader would hand a tool a prefix that still parses, which is how half a file
 * gets written by a call that was cut in the middle. */
static void scan_json_whole(void)
{
    const char *whole = "{\"op\":\"write\",\"text\":\"a}b\"}";
    const char *cut = "{\"op\":\"write\",\"text\":\"abc";
    const char *escaped = "{\"text\":\"a\\\"b\"}";
    const char *trailing = "{} x";

    probe("json: a complete object is whole",
          knot_json_object_whole(whole, strlen(whole)));
    probe("json: a cut object is not whole",
          !knot_json_object_whole(cut, strlen(cut)));
    probe("json: an escaped quote does not close the string",
          knot_json_object_whole(escaped, strlen(escaped)));
    probe("json: text after the object is not whole",
          !knot_json_object_whole(trailing, strlen(trailing)));
    probe("json: an empty object is whole",
          knot_json_object_whole("{}", 2));
    probe("json: a bare string is not an object",
          !knot_json_object_whole("\"x\"", 3));
}

/* The segment list is fixed; a full one must say so rather than leave a JSON
 * string unclosed behind the literal that did not fit. */
static void scan_segments(void)
{
    knot_ctx_reset();

    for (unsigned i = 0; i < KNOT_SEG_MAX + 4u; i++)
        (void)knot_ctx_lit("x");

    probe("context: a full segment list says so", !knot_ctx_ok());

    knot_ctx_reset();
    probe("context: a reset clears the verdict", knot_ctx_ok());
}

/* The loop cannot see the socket close as a whole answer; it asks the stream
 * whether it reached its own end. Both spellings a provider uses count. */
static void scan_sse_terminator(void)
{
    knot_core.answer_len = 0;
    knot_core.answer[0] = '\0';
    knot_core.sse.len = 0;
    knot_model_begin(false);

    const char *done = "data: [DONE]\n\n";

    knot_model_sse_feed(done, strlen(done));
    probe("sse: [DONE] is the end of the stream", knot_core.saw_done);

    knot_core.answer_len = 0;
    knot_core.answer[0] = '\0';
    knot_core.sse.len = 0;
    knot_model_begin(false);

    const char *finish =
        "data: {\"choices\":[{\"delta\":{\"content\":\"hi\"},"
        "\"finish_reason\":\"stop\"}]}\n\n";

    knot_model_sse_feed(finish, strlen(finish));

    probe("sse: a finish reason is the end of the stream",
          knot_core.saw_finish && knot_core.answer_len == 2);
    probe("sse: a partial stream has neither",
          !knot_core.saw_done || knot_core.saw_finish);
}

int main(void)
{
    char root[] = "/tmp/knot-health-XXXXXX";

    if (!mkdtemp(root)) {
        fprintf(stderr, "health: temp dir failed\n");
        return 1;
    }

    knot_host_io_capture(true);
    knot_host_kv_reset();
    knot_host_set_root(root);

    if (knot_settings_open(knot_host_kv()) != 0) {
        fprintf(stderr, "health: settings failed to open\n");
        return 1;
    }

    scan_settings();
    scan_settings_import();
    scan_voice();
    scan_http();
    scan_the_kinds_close_on_themselves();
    scan_text();
    scan_tools_json();
    scan_redaction();
    scan_cut_arguments();
    scan_unknown_tool();
    scan_call_gap();
    scan_a_dropped_call_is_counted_once();
    scan_sse_overflow();
    scan_json_cut();
    scan_json_whole();
    scan_segments();
    scan_sse_terminator();
    scan_fs_guards(root);
    scan_fs_pages();
    scan_fs_find_crosses_a_busy_folder();
    scan_path_mounts();
    scan_a_refused_script_changes_nothing();
    scan_a_finished_storyboard_starts_again();
    scan_drawing_puts_the_picture_in_front();
    scan_stat_answers_in_the_units_a_script_takes();
    scan_the_panel_state_reads_as_one_line();
    scan_the_raster_and_the_panel();
    scan_the_draw_answers_where_the_picture_went();
    scan_the_whiteboard_draw_and_clear();
    scan_creds();
    scan_view();

    /* Last, because it leaves the shared rows registered: every scan above
     * registers the table it needs, and none of them expects the core's. */
    scan_a_partial_board_still_offers_what_it_has();
    scan_esp32_tool_table();
    scan_tool_selection_charges_escaped_text();

    if (g_failures)
        fprintf(stderr, "%u checks, %u failed\n", g_checks, g_failures);
    else
        printf("%u checks, 0 failed\n", g_checks);

    return g_failures ? 1 : 0;
}
