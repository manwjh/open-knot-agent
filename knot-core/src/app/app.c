#include "app_def.h"

#include "knot/app.h"
#include "knot/audio.h"
#include "knot/board.h"
#include "knot/log.h"
#include "knot/meeting.h"
#include "knot/settings.h"
#include "knot/view.h"
#include "knot_internal.h"

#include "tts/tts.h"
#include "voice/chat.h"

#include <stdio.h>
#include <string.h>

/* The page and the app are one fact. The names are the faces'. The apps are
 * named in one place - `APP_DEFS[]` below - and the generic state machine that
 * follows operates on that table alone. Adding or removing an app is a row in
 * the table plus one `app_*.c`; nothing here branches on an app's name. */

enum {
    ST_AGENT = 0,
    ST_TRANSLATE,
    ST_MEETING,
    ST_CANVAS,
    ST_AGENDA,
    ST_COUNT
};

/* The one table the core names an app. The per-app callbacks live in their
 * own `app_*.c`; a NULL callback is a step that app does not take. */
static const knot_app_def_t APP_DEFS[ST_COUNT] = {
    [ST_AGENT] = {
        .name = "tui",
        .label = "KNOT",
        .web = true,
        .decl = KNOT_RES_MIC | KNOT_RES_ASR | KNOT_RES_WIRE | KNOT_RES_TURN |
                KNOT_RES_SPEAKER | KNOT_RES_CARD | KNOT_RES_CAMERA |
                KNOT_RES_PANEL | KNOT_RES_JOURNAL | KNOT_RES_TOOLS,
        .base = 0,
        .runs_turn = true,
        .prewarm = true,
        .leave_first = true,
        .leave = app_agent_leave,
        .state = app_agent_state,
        .key_a = app_agent_key_a,
        .key_b = app_agent_key_b,
        .stop = app_agent_stop,
    },
    [ST_TRANSLATE] = {
        .name = "translate",
        .label = "TRANSLATE",
        .web = true,
        .decl = KNOT_RES_MIC | KNOT_RES_ASR | KNOT_RES_WIRE | KNOT_RES_CARD |
                KNOT_RES_PANEL,
        /* The ear opens on the A key, not on entry: the idle page holds no
         * resource, and the input claims the microphone like the chat key.
         * The sensor is warmed while the page is up, so the key that opens it
         * does not wait out the codec's cold start. */
        .base = 0,
        .prewarm = true,
        .leave = app_translate_leave,
        .enter = app_translate_enter,
        .state = app_translate_state,
        .key_a = app_translate_key_a,
        .key_b = app_translate_key_b,
        .stop = app_translate_stop,
    },
    [ST_MEETING] = {
        .name = "meeting",
        .label = "MEETING",
        .web = true,
        .decl = KNOT_RES_MIC | KNOT_RES_ASR | KNOT_RES_WIRE | KNOT_RES_CARD |
                KNOT_RES_PANEL,
        .base = KNOT_RES_MIC | KNOT_RES_ASR,
        .prewarm = true,
        .enter_first = true,
        .running = knot_meeting_on,
        .leave = app_meeting_leave,
        .enter = app_meeting_enter,
        .poll = app_meeting_poll,
        .state = app_meeting_state,
        .key_a = app_meeting_key_a,
        .key_b = app_meeting_key_b,
        .stop = app_meeting_stop,
    },
    [ST_CANVAS] = {
        .name = "canvas",
        .label = "CANVAS",
        .web = false,
        /* The canvas runs turns: it needs the microphone, the recognizer and
         * the wire, and it offers the one `screen` tool. It writes no journal
         * and it never speaks, so card, speaker, turn and journal are not
         * declared. */
        .decl = KNOT_RES_MIC | KNOT_RES_ASR | KNOT_RES_WIRE | KNOT_RES_PANEL |
                KNOT_RES_TOOLS,
        .base = KNOT_RES_MIC | KNOT_RES_ASR,
        .runs_turn = true,
        .leave = app_canvas_leave,
        .enter = app_canvas_enter,
        .state = app_canvas_state,
        .key_a = app_canvas_key_a,
        .key_b = app_canvas_key_b,
        .stop = app_canvas_stop,
        .post = app_canvas_post,
    },
    [ST_AGENDA] = {
        .name = "agenda",
        .label = "AGENDA",
        .web = false,
        /* The clock and the schedule read as one page. It is passive on entry:
         * the panel alone is declared and nothing is held, while the beat keeps
         * firing in the background. A may invite an ordinary chat turn; leaving
         * cancels that turn just as it does on the other conversation pages. */
        .decl = KNOT_RES_PANEL,
        .base = 0,
        .runs_turn = true,
        .leave = app_agenda_leave,
        .enter = app_agenda_enter,
        .state = app_agenda_state,
        .key_a = app_agenda_key_a,
        .key_b = app_agenda_key_b,
        .stop = app_agenda_stop,
    },
};

