#include "knot/console.h"

#include "knot/app.h"
#include "knot/knot.h"
#include "knot/reset.h"
#include "knot/rtos.h"
#include "knot/session.h"
#include "knot/settings.h"
#include "knot/time.h"
#include "knot/tool.h"
#include "knot/view.h"
#include "knot/display.h"

#include "knot_internal.h"      /* knot_wire_emit_n, knot_time_iso, knot_local_offset */
#include "schema.h"

#include <stdio.h>
#include <string.h>

/* A setting name is short by construction; a value is bounded by the frame it
 * arrived in, and `name=` has to leave room for both. */
#define NAME_MAX  40
#define VALUE_MAX (KNOT_VALUE_MAX + 40u)

static knot_console_status_t g_status;
static knot_console_applied_t g_applied;
static knot_console_wipe_t g_wipe;
static knot_console_ap_t g_ap;
static knot_console_format_t g_format;
static knot_console_policy_t g_policy;
static knot_console_ble_t g_ble;

static void refuse(const knot_frame_t *f, const char *key, const char *why)
{
    char v[96];

    snprintf(v, sizeof v, "%s: %s", key, why);
    knot_session_emit("err", NULL, f->id[0] ? f->id : NULL, v);
}

/* A setting is not a turn, so the reply carries no turn id: a host that matched
 * one would wait for a turn that never opens. */
static void answer(const char *key, const char *value)
{
    knot_session_emit("cfg", key, NULL, value);
}

/* `name=value`. Only the first `=` separates: a token may hold one, and a name
 * never does. */
static bool split(const char *text, char *name, char *value)
{
    const char *eq = text ? strchr(text, '=') : NULL;

    if (!eq || eq == text)
        return false;

    size_t len = (size_t)(eq - text);

    while (len > 0 && (text[len - 1] == ' ' || text[len - 1] == '\t'))
        len--;

    if (len == 0 || len >= NAME_MAX)
        return false;

    memcpy(name, text, len);
    name[len] = '\0';

    snprintf(value, VALUE_MAX, "%s", eq + 1);
    return true;
}

static const char *reason(int rc)
{
    switch (rc) {
    case KNOT_SET_UNKNOWN:  return "no such setting";
    case KNOT_SET_READONLY: return "read-only";
    case KNOT_SET_INVALID:  return "value refused";
    case KNOT_SET_FOREIGN:  return "newer schema: reset first";
    default:                return "storage refused";
    }
}

/* The hour the app would put in a prompt, for anyone asking over the console. It
 * goes through the same two functions the prompt does, so "what time is it" has
 * one answer on this board - and a clock with no fix says so rather than showing
 * a zero. */
static bool settings_status_reading(char *out, size_t cap)
{
    const char *text = knot_settings_ready_text(knot_settings_ready());

    snprintf(out, cap, "%s", text);
    return true;
}

static bool clock_reading(char *out, size_t cap)
{
    int64_t epoch;

    if (!knot_time_epoch(&epoch)) {
        snprintf(out, cap, "no fix");
        return true;
    }

    knot_time_iso(epoch, true, knot_local_offset(), out, cap);
    return true;
}

static bool on_get(const knot_frame_t *f)
{
    /* The spec puts the name in `v`, which is what a host sends; a person at a
     * terminal reaches for `k`. Both are read, and nothing else is. */
    const char *key = f->v[0] ? f->v : f->k;
    char value[VALUE_MAX];
    int rc = knot_settings_get(key, value, sizeof value);

    if (rc == KNOT_SET_OK) {
        answer(key, value);
        return true;
    }

    /* A reading: one list in settings names every one of them, and each row's
     * owner says who computes the answer. The board's own arrive through the hook
     * the app supplies at start-up, so nothing here has to know which are its. */
    bool served = false;

    switch (knot_settings_reading(key)) {
    case KNOT_READING_CORE:
        if (strcmp(key, "settings.status") == 0)
            served = settings_status_reading(value, sizeof value);
        else
            served = clock_reading(value, sizeof value);
        break;
    case KNOT_READING_BOARD:
        served = g_status && g_status(key, value, sizeof value);
        break;
    default:
        break;
    }

    if (served) {
        answer(key, value);
        return true;
    }

    /* A read-only key nobody answers is not a typo: it exists, and this build
     * cannot serve it. Saying so is more use than "no such setting". */
    refuse(f, key, rc == KNOT_SET_READONLY ? "not available" : reason(rc));
    return true;
}

