/* L0: a look, without a sensor or a vision service.
 *
 * The host has no camera, so one is attached: it writes a fixed 601-byte frame,
 * which is enough to exercise every check the board makes - the minimum size,
 * the read back, the base64 padding on the final slice - and enough for the
 * request body to be read back by the fake transport. The fixture is the
 * vision endpoint's answer.
 *
 * What is asserted is the whole path a look owns: the row is offered only when
 * the build carries a camera, the switch is asked before the shutter, the JPEG
 * leaves as a `data:` URL with the question beside it, the model and endpoint
 * ship as the DeepSeek account's own, and the description that comes back is
 * the tool's answer.
 *
 * A real photo and a real endpoint are what the K10 board proves; this scan is
 * the part that can be wrong on any board. */

#include "knot/camera.h"
#include "knot/config.h"
#include "knot/log.h"
#include "knot/memory.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/tool.h"
#include "knot/view.h"
#include "knot_internal.h"
#include "text/base64.h"
#include "knot/vision.h"

#include "host.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned g_checks;
static unsigned g_failures;
static char g_root[256];

static void probe(const char *name, bool ok)
{
    g_checks++;

    if (ok)
        return;

    g_failures++;
    fprintf(stderr, "  %s\n", name);
}

static bool contains(const char *hay, const char *needle)
{
    return hay && needle && strstr(hay, needle) != NULL;
}

/* Whether any row of the conversation holds `needle`. */
static bool conversation_has(const char *needle)
{
    knot_view_row_t row;

    for (size_t i = 0; knot_view_item(i, &row); i++)
        if (contains(row.text, needle))
            return true;
    return false;
}

/* One answer per request, in the order the scans below make them. */
static bool write_fixture(void)
{
    char path[320];

    snprintf(path, sizeof path, "%s/fixture.txt", g_root);

    FILE *f = fopen(path, "wb");

    if (!f)
        return false;

    /* SSE, one content delta per event: the shape the transport negotiates and
     * the one a streamed vision answer takes. */
    fputs("data: {\"choices\":[{\"delta\":{\"content\":\"A red cup \"}}]}\n\n"
          "data: {\"choices\":[{\"delta\":{\"content\":\"on a desk.\"}}]}\n\n"
          "data: [DONE]\n---\n", f);
    fputs("data: {\"choices\":[{\"delta\":{\"content\":"
          "\"A blue mug and a notebook.\"}}]}\n\n"
          "data: [DONE]\n---\n", f);
    fputs("data: {\"choices\":[{\"delta\":{\"content\":"
          "\"A label that says EXIT.\"}}]}\n\n"
          "data: [DONE]\n", f);
    fclose(f);

    if (setenv("KNOT_FIXTURE", path, 1) != 0)
        return false;

    return true;
}

static bool boot(void)
{
    snprintf(g_root, sizeof g_root, "/tmp/knot-vision-XXXXXX");

    if (!mkdtemp(g_root)) {
        fprintf(stderr, "vision: temp dir failed\n");
        return false;
    }

    knot_host_set_root(g_root);

    knot_store_t *flash = knot_store_open();

    if (!flash || knot_log_init(flash) != 0)
        return false;
    if (knot_settings_open(knot_host_kv()) != 0)
        return false;
    if (knot_settings_set("llm.key", "k-1") != KNOT_SET_OK)
        return false;

    knot_host_card_attach(true);   /* the photograph half reads the card */

    if (!write_fixture())
        return false;

    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;
    return true;
}

/* Drive one call to its end and return the tool's verdict. The output is the
 * sink's, because a tool that answers in pieces is still one answer. */
static knot_tool_rc_t run(const knot_tool_t *t, const char *args, char *out,
                          size_t cap, uint16_t *len)
{
    static char json[KNOT_ARGS_MAX];
    knot_args_t a = { json, 0 };

    snprintf(json, sizeof json, "%s", args);
    a.len = strlen(json);

    *len = 0;
    out[0] = '\0';

    bool truncated = false;

    knot_tools_sink(out, cap, len, &truncated, NULL);

    knot_tool_rc_t rc = t->start(&a, NULL);

    for (unsigned i = 0; rc == KNOT_TOOL_RUNNING && i < 100u; i++)
        rc = t->poll(NULL);

    return rc;
}