static int g_cur = ST_AGENT;
static int g_want;
static bool g_armed;
static bool g_usb_after;      /* the B long in the settings card asked for the drive */
static bool g_ble_after;      /* the A long in the settings card asked for BLE provisioning */
static char g_why[160];
static int g_fault_app = -1;
/* The last switch opened its page in the degraded form: the app's own enter
 * answered 0 and named a reason. The face is up, so this is a hint on the page
 * rather than a refusal that kept the previous one. */
static bool g_hint;

/* The one sentence a page switch carried in: the words the person left behind
 * when they asked for the page. It is the handover from the agent to the app,
 * read once and cleared. */
static char g_input[KNOT_Q_MAX];
static size_t g_input_len;

/* An app's exit summary, read once by the agent's next prompt. One tool answer's
 * page is enough: the summary is the scene's first line, not every vertex. */
static char g_handback[KNOT_RESULT_MAX];
static size_t g_handback_len;

#define RES_COUNT 10

static const char *const RES_NAME[RES_COUNT] = {
    "mic", "asr", "wire", "turn", "speaker",
    "card", "camera", "panel", "journal", "tools"
};

static uint8_t g_owner[RES_COUNT];      /* app index + 1, 0 for free */
static uint8_t g_shared[RES_COUNT];     /* how many apps hold a shared bit */
static unsigned g_held[ST_COUNT];

/* The index of an app name, or -1. One place turns a name into a station. */
static int app_id(const char *name)
{
    if (!name)
        return -1;

    for (int i = 0; i < ST_COUNT; i++) {
        if (strcmp(APP_DEFS[i].name, name) == 0)
            return i;
    }
    return -1;
}

void knot_app_refuse(const char *text)
{
    if (text && text[0])
        snprintf(g_why, sizeof g_why, "%s", text);
    else
        g_why[0] = '\0';
}

bool knot_app_armed_for(const char *name)
{
    return g_armed && app_id(name) == g_want;
}

void knot_app_fault_clear(void)
{
    g_fault_app = -1;
    g_hint = false;
}

const char *knot_app_why(void)
{
    return g_why;
}

bool knot_app_owns(const char *name)
{
    return app_id(name) >= 0;
}

const char *knot_app_name(void)
{
    return APP_DEFS[g_cur].name;
}

const char *knot_app_pending(void)
{
    return g_armed ? APP_DEFS[g_want].name : "";
}

const char *knot_app_label(const char *name)
{
    const int id = app_id(name);

    return id >= 0 ? APP_DEFS[id].label : "";
}

unsigned knot_app_count(void)
{
    return ST_COUNT;
}

const char *knot_app_at(unsigned i)
{
    return i < ST_COUNT ? APP_DEFS[i].name : NULL;
}

bool knot_app_web(const char *name)
{
    const int id = app_id(name);

    return id >= 0 && APP_DEFS[id].web;
}

