#include "knot_internal.h"

#include "knot/board_config.h"
#include "knot/card.h"
#include "knot/camera.h"
#include "knot/prompt.h"
#include "knot/settings.h"
#include "knot/time.h"

#include "tools/fstool.h"
#include "canvas/screentool.h"
#include "knot/beat.h"
#include "knot/meeting.h"
#include "knot/app.h"
#include "voice/ear.h"

#include <stdio.h>
#include <string.h>

/* The board says where a large buffer that is idle most of the time belongs. A
 * board without external RAM leaves the attribute out and the bytes stay in the
 * segment they were always in; the same code, a different address. */
#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

/* One stream line. It is written and read by the loop's own task and never by a
 * driver, so a board with PSRAM can keep these three kilobytes there and leave
 * internal DRAM to the handshake. */
static char g_sse[KNOT_SSE_MAX] KNOT_EXT_RAM_BSS;

/* The reader's buffer and width are stated here and re-stated in `knot_init`
 * after its reset, so a test that reaches the parser without a full init still
 * has a reader that points at a buffer. */
knot_core_t knot_core = { .sse = { .line = g_sse, .cap = KNOT_SSE_MAX } };

/* One line: whether the tree was already there, freshly seeded, or read-only. */
static void log_card_verdict(const knot_card_verdict_t *card)
{
    char text[64];

    knot_card_verdict_text(card, text, sizeof text);
    knot_log(KNOT_LOG_INFO, "tree: %s", text);
}

/* The same line the console's `prompt` row answers with, from the same formatter:
 * a boot log and a cable reading that disagreed would be two accounts of one
 * request. */
static void log_prompt_sizes(void)
{
    char text[96];

    if (knot_prompt_status_format(text, sizeof text) > 0)
        knot_log(KNOT_LOG_INFO, "prompt: %s", text);
}

/* An absent budget is the measured default, and a value outside the range is
 * clamped into it: the core never runs with a window the assembly cannot build
 * or one the model answers badly in. */
static uint32_t held_budget(uint32_t bytes)
{
    if (bytes == 0)
        return KNOT_PROMPT_DEFAULT;
    if (bytes < KNOT_PROMPT_FLOOR)
        return KNOT_PROMPT_FLOOR;
    if (bytes > KNOT_PROMPT_CEILING)
        return KNOT_PROMPT_CEILING;
    return bytes;
}

int knot_init(const knot_cfg_t *cfg)
{
    if (!cfg)
        return -1;

    memset(&knot_core, 0, sizeof knot_core);
    /* The one field that is a place rather than a value: the reset above must
     * not take the buffer away from the parser. */
    knot_core.sse.line = g_sse;
    knot_core.sse.cap = KNOT_SSE_MAX;
    knot_core.cfg = *cfg;

    if (!knot_core.cfg.model)
        knot_core.cfg.model = "knot";
    /* An absent credential is an empty one, not a special case: the builder reads
     * the string, so NULL would have to be tested everywhere it is read. */
    if (!knot_core.cfg.auth)
        knot_core.cfg.auth = "";
    knot_core.cfg.prompt_budget = held_budget(knot_core.cfg.prompt_budget);

    if (knot_core.cfg.max_tool_rounds == 0)
        knot_core.cfg.max_tool_rounds = KNOT_TOOL_ROUNDS;

    /* One volume. A board whose flash will not mount cannot run a turn, so
     * there is no degraded mode: no volume, no journal, no start. */
    knot_core.flash = knot_store_open();
    if (!knot_core.flash)
        return -1;

    /* What the port noted before this point counts too: the panel is open and
     * drawn on before the core is built, and only the app could see it. The
     * board's own flash is a precondition rather than a row's gate - the core
     * does not start without it - while which card is in is something only the
     * app observed, so it arrives in the same bits. */
    uint8_t caps = knot_caps_observed() | KNOT_CAP_NET;

    /* The camera is a build fact, not something that changes between boots: a
     * board sets `KNOT_CAMERA` and supplies the port, or it links the absent
     * backend and never offers the row. Opening the sensor is deferred to the
     * first look, so a board that never looks never pays for it. */
    if (knot_camera_present())
        caps |= KNOT_CAP_CAMERA;

    knot_tools_set_observed(caps);

    /* The canvas app owns `screen`: the core registers it on the app table, so
     * the agent never offers it and the canvas page does. The row carries
     * KNOT_CAP_PANEL, so a build with no screen registers a table the registry
     * drops outright. */
    {
        size_t ct = 0;
        const knot_tool_t *canvas_tools = knot_canvas_tools(&ct);
        knot_tools_register_app(canvas_tools, ct);
    }

    if (knot_memory_init(knot_core.flash) != 0)
        return -1;

    /* The tree is completed before either reader runs, because both read what it
     * holds: a roster scanned first would miss a skill directory made below it,
     * and a prompt read first would find no `SOUL.md` and start without one. */
    const char *root = knot_store_root();

    knot_card_verdict_t card;

    knot_card_init(root, &card);
    log_card_verdict(&card);

    /* The roster is read first: a skill lives as a directory on internal flash,
     * and the lines a prompt pays for are rendered from these entries. */
    knot_skills_scan(root);

    /* Policy is where every request starts, so the six parts that make it up are
     * settled once, before the first prompt: the three files a person writes, and
     * the three this firmware derives from itself. */
    knot_parts_settle();
    knot_prompt_audit();

    log_prompt_sizes();

    knot_wire_init();
    knot_loop_reset();
    knot_beat_start();

    /* The board always comes up on the agent. A meeting that was open when the
     * power went is not resumed here: its state file stays, and the meeting
     * page resumes it when entered. */
    knot_app_boot();
    knot_ear_boot();

    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;

    knot_log(KNOT_LOG_INFO, "knot: knot-core ready, caps 0x%02x", (unsigned)caps);
    return 0;
}