static void scan_the_encoder(void)
{
    char out[16];

    probe("base64: three bytes are four characters",
          knot_b64_encode((const uint8_t *)"abc", 3, out, sizeof out) == 4 &&
              strcmp(out, "YWJj") == 0);
    probe("base64: two bytes pad with one",
          knot_b64_encode((const uint8_t *)"ab", 2, out, sizeof out) == 4 &&
              strcmp(out, "YWI=") == 0);
    probe("base64: one byte pads with two",
          knot_b64_encode((const uint8_t *)"a", 1, out, sizeof out) == 4 &&
              strcmp(out, "YQ==") == 0);
    probe("base64: a buffer that cannot hold the whole answer is refused",
          knot_b64_encode((const uint8_t *)"abc", 3, out, 4) == 0);
}

static void scan_the_gate(void)
{
    knot_tools_set_observed(KNOT_CAP_NET);
    knot_tools_register_shared();

    probe("vision: a board with no camera is not offered look",
          knot_tools_find(KNOT_VISION_TOOL_NAME,
                          strlen(KNOT_VISION_TOOL_NAME)) == NULL);

    knot_host_camera_attach(true);
    knot_caps_note(KNOT_CAP_CAMERA);

    const knot_tool_t *t = knot_tools_find(KNOT_VISION_TOOL_NAME,
                                           strlen(KNOT_VISION_TOOL_NAME));

    probe("vision: a board with a camera is offered look", t != NULL);

    if (!t)
        return;

    probe("vision: the row is gated on the camera",
          (t->caps & KNOT_CAP_CAMERA) != 0);

    /* The table is a byte budget: a row that does not fit takes the rows after
     * it with it, and the model never learns they exist. The shared half is
     * what this suite can see; the board's own row is the board's business. */
    knot_tools_set_observed(KNOT_CAP_NET | KNOT_CAP_PANEL | KNOT_CAP_MIC |
                            KNOT_CAP_SPEAKER | KNOT_CAP_CAMERA);
    static char table[KNOT_TOOLS_MAX];
    size_t n = knot_tools_render(table, sizeof table);

    fprintf(stderr, "vision: shared tool table %u B of %u\n",
            (unsigned)n, (unsigned)sizeof table);
    probe("vision: the shared table fits the request",
          n > 0 && n + 1u < sizeof table);
}

static void scan_the_ship_defaults(void)
{
    /* A look reads the llm account: the same base, model and key a turn uses,
     * never a separate vision row. */
    probe("settings: vision.on ships on",
          knot_settings_vision_on());
    probe("settings: a look reads the llm base",
          strcmp(knot_settings_vision_url(),
                 "https://api.deepseek.com/chat/completions") == 0);
    probe("settings: a look reads the llm model",
          strcmp(knot_settings_vision_model(), "deepseek-flash") == 0);
    probe("settings: a look reads the llm key",
          strcmp(knot_settings_vision_key(), "k-1") == 0);
}