bool knot_app_is_agent(void)
{
    if (g_armed)
        return g_want == ST_AGENT;
    return g_cur == ST_AGENT;
}

bool knot_app_is_canvas(void)
{
    if (g_armed)
        return g_want == ST_CANVAS;
    return g_cur == ST_CANVAS;
}

bool knot_app_is_agenda(void)
{
    if (g_armed)
        return g_want == ST_AGENDA;
    return g_cur == ST_AGENDA;
}

bool knot_app_runs_turn(void)
{
    const int id = g_armed ? g_want : g_cur;

    return APP_DEFS[id].runs_turn;
}

const char *knot_app_input(size_t *len)
{
    if (len)
        *len = g_input_len;
    return g_input_len > 0 ? g_input : NULL;
}

void knot_app_input_clear(void)
{
    g_input[0] = '\0';
    g_input_len = 0;
}

void knot_app_handback_set(const char *text, size_t len)
{
    if (!text || len == 0) {
        knot_app_handback_clear();
        return;
    }

    if (len >= sizeof g_handback)
        len = sizeof g_handback - 1u;
    memcpy(g_handback, text, len);
    g_handback[len] = '\0';
    g_handback_len = len;
}

const char *knot_app_handback(size_t *len)
{
    if (len)
        *len = g_handback_len;
    return g_handback_len > 0 ? g_handback : NULL;
}

void knot_app_handback_clear(void)
{
    g_handback[0] = '\0';
    g_handback_len = 0;
}

int knot_app_set_input(const char *name, const char *input, size_t len)
{
    int rc = knot_app_set(name);

    if (rc != 0)
        return rc;

    /* The handover is kept only when the page actually opened: a refused page
     * keeps the caller's sentence where it can be asked again. */
    if (input && len > 0 && len < sizeof g_input) {
        memcpy(g_input, input, len);
        g_input[len] = '\0';
        g_input_len = len;
    } else if (!input || len == 0) {
        knot_app_input_clear();
    }

    return 0;
}

/* Enter the page `to` describes. A refusal names the reason and is returned
 * as -1; the fault is kept so the state language can report it.
 *
 * An enter may also answer 0 and still name a reason: that is the degraded
 * page - an app whose capability is off opens, keeps its glass, and says what
 * is missing instead of pretending to run. The reason stays as the page's
 * hint; the previous page is not kept, because this one did open. */
static int enter_app(const knot_app_def_t *to, int id)
{
    g_hint = false;

    if (!to->enter)
        return 0;

    g_why[0] = '\0';

    if (to->enter() >= 0) {
        if (g_why[0]) {
            g_hint = true;
            g_fault_app = id;
            knot_log(KNOT_LOG_WARN, "app: %s (degraded)", g_why);
        }
        return 0;
    }

    g_fault_app = id;
    knot_log(KNOT_LOG_WARN, "app: %s", g_why[0] ? g_why : "the page was refused");
    return -1;
}

/* Leave the app that was up and enter the one asked for. A meeting folder
 * that will not open is refused before the page that was up is touched; the
 * meeting page itself opens either way and waits idle. Returns 0 when the
 * target can be entered now, 1 when the meeting is closing first (the caller
 * keeps the target armed), and -1 when the page refused. */
static int switch_to(int id)
{
    const knot_app_def_t *from = &APP_DEFS[g_cur];
    const knot_app_def_t *to = &APP_DEFS[id];
    const bool changing = id != g_cur;
    int rc;

    /* The microphone is one wire, and the chat, the translate page and the
     * meeting share it. The order of the leave and the enter matters: the
     * agent's chat frees it first (`leave_first`), a meeting's folder takes it
     * next (`enter_first`), and the plain pages switch last, so a translate
     * stop that follows a meeting open sees the meeting already on and leaves
     * the wire alone. A meeting start can land on the page already up, so its
     * enter runs even when the page does not change. */
    if (changing && from->leave_first && from->leave) {
        rc = from->leave();
        if (rc != 0)
            return rc;
    }

    if (to->enter_first) {
        rc = enter_app(to, id);
        if (rc != 0)
            return rc;
    }

    if (changing && !from->leave_first && from->leave) {
        rc = from->leave();
        if (rc != 0)
            return rc;
    }

    if (changing && !to->enter_first) {
        rc = enter_app(to, id);
        if (rc != 0)
            return rc;
    }

    return 0;
}