static bool on_set(const knot_frame_t *f)
{
    char name[NAME_MAX];
    char value[VALUE_MAX];

    if (!split(f->v, name, value)) {
        knot_session_emit("err", NULL, f->id[0] ? f->id : NULL,
                          "set needs name=value");
        return true;
    }

    /* A write moves the ground under an answer already being assembled. The
     * console is idle between turns, which is when a person types one anyway. */
    if (knot_state() != KNOT_STATE_IDLE) {
        refuse(f, name, "busy");
        return true;
    }

    int rc = knot_settings_set(name, value);

    if (rc != KNOT_SET_OK) {
        refuse(f, name, reason(rc));
        return true;
    }

    if (g_applied)
        g_applied(name);

    /* The value buffer has done its job, so the masked read reuses it: a frame
     * is handled on the loop's stack, and a board's stack is not generous. */
    knot_settings_get(name, value, sizeof value);
    answer(name, value);
    return true;
}

static bool on_reset(const knot_frame_t *f)
{
    if (knot_state() != KNOT_STATE_IDLE) {
        refuse(f, f->v[0] ? f->v : "settings", "busy");
        return true;
    }

    if (!f->v[0]) {
        knot_settings_reset(NULL);
        if (g_applied)
            g_applied(NULL);
        knot_session_emit("cfg", "reset", NULL, "all");
        return true;
    }

    int rc = knot_settings_reset(f->v);

    if (rc != KNOT_SET_OK) {
        refuse(f, f->v, reason(rc));
        return true;
    }

    if (g_applied)
        g_applied(f->v);

    char shown[VALUE_MAX];
    knot_settings_get(f->v, shown, sizeof shown);
    answer(f->v, shown);
    return true;
}

/* The scope a word names. The vocabulary is the console's because a person types
 * it, and the doing is the board's because only the board knows where the card
 * is. `all` is the sum and not a fourth thing: nothing clears anything that one
 * of the three names does not already name. */
static bool scope_of(const char *word, uint8_t *scope)
{
    if (strcmp(word, "settings") == 0)
        *scope = KNOT_RESET_SETTINGS;
    else if (strcmp(word, "memory") == 0)
        *scope = KNOT_RESET_MEMORY;
    else if (strcmp(word, "card") == 0)
        *scope = KNOT_RESET_CARD;
    else if (strcmp(word, "all") == 0)
        *scope = KNOT_RESET_SETTINGS | KNOT_RESET_MEMORY | KNOT_RESET_CARD;
    else
        return false;
    return true;
}

/* `wipe <scope>`: the one console verb that destroys. It is separate from `reset`,
 * which puts one setting back to its factory value, because the two are not the
 * same promise: a person who types the shorter word must not lose a week of
 * memory, and a person who types this one is saying they mean to. */
static bool on_wipe(const knot_frame_t *f)
{
    uint8_t scope = 0;

    if (!scope_of(f->v, &scope)) {
        refuse(f, f->v[0] ? f->v : "wipe", "say settings, memory, card or all");
        return true;
    }

    if (!g_wipe) {
        refuse(f, "wipe", "this board cannot");
        return true;
    }

    char done[128];
    int rc = g_wipe(scope, done, sizeof done);

    if (rc == KNOT_RESET_BUSY) {
        refuse(f, "wipe", "busy");
        return true;
    }
    if (rc == KNOT_RESET_FAILED) {
        refuse(f, "wipe", "the medium refused");
        return true;
    }

    /* The reply is the verdict, because the count is the only thing that says
     * whether the card was written or merely read. Settings take effect on the
     * next boot and not before: the values this process holds were parsed once,
     * and half-changing them under a running loop is the state a reset exists to
     * avoid. */
    char text[192];

    snprintf(text, sizeof text, "%s%s", done,
             (scope & KNOT_RESET_SETTINGS) ? "; settings apply at boot" : "");
    answer("wipe", text);
    return true;
}

/* "What does the panel say" is a question a person at the console can ask on behalf
 * of a person at the board. The answer is the drawn grid, one row per line, and
 * it arrives row by row because a row of CJK is three bytes a column and the
 * buffer is the module's: a whole face would have to be sized for the worst one,
 * and a byte short is a dump that stops early and reads as a shorter panel. One
 * console means one dump at a time.
 *
 * While a picture is in front this is the face's last frame rather than the
 * glass: the picture is pixels, not rows. The state that stays true is the one
 * `screen mode` answers, and a person reading this while a picture covers the
 * panel is looking at what the picture will reveal. */