static void scan_one_look(void)
{
    const knot_tool_t *t = knot_tools_find(KNOT_VISION_TOOL_NAME,
                                           strlen(KNOT_VISION_TOOL_NAME));
    char out[2048];
    uint16_t len = 0;

    if (!t) {
        probe("vision: the row a look needs", false);
        return;
    }

    unsigned before = knot_host_camera_captures();

    knot_tool_rc_t rc = run(t, "{}", out, sizeof out, &len);

    probe("vision: a look answers", rc == KNOT_TOOL_DONE);
    probe("vision: the classification is the tool's answer",
          strcmp(out, "A red cup on a desk.") == 0);
    probe("vision: one look is one capture",
          knot_host_camera_captures() == before + 1u);

    size_t body_len = 0;
    const char *body = knot_host_net_body(&body_len);

    probe("vision: the request names the model",
          contains(body, "\"model\":\"deepseek-flash\""));
    probe("vision: the classification prompt is the text block",
          contains(body, "\"type\":\"text\"") &&
              contains(body, "Classify the photo"));
    probe("vision: the photo is a JPEG data URL",
          contains(body, "\"type\":\"image_url\"") &&
              contains(body, "\"url\":\"data:image/jpeg;base64,/9j/"));
    probe("vision: the last slice is padded",
          contains(body, "=="));
    probe("vision: detail is low",
          contains(body, "\"detail\":\"low\""));

    /* The look files its classification as a journal turn of its own - the
     * visual memory a later recall finds, apart from the turn the conversation
     * wrote. The fixture's prose answer classifies as a snapshot, so the memory
     * names the kind and the words together. */
    long off = 0;
    uint16_t tlen = 0;
    char mem[320];

    probe("vision: a look files a journal turn",
          knot_memory_turn_at(0, &off, &tlen) && off > 0 && tlen > 0);

    uint16_t head = knot_memory_head_at(off, tlen, NULL);
    long got = knot_memory_read(off + (long)head, mem, sizeof mem - 1);

    if (got > 0) {
        mem[got] = '\0';
        probe("vision: the memory names the photograph",
              contains(mem, "photo photos/"));
        probe("vision: the memory names the kind",
              contains(mem, "scene "));
        probe("vision: the memory holds the classified words",
              contains(mem, "A red cup on a desk."));
    } else {
        probe("vision: the memory reads back", false);
    }
}

static void scan_the_llm_account(void)
{
    const knot_tool_t *t = knot_tools_find(KNOT_VISION_TOOL_NAME,
                                           strlen(KNOT_VISION_TOOL_NAME));

    if (!t) {
        probe("vision: the row an account check needs", false);
        return;
    }

    /* A look reads the llm account, not a separate vision row: changing the
     * conversation model changes the model a look asks for. */
    if (knot_settings_set("llm.model", "sight-1") != KNOT_SET_OK) {
        probe("vision: the conversation model can change", false);
        return;
    }

    char out[2048];
    uint16_t len = 0;

    knot_tool_rc_t rc = run(t, "{}", out, sizeof out, &len);

    probe("vision: a bare look classifies",
          rc == KNOT_TOOL_DONE &&
              strcmp(out, "A blue mug and a notebook.") == 0);

    size_t body_len = 0;
    const char *body = knot_host_net_body(&body_len);

    probe("vision: a look asks the conversation model",
          contains(body, "\"model\":\"sight-1\""));
    probe("vision: a bare look uses detail low",
          contains(body, "\"detail\":\"low\""));
    probe("vision: the classification prompt is sent",
          contains(body, "Classify the photo"));
}

static void scan_the_refusals(void)
{
    const knot_tool_t *t = knot_tools_find(KNOT_VISION_TOOL_NAME,
                                           strlen(KNOT_VISION_TOOL_NAME));

    if (!t) {
        probe("vision: the row a refusal needs", false);
        return;
    }

    unsigned before = knot_host_camera_captures();
    char out[2048];
    uint16_t len = 0;

    probe("settings: vision can be turned off",
          knot_settings_set("vision.on", "off") == KNOT_SET_OK);

    knot_tool_rc_t rc = run(t, "{}", out, sizeof out, &len);

    probe("vision: off refuses the look", rc == KNOT_TOOL_FAILED);
    probe("vision: off names the switch", contains(out, "vision is off"));
    probe("vision: off takes no picture",
          knot_host_camera_captures() == before);

    probe("settings: vision can be turned back on",
          knot_settings_set("vision.on", "on") == KNOT_SET_OK);
}

/* A photograph the card already holds. This is the second half of the photo
 * key: the index names a file, and a later turn looks at it again without
 * waking the sensor. A path outside the photograph folder is refused. */