static int apply(int id)
{
    const int was = g_cur;
    const knot_app_def_t *from = &APP_DEFS[was];
    const knot_app_def_t *to = &APP_DEFS[id];
    int rc = switch_to(id);

    if (rc < 0)
        return -1;
    if (rc > 0)
        return 1;

    /* The service of the page that is leaving is released before the new one
     * claims. The claims are bookkeeping here; the modules keep their own
     * busy flags. A start the registry refuses is a log line, not a page that
     * refuses to open, until the claim is what gates the module. */
    if (was != id)
        knot_res_release(from->name, from->base);

    /* A page that opened degraded keeps the reason it named; every other
     * successful switch clears the one the last fault left. */
    if (!g_hint) {
        g_why[0] = '\0';
        if (g_fault_app == id)
            g_fault_app = -1;
    }
    g_cur = id;

    /* An idle meeting page holds nothing: the microphone is claimed when the
     * folder opens, and the poll releases it once the folder is gone. */
    if (to->base && (!to->running || to->running())) {
        char why[96];

        if (knot_res_claim(to->name, to->base, why, sizeof why) != 0)
            knot_log(KNOT_LOG_WARN, "app: %s", why);
    }

    /* The setup card is the system face, not an app: leaving it is its own
     * close (the AP goes down), then the face. The picture and a preview are
     * taken down by the face in the same transition. */
    knot_view_provision_close();
    knot_view_face(to->name);

    /* The app's own visual step: the canvas brings its board in front. */
    if (to->post)
        to->post();

    /* The app is why the turn is no longer wanted. A turn belongs to the page
     * that was up - the agent, the canvas or the agenda, the pages that run
     * one - and leaving either for another page cancels it. A tool already
     * inside EXECUTE is left to finish: the cancel is taken at the next step
     * that is not that tool, which is the same rule a stop from the cable
     * follows. */
    if (id != was && from->runs_turn && knot_core.ready &&
        (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question))
        knot_loop_cancel();

    return 0;
}

int knot_app_set(const char *name)
{
    const int id = app_id(name);

    if (id < 0)
        return -1;

    /* A direct enter beats a key that has not been taken yet. The meeting's
     * close is asynchronous, so a target that has to wait for it stays armed
     * and is entered by the poll. Entering the meeting page does not open its
     * folder; that is a start. */
    g_armed = false;
    knot_app_meeting_abandon();

    int rc = apply(id);

    if (rc == 1) {
        g_want = id;
        g_armed = true;
        return 0;
    }
    return rc < 0 ? -1 : 0;
}

int knot_app_request(const char *name)
{
    const int id = app_id(name);

    if (id < 0)
        return -1;

    g_want = id;
    if (g_fault_app == g_want)
        g_fault_app = -1;

    knot_app_meeting_cancel();
    g_armed = true;
    return 0;
}

/* The A key is the ear on every page, so this dispatch is the one place the
 * contract is kept: each app's handler opens or closes its own voice input and
 * does nothing else. The B key is the page's own control, and the long B is its
 * stop. */
void knot_app_key_a(void)
{
    if (APP_DEFS[g_cur].key_a)
        APP_DEFS[g_cur].key_a();
}

void knot_app_key_b(void)
{
    if (APP_DEFS[g_cur].key_b)
        APP_DEFS[g_cur].key_b();
}