static bool on_view(const knot_frame_t *f)
{
    static char line[SCREEN_MAX_COLS * 3 + 1];
    char chunk[sizeof line + 1];
    const char *id = f->id[0] ? f->id : NULL;

    if (knot_view_row(line, sizeof line, 0) < 0) {
        refuse(f, "view", "no panel");
        return true;
    }

    /* The frames are joined as they arrive and an empty one closes the dump, so
     * every row carries the line break that ends it. A blank row therefore
     * arrives as one byte rather than as nothing, and cannot be mistaken for the
     * end of the dump. */
    for (int r = 0;; r++) {
        int len = knot_view_row(line, sizeof line, r);

        if (len < 0)
            break;
        memcpy(chunk, line, (size_t)len);
        chunk[len] = '\n';
        knot_wire_emit_n("view", id, chunk, (size_t)len + 1u);
    }

    /* The empty row closes the dump: a reader adds chunks until it arrives, so
     * no reader has to know how many rows the panel has. */
    knot_wire_emit("view", id, "");
    return true;
}

/* A key gesture a person or a script asks for, in the words a hand uses: `A` or
 * `B` names the key, and `click`, `double` or `long` names the gesture. The
 * event is aimed at the key action directly - the one place every gesture, real
 * or synthetic, lands - so a test can drive the board without the buttons, and
 * a script can hold a page the way a finger would. */
static bool on_key(const knot_frame_t *f)
{
    const char *space = strchr(f->v, ' ');
    size_t key_len = space ? (size_t)(space - f->v) : strlen(f->v);

    if (!space || key_len != 1u) {
        refuse(f, "key", "say A or B, then click, double or long");
        return true;
    }

    unsigned key;
    char c = f->v[0];

    if (c == 'A' || c == 'a')
        key = KNOT_KEY_CHAT;
    else if (c == 'B' || c == 'b')
        key = KNOT_KEY_NEXT;
    else {
        refuse(f, "key", "the key is A or B");
        return true;
    }

    const char *word = space + 1;
    knot_key_gesture_t gesture;

    if (strcmp(word, "click") == 0)
        gesture = KNOT_KEY_CLICK;
    else if (strcmp(word, "double") == 0)
        gesture = KNOT_KEY_DOUBLE;
    else if (strcmp(word, "long") == 0)
        gesture = KNOT_KEY_LONG;
    else {
        refuse(f, "key", "say click, double or long");
        return true;
    }

    knot_view_key_emit(key, gesture);
    knot_session_emit("key", NULL, f->id[0] ? f->id : NULL, f->v);
    return true;
}

/* The same tools the model calls, asked for by a person: `v` is the tool's name
 * and, after one space, the arguments object the model would have sent. Nothing
 * here has a schema of its own - a second way to measure the heap would be a
 * second answer to the same question.
 *
 * A turn owns the call records and the wire, so this is refused while one is
 * open, exactly like `set`. A tool that finishes across steps is driven here
 * rather than refused: the console is the only place a person can ask it, and no
 * turn can arrive inside a window this task holds. */

/* The step a person's call may hold. The station tool gives up on its own after
 * twenty seconds, so this sits just above it - and below the point where a hand
 * on the console would conclude the board had hung. A runaway tool is the reason
 * the wait is bounded at all: the console is the only way to ask what happened. */
#define CALL_WAIT_MS 25000u

/* The row a call names, run to its answer. The caller owns the core while this
 * runs, so nothing here has to ask whether another lane is using the sink. */
static bool run_call(const knot_frame_t *f)
{
    static char answer_text[KNOT_RESULT_MAX + 1];
    static uint16_t answer_len;

    const char *space = strchr(f->v, ' ');
    size_t name_len = space ? (size_t)(space - f->v) : strlen(f->v);
    const knot_tool_t *tool = knot_tools_find(f->v, name_len);

    if (!tool) {
        char name[NAME_MAX];

        snprintf(name, sizeof name, "%.*s", (int)name_len, f->v);
        refuse(f, name, "no such tool");
        return true;
    }

    const char *args_text = space ? space + 1 : "{}";
    knot_args_t args = { args_text, strlen(args_text) };
    bool truncated = false;

    answer_len = 0;
    answer_text[0] = '\0';

    knot_tools_sink(answer_text, KNOT_RESULT_MAX, &answer_len, &truncated, NULL);
    knot_tool_rc_t rc = tool->start(&args, NULL);
    uint32_t started = knot_time_mono_ms();

    /* One step per poll, with a pause in between: the radio task needs to run for
     * a request to move, and the answer is what the person at the console asked
     * for. No turn can arrive inside this window, because it is this task that
     * would open one. */
    while (rc == KNOT_TOOL_RUNNING) {
        if (knot_time_mono_ms() - started >= CALL_WAIT_MS) {
            knot_tools_sink(NULL, 0, NULL, NULL, NULL);
            refuse(f, tool->name, "did not finish: the tool is still running");
            return true;
        }
        knot_delay_ms(10);
        rc = tool->poll ? tool->poll(NULL) : KNOT_TOOL_DONE;
    }

    knot_tools_sink(NULL, 0, NULL, NULL, NULL);

    /* A tool that failed in silence leaves the model an empty answer, which reads
     * as success - so the row says the failure instead of closing on nothing. */
    if (rc == KNOT_TOOL_FAILED && answer_len == 0) {
        refuse(f, tool->name, "failed without a reason");
        return true;
    }

    /* The words have already left, chunk by chunk; the empty row ends them. */
    knot_wire_emit("tool", f->id[0] ? f->id : NULL, "");
    return true;
}