static void scan_a_stored_photo(void)
{
    const knot_tool_t *t = knot_tools_find(KNOT_VISION_TOOL_NAME,
                                           strlen(KNOT_VISION_TOOL_NAME));
    unsigned char jpg[600];
    char out[2048];
    uint16_t len = 0;

    if (!t) {
        probe("vision: the row a stored photograph needs", false);
        return;
    }

    memset(jpg, 0x22, sizeof jpg);
    jpg[0] = 0xff;
    jpg[1] = 0xd8;
    jpg[2] = 0xff;

    if (!knot_file_mkdir("photos") ||
        knot_file_write("photos/20260101-120000-1.jpg", jpg, sizeof jpg) !=
            (long)sizeof jpg) {
        probe("vision: a stored photograph is on the card", false);
        return;
    }

    unsigned before = knot_host_camera_captures();
    knot_tool_rc_t rc = run(t,
                            "{\"photo\":\"photos/20260101-120000-1.jpg\"}",
                            out, sizeof out, &len);

    probe("vision: a stored photograph is described",
          rc == KNOT_TOOL_DONE && len > 0);
    probe("vision: describing a stored photograph takes no picture",
          knot_host_camera_captures() == before);

    size_t body_len = 0;
    const char *body = knot_host_net_body(&body_len);

    probe("vision: the stored photograph leaves as a data URL",
          contains(body, "data:image/jpeg;base64,") &&
              contains(body, "IiIi"));

    rc = run(t, "{\"photo\":\"notes/x.jpg\"}", out, sizeof out, &len);

    probe("vision: a path outside the photograph folder is refused",
          rc == KNOT_TOOL_FAILED &&
              contains(out, "not one this board keeps"));
    probe("vision: the refusal takes no picture",
          knot_host_camera_captures() == before);
}

/* A JPEG that is already a file, not a shutter. The camera's counter must not
 * move, and the request is the same shape a look sends. */
static void scan_a_file(void)
{
    unsigned char frame[600];
    unsigned before = knot_host_camera_captures();

    memset(frame, 0x11, sizeof frame);
    frame[0] = 0xff;
    frame[1] = 0xd8;
    frame[2] = 0xff;

    if (!knot_file_mkdir("vision") ||
        knot_file_write(KNOT_VISION_INBOX, frame, sizeof frame) != (long)sizeof frame) {
        probe("vision: the inbox file is written", false);
        return;
    }

    knot_tool_rc_t rc = knot_vision_open(KNOT_VISION_INBOX, NULL);

    for (unsigned i = 0; rc == KNOT_TOOL_RUNNING && i < 100u; i++)
        rc = knot_vision_poll(NULL);

    probe("vision: a file is described without a tool row",
          rc == KNOT_TOOL_DONE &&
              strcmp(knot_vision_text(), "A label that says EXIT.") == 0);
    probe("vision: describing a file takes no picture",
          knot_host_camera_captures() == before);

    size_t body_len = 0;
    const char *body = knot_host_net_body(&body_len);

    probe("vision: the file leaves as a JPEG data URL",
          contains(body, "\"type\":\"image_url\"") &&
              contains(body, "data:image/jpeg;base64,/9j/"));

    /* A description the loop drops must be able to start again. Abandoning
     * before the answer arrives consumes one fixture and leaves the module idle. */
    rc = knot_vision_open(KNOT_VISION_INBOX, NULL);
    probe("vision: a file description can be started again",
          rc == KNOT_TOOL_RUNNING);
    knot_vision_abandon();
    rc = knot_vision_open(KNOT_VISION_INBOX, NULL);
    probe("vision: abandoning a description lets the next one start",
          rc == KNOT_TOOL_RUNNING);

    for (unsigned i = 0; rc == KNOT_TOOL_RUNNING && i < 100u; i++)
        rc = knot_vision_poll(NULL);

    probe("vision: the description after an abandon still arrives",
          rc == KNOT_TOOL_DONE && knot_vision_text()[0]);

    before = knot_host_camera_captures();
    rc = knot_vision_start(NULL, NULL);
    probe("vision: a look can be in flight", rc == KNOT_TOOL_RUNNING);
    knot_vision_abandon();
    rc = knot_vision_open(KNOT_VISION_INBOX, NULL);
    probe("vision: a page does not interrupt a look",
          rc == KNOT_TOOL_FAILED &&
              contains(knot_vision_text(), "already in progress"));
    probe("vision: refusing the page takes no picture",
          knot_host_camera_captures() == before + 1u);
}