void knot_app_poll(void)
{
    const knot_app_def_t *def = &APP_DEFS[g_cur];

    /* The page's own step runs first, so a meeting that is closing holds the
     * armed switch a step longer. */
    if (def->poll && def->poll())
        return;

    if (!knot_core.ready)
        return;

    /* The pages that own the microphone warm its sensor while they are up, so
     * the key that starts a conversation or a meeting does not wait out the
     * codec's cold start. Warm is the sensor alone - nothing is recorded until
     * the key - and the recorder's own enable/disable wins over it, so a chat
     * take or a live meeting is never pushed back into the warm. The warm is
     * idempotent: this runs every step, and only the first on a cold page pays
     * the codec's settle.
     *
     * A page that is up but whose service is off must not keep the sensor hot:
     * a paused meeting has nothing to warm, and re-opening the microphone the
     * moment it pauses reads as "the ear did not close". `running` (NULL =
     * running while up) gates the warm, so the meeting page only warms while
     * its folder is actually live. */
    if (def->prewarm && (!def->running || def->running()))
        knot_rec_prewarm(true);
    else
        knot_rec_prewarm(false);

    /* The B long on the settings card asked for the card reader. The turn is
     * cancelled by `knot_app_usb`, and this is the step that asks the board
     * once the turn is really idle: a restarted board with a turn in flight
     * would cut the answer off. */
    if (g_usb_after) {
        char why[96];

        if (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question)
            return;

        if (knot_board_usb_request("store", why, sizeof why) != 0) {
            knot_log(KNOT_LOG_WARN, "usb: %s",
                     why[0] ? why : "the board refused the drive");
            /* The drive is not coming: leave the USB card, which only ever
             * shows a hand-over in flight. Back on the settings card the person
             * can read the state and try again or leave. */
            knot_view_face("settings");
        }

        /* The request has landed (or failed): `restart_soon` owns the restart
         * from here. Do not ask again, or each poll re-runs the mailbox write
         * and keeps resetting the grace timer, so the board never restarts. */
        g_usb_after = false;
        return;
    }

    /* `knot_app_ble_prov` asked for BLE provisioning. The same idle discipline
     * as the drive: a restarted board with a turn in flight would cut the
     * answer off, and the BLE card stays up while the request lands. */
    if (g_ble_after) {
        char why[96];

        if (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question)
            return;

        if (knot_board_ble_prov_request("store", why, sizeof why) != 0) {
            knot_log(KNOT_LOG_WARN, "ble: %s",
                     why[0] ? why : "the board refused BLE provisioning");
            /* The BLE boot is not coming: back to the settings card, so the
             * person can read the state and try again or leave. */
            knot_view_face("settings");
        }

        /* The request has landed (or failed): `restart_soon` owns the restart
         * from here. Do not ask again, or each poll re-runs the otadata write
         * plus its image verify and keeps resetting the grace timer, and the
         * board never actually restarts. */
        g_ble_after = false;
        return;
    }

    if (!g_armed)
        return;

    /* The tool inside EXECUTE is allowed to finish. Asking again next step is
     * what waits it out. */
    if (knot_core.state == KNOT_STATE_EXECUTE)
        return;

    if (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question) {
        knot_loop_cancel();
        return;
    }

    int rc = apply(g_want);

    if (rc == 1)
        return;                 /* the meeting is closing; the target waits */

    /* A page that will not open must not swallow the key. A start with no
     * clock stays shut: the press would otherwise leave the person on a page
     * no key can leave. The meeting page itself is already that page when the
     * folder refuses, so the idle page stays up and `why` names the refusal.
     * The agent is the page that always opens. */
    if (rc != 0 && g_want != ST_AGENT) {
        if (g_cur == g_want) {
            g_armed = false;
            return;
        }
        /* The fallback opens the agent, and a successful open clears the
         * reason. The person is back here because the page refused, so the
         * reason stays until the next page that does open. */
        char kept[sizeof g_why];

        snprintf(kept, sizeof kept, "%s", g_why);
        (void)apply(ST_AGENT);
        if (kept[0])
            snprintf(g_why, sizeof g_why, "%s", kept);
    }

    g_armed = false;
}