static bool on_call(const knot_frame_t *f)
{
    if (knot_state() != KNOT_STATE_IDLE) {
        refuse(f, f->v, "busy");
        return true;
    }

    /* The schedule runs tools between turns too, and the two lanes share one sink
     * and every tool's own static state: whoever gets here first owns the core
     * until its tool finishes. */
    if (!knot_tools_claim()) {
        refuse(f, f->v, "busy");
        return true;
    }

    bool answered = run_call(f);

    knot_tools_release();
    return answered;
}

/* The names in the one table `app.c` carries. There is no iterator, because a
 * caller names an app and the registry answers; the console's dump is the one
 * place that wants the whole list, and it reads the table the same way a person
 * reads it - top to bottom. */
static const char *const g_app_names[] = {
    "tui", "translate", "meeting", "canvas", "agenda"
};

/* `app`: which page is up and where its lifecycle is. The row is a read, never
 * a change - a person at the console watching a page settle asks it again, the
 * way `meeting` is asked again. `pending` appears while a key or a page has
 * asked for a switch the loop has not taken yet. */
static bool on_app(const knot_frame_t *f)
{
    char text[96];
    const char *name = knot_app_name();
    const char *pend = knot_app_pending();

    if (pend[0])
        snprintf(text, sizeof text, "%s %s pending %s",
                 name, knot_app_state_name(knot_app_state(name)), pend);
    else
        snprintf(text, sizeof text, "%s %s",
                 name, knot_app_state_name(knot_app_state(name)));

    knot_session_emit("app", name, f->id[0] ? f->id : NULL, text);
    return true;
}

/* `res`: what each app declares and what it holds right now. One row per app,
 * an empty row to close, the same way `view` ends - a reader appends rows until
 * the empty one, so the number of apps is not a fact a host has to carry. */
static bool on_res(const knot_frame_t *f)
{
    char line[160];
    const char *id = f->id[0] ? f->id : NULL;

    for (size_t i = 0; i < sizeof g_app_names / sizeof g_app_names[0]; i++) {
        char held[64];
        char decl[64];
        const char *name = g_app_names[i];

        knot_res_text(knot_app_held(name), held, sizeof held);
        knot_res_text(knot_app_resources(name), decl, sizeof decl);
        snprintf(line, sizeof line, "%s holds %s of %s", name, held, decl);
        knot_wire_emit_n("res", id, line, strlen(line));
    }

    knot_wire_emit("res", id, "");
    return true;
}

/* The saved networks, read and changed from the console. A network is added
 * without being joined first, which is the whole point: a board whose remembered
 * names are all out of range could otherwise never learn a new one.
 *
 * A write waits for the idle state for the same reason a setting does - the
 * station is sweeping the list, and a list that changed under a sweep is a sweep
 * that has to start again - and the hook acts on it by rejoining. */
static bool tf_target(const char *word)
{
    return strcmp(word, "sd") == 0 || strcmp(word, "tf") == 0;
}

/* `format sd` or `format tf`: FAT format the removable card and recreate its tree.
 * Internal flash (knotfs) is untouched.
 *
 * Both words name the one card: `knot_console_format_t` is the board's removable
 * medium, and a person calls that slot either thing. The word is checked so that
 * a typo is refused, and it carries no further choice - a board with two media
 * would be a second hook, not a parameter this one guesses at. */