/* ---- the photograph half --------------------------------------------------
 *
 * The photo key leaves two things behind: a JPEG under `photos/` and a line in
 * `photos/index.jsonl` that says what the board saw. The picture is the
 * board's; the line is what a later turn searches. These scans are the card
 * half - the host has no sensor, but they do everything a photo does after the
 * shutter: name the file, file the description, replace a description when the
 * turn has a better one, and answer a search.
 *
 * They also pin the two refusals: a path outside `photos/` is not this
 * module's to index, and a card that is not there is a medium that cannot
 * answer rather than an empty index. */

static void scan_the_photo_index(void)
{
    char out[1024];

    probe("vision: a photograph is filed",
          knot_vision_photo_index_add("photos/20260101-120000-1.jpg",
                                      "a red mug on a desk") == 0);
    probe("vision: a second photograph is filed",
          knot_vision_photo_index_add("photos/20260101-120001-2.jpg",
                                      "a window and a plant") == 0);

    size_t n = knot_vision_photo_find("mug", out, sizeof out);

    probe("vision: the description finds the file",
          n > 0 && contains(out, "photos/20260101-120000-1.jpg") &&
              contains(out, "red mug on a desk"));
    probe("vision: a search answers only what matched",
          !contains(out, "20260101-120001-2.jpg"));

    n = knot_vision_photo_find(NULL, out, sizeof out);

    const char *newer = strstr(out, "20260101-120001-2.jpg");
    const char *older = strstr(out, "20260101-120000-1.jpg");

    probe("vision: a listing is newest first",
          newer && older && newer < older);

    probe("vision: words nobody wrote find nothing",
          knot_vision_photo_find("unicorn", out, sizeof out) == 0);
}

/* A description can arrive after the path: the shutter files the name, the
 * vision model answers, and the turn adds the words. The second line for the
 * same path is the one a search answers with - the path is not listed twice. */
static void scan_a_late_description(void)
{
    char out[1024];

    probe("vision: the shutter files the name alone",
          knot_vision_photo_index_add("photos/20260101-120002-3.jpg", "") == 0);
    probe("vision: the turn adds what it saw",
          knot_vision_photo_index_add("photos/20260101-120002-3.jpg",
                                      "a whiteboard with two arrows") == 0);

    size_t n = knot_vision_photo_find("whiteboard", out, sizeof out);

    probe("vision: the newer line answers", n > 0 &&
          contains(out, "20260101-120002-3.jpg") &&
          contains(out, "two arrows"));

    const char *first = strstr(out, "20260101-120002-3.jpg");

    probe("vision: one path is one hit",
          first && !contains(first + 1, "20260101-120002-3.jpg"));
}

/* The panel shows the short ask. The journal keeps the file on the same
 * question, which is the path a later turn has to hand to an upload. */
static void scan_the_journal_naming(void)
{
    char line[192];
    static const char ASK[] = "What is in this picture?";

    size_t n = knot_vision_photo_record(ASK,
                                        "photos/20260101-120000-1.jpg",
                                        line, sizeof line);

    probe("vision: the journal question names the file",
          n > 0 &&
              strcmp(line, "What is in this picture?\nphoto: photos/20260101-120000-1.jpg") == 0);
    probe("vision: a path outside the folder is not a photograph",
          knot_vision_photo_record(ASK, "vision/last.jpg",
                                   line, sizeof line) == 0);
    probe("vision: a line that does not fit is not a cut line",
          knot_vision_photo_record(ASK,
                                   "photos/20260101-120000-1.jpg", line, 8) == 0);
}