void knot_app_boot(void)
{
    knot_app_fault_clear();

    /* The board comes up on the agent. A `boot` callback is the one seam an app
     * whose service survived the power could use to declare itself instead -
     * none does today - so the loop below finds nothing and the default page
     * stands. */
    for (int i = 0; i < ST_COUNT; i++) {
        const knot_app_def_t *def = &APP_DEFS[i];

        if (!def->boot || !def->boot())
            continue;

        g_cur = i;
        if (def->base)
            (void)knot_res_claim(def->name, def->base, NULL, 0);
        return;
    }
}

void knot_app_show(void)
{
    knot_view_face(APP_DEFS[g_cur].name);
}

/* The B key's long press: stop what the app is doing, without leaving it. The
 * agent's turn and its voice; translate's session; the meeting's end (its
 * one-screen summary, with the page staying up); a layer has no long
 * press. */
void knot_app_stop(void)
{
    if (APP_DEFS[g_cur].stop)
        APP_DEFS[g_cur].stop();
}

/* The B long press inside the settings card: hand the card to a PC. This is
 * the one transition that leaves the glass for a boot, so it runs the agent's
 * exit first, puts the USB card on the glass, and lets the poll ask the board
 * once the turn is idle. */
void knot_app_usb(void)
{
    if (g_cur != ST_AGENT || g_usb_after)
        return;

    if (knot_chat_on())
        (void)knot_chat_set(false);

    if (knot_core.ready &&
        (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question))
        knot_loop_cancel();

    knot_play_stop();
    knot_tts_cancel();
    knot_view_face("usb");
    g_usb_after = true;
}

/* Hand the board to BLE Wi-Fi provisioning. This is the same leave-the-glass
 * transition as `knot_app_usb`: the turn is stopped, the BLE card goes up on
 * the glass, and the poll asks the board once the turn is idle. The card stays
 * up only until the restart - it has no live facts, so the Wi-Fi teardown the
 * reset does on the way out cannot flash "no network" on a card still reading
 * the station. The settings card's long A hooks here. */
void knot_app_ble_prov(void)
{
    if (g_cur != ST_AGENT || g_ble_after)
        return;

    if (knot_chat_on())
        (void)knot_chat_set(false);

    if (knot_core.ready &&
        (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question))
        knot_loop_cancel();

    knot_play_stop();
    knot_tts_cancel();
    knot_view_face("ble");
    g_ble_after = true;
}

/* ---- the state language ------------------------------------------------ */

static const char *const STATE_NAME[] = {
    "off", "starting", "on", "busy", "stopping", "fault"
};

static const char *const STATE_CODE[] = {
    "off", "strt", "on", "busy", "stop", "flt"
};

#define STATE_COUNT ((int)(sizeof STATE_NAME / sizeof STATE_NAME[0]))

const char *knot_app_state_name(knot_app_state_t state)
{
    return state >= 0 && state < STATE_COUNT ? STATE_NAME[state] : "off";
}

const char *knot_app_state_code(knot_app_state_t state)
{
    return state >= 0 && state < STATE_COUNT ? STATE_CODE[state] : "off";
}

/* A page that is the current one while its own start is still on the way is
 * `starting`, not `off`; a meeting that is closing its last sentence is
 * `stopping`, not `on`. The state says whether the page is running, not what
 * kind of work it is doing; each page's status row says that in its own word. */
knot_app_state_t knot_app_state(const char *name)
{
    const int id = app_id(name ? name : knot_app_name());

    if (id < 0)
        return KNOT_APP_OFF;

    if (g_fault_app == id)
        return KNOT_APP_FAULT;

    if (APP_DEFS[id].state)
        return APP_DEFS[id].state();

    return KNOT_APP_OFF;
}

/* ---- the resource registry -------------------------------------------- */

static bool res_shared(unsigned one)
{
    return one == KNOT_RES_CARD || one == KNOT_RES_PANEL;
}