static bool on_format(const knot_frame_t *f)
{
    char done[128];

    if (!g_format) {
        refuse(f, "format", "this board cannot");
        return true;
    }

    if (!tf_target(f->v)) {
        refuse(f, f->v[0] ? f->v : "format", "say sd or tf");
        return true;
    }

    if (knot_state() != KNOT_STATE_IDLE) {
        refuse(f, "format", "busy");
        return true;
    }

    int rc = g_format(done, sizeof done);

    if (rc == KNOT_RESET_BUSY) {
        refuse(f, "format", "busy");
        return true;
    }
    if (rc == KNOT_RESET_FAILED) {
        refuse(f, "format", done[0] ? done : "the medium refused");
        return true;
    }

    answer("format", done);
    return true;
}

static bool on_ap(const knot_frame_t *f)
{
    char text[192];

    if (!g_ap) {
        refuse(f, "ap", "this board keeps no list");
        return true;
    }

    if (knot_state() != KNOT_STATE_IDLE) {
        refuse(f, "ap", "busy");
        return true;
    }

    int rc = g_ap(f->v, text, sizeof text);

    if (rc != 0) {
        refuse(f, "ap", text);
        return true;
    }

    answer("ap", text);
    return true;
}

/* `policy reseed`: the volume's three policy files rewritten from this firmware.
 * Only the console carries it, and only while idle: a policy that changed under a
 * turn in flight would be a prompt assembled from two documents. */
static bool on_policy(const knot_frame_t *f)
{
    if (!g_policy) {
        refuse(f, "policy", "this board cannot");
        return true;
    }

    if (strcmp(f->v, "reseed") != 0) {
        refuse(f, f->v[0] ? f->v : "policy", "say reseed");
        return true;
    }

    if (knot_state() != KNOT_STATE_IDLE) {
        refuse(f, "policy", "busy");
        return true;
    }

    char done[128];
    int rc = g_policy(done, sizeof done);

    if (rc == KNOT_RESET_BUSY) {
        refuse(f, "policy", "busy");
        return true;
    }
    if (rc != KNOT_RESET_OK) {
        refuse(f, "policy", done[0] ? done : "the volume refused");
        return true;
    }

    answer("policy", done);
    return true;
}

/* `ble store`: the next boot advertises the BLE GATT service that takes the
 * Wi-Fi credentials, instead of the console. The word is the console's, the board
 * owns the doing, and it is a one-shot personality, not a setting. Empty reads
 * back what the next boot would do. */
static bool on_ble(const knot_frame_t *f)
{
    char done[128];

    if (!g_ble) {
        refuse(f, "ble", "this board cannot");
        return true;
    }

    if (f->v[0] && strcmp(f->v, "store") != 0) {
        refuse(f, f->v, "say store");
        return true;
    }

    /* A restart lands between turns, never inside one. */
    if (knot_state() != KNOT_STATE_IDLE) {
        refuse(f, "ble", "busy");
        return true;
    }

    int rc = g_ble(f->v, done, sizeof done);

    if (rc != 0) {
        refuse(f, "ble", done[0] ? done : "this board cannot");
        return true;
    }

    answer("ble", done);
    return true;
}

static bool handle(const knot_frame_t *f)
{
    if (strcmp(f->t, "get") == 0)
        return on_get(f);
    if (strcmp(f->t, "set") == 0)
        return on_set(f);
    if (strcmp(f->t, "reset") == 0)
        return on_reset(f);
    if (strcmp(f->t, "wipe") == 0)
        return on_wipe(f);
    if (strcmp(f->t, "format") == 0)
        return on_format(f);
    if (strcmp(f->t, "policy") == 0)
        return on_policy(f);
    if (strcmp(f->t, "ap") == 0)
        return on_ap(f);
    if (strcmp(f->t, "ble") == 0)
        return on_ble(f);
    if (strcmp(f->t, "view") == 0)
        return on_view(f);
    if (strcmp(f->t, "key") == 0)
        return on_key(f);
    if (strcmp(f->t, "call") == 0)
        return on_call(f);
    if (strcmp(f->t, "app") == 0)
        return on_app(f);
    if (strcmp(f->t, "res") == 0)
        return on_res(f);
    return false;
}

void knot_console_start(knot_console_status_t status,
                        knot_console_applied_t applied,
                        knot_console_wipe_t wipe,
                        knot_console_ap_t ap,
                        knot_console_format_t format,
                        knot_console_policy_t policy,
                        knot_console_ble_t ble)
{
    g_status = status;
    g_applied = applied;
    g_wipe = wipe;
    g_ap = ap;
    g_format = format;
    g_policy = policy;
    g_ble = ble;
    knot_session_on_app(handle);
}