/* The key's whole path, with a fake sensor and no wire: the shutter writes a
 * JPEG to the card and the terminal gets the picture row - and that is all. No
 * turn opens, and the photograph is not filed in the index: a bare capture is a
 * temporary state, and only a turn the agent answers files it. */
static void scan_the_photo_key(void)
{
    char before[1024], after[1024];

    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;
    knot_core.has_question = false;

    knot_host_camera_attach(true);

    unsigned captures = knot_host_camera_captures();
    size_t indexed = knot_vision_photo_find(NULL, before, sizeof before);

    knot_vision_photo_request();
    probe("vision: the key has an ask waiting", knot_vision_photo_pending());
    knot_vision_photo_poll();

    probe("vision: the ask was served", !knot_vision_photo_pending());
    probe("vision: a bare capture opens no turn", !knot_core.has_question);
    probe("vision: one press is one capture",
          knot_host_camera_captures() == captures + 1u);

    int id = 0, pw = 0, ph = 0;

    probe("vision: and its picture joins the conversation",
          knot_view_photo_pinned(&id, &pw, &ph) && id > 0 && ph > 0);
    probe("vision: the take-a-photo row is shown",
          conversation_has("take a photo"));
    probe("vision: the menu of quick actions is shown",
          conversation_has("1) What is this") &&
              conversation_has("3) Read text"));

    /* The photograph is on the card but not yet a fact: the index is exactly as
     * it was before the press. */
    size_t n = knot_vision_photo_find(NULL, after, sizeof after);

    probe("vision: a bare capture is not yet indexed",
          n == indexed && strcmp(before, after) == 0);
}

/* A photograph never asked about is temporary, so the next press replaces it:
 * the first frame's JPEG and its panel copy are removed, and the card never
 * accumulates frames nobody used. */
static void scan_the_photo_key_replaces(void)
{
    char first[96], thumb[96];

    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;
    knot_core.has_question = false;
    knot_host_camera_attach(true);

    knot_vision_photo_request();
    knot_vision_photo_poll();

    snprintf(first, sizeof first, "%s", knot_loop_photo_pending());
    probe("vision: the first capture is on the card", knot_file_exists(first));

    size_t n = strlen(first);

    if (n > 4u && strcmp(first + n - 4u, ".jpg") == 0)
        snprintf(thumb, sizeof thumb, "%.*s.thumb.rgb565", (int)(n - 4u), first);
    else
        thumb[0] = '\0';

    knot_vision_photo_request();
    knot_vision_photo_poll();

    probe("vision: a second capture is a new file",
          strcmp(first, knot_loop_photo_pending()) != 0);
    probe("vision: the second capture is on the card",
          knot_file_exists(knot_loop_photo_pending()));
    probe("vision: the replaced JPEG is gone", !knot_file_exists(first));
    if (thumb[0])
        probe("vision: the replaced panel copy is gone", !knot_file_exists(thumb));
}

/* The quick-action menu: three options, and a bare number - or its English word
 * - names one while anything else is the person's own words. */
static void scan_the_photo_options(void)
{
    unsigned count = 0;
    const knot_vision_option_t *opts = knot_vision_options(&count);

    probe("vision: the menu holds three quick actions", count == 3 && opts);
    if (!opts)
        return;
    probe("vision: the first action is \"What is this\"",
          strcmp(opts[0].label, "What is this") == 0);
    probe("vision: the card action asks for the card's fields",
          opts[1].vision && strstr(opts[1].vision, "name") != NULL);

    unsigned n = 0;

    probe("vision: \"1\" names the first action",
          knot_vision_option("1", 1, &n) == &opts[0] && n == 1);
    probe("vision: \"2\" names the card action",
          knot_vision_option("2", 1, &n) == &opts[1] && n == 2);
    probe("vision: \"one\" names the first action",
          knot_vision_option("one", 3, &n) == &opts[0] && n == 1);
    probe("vision: \"Three\" names the third action",
          knot_vision_option("Three", 5, &n) == &opts[2] && n == 3);
    probe("vision: a word is the person's own, not an option",
          knot_vision_option("hello", 5, &n) == NULL);
    probe("vision: a number past the menu is not an option",
          knot_vision_option("9", 1, &n) == NULL);
    probe("vision: an empty ask is not an option",
          knot_vision_option("", 0, &n) == NULL);
}