/* Whether the board offers the thing behind a bit at all. A capability switch
 * is part of the claim: the registry used to answer only "who else holds it",
 * and a page could take `ASR` on a board whose deployment has no recogniser
 * and then fail at the first sentence. The hardware bits stay with the
 * modules that observe them; this one is the person's switch. */
static bool res_available(unsigned one)
{
    if (one == KNOT_RES_ASR)
        return knot_settings_asr_enabled();
    return true;
}

unsigned knot_app_resources(const char *name)
{
    const int id = app_id(name);

    return id >= 0 ? APP_DEFS[id].decl : 0;
}

unsigned knot_app_held(const char *name)
{
    const int id = app_id(name);

    return id >= 0 ? g_held[id] : 0;
}

const char *knot_res_name(unsigned one)
{
    for (int i = 0; i < RES_COUNT; i++) {
        if (one == (1u << i))
            return RES_NAME[i];
    }
    return "";
}

size_t knot_res_text(unsigned mask, char *out, size_t cap)
{
    size_t at = 0;

    if (!out || cap == 0)
        return 0;

    out[0] = '\0';

    for (int i = 0; i < RES_COUNT; i++) {
        int n;

        if (!(mask & (1u << i)))
            continue;

        n = snprintf(out + at, cap - at, "%s%s",
                     at ? " " : "", RES_NAME[i]);
        if (n < 0)
            break;
        if ((size_t)n >= cap - at) {
            at = cap - 1u;
            break;
        }
        at += (size_t)n;
    }

    if (at == 0) {
        snprintf(out, cap, "none");
        return strlen(out);
    }
    return at;
}

static int res_refuse(char *why, size_t cap, const char *text)
{
    if (why && cap)
        snprintf(why, cap, "%s", text);
    return -1;
}

int knot_res_claim(const char *name, unsigned mask, char *why, size_t cap)
{
    const int id = app_id(name);
    char list[96];

    if (why && cap)
        why[0] = '\0';

    if (id < 0)
        return res_refuse(why, cap, "not an app");

    if (mask & ~APP_DEFS[id].decl) {
        (void)knot_res_text(mask & ~APP_DEFS[id].decl, list, sizeof list);
        if (why && cap)
            snprintf(why, cap, "%s does not declare %s", APP_DEFS[id].name, list);
        return -1;
    }

    /* Every conflict is found before the first bit is taken, so a refused
     * claim leaves the registry exactly as it found it. */
    for (int i = 0; i < RES_COUNT; i++) {
        if (!(mask & (1u << i)) || res_available(1u << i))
            continue;
        if (why && cap)
            snprintf(why, cap, "the ASR service is not configured or unavailable");
        return -1;
    }

    for (int i = 0; i < RES_COUNT; i++) {
        if (!(mask & (1u << i)) || res_shared(1u << i))
            continue;
        if (g_owner[i] && g_owner[i] != id + 1) {
            if (why && cap)
                snprintf(why, cap, "%s owns the %s",
                         APP_DEFS[g_owner[i] - 1].name, RES_NAME[i]);
            return -1;
        }
    }

    for (int i = 0; i < RES_COUNT; i++) {
        if (!(mask & (1u << i)))
            continue;

        if (res_shared(1u << i))
            g_shared[i]++;
        else
            g_owner[i] = (uint8_t)(id + 1);
    }

    g_held[id] |= mask;
    return 0;
}

void knot_res_release(const char *name, unsigned mask)
{
    const int id = app_id(name);

    if (id < 0)
        return;

    mask &= g_held[id];

    for (int i = 0; i < RES_COUNT; i++) {
        if (!(mask & (1u << i)))
            continue;

        if (res_shared(1u << i)) {
            if (g_shared[i])
                g_shared[i]--;
        } else if (g_owner[i] == id + 1) {
            g_owner[i] = 0;
        }
    }

    g_held[id] &= ~mask;
}