void knot_step(void)
{
    knot_loop_advance();

    /* A turn that ended with a note still held is the one moment the volume is
     * free of it: closing a write is what costs the sectors, so it waits for the
     * step that has nothing else to do. */
    if (knot_core.state == KNOT_STATE_IDLE)
        (void)knot_card_settle();
}

knot_state_t knot_state(void)
{
    return knot_core.state;
}

uint32_t knot_step_count(void)
{
    return knot_core.steps;
}

bool knot_turn_busy(void)
{
    return knot_core.state != KNOT_STATE_IDLE || knot_core.has_question;
}

bool knot_turn_owed(void)
{
    const knot_core_t *c = &knot_core;
    const bool housekeeping = c->mode != KNOT_MODE_TURN &&
                              !c->has_question && !c->question_held;

    if (housekeeping)
        return false;

    return knot_turn_busy() || c->question_held || c->retry_at != 0;
}

uint32_t knot_prompt_budget(void)
{
    return knot_core.cfg.prompt_budget;
}

void knot_cfg_reload(void)
{
    knot_cfg_t cfg;

    knot_settings_cfg(&cfg);

    knot_core.cfg.url = cfg.url;
    knot_core.cfg.auth = cfg.auth ? cfg.auth : "";
    knot_core.cfg.model = cfg.model ? cfg.model : "knot";
    knot_core.cfg.prompt_budget = held_budget(cfg.prompt_budget);
    knot_core.cfg.max_tool_rounds = cfg.max_tool_rounds ? cfg.max_tool_rounds
                                                        : KNOT_TOOL_ROUNDS;
}

void knot_set_budget(uint32_t bytes)
{
    knot_core.cfg.prompt_budget = held_budget(bytes);
}

void knot_memory_seed(knot_seed_state_t *out)
{
    knot_memory_state_t held;

    if (!out)
        return;

    knot_memory_state(&held);

    out->nodes = held.nodes;
    out->in_view = knot_ctx_seeds_seen();
    out->dropped = held.dropped;
    out->bytes = held.bytes;
    out->from = held.from;
    out->to = held.to;
}

bool knot_seal_after_turn(void)
{
    return knot_loop_seal_after_turn();
}

void knot_set_tool_rounds(uint8_t rounds)
{
    knot_core.cfg.max_tool_rounds = rounds ? rounds : KNOT_TOOL_ROUNDS;
}

/* The whole loop on one line: what was written, what is still reachable, what
 * has been folded away, and what the last lookup paid.
 *
 * The links are one fact, not five: a turn is indexed, an index is walked, a
 * window is folded into a band, and a band is what the journal released its
 * turns against. Read apart, every link can look healthy while the folder grows
 * past the point where a seal can still name one - so the loop is answered as
 * the loop it is, in the order it runs.
 *
 * It costs nothing to ask: the band count is ten name asks kept for the boot,
 * and everything else is a counter. */
size_t knot_memory_cycle(char *out, size_t cap)
{
    knot_mem_cost_t cost = { 0 };
    knot_memory_state_t held = { 0 };
    char journal[48];

    if (!out || cap == 0)
        return 0;

    knot_memory_seen(&cost);
    knot_memory_state(&held);

    if (held.journaled)
        snprintf(journal, sizeof journal, "journal %u of %u B %s",
                 (unsigned)held.used, (unsigned)held.total,
                 held.refused ? "REFUSING" : "keeping");
    else
        snprintf(journal, sizeof journal, "journal none");

    snprintf(out, cap,
             "%s, %u turns (%u pending index), %u bands, "
             "%u nodes (%u in view, newest %u B%s), "
             "last lookup %u of %u over %u turns in %u ms%s",
             journal, (unsigned)held.turns, (unsigned)held.pending,
             (unsigned)held.bands, (unsigned)held.nodes,
             (unsigned)knot_ctx_seeds_seen(), (unsigned)held.bytes,
             held.dropped ? " cut" : "", (unsigned)cost.spliced,
             (unsigned)cost.hits, (unsigned)cost.turns, (unsigned)cost.ms,
             cost.stop == KNOT_MEM_STOP_SCAN ? " (scan ran out)"
             : cost.stop == KNOT_MEM_STOP_TIME ? " (clock ran out)" : "");

    return strlen(out);
}