/* A press that lands while a turn is in flight is kept, not dropped: the poll
 * leaves the ask waiting until the board is idle, then serves it. */
static void scan_the_photo_key_deferred(void)
{
    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_EXECUTE;   /* a turn is mid-flight */
    knot_core.ready = true;
    knot_core.has_question = false;
    knot_host_camera_attach(true);

    knot_vision_photo_request();
    knot_vision_photo_poll();

    probe("vision: a busy board keeps the ask", knot_vision_photo_pending());

    /* The turn ends; the next poll serves the waiting ask. */
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_vision_photo_poll();

    probe("vision: the kept ask is served once idle",
          !knot_vision_photo_pending());
    probe("vision: the deferred capture opens no turn", !knot_core.has_question);

    knot_core.has_question = false;
    knot_core.state = KNOT_STATE_IDLE;
}

/* Two refusals: a path this module does not own, and a card that is not there. */
static void scan_the_photo_refusals(void)
{
    char out[256];

    probe("vision: only the photograph folder is indexable",
          knot_vision_photo_index_add("vision/last.jpg", "not this file") != 0);

    knot_host_card_attach(false);

    probe("vision: no card, no search",
          knot_vision_photo_find("mug", out, sizeof out) == (size_t)-1);
    probe("vision: no card, no filing",
          knot_vision_photo_index_add("photos/x.jpg", "nowhere") != 0);

    knot_host_card_attach(true);
}

/* The vision model's one answer is classified into a kind and its prose, and a
 * model that does not answer in the JSON shape is still read. */
static void scan_the_classifier(void)
{
    char buf[128];

    knot_vision_photo_kind_t k = knot_vision_photo_classify(
        "{\"type\":\"card\",\"text\":\"张三|10000000000|示例公司\"}", buf, sizeof buf);
    probe("vision: a card is classified and extracted",
          k == KNOT_VISION_PHOTO_CARD && contains(buf, "张三"));

    k = knot_vision_photo_classify(
        "{\"type\":\"snap\",\"text\":\"一张桌上的红马克杯\"}", buf, sizeof buf);
    probe("vision: a scene is classified and described",
          k == KNOT_VISION_PHOTO_SNAP && contains(buf, "红马克杯"));

    k = knot_vision_photo_classify("{\"type\":\"bad\",\"text\":\"\"}", buf, sizeof buf);
    probe("vision: a blank frame is classified bad",
          k == KNOT_VISION_PHOTO_BAD && buf[0] == '\0');

    k = knot_vision_photo_classify("这不是JSON，是一句话。", buf, sizeof buf);
    probe("vision: prose degrades to a snapshot",
          k == KNOT_VISION_PHOTO_SNAP && contains(buf, "一句话"));

    k = knot_vision_photo_classify("", buf, sizeof buf);
    probe("vision: an empty answer is bad",
          k == KNOT_VISION_PHOTO_BAD && buf[0] == '\0');
}

int main(void)
{
    if (!boot()) {
        fprintf(stderr, "vision: boot failed\n");
        return 1;
    }

    scan_the_encoder();
    scan_the_gate();
    scan_the_ship_defaults();
    scan_one_look();
    scan_the_llm_account();
    scan_the_refusals();
    scan_a_stored_photo();
    scan_a_file();
    scan_the_photo_index();
    scan_the_journal_naming();
    scan_a_late_description();
    scan_the_photo_key();
    scan_the_photo_key_replaces();
    scan_the_photo_options();
    scan_the_photo_key_deferred();
    scan_the_photo_refusals();
    scan_the_classifier();

    if (g_failures > 0) {
        fprintf(stderr, "vision: %u of %u checks failed\n", g_failures, g_checks);
        return 1;
    }

    printf("vision: %u checks passed\n", g_checks);
    return 0;
}
