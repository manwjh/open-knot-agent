#include "knot/board_config.h"
#include "knot/memory.h"
#include "knot_internal.h"
#include "knot/vision.h"

#include "bus/bus.h"
#include "knot/audio.h"
#include "knot/beat.h"
#include "knot/card.h"
#include "knot/canvasapp.h"
#include "knot/clue.h"
#include "knot/meeting.h"
#include "knot/app.h"
#include "canvas/screentool.h"
#include "knot/board.h"
#include "knot/transform.h"
#include "knot/translate.h"
#include "knot/prompt.h"
#include "knot/probe.h"
#include "knot/session.h"
#include "knot/settings.h"
#include "knot/time.h"
#include "knot/view.h"
#include "json/json.h"
#include "text/text.h"
#include "asr/asr.h"
#include "voice/chat.h"
#include "voice/ear.h"
#include "voice/intake.h"
#include "voice/voice.h"
#include "tts/tts.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* One turn walks every state in this file, and these are the only ways it can
 * leave them:
 *
 *   IDLE --> ASSEMBLE --> REQUEST --> STREAMING --> DECIDE --+--> EXECUTE --+
 *     ^                                                      |              |
 *     +--------------------- COMMIT <--------------------------+--------------+
 *
 * Each box is one branch of `knot_step`, and each arrow leaves the state it
 * names in a condition a caller can observe on the cable. A failure is placed on
 * the state that met it rather than on a single error path, because what a
 * caller keeps differs: a refused turn keeps its words, a failed exchange keeps
 * the reason, and a cut keeps everything before the record it was writing.
 *
 * What a turn touches, and the lifetime of each: the volume gives prompt files
 * and skills at ASSEMBLE, RAM gives the window, the retrieved turns and the seed,
 * the model body and the sink are both the same source callback, DECIDE hands
 * out one call a step, and COMMIT writes one record and one index batch. Nothing
 * crosses a turn that is not on that list. The window is rebuilt from the journal
 * at boot rather than kept; the volume holds files, skills and the per-band
 * transcripts a node points at, never a second journal; and the panel's scene and
 * the voice take are records like any other, which is why they survive a reset.
 *
 * A turn is not the only request the loop makes. A fold the window owes and a
 * session boundary the silence has reached are requests too, and they are taken
 * from `idle`: they cost the same round trip there, and nobody is waiting on
 * them. The turn that owed the fold answers from the short window and leaves the
 * band for the gap after it; the seal is begun the moment the silence elapses,
 * not when the next question arrives. */

/* Every round of one turn appends to this, so the last round sees the work the
 * first one did. A write, the read that follows it and the comparison between
 * them are one sequence, and a view of the last round alone would let the model
 * deny a call it made two rounds ago.
 *
 * It is idle between turns and never handed to a driver, so a board with
 * external RAM keeps these three kilobytes there: internal DRAM is what the
 * handshake and the tool stacks come from. */
#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

static char g_exchange[KNOT_EXCHANGE_MAX] KNOT_EXT_RAM_BSS;
static uint16_t g_exchange_len;

#if KNOT_BOARD_EXT_RAM
/* The system message a turn shares across its rounds, and the turns that follow
 * while its inputs hold, kept as the three parts that change for different
 * reasons: the files and roster (a settle), the node chain (a fold or a seal),
 * the clue tail (a meeting or a translation).
 *
 * They live where the board said idle buffers belong. A part that does not fit
 * its buffer is not cached; the message is built whole that turn. */
static char g_prefix_cache[KNOT_PREFIX_CACHE_MAX] KNOT_EXT_RAM_BSS;
static size_t g_prefix_len;
static bool g_prefix_ready;
static uint16_t g_prefix_gen;

static char g_seeds_cache[KNOT_SEEDS_CACHE_MAX] KNOT_EXT_RAM_BSS;
static size_t g_seeds_len;
static bool g_seeds_ready;
static uint16_t g_seeds_nodes;
static uint32_t g_seeds_budget;
static int g_seeds_offset;

static char g_clues_cache[KNOT_CLUES_CACHE_MAX] KNOT_EXT_RAM_BSS;
static size_t g_clues_bytes;
static bool g_clues_ready;
static uint16_t g_clues_gen;
static bool g_clues_sd;

_Static_assert(KNOT_PREFIX_CACHE_MAX >=
                   KNOT_ENV_MAX + KNOT_PROMPT_TOTAL_MAX + 4096u,
               "the prefix cache must hold the widest legal files and roster");
_Static_assert(KNOT_SEEDS_CACHE_MAX >=
                   KNOT_PROMPT_CEILING / KNOT_SEED_SHARE + 2048u,
               "the seed cache must hold the widest legal band list");
_Static_assert(KNOT_CLUES_CACHE_MAX >= 512u,
               "the clue cache must hold the widest legal clue tail");
#endif

/* The clue tail, read once per assembly: the base embeds its bytes and the key
 * hashes them, so a clue written between turns is noticed without rebuilding the
 * base to find out. */
static char g_clues[480];
static size_t g_clues_len;

/* The literal a round opens with, and therefore what makes the oldest round in
 * the buffer findable when room has to be made. */
#define ROUND_OPEN ",{\"role\":\"assistant\",\"content\":null,\"tool_calls\":["

/* Set when a turn's tool results were dropped for want of room. The model is told
 * in the next prompt, because a model that reaches for a tool, is not handed the
 * answer, and is not told either will answer from what it said a moment ago -
 * which is a claim wearing the clothes of a reading. */
static bool g_evidence_dropped;

/* The boot's greeting turn, from the net coming up to its words landing. */
static bool g_greet;

/* A turn takes one second look at the journal: the one after a tool round that
 * came back empty, with the words that round chose. Asking again on the next
 * round would spend the same clock on the same journal. */
static bool g_relooked;

/* When the last turn closed, on the monotonic clock. A session boundary is a
 * silence between turns, so it is measured from the end of one to the start of
 * the next rather than against a wall clock - which is also why a reboot, where
 * this restarts, is a boundary in its own right. */
static uint32_t g_turn_ended;

/* When the question in flight was taken up, so a turn that keeps calling has a
 * ceiling of its own rather than the product of its tools' deadlines. */
static uint32_t g_turn_start;

/* How long into the round the panel is next told the board is still waiting. It
 * is a target rather than a deadline: the note goes out on the first step after
 * it, which is the step that also reads the wire. */
static uint32_t g_wait_note_at;

/* A stop pressed on the cable. It is honoured at the next state boundary rather
 * than where it is read: a tool mid-poll cannot be unwound, and half a request
 * left on the wire is worse than one more step. */
static bool g_cancel;

/* The station's link, remembered across steps. A falling edge closes the
 * recognizer's socket at once: once net_down stops the loop from polling it,
 * the socket's own auto-reconnect is what would keep redialing a dead network. */
static bool g_was_net_up;

/* A boundary asked for rather than waited for. A person knows when a topic ended
 * and a clock only knows when the room went quiet, so the same seal can be begun
 * by either. It is a flag rather than a state because the seal itself is the
 * ordinary close: nothing about the record changes, only what started it. */
static bool g_close_asked;

/* The same boundary, asked for by the model in the middle of a turn. The flag is
 * honoured in `commit`, because a tool runs inside `EXECUTE` and the boundary it
 * asks for belongs after the answer it was asked during. */
static bool g_seal_asked;

/* When the tool now running was started, so the deadline has something to
 * measure from. One tool runs at a time, so one number is enough. */
static uint32_t g_call_start;

/* Set when a seal was attempted and did not happen, and cleared when a turn is
 * written. Silence is a condition, not an event: it stays true until the session
 * is sealed, so a seal that failed on silence alone would be attempted again on
 * the very next question - and again, because a seal that failed once fails the
 * same way. The turn that triggered it would never be answered, and the board
 * would look hung while it retried for ever. New material is what makes another
 * attempt worth its round trip; until a turn is written, the question is the
 * only thing worth spending one on. */
static bool g_close_failed;

/* A fold the turn owed and did not take. The window is wider than the budget the
 * next prompt will have, and folding it costs a request; taken in `assemble` it
 * is taken in front of the person who is waiting for an answer. So the turn
 * answers from the short window - the newest turns, the nodes and the lookup are
 * still there - and the fold happens on the first idle step after it. The flag
 * outlives a turn for the same reason: a question that arrives first is answered
 * first, and the fold waits for the gap. */
static bool g_fold_asked;
/* How much of the answer the say filter has already eaten. `offer_voice` feeds
 * it the bytes after this offset, so a stream that grew the answer one chunk at
 * a time is filtered once and never re-read. */
static uint16_t g_voiced;
/* The say the stream has already carried, and the filter that picks the say
 * out of the answer: the speaker hears the say, the panel the whole of it. */
static uint16_t g_said_len;
static knot_text_say_filter_t g_speak_say;

static void voice_reset(void);

/* The last round the loop will send came back with a call in it. The rounds are
 * spent, so the next request goes out without a tool table and the model answers
 * from what it has already read: one more exchange is cheaper than a turn thrown
 * away, and the person asked a question rather than for a call trace. */
static bool g_force_answer;

/* Calls the stream named past the four this board carries. Read out of the core
 * once per assembly and cleared there, because the model is told on the round
 * after the one that named them; the count does not outlive that telling. */
static uint8_t g_calls_dropped_note;

/* What one turn cost, read out at its end: the requests it took (retries and
 * tool rounds included), the steps it was given, the bytes of its last prompt and
 * when the peer first spoke. A turn already owns a clock; this is the rest of the
 * reading, and it is what lets a slow model and a slow board be told apart
 * without a cable, a debugger or a guess. */
static uint8_t g_turn_requests;
static uint8_t g_turn_tools;
static uint32_t g_turn_steps_at;
static uint32_t g_prompt_bytes;
static uint32_t g_assemble_ms;
static uint32_t g_lookup_ms;
static char g_turn_error_code[16];
static char g_turn_error[160];
static knot_agent_turn_t g_last_turn;
static knot_memory_state_t g_agent_journal;

/* The question's lookup is a fact about the question, not about the round: the
 * same words over a journal that has not changed find the same turns. The hits
 * and their charge are kept for the turn; the second look, with the words the
 * model chose, stays its own (it runs once). */
static uint16_t g_hits_found;
static uint16_t g_hits_keep;
static uint32_t g_hits_cost;
static bool g_hits_ready;

/* One retry when the answer claimed a call it never made: the nudge is a user
 * row in the next request, not more prose. */
static bool g_tool_nudge;

/* A picture the page uploaded, or a photograph the photo key just took.
 * `waiting` means this question has one that has not been read yet; `open`
 * means that request is on the wire; `note` is its words, carried into the
 * prompt as its own segment and cleared when the question ends. The page's
 * JPEG stays in `vision/inbox.jpg`; a photograph lives on the card.
 * `g_pending_photo` is a photograph taken between turns, held until the next
 * question makes it that turn's image. */
static bool g_image_waiting;
static bool g_image_open;
static char g_image_note[KNOT_VISION_TEXT_MAX + 1];
static char g_image_path[96] = KNOT_VISION_INBOX;
static char g_pending_photo[96];
/* The question the vision model reads the picture with. NULL = the default; a
 * photo key's option sets it to that option's own question. */
static const char *g_image_question;

#define IMAGE_OPEN ",{\"role\":\"user\",\"content\":\"The attached image: "

/* A boundary needs a turn to be silent after: zero means this session has not
 * answered anything yet, and nothing can be measured from a turn that has not
 * happened. */
static bool session_silent(void)
{
    uint32_t idle = knot_settings_session_idle_ms();

    if (idle == 0 || g_turn_ended == 0)
        return false;
    return knot_time_mono_ms() - g_turn_ended >= idle;
}

/* A dialogue that is listening owns the wire. A silence seal started under it
 * would hang up the recognizer and then sit on the panel as a reply nobody
 * asked for. The seal waits until the ear is put down. */
static bool dialogue_listening(void)
{
    int sink;

    if (knot_chat_on())
        return true;
    sink = knot_ear_armed();
    return sink == KNOT_EAR_TURN || sink == KNOT_EAR_PATH;
}

/* One tool message costs its id and wrappers before it can carry any answer
 * text; below this the message cannot be formed at all. */
enum { EXCHANGE_MESSAGE = 2 * KNOT_ID_MAX + 96 };

/* Said in place of a failed call's answer when the tool said nothing. An empty
 * tool message reads as a tool that found nothing, and the model would answer
 * from it as if it had been told something. */
#define FAILED_SILENT " (the tool failed without a reason)"

/* Said in place of running a call whose arguments did not fit. What arrived is a
 * prefix of the object, and a prefix still parses: a tool run on it would carry
 * out half a request and answer as though it had carried out all of it. */
#define ARGS_CUT "the arguments were longer than this board can hold, so nothing was done"

/* Below this a condensation is not a memory, it is an acknowledgement: the
 * length a model returns when it answered the request instead of doing it. It is
 * not refused, because the band is already on the volume and refusing would leave
 * the window over budget, but it is worth a line in the log. */
#define CONDENSE_MIN 24u

/* How many turns one fold must take over to be worth its request. A band of one
 * or two turns is shorter than the node that replaces it - the average turn is a
 * few hundred bytes and a node is up to a kilobyte - so folding them makes the
 * memory wider, and each fold costs a round trip. Below this the turns stay in the
 * window and fall out of the prompt by budget instead: they are still on the
 * volume, and a lookup still finds them. */
#define FOLD_MIN 3u

static const char *knot_state_name(knot_state_t state)
{
    switch (state) {
    case KNOT_STATE_IDLE:      return "idle";
    case KNOT_STATE_ASSEMBLE:  return "assemble";
    case KNOT_STATE_REQUEST:   return "request";
    case KNOT_STATE_STREAMING: return "streaming";
    case KNOT_STATE_DECIDE:    return "decide";
    case KNOT_STATE_EXECUTE:   return "execute";
    case KNOT_STATE_COMMIT:    return "commit";
    }
    return "?";
}

/* The loop's runtime resources: TURN for the whole turn, WIRE for the socket
 * one request opens, SPEAKER for the spoken answer. They are declared in the
 * registry but held here, at the loop, because the loop alone knows their
 * edges. Each remembers the app that took it: a release can run on a path
 * where a page switch has already moved the current app. */
struct res_held {
    unsigned mask;
    char app[16];
};

static struct res_held g_turn_res, g_wire_res, g_speak_res;

static void res_take(struct res_held *r, const char *app, unsigned bit)
{
    char why[96];
    unsigned mask = knot_app_resources(app) & bit;

    if (mask == 0)
        return;
    r->mask = mask;
    snprintf(r->app, sizeof r->app, "%s", app);
    if (knot_res_claim(app, mask, why, sizeof why) != 0)
        knot_log(KNOT_LOG_WARN, "loop: %s", why);
}

static void res_give(struct res_held *r)
{
    if (r->mask == 0)
        return;
    knot_res_release(r->app, r->mask);
    r->mask = 0;
    r->app[0] = '\0';
}

static void enter(knot_state_t state)
{
    const bool was_idle = knot_core.state == KNOT_STATE_IDLE;

    knot_core.state = state;

    /* The clock belongs to the question, not to the visit to `idle`. A retry
     * leaves the turn between attempts and comes back to it with the same
     * ceiling; clearing here would give every attempt a fresh 300 s and turn
     * one turn's promise into three. `reset_turn` is where a question ends and
     * the clock goes with it, and a boundary with no question clears it where
     * it ends. */
    knot_wire_emit_state(knot_state_name(state));

    /* TURN is the loop's: taken on the first leave of idle, given back on the
     * return. Tool rounds leave and come back to ASSEMBLE without visiting
     * idle, so the take runs once per turn. The canvas runs a turn but declares
     * no TURN, so `res_take` keeps it at zero there. */
    if (state == KNOT_STATE_IDLE)
        res_give(&g_turn_res);
    else if (was_idle)
        res_take(&g_turn_res, knot_app_name(), KNOT_RES_TURN);
}

/* Everything one exchange accumulates. The question is not in here: it outlives
 * a condensation, because the person is still owed an answer. */
static void reset_exchange(void)
{
    knot_core_t *c = &knot_core;

    /* A pin belongs to the turn that reached for the row; the next turn starts
     * from the core table again. */
    knot_tools_select_reset();

    c->mode = KNOT_MODE_TURN;
    c->summary_span = 0;
    c->answer_len = 0;
    c->round_start = 0;
    c->n_calls = 0;
    c->cur_call = 0;
    c->rounds = 0;
    c->calls_dropped = 0;
    c->cut_by_length = false;
    c->sse.len = 0;
    c->sse.discard = false;
    g_exchange_len = 0;
    g_evidence_dropped = false;
    g_relooked = false;
    g_hits_ready = false;
    g_hits_found = 0;
    g_hits_keep = 0;
    g_hits_cost = 0;
    g_cancel = false;
    g_close_asked = false;
    g_call_start = 0;
    /* A cancelled socket may never reach `on_done`; the exchange is over either
     * way, so the wire claim is given back here too (idempotent). */
    res_give(&g_wire_res);
}

static void drop_image(void)
{
    if (g_image_open) {
        knot_net_cancel();
        knot_vision_abandon();
        g_image_open = false;
    }
    g_image_waiting = false;
    g_image_note[0] = '\0';
    g_image_question = NULL;
    snprintf(g_image_path, sizeof g_image_path, "%s", KNOT_VISION_INBOX);
}

static void reset_turn(void)
{
    drop_image();
    reset_exchange();
    knot_core.has_question = false;
    knot_core.question_len = 0;
    knot_core.question_held = false;
    knot_core.turn_pending = false;
    g_turn_start = 0;
    /* A seal belongs to the turn that asked for it, and a turn ends here. */
    g_seal_asked = false;
    g_tool_nudge = false;
    /* A force answer belongs to the turn whose rounds were spent; the next
     * question starts with the table again. */
    g_force_answer = false;
}

/* One turn has one ceiling. A tool bounds itself and a round multiplies that
 * bound, so without this the length of a turn is a product nobody states. */
static bool turn_past_ceiling(void)
{
    return g_turn_start != 0 &&
           knot_time_mono_ms() - g_turn_start > KNOT_TURN_DEADLINE_MS;
}

/* A reading starts when a turn does, and a retry is the same turn: the words that
 * failed and the words that answer them are one request count, one clock. */
static void turn_stats_reset(void)
{
    g_turn_requests = 0;
    g_turn_tools = 0;
    g_turn_steps_at = knot_core.steps;
    g_prompt_bytes = 0;
    g_assemble_ms = 0;
    g_lookup_ms = 0;
    g_turn_error_code[0] = '\0';
    g_turn_error[0] = '\0';
    knot_core.first_byte_at = 0;
}

/* A question held under housekeeping starts here, whether the boundary ended in
 * idle or handed the assembler straight back to a person's question. */
static void begin_held_turn(void)
{
    knot_wire_begin_turn();
    g_turn_start = knot_time_mono_ms();
    turn_stats_reset();
}

/* One line at the end of every turn, fold and close, at info: the four numbers
 * that say whether a slow answer was the peer, the prompt, a retry or the board.
 * `what` is null for a turn, which is named by its id, and the housekeeping's own
 * name otherwise - a fold has no turn id to be confused with. */
static void turn_stats(const char *what)
{
    knot_core_t *c = &knot_core;

    /* This runs on the loop's internal stack, where the journal's storage reads
     * are safe. The HTTP task reads the cached copy through agent_status. */
    knot_memory_state(&g_agent_journal);

    uint32_t total = g_turn_start ? knot_time_mono_ms() - g_turn_start : 0;
    uint32_t first = g_turn_start && c->first_byte_at >= g_turn_start
                         ? c->first_byte_at - g_turn_start
                         : 0;
    char who[KNOT_ID_MAX + 12];

    /* Bounded, because the compiler has to assume a `%s` is as long as the
     * widest string in the unit and the board's format checks are fatal. */
    if (what)
        snprintf(who, sizeof who, "%.*s", (int)(sizeof who - 1u), what);
    else
        snprintf(who, sizeof who, "turn %.*s", KNOT_ID_MAX, c->turn_id);

    knot_log(KNOT_LOG_INFO,
             "%s: %u request(s), %u round(s), %u step(s), %u ms, first byte "
             "%u ms, assemble %u ms, lookup %u ms, prompt %u B",
             who, (unsigned)g_turn_requests, (unsigned)c->rounds,
             (unsigned)(c->steps - g_turn_steps_at), (unsigned)total,
             (unsigned)first, (unsigned)g_assemble_ms, (unsigned)g_lookup_ms,
             (unsigned)g_prompt_bytes);
}

/* Keep the user's last turn after reset_exchange clears the work in flight.
 * Housekeeping calls turn_stats for its own log line but never comes here. */
static void turn_snapshot(const char *result, const char *code, const char *why)
{
    knot_core_t *c = &knot_core;
    uint32_t now = knot_time_mono_ms();
    uint32_t first = g_turn_start && c->first_byte_at >= g_turn_start
                         ? c->first_byte_at - g_turn_start
                         : 0;

    memset(&g_last_turn, 0, sizeof g_last_turn);
    snprintf(g_last_turn.result, sizeof g_last_turn.result, "%s", result);
    snprintf(g_last_turn.error_code, sizeof g_last_turn.error_code, "%s",
             code ? code : "");
    snprintf(g_last_turn.error, sizeof g_last_turn.error, "%s", why ? why : "");
    g_last_turn.ended_at = now;
    g_last_turn.total_ms = g_turn_start ? now - g_turn_start : 0;
    g_last_turn.first_byte_ms = first;
    g_last_turn.prompt_bytes = g_prompt_bytes;
    g_last_turn.requests = g_turn_requests;
    g_last_turn.rounds = c->rounds;
    g_last_turn.tools = g_turn_tools;
}

/* A core built now has no turn behind it. The silence a boundary is measured from
 * belongs to the session that is open, and the exchange belongs to a question
 * nobody has asked yet - neither survives a rebuild. */
void knot_loop_reset(void)
{
    /* A core built now has no utterance behind it either: the request, the
     * queued answer and the live stream all belong to the loop that is being
     * replaced. */
    knot_voice_interrupt();
    knot_voice_unchoose();
    voice_reset();
    knot_asr_interrupt();
    reset_turn();
    /* A core built now has no photograph waiting either: the held path belongs
     * to the loop that is being replaced. */
    g_pending_photo[0] = '\0';
    /* A reset abandons the whole loop: whatever runtime claim a step of the
     * machine was still holding goes back here, so the next core starts clean.
     * The wire is already gone through `reset_turn`; the turn and the speaker
     * are given back directly, since no state transition will run for them. */
    res_give(&g_turn_res);
    res_give(&g_speak_res);
    g_turn_ended = 0;
    memset(&g_last_turn, 0, sizeof g_last_turn);
    knot_memory_state(&g_agent_journal);
    /* Housekeeping belongs to the session that is being replaced: a fold or a
     * force answer owed to it is not owed to the core built here. */
    g_fold_asked = false;
    g_calls_dropped_note = 0;
#if KNOT_BOARD_EXT_RAM
    /* A core built now may be looking at a different volume, and the keys are
     * made of counters that do not know that. */
    g_prefix_ready = false;
    g_seeds_ready = false;
    g_clues_ready = false;
#endif
    turn_stats_reset();
}

void knot_loop_turn_begun(void)
{
    g_turn_start = 0;
    /* The previous question's picture does not belong to this one. A retry does
     * not come through here, so a description already paid for stays. */
    drop_image();

    /* A photograph the photo key took between turns becomes this turn's image:
     * it was held apart from `g_image_path`, so the clear above cannot take it,
     * and the question that is beginning is the one that carries it. It belongs
     * to the agent page alone - a canvas or agenda turn does not take a picture
     * the person took on the conversation, so the photograph waits through a
     * detour and joins the next agent question. The held path is not cleared
     * here: it stays until the turn answers, so a turn that fails hands the
     * photograph back to the next question instead of losing it. */
    if (g_pending_photo[0] && knot_app_is_agent()) {
        knot_core_t *c = &knot_core;

        snprintf(g_image_path, sizeof g_image_path, "%s", g_pending_photo);
        g_image_waiting = true;

        /* A bare option number names one of the photograph's quick actions: the
         * question becomes that action's instruction, and the vision model is
         * told to read the picture with that action's own question. */
        unsigned number = 0;
        const knot_vision_option_t *opt =
            knot_vision_option(c->question, c->question_len, &number);

        g_image_question = opt ? opt->vision : NULL;

        if (opt) {
            size_t n = strlen(opt->ask);

            if (n < sizeof c->question) {
                memcpy(c->question, opt->ask, n + 1u);
                c->question_len = (uint16_t)n;
            }
        }
    }
}

void knot_loop_attach_image(void)
{
    snprintf(g_image_path, sizeof g_image_path, "%s", KNOT_VISION_INBOX);
    g_image_waiting = true;
}

void knot_loop_photo_hold(const char *rel)
{
    snprintf(g_pending_photo, sizeof g_pending_photo, "%s", rel ? rel : "");
}

const char *knot_loop_photo_pending(void)
{
    return g_pending_photo;
}

bool knot_loop_greeting(void)
{
    return g_greet;
}

bool knot_loop_greet(void)
{
    static const char ASK[] = "Boot completed. Send a one-sentence greeting to user.";

    if (g_greet)
        return false;

    g_greet = true;

    if (!knot_wire_ask_text(ASK, sizeof ASK - 1)) {
        g_greet = false;
        return false;
    }

    return true;
}

static void refuse_image(void);

/* Read the picture for the prompt before the turn is assembled. False means
 * stay here: the request is still open, or the turn was refused. */
static bool image_ready(void)
{
    if (!g_image_waiting)
        return true;

    if (!g_image_open) {
        knot_tool_rc_t rc = knot_vision_open(g_image_path, g_image_question);

        if (rc == KNOT_TOOL_FAILED) {
            refuse_image();
            return false;
        }
        g_image_open = true;
        if (g_turn_start == 0)
            g_turn_start = knot_time_mono_ms();
        return false;
    }

    knot_tool_rc_t rc = knot_vision_poll(NULL);

    if (rc == KNOT_TOOL_RUNNING)
        return false;

    g_image_open = false;
    g_image_waiting = false;

    if (rc != KNOT_TOOL_DONE) {
        refuse_image();
        return false;
    }

    const char *words = knot_vision_text();

    if (!words || !words[0]) {
        refuse_image();
        return false;
    }

    snprintf(g_image_note, sizeof g_image_note, "%s", words);

    return true;
}

static void refuse_image(void)
{
    const char *why = knot_vision_text();
    char value[384];

    if (!why || !why[0])
        why = "the image could not be read";

    snprintf(value, sizeof value, "internal %s", why);
    knot_wire_emit("err", knot_core.turn_id, value);
    reset_turn();
    enter(KNOT_STATE_IDLE);
}

/* How long the board waits before saying the same words again. Short enough that
 * a socket that died is invisible, long enough that a rate limit has eased.
 *
 * An empty answer is the exception. The peer answered, so there is no socket to
 * wait for and no limit to let pass: the same request is sent again on the next
 * step, and the three seconds a network fault earns would otherwise be spent on
 * the person's clock for nothing. */
static uint32_t retry_wait(knot_fail_t kind, uint8_t attempt)
{
    if (kind == KNOT_FAIL_EMPTY)
        return 0;

    return attempt == 1 ? KNOT_RETRY_FIRST_MS : KNOT_RETRY_SECOND_MS;
}

/* A turn that produced nothing: the kind says what the person can do about it,
 * the sentence says what happened for the log.
 *
 * Some failures are worth saying the same words into again. Those are absorbed
 * by the board rather than shown: an endpoint that dropped a socket, was
 * rate-limiting, or answered with nothing is usually the same endpoint a few
 * seconds later, and asking somebody to retype a question to find that out is the
 * board making its own work theirs. The panel is told what is happening, the cable
 * is not told the turn failed - a failure the board is already handling is not a
 * turn that ended. The wait is bounded, so a board with no link ends with the
 * reason instead of a loop. */
static void fail(knot_fail_t kind, const char *why)
{
    knot_core_t *c = &knot_core;
    char host[80];
    knot_url_host(c->cfg.url, host, sizeof host);
    /* A close owed with nobody behind it is housekeeping even before `assemble`
     * has turned it into a KNOT_MODE_CLOSE request: `turn_block` can refuse it
     * first, and reading that refusal as a failed turn would leave the silence
     * armed to ask again on the next step, for ever. */
    bool close_owed = g_close_asked && !c->has_question;
    bool condensing = c->mode != KNOT_MODE_TURN || close_owed;
    /* A failure that retries is not the end of the turn: the same words go out
     * again and the reading is taken when they finally answer or give up. */
    bool again = !condensing && knot_fail_retryable(kind) &&
                 c->attempts < KNOT_TURN_ATTEMPTS;

    snprintf(g_turn_error_code, sizeof g_turn_error_code, "%s", knot_fail_code(kind));
    snprintf(g_turn_error, sizeof g_turn_error, "%s", why ? why : "");

    /* A stream already fed this answer. The failure is not prose, and the
     * socket has to be free for whatever the retry or the next turn asks. */
    knot_voice_drop();
    voice_reset();

    /* Which request failed is half of what the log is for: a condensation is
     * the board's own housekeeping, and reading it as the person's turn hides
     * the fact that the turn was still owed an answer. */
    if (condensing)
        knot_log(KNOT_LOG_WARN, "loop: condensation failed: %s: %s",
                 knot_fail_code(kind), why);
    else
        knot_log(KNOT_LOG_WARN, "loop: turn %s failed: %s: %s", c->turn_id,
                 knot_fail_code(kind), why);

    /* A seal that failed must not be retried by the silence that asked for it -
     * the silence is still there, so it would ask again on every question and
     * none of them would be answered. Recording the turn count is what says "not
     * until something new has been written". */
    if (c->mode == KNOT_MODE_CLOSE || close_owed) {
        g_close_failed = true;

        /* The silence was consumed by the attempt, successful or not: another
         * one is not due until a turn is written. */
        if (close_owed)
            g_close_asked = false;
    }

    /* A fold that failed is not retried by the idle it was deferred to: the
     * window has not changed, so it would fail the same way on the next step. */
    if (condensing)
        g_fold_asked = false;

    /* The reading is taken while the counters still describe the turn: after
     * `reset_exchange` there is nothing left to read. A fold and a close are
     * reported under their own names, because neither has a turn id of its own. */
    if (condensing) {
        turn_stats(c->mode == KNOT_MODE_CLOSE ? "close" : "fold");
    } else if (!again) {
        turn_stats(NULL);
        turn_snapshot("error", knot_fail_code(kind), why);
    }

    reset_exchange();       /* a failed condensation still owes the answer */

    if (condensing) {
        /* The panel's sentence is about a turn that failed, and a fold taken
         * from idle has no turn behind it: a red note for the board's own
         * housekeeping would be a report on work nobody asked for. */
        if (c->has_question)
            knot_view_note(knot_fail_say(kind, false, host));
        else
            knot_view_note("");
        if (!c->has_question)
            g_turn_start = 0;
        enter(KNOT_STATE_IDLE);
        return;
    }

    /* The person's words are not the part that failed, whatever happens next. */
    c->question_held = c->question_len > 0;
    g_greet = false;

    if (again) {
        c->attempts++;
        c->retry_at = knot_time_mono_ms() + retry_wait(kind, c->attempts);
        c->has_question = false;

        /* What the stream had said by the time it died is not this turn's answer:
         * the retry writes the words again, and a reader that kept the half that
         * arrived would hold a sentence that stopped in the middle. */
        knot_wire_emit("drop", c->turn_id, "");

        knot_view_note(knot_fail_say(kind, true, host));
        knot_log(KNOT_LOG_INFO, "loop: turn %s: attempt %u of %u in %u ms", c->turn_id,
                 (unsigned)c->attempts, (unsigned)KNOT_TURN_ATTEMPTS,
                 (unsigned)retry_wait(kind, c->attempts));
        enter(KNOT_STATE_IDLE);
        return;
    }

    /* The cable carries the word first: a host that wants its own language takes
     * the token before the space; the rest is the diagnosis. */
    char value[KNOT_A_MAX];

    snprintf(value, sizeof value, "%s %s", knot_fail_code(kind), why);
    /* The cable carries the kind and the diagnosis; the glass reads the same
     * frame off the bus and says the failure in the person's words. */
    knot_wire_emit("err", c->turn_id, value);

    /* Out of attempts, or a fault saying the words again cannot change. An idle
     * state that still has a question to send would retry into a dead network for
     * ever; saying nothing and asking again sends the words the board kept.
     *
     * The panel already has this failure: the `err` above is read by it and said in
     * the person's words, so a note here would be the same sentence twice. */
    c->attempts = 0;
    c->retry_at = 0;
    c->has_question = false;
    /* The forced answer belonged to the turn that spent its rounds; this turn is
     * over, and the next question may offer the table again. */
    g_force_answer = false;
    g_turn_start = 0;          /* the question ended here, not at a later idle */
    enter(KNOT_STATE_IDLE);
}

/* A turn a person stopped is not a turn that failed. Nothing is kept for a bare
 * `ask` to send again, because asking again would resume exactly what was just
 * stopped - and the words are still theirs to retype if they change their mind. */
static void cancel_turn(void)
{
    /* The fragment was not the answer. The cable is told the turn was stopped;
     * the glass takes the fragment back - through the bus, which is the one
     * reader of a `drop` - and does not call that a failure. */
    knot_bus_event_emit("drop", knot_core.turn_id, "", 0);
    knot_wire_emit("err", knot_core.turn_id, "cancelled");
    knot_voice_drop();
    voice_reset();
    knot_asr_interrupt();
    turn_stats("cancelled");
    turn_snapshot("cancelled", NULL, NULL);
    reset_turn();
    enter(KNOT_STATE_IDLE);
}

void knot_loop_cancel(void)
{
    /* A reading is not a turn. Stopping while one is in flight drops the
     * sentence instead of letting the word that comes back move the glass. */
    knot_wire_page_drop();

    /* A stop with nothing to stop is not an error: the button was pressed twice,
     * or pressed at a board that had already finished. */
    if (knot_core.has_question)
        g_cancel = true;
}

void knot_loop_close(void)
{
    /* A boundary taken because the topic ended, rather than measured from a
     * silence. It is refused while a turn holds the core: a seal started
     * mid-turn would fold a half-built exchange into the resume, and the records
     * of a turn still running have not been written yet. A session with nothing
     * in it needs no seal, so closing one that never opened is silence too. */
    if (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question)
        return;

    /* The seal is a request of its own and takes the wire the utterance is
     * holding. A boundary asked for is more urgent than the last answer being
     * finished out loud, so the voice gives way here rather than making the
     * seal wait for it. */
    knot_voice_interrupt();
    knot_asr_interrupt();
    g_close_asked = true;
}

bool knot_loop_seal_after_turn(void)
{
    /* A seal that already failed would fail the same way: the request costs a
     * round trip, and spending one to be told the same thing leaves the turn
     * that asked for it unanswered. Until a turn is written, there is nothing new
     * to fold either. */
    if (g_close_failed || !knot_core.has_question)
        return false;

    g_seal_asked = true;
    return true;
}

/* ---- the request body ---- */

static bool drop_oldest_round(void);

#define USER_OPEN     ",{\"role\":\"user\",\"content\":\""
#define NOTES_OPEN    "\\n\\nwhat you remember:\\n"

/* Said when the lookup ran over the journal and admitted nothing. The count is
 * what makes it a reading rather than a shrug: a model that knows the board
 * searched says it looked and found nothing, instead of answering from its last
 * sentence. */
#define NO_MEMORY     "\\n(memory: %u turns searched, none matched)"

/* Said on the last round the loop will send. The round budget is the core's and
 * the model cannot see it, so a model that is not told spends that round calling
 * once more, the call is dropped, and the turn ends with nothing to say instead
 * of with everything the earlier rounds had gathered. */
#define LAST_ROUND \
    "\\n\\nthis is the final round: answer now from what is in view"

/* Said in place of the tool results when there are none to send, and said to the
 * model rather than to the log, because the log already had it. A model that is
 * not told will answer from its own last sentence, and nothing in the prompt
 * would mark that sentence as a recollection instead of a reading.
 *
 * The last-round variant drops the invitation to call again: there is no round
 * left for it, and a prompt that asks for both leaves the model choosing. */
#define EVIDENCE_LOST                                                          \
    "\\n\\n(a tool result was dropped for want of room. Say what you called and " \
    "what did not come back, then call again with narrower arguments.)"
#define EVIDENCE_LOST_LAST                                                     \
    "\\n\\n(a tool result was dropped for want of room. Say what you called and " \
    "what did not come back; this turn answers without it.)"

/* Strlen of a string literal, at compile time, for the budget arithmetic. */
#define LEN(s)        ((uint32_t)sizeof(s) - 1u)

static uint32_t image_note_cost(void)
{
    if (!g_image_note[0])
        return 0;

    return (uint32_t)knot_escape_len(g_image_note, strlen(g_image_note)) +
           LEN(IMAGE_OPEN) + 2u;
}

/* True while assembling the last round the loop will send. `rounds` counts the
 * rounds already executed, so a call made now would exceed the cap and be
 * refused; the model answers from the results already in hand. */
static bool last_tool_round(void)
{
    return g_exchange_len > 0 &&
           (unsigned)knot_core.rounds >= knot_core.cfg.max_tool_rounds;
}

/* The fixed bytes of this round's request: the system message as built plus the
 * table, the question, the picture note and the reserves, everything the budget
 * must hold before the exchange is considered. Re-read after the system message
 * is rebuilt, because the evidence note changes its size. */
static uint32_t assemble_fixed(uint32_t tools, uint32_t question,
                               uint32_t picture, uint32_t nudge)
{
    return knot_ctx_bytes() + tools + question + picture +
           LEN(USER_OPEN) + 2u + 2u + LEN(NO_MEMORY) + 10u + nudge +
           knot_model_envelope_len(tools > 0);
}

/* The part of the system message a turn shares across all its rounds: what the
 * board is, what it has been told, what it remembers and what happened. It is
 * built once per turn and then served from the cache above. */
/* The files and the roster: what the board is and what it has been told. This
 * part changes only when a prompt file is settled. */
static void open_system_prefix(void)
{
    knot_ctx_lit("{\"role\":\"system\",\"content\":\"");

    /* What this board is, where anything lives, and how a turn ends. It opens the
     * message because every statement after it is a qualification of it, and it is
     * fixed because the body ships with the firmware: one accurate description of
     * the board, in the build that runs on it.
     *
     * It is a file on the volume, rewritten by the firmware when what it should
     * say differs from what it says. The bytes are streamed out of the file when
     * this part is built, and the cache hands the same bytes to every later
     * turn until a settle changes them. */
    knot_ctx_file("prompt/env.md");

    if (knot_prompt_policy_loads(0))
        knot_ctx_file(KNOT_PROMPT_SOUL_PATH);

    if (knot_prompt_policy_loads(1) && knot_ctx_file(KNOT_PROMPT_AGENTS_PATH))
        knot_ctx_lit("\\n\\n");

    /* The person this board belongs to, when the person said who they are. It
     * sits after the standing rules and before the person's own prose, and it
     * renders nothing at all until at least one fact is set. */
    knot_ctx_owner();

    if (knot_prompt_policy_loads(2) && knot_ctx_file(KNOT_PROMPT_USER_PATH))
        knot_ctx_lit("\\n\\n");

    /* What skills flash holds, one line each: a model that knows a procedure
     * exists and where it lives can read it with the file tool it already has. */
    knot_ctx_skills();
}

/* The newest bands the journal has written down, oldest first. This is what a
 * fold changes, and nothing else in the base does. */
static void open_system_seeds(void)
{
    if (knot_memory_nodes() > 0) {
        knot_ctx_lit(NOTES_OPEN);
        knot_ctx_seeds(knot_memory_seed_share(knot_core.cfg.prompt_budget));
    }
}

/* Meetings and translations, as clues: one line each, naming the file a later
 * call reads. The list is read only when this part is rebuilt. */
static void open_system_clues(void)
{
    if (g_clues_len > 0) {
        knot_ctx_lit("\\n\\nwhat happened:\\n");
        knot_ctx_mem(g_clues, g_clues_len);
    }
}

/* The three parts in the order the message carries them. */
static void open_system_base(void)
{
    open_system_prefix();
    open_system_seeds();
    open_system_clues();
}

/* The part that can differ from round to round: a warning that evidence was
 * dropped, a count of calls the board could not carry, the final-round notice.
 * It is emitted after the shared base, so a change here never invalidates the
 * cache above. */
static void open_system_tail(void)
{
    /* What an app handed back on the way out (the canvas's scene summary). It
     * is one read-once fact, and it belongs to a turn, not to a condensation:
     * a fold built behind a person's back would spend it on a request nobody
     * reads. */
    if (knot_core.mode == KNOT_MODE_TURN) {
        size_t hb_len = 0;
        const char *hb = knot_app_handback(&hb_len);

        if (hb && hb_len > 0) {
            knot_ctx_lit("\\n\\nwhat was drawn:\\n");
            knot_ctx_mem(hb, hb_len);
            knot_app_handback_clear();
        }
    }

    /* Said whether or not there is a memory to sit against, because a model with
     * no recollection is exactly the one that would reach for its last sentence.
     * It sits at the end of the system message, where a model still holds it when
     * it reads the question. */
    if (g_evidence_dropped)
        knot_ctx_lit(last_tool_round() ? EVIDENCE_LOST_LAST : EVIDENCE_LOST);

    /* A call the stream named past the four this board carries is a call the
     * model believes it made. Said here rather than left to be inferred from an
     * answer that never came back. */
    if (g_calls_dropped_note > 0) {
        static char note[112];
        int n = snprintf(note, sizeof note,
                         "\\n\\n(%u tool calls were dropped: this board carries "
                         "four in one round)", (unsigned)g_calls_dropped_note);

        if (n > 0 && (size_t)n < sizeof note)
            knot_ctx_lit(note);
    }

    /* A table wider than one request leaves rows out; a model that does not
     * know they exist cannot ask for them, so the way back is said here. */
    if (knot_tools_selecting())
        knot_ctx_lit("\\n\\n(this board has more tools than fit here: call "
                     "`tool` with no name to list them, or with a name to read "
                     "its schema)");

    if (last_tool_round())
        knot_ctx_lit(LAST_ROUND);
}

/* The system message is the one part of the body assembled before the lookup has
 * run - what is remembered is standing fact and a question's hits are not - so
 * it is closed after it, and the line saying the lookup showed nothing lands
 * inside it, next to the rules a model reads before it answers. */
static void close_system(void)
{
    knot_ctx_lit("\"}");
}

#if KNOT_BOARD_EXT_RAM
typedef void (*build_part_t)(void);

/* Build one part in an empty list and materialise it into its buffer. The
 * caller has reset the list; this leaves it empty again, so the next part starts
 * clean and the message is assembled from the three buffers at the end. False
 * when the buffer cannot hold the part, which sends the assembly down the
 * uncached path for that turn. */
static bool build_part(build_part_t build, char *buf, size_t cap, size_t *len)
{
    knot_ctx_reset();
    build();

    size_t total = knot_ctx_bytes();
    size_t n = 0;

    while (n < total) {
        size_t moved = knot_ctx_fill(NULL, buf + n, cap - n);

        if (moved == 0)
            break;
        n += moved;
    }

    bool whole = n == total && knot_ctx_ok();

    knot_ctx_reset();

    if (!whole)
        return false;

    *len = n;
    return true;
}
#endif

/* The system message: the base a turn shares, then the tail this round changes.
 * The caller closes the string itself - the turn after the history, a
 * condensation after the excerpt - so this leaves it open.
 *
 * Each part is checked against its own inputs: a fold rebuilds the nodes, a
 * meeting rebuilds the clues, a settle rebuilds the files, and the other two are
 * copied from their buffers. A clue list is read only when its part is rebuilt,
 * so a steady turn never touches the card for it. */
static void system_open(void)
{
#if KNOT_BOARD_EXT_RAM
    uint16_t nodes = knot_memory_nodes();
    uint16_t gen = knot_prompt_generation();
    uint32_t budget = knot_core.cfg.prompt_budget;
    uint16_t clue_gen = knot_clue_generation();
    bool sd = knot_sd_ready();
    int offset = knot_local_offset();

    if (!g_prefix_ready || g_prefix_gen != gen) {
        knot_log(KNOT_LOG_DEBUG, "system: rebuilding the files and roster");
        g_prefix_ready = build_part(open_system_prefix, g_prefix_cache,
                                    sizeof g_prefix_cache, &g_prefix_len);

        if (g_prefix_ready)
            g_prefix_gen = gen;
    }

    if (g_prefix_ready &&
        (!g_seeds_ready || g_seeds_nodes != nodes || g_seeds_budget != budget ||
         g_seeds_offset != offset)) {
        knot_log(KNOT_LOG_DEBUG, "system: rebuilding %u nodes", (unsigned)nodes);
        g_seeds_ready = build_part(open_system_seeds, g_seeds_cache,
                                   sizeof g_seeds_cache, &g_seeds_len);

        if (g_seeds_ready) {
            g_seeds_nodes = nodes;
            g_seeds_budget = budget;
            g_seeds_offset = offset;
        }
    }

    if (g_prefix_ready && g_seeds_ready &&
        (!g_clues_ready || g_clues_gen != clue_gen || g_clues_sd != sd)) {
        knot_log(KNOT_LOG_DEBUG, "system: rebuilding the clue tail");
        g_clues_len = knot_clue_recent(g_clues, sizeof g_clues);
        g_clues_ready = build_part(open_system_clues, g_clues_cache,
                                   sizeof g_clues_cache, &g_clues_bytes);

        if (g_clues_ready) {
            g_clues_gen = clue_gen;
            g_clues_sd = sd;
        }
    }

    if (g_prefix_ready && g_seeds_ready && g_clues_ready) {
        knot_ctx_reset();
        knot_ctx_raw(g_prefix_cache, g_prefix_len);

        if (g_seeds_len > 0)
            knot_ctx_raw(g_seeds_cache, g_seeds_len);
        if (g_clues_bytes > 0)
            knot_ctx_raw(g_clues_cache, g_clues_bytes);

        open_system_tail();
        return;
    }

    /* A part that does not fit its buffer is not cached: the message is built
     * whole this turn and the next assembly tries again. */
#endif

    knot_log(KNOT_LOG_DEBUG, "system: rebuilding the whole base");
    g_clues_len = knot_clue_recent(g_clues, sizeof g_clues);
    knot_ctx_reset();
    open_system_base();
    open_system_tail();
}

/* Said where the memory would have been when the walk ran and refused every turn
 * it found. Silence and "I looked and would not stand behind it" are different
 * answers: the first invites the model to invent, the second tells it to say so
 * and to spend a `recall` call on the words it would have used itself. */
static void note_none(uint16_t shown)
{
    static char line[LEN(NO_MEMORY) + 10u];
    int n;

    if (shown > 0)
        return;

    uint16_t searched = knot_memory_searched();

    if (searched == 0)
        return;     /* no walk: the lookup was off, or had nothing to search */

    n = snprintf(line, sizeof line, NO_MEMORY, (unsigned)searched);

    if (n > 0 && (size_t)n < sizeof line)
        knot_ctx_lit(line);
}

/* Builds the condensation prompt on top of the system message already open. A
 * band whose oldest record will not read cannot be summarised, so the caller
 * falls back to answering: a summary of the wrong turns is worse than none. */
static bool add_condensation(uint16_t span)
{
    close_system();
    knot_ctx_lit(USER_OPEN);

    if (!knot_ctx_excerpts(span)) {
        knot_ctx_reset();
        system_open();
        return false;
    }

    knot_ctx_condense_ask();
    knot_ctx_lit("\"}");

    /* A condenser prompt is still a prompt: the frame, the band's excerpt and
     * the instruction have to fit the same budget as a turn. A band chosen for
     * a budget that then does not hold the sentence asking for its summary
     * would be a request sent over the setting, so it is refused here and the
     * caller keeps its window. */
    if (!knot_ctx_ok() ||
        knot_ctx_bytes() > knot_core.cfg.prompt_budget) {
        knot_ctx_reset();
        system_open();
        return false;
    }
    return true;
}

/* What a lookup offered, kept across the assembly that charges it: the segment
 * carries offsets, not text, so the list is all the prompt holds until it is
 * filled. A second look writes behind what the first one kept, so the one array
 * holds both and `splice` decides which of them the prompt gets. */
static knot_hit_t g_found[KNOT_HITS_MAX];

/* The words a round chose, read out of the arguments it passed. A lookup reads
 * at most `KNOT_TOKENS_MAX` of them, so the buffer only has to be wider than
 * twelve tokens; one look a turn, and nothing outlives it. */
#define WORDS_MAX 256u
static char g_words[WORDS_MAX];

/* The turns behind `floor` - the oldest one the prompt still carries verbatim -
 * whose text the question named something in, charged against `room`. */
static uint32_t retrieve(const char *q, uint16_t qn, long floor, uint32_t room,
                         uint16_t *found)
{
    knot_look_t look = {
        .max = knot_settings_mem_hits(),
        .scan = knot_settings_mem_scan(),
        .budget_ms = KNOT_MEM_MS_AUTO,
    };

    *found = 0;

    if (look.max == 0 || qn == 0 || room == 0) {
        knot_memory_seen_clear();
        return 0;
    }

    return knot_memory_lookup(q, qn, floor, &look, room,
                              knot_ctx_seeds_seen(), g_found, found);
}

/* A round answered nothing when no call in it brought back a word: every one
 * either failed or said nothing. A model that reached for a tool and got no
 * evidence is the one case where a second look at the journal is worth its
 * clock - the first look used the person's words, this one uses the model's. */
static bool round_answered_nothing(void)
{
    knot_core_t *c = &knot_core;

    for (uint8_t i = 0; i < c->n_calls; i++)
        if (!c->calls[i].failed && c->calls[i].result_len > 0)
            return false;

    return c->n_calls > 0;
}

/* The words a round chose, copied out of the arguments it passed. The arguments
 * are JSON, and the words are the values in it: searching for `op` and `path`
 * would look for the schema instead of the thing that was asked for. A quoted
 * string followed by a colon is the one that names the next value, so it is
 * dropped rather than searched for. */
static uint16_t chosen_words(void)
{
    knot_core_t *c = &knot_core;
    size_t used = 0;

    for (uint8_t i = 0; i < c->n_calls && used + 2 < WORDS_MAX; i++) {
        const char *args = c->calls[i].args;
        size_t len = c->calls[i].args_len;
        size_t start = 0;
        bool quoted = false;

        for (size_t k = 0; k < len && used + 2 < WORDS_MAX; k++) {
            if (args[k] == '\\' && quoted && k + 1 < len) {
                /* `\"` is the quote itself, not the end of a word; every other
                 * escape is a byte the tokeniser drops on its own. */
                if (args[k + 1] == '"' || args[k + 1] == '\\')
                    g_words[used++] = args[++k];
                else
                    k++;
                continue;
            }
            if (args[k] == '"') {
                quoted = !quoted;
                if (quoted) {
                    start = used;
                    continue;
                }
                size_t next = k + 1;
                while (next < len && args[next] == ' ')
                    next++;
                if (next < len && args[next] == ':')
                    used = start;           /* a name, not a word */
                else if (used > 0 && g_words[used - 1] != ' ')
                    g_words[used++] = ' ';
                continue;
            }
            if (quoted)
                g_words[used++] = args[k];
        }
    }

    while (used > 0 && g_words[used - 1] == ' ')
        used--;
    g_words[used] = '\0';
    return (uint16_t)used;
}

/* One second look at the journal, after a round that answered nothing, with the
 * words that round chose. The first look used the person's words; a model that
 * reached for a tool and came back empty took a different route to the same
 * subject, and either way the difference is between "the board has nothing" and
 * "the board did not look". A `recall` is what the model spends when it knows
 * what the question meant; this is the board spending it when the model does
 * not. */
static uint32_t relook(long floor, uint32_t room, uint16_t *found)
{
    knot_look_t look = {
        .max = knot_settings_mem_hits(),
        .scan = knot_settings_mem_scan(),
        .budget_ms = KNOT_MEM_MS_RECALL,
    };
    uint16_t before = *found;
    uint16_t qn;
    uint32_t cost;

    if (g_relooked || look.max <= before || room == 0 || !round_answered_nothing())
        return 0;

    qn = chosen_words();
    if (qn == 0)
        return 0;

    g_relooked = true;

    /* The second look appends behind what the first one kept, so nothing already
     * accepted is charged twice. */
    cost = knot_memory_lookup(g_words, qn, floor, &look, room,
                              knot_ctx_seeds_seen(), g_found, found);

    knot_log(KNOT_LOG_DEBUG, "relook: %u more from %u B of chosen words",
             (unsigned)(*found - before), (unsigned)qn);
    return cost;
}

/* Provision order matches knot_settings_ready(): no pointless TLS when the
 * endpoint would refuse the request anyway. The kind travels with the sentence so
 * the person is told what to do, not only what happened. */
static knot_fail_t provision_fail(const char **why)
{
    switch (knot_settings_ready()) {
    case KNOT_READY_OK:
        return KNOT_FAIL_NONE;
    case KNOT_READY_NO_KEY:
        *why = "no answer: llm.key is not set";
        return KNOT_FAIL_KEY;
    case KNOT_READY_NO_NETWORK:
        *why = "no link: no address yet";
        return KNOT_FAIL_OFFLINE;
    default:
        *why = "no answer: settings on this board need a reset";
        return KNOT_FAIL_INTERNAL;
    }
}

/* Everything the board already knows about a request it cannot make. Asked
 * before the prompt is built, so a turn that cannot be sent costs the question
 * rather than the whole prompt: the buffers a handshake needs were taken at boot
 * and are not coming back, and assembling anyway spends the attempt on finding
 * that out. */
static knot_fail_t turn_block(const char **why)
{
    knot_fail_t kind = provision_fail(why);

    if (kind != KNOT_FAIL_NONE)
        return kind;

    /* The handshake buffers are the board's own bytes, so a board that could not
     * build them is short of memory rather than out of reach. */
    *why = knot_net_block(knot_core.cfg.url);
    return *why ? KNOT_FAIL_MEMORY : KNOT_FAIL_NONE;
}

/* The fold a turn deferred, taken from idle. The band is chosen against the
 * budget the condensation itself will have - the system message is already
 * built, so what is left is the excerpt - and the half-the-window rule is kept:
 * a band of one or two turns is shorter than the node that replaces it, so a
 * fold that is not worth its request is not made and the flag is dropped.
 *
 * Nothing here has a person behind it, so a build that does not fit ends at idle
 * rather than at a failure on the cable, and the clock the turn had is given
 * back: the next question starts its own ceiling. */
static void fold_from_idle(uint32_t since)
{
    knot_core_t *c = &knot_core;
    uint16_t avail = (uint16_t)knot_window_turns();
    uint32_t room = c->cfg.prompt_budget > knot_ctx_bytes()
                        ? c->cfg.prompt_budget - knot_ctx_bytes()
                        : 0;

    /* The band is sized against what a *turn* can carry, not what this prompt
     * can: the tool table and the question are the difference, and at a floor
     * budget they are most of it. A fold that only asks whether the window fits
     * the tool-free prompt declines exactly when the turn needs it. */
    uint32_t reserved = (uint32_t)knot_model_tools_len() + KNOT_Q_MAX +
                        knot_model_envelope_len(true) + 64u;
    uint32_t turn_room = c->cfg.prompt_budget > knot_ctx_bytes() + reserved
                             ? c->cfg.prompt_budget - knot_ctx_bytes() - reserved
                             : 0;
    uint16_t keep = knot_ctx_history_count(turn_room);
    uint16_t need = (uint16_t)(avail - keep);
    uint16_t half = (uint16_t)(avail / 2);
    uint16_t want = half > need ? half : need;
    uint16_t span = keep < avail
                        ? knot_memory_absorb(avail, (uint16_t)(avail - want), room)
                        : 0;

    if (span < FOLD_MIN || c->condensed_at == knot_memory_turns() ||
        !add_condensation(span)) {
        g_fold_asked = false;
        knot_ctx_reset();
        /* The mode is the request's, not the state's: left at SUMMARY, the next
         * close would be read as a fold and the boundary would never be built. */
        reset_exchange();
        g_turn_start = 0;
        g_assemble_ms += knot_time_mono_ms() - since;
        enter(KNOT_STATE_IDLE);
        return;
    }

    c->condensed_at = knot_memory_turns();
    c->mode = KNOT_MODE_SUMMARY;
    c->summary_span = span;

    knot_log(KNOT_LOG_DEBUG, "loop: folding %u turns from idle", (unsigned)span);
    g_assemble_ms += knot_time_mono_ms() - since;
    enter(KNOT_STATE_REQUEST);
}

/* The window is chosen by bytes, then described by one segment: the turns stay
 * on storage and the assembler carries their offsets, not their payloads. A
 * window the budget cannot hold is not condensed here: the fold is deferred to
 * idle, where it costs the same request and nobody waits for it. */
/* The canvas builds its own prompt: the thin drawing line, the question and the
 * exchange a tool round left, with none of the board's memory, seeds, clues or
 * history. The scene is the whole of its memory, read back through `screen`. */
static void assemble_canvas(knot_core_t *c, uint32_t since)
{
    /* A new question takes the wire. A canvas turn never speaks, so there is
     * no utterance to interrupt; the recognizer is the only thing to quiet. */
    knot_asr_interrupt();

    knot_ctx_reset();

    knot_ctx_lit("{\"role\":\"system\",\"content\":\"");
    knot_ctx_mem(knot_canvas_prompt(), strlen(knot_canvas_prompt()));
    knot_ctx_lit("\"}");

    knot_ctx_lit(USER_OPEN);
    knot_ctx_mem(c->question, c->question_len);
    knot_ctx_lit("\"}");

    if (g_exchange_len > 0)
        knot_ctx_raw(g_exchange, g_exchange_len);

    if (!knot_ctx_ok()) {
        fail(KNOT_FAIL_INTERNAL, "prompt: the segment list is full");
        return;
    }

    c->round_start = c->answer_len;
    g_assemble_ms += knot_time_mono_ms() - since;
    enter(KNOT_STATE_REQUEST);
}

static void assemble(void)
{
    knot_core_t *c = &knot_core;
    const uint32_t since = knot_time_mono_ms();

    /* The canvas is a turn on the same loop with a prompt of its own. */
    if (knot_app_is_canvas()) {
        assemble_canvas(c, since);
        return;
    }

    /* A new question takes the wire. Whatever the last answer was saying stops
     * here, before the request that will replace it is built: an utterance is
     * not a turn, and nothing about it should wait in front of the person's
     * next question. A retry of a question that has not chosen its own words
     * is the same case.
     *
     * Words this turn already chose stay queued. They are spoken from idle
     * after commit, and the assemble that carries a tool result back is the
     * same turn, not the next question. Cancelling them here is how a sentence
     * the person asked to hear never reached the speaker.
     *
     * A fold is not a turn: it is built here because the system message and the
     * excerpt share one budget, but it has no question and no utterance behind
     * it, so it takes neither the microphone nor the speaker. */
    if (c->mode == KNOT_MODE_TURN) {
        if (!knot_voice_chosen())
            knot_voice_interrupt();
        knot_asr_interrupt();
    }

    const char *block = NULL;
    knot_fail_t kind = turn_block(&block);

    if (kind != KNOT_FAIL_NONE) {
        fail(kind, block);
        return;
    }

    /* Calls the stream named past the four this board carries are read out of
     * the core here, because this is the round that tells the model: they are a
     * fact about the last exchange, not about the question. */
    g_calls_dropped_note = c->calls_dropped;
    c->calls_dropped = 0;

    knot_ctx_reset();
    system_open();

    /* A fold the last turn owed: built on the same system message a turn gets,
     * sent from idle rather than from in front of the next question. A question
     * that arrived between the step that queued the fold and this one is newer
     * than the housekeeping and outranks it: the mode goes back to a turn, and
     * the band waits for the next gap. */
    if (c->mode != KNOT_MODE_TURN) {
        if (!c->has_question) {
            fold_from_idle(since);
            return;
        }

        /* The question was held under the fold's state, so no turn id was
         * minted for it: the answer would leave under the previous turn's id. */
        if (c->turn_pending)
            begin_held_turn();
        c->mode = KNOT_MODE_TURN;
    }

    /* The exchange is the answer to a call the model already made, so it is
     * charged before history: the window shortens to make room for it, which is
     * the same order the sections drop in. The tool table is charged on every turn
     * that offers it, which is every turn that may call: a request without that
     * reservation overruns the budget by the size of the table.
     *
     * A forced answer offers none. */
    uint32_t tools = c->mode == KNOT_MODE_TURN && !g_force_answer
                         ? knot_model_tools_len()
                         : 0;

    /* The question is charged as it will appear on the wire, not as it was
     * typed: a quotation mark is one byte here and two there, and the budget is
     * a promise about the wire. The two closing braces, the `0 shown` reserve
     * and the one-shot nudge are charged whether or not they are emitted, so
     * the arithmetic never runs short at the end. */
    uint32_t question = (uint32_t)knot_escape_len(c->question, c->question_len);
    uint32_t picture = image_note_cost();
    uint32_t nudge = g_tool_nudge ? 256u : 0u;

    /* The frame is fixed before the exchange is considered. If the exchange
     * alone does not fit, the oldest whole round is dropped - the same remedy
     * `capture_exchange` uses when its own buffer is full - and the model is
     * told, rather than the turn being sent over the setting. */
    bool noted = g_evidence_dropped;
    uint32_t fixed = assemble_fixed(tools, question, picture, nudge);

    while (g_exchange_len > 0 && fixed + g_exchange_len > c->cfg.prompt_budget) {
        if (!drop_oldest_round()) {
            g_exchange[0] = '\0';
            g_exchange_len = 0;
            g_evidence_dropped = true;
        }
    }

    /* The evidence note is part of the system message, and `open_system` has
     * already run. Rebuild it when trimming added the note (or changed the
     * final-round line), then charge once more: the note itself is a few dozen
     * bytes, so a second trim can be needed. */
    if (g_evidence_dropped != noted) {
        knot_ctx_reset();
        system_open();

        fixed = assemble_fixed(tools, question, picture, nudge);

        while (g_exchange_len > 0 &&
               fixed + g_exchange_len > c->cfg.prompt_budget) {
            if (!drop_oldest_round()) {
                g_exchange[0] = '\0';
                g_exchange_len = 0;
                break;
            }
        }
    }

    uint32_t reserved = fixed + g_exchange_len;

    /* The numbers, not just the fact. A board that grows a tool row is a board
     * whose frame grew too, and "it does not fit" leaves a person guessing which
     * of the two numbers to move. `tools` is the table's own cost, so a row that
     * pushed the turn over can be named. */
    if (reserved > c->cfg.prompt_budget) {
        static char why[160];

        snprintf(why, sizeof why,
                 "prompt: frame %lu B + question %lu B + tools %lu B does not "
                 "fit agent.budget %lu B",
                 (unsigned long)(fixed + g_exchange_len),
                 (unsigned long)question, (unsigned long)tools,
                 (unsigned long)c->cfg.prompt_budget);
        fail(KNOT_FAIL_INTERNAL, why);
        return;
    }

    /* Headroom is a number that only gets smaller: a row or a seed added later
     * will spend it, and the failure above is the only place it shows. Saying it
     * once while the turn still runs is what turns a surprise into a note. */
    {
        static bool warned;

        if (!warned && c->cfg.prompt_budget - reserved < 2048u) {
            warned = true;
            knot_log(KNOT_LOG_WARN,
                     "prompt: %lu B of agent.budget %lu B left; the tool table "
                     "costs %lu B",
                     (unsigned long)(c->cfg.prompt_budget - reserved),
                     (unsigned long)c->cfg.prompt_budget, (unsigned long)tools);
        }
    }

    uint32_t budget = c->cfg.prompt_budget - reserved;

    uint16_t avail = (uint16_t)knot_window_turns();

    /* A boundary the silence reached, or one a person or the model asked for.
     * Silence is taken from idle now, where the wait costs nobody anything; a
     * question that arrives with the seal already owed still waits for it, which
     * is the one case this cannot move out of the way. */
    bool wanted = g_close_asked;

    if (c->mode == KNOT_MODE_TURN && avail > 0 && wanted) {
        uint32_t room = c->cfg.prompt_budget > knot_ctx_bytes()
                            ? c->cfg.prompt_budget - knot_ctx_bytes()
                            : 0;
        uint16_t span = knot_memory_absorb(avail, 0, room);

        if (span == avail && add_condensation(span)) {
            g_close_asked = false;
            c->mode = KNOT_MODE_CLOSE;

            /* The band the seal covers, carried the same way a fold carries its
             * own: `commit_close` cannot recount it, because sealing empties the
             * window the count would be taken from. */
            c->summary_span = span;
            knot_log(KNOT_LOG_DEBUG, "loop: closing the session over %u turns",
                     (unsigned)span);
            g_assemble_ms += knot_time_mono_ms() - since;
            enter(KNOT_STATE_REQUEST);
            return;
        }

        /* A window too wide for one request keeps its turns and waits for the
         * ordinary condensation; a close a person asked for must not look like
         * one that happened. */
        if (g_close_asked)
            knot_log(KNOT_LOG_WARN,
                     "close: %u of %u turns would not fold into one request",
                     (unsigned)span, (unsigned)avail);
    }

    /* A close that did not happen - nothing to fold, or a band too wide for one
     * request - has nobody waiting on an answer, so the turn ends instead of
     * putting a boundary to the model as a question. */
    if (g_close_asked) {
        g_close_asked = false;

        /* The silence - or the person - asked for a boundary that the budget
         * would not carry in one request. Nothing is going to make that fit by
         * waiting, and the silence stays true for as long as the board is idle,
         * so the attempt is recorded rather than repeated on every step. New
         * material is what makes another attempt worth its round trip. */
        if (!c->has_question) {
            g_close_failed = true;
            reset_exchange();
            /* The clock belongs to the question; a close that never became a
             * request has none, so it ends here and not at a later idle. */
            g_turn_start = 0;
            enter(KNOT_STATE_IDLE);
            return;
        }
    }

    uint16_t keep = knot_ctx_history_count(budget);

    /* The question is "is the window wider than the budget buys", not "does a
     * band fit what this turn has left". The band is sized from idle, where the
     * tool table and the question are not in the prompt, so its room is the whole
     * message; a decision made against the turn's remnant can conclude that no
     * band of `FOLD_MIN` fits and leave the window growing for ever.
     *
     * One attempt per new turn: a model that cannot condense must not be asked
     * the same thing every step of every turn, and the person's question keeps
     * its short window meanwhile. The fold is deferred for the same reason it is
     * sized there: taken here it would be a request in front of the person
     * waiting for the answer. */
    if (keep < avail && avail >= FOLD_MIN &&
        c->condensed_at != knot_memory_turns()) {
        g_fold_asked = true;
        knot_log(KNOT_LOG_DEBUG, "loop: fold owed; the window is wider than the budget");
    }

    /* What the question named is charged before the window, which is the one
     * place this design spends window on memory: a hit is a fact the person
     * named, bounded by `memory.hits`; the window is bulk, and it shortens by the
     * turns those bytes could have carried. */
    uint16_t found = 0;

    if (c->mode == KNOT_MODE_TURN) {
        /* What the prompt already carries verbatim: the window as it stood before
         * the lookup took a share of the budget. A turn the lookup then pushes out
         * of the window may come back as a hit, which costs nothing and loses
         * nothing. */
        long floor = -1;
        uint32_t cost = 0;
        knot_mem_cost_t paid;
        /* `retrieve` refuses a walk on the same three conditions, and its cost
         * reading would otherwise be the previous turn's: only a walk this turn
         * ran is added to the reading. */
        bool walks = knot_settings_mem_hits() > 0 && c->question_len > 0 &&
                     budget > 0;

        if (keep > 0)
            floor = knot_memory_floor((uint16_t)(keep - 1));

        /* The question's own lookup is a fact about the question, not about the
         * round: the same words over a journal that has not changed find the
         * same turns, and the walk follows the index one record at a time. It
         * runs once a turn; a later round reuses the hits while the budget still
         * holds their charge, and asks again, bounded by what is left, only when
         * the exchange has eaten the room they were charged against. */
        /* A window that grew may now hold a turn the cached hits would repeat,
         * so the cache is only used while it is the same window or a narrower
         * one; the charge itself is the other half of the key. */
        if (!g_hits_ready || g_hits_cost > budget || keep > g_hits_keep) {
            cost = retrieve(c->question, c->question_len, floor, budget, &found);
            g_hits_ready = true;
            g_hits_found = found;
            g_hits_keep = keep;
            g_hits_cost = cost;

            if (walks) {
                knot_memory_seen(&paid);
                g_lookup_ms += paid.ms;
            }
        } else {
            found = g_hits_found;
            cost = g_hits_cost;
        }

        budget = cost < budget ? budget - cost : 0;

        /* A tool round that answered nothing leaves the model with no evidence,
         * and the look that ran before it used the person's words. One second
         * look, with the words the round chose, is what separates "the board has
         * nothing" from "the board did not look". */
        bool relooked = g_relooked;

        cost = relook(floor, budget, &found);

        if (cost > 0) {
            g_hits_cost += cost;
            g_hits_found = found;
        }

        /* A second look that admitted nothing still walked the index. */
        if (!relooked && g_relooked) {
            knot_memory_seen(&paid);
            g_lookup_ms += paid.ms;
        }

        budget = cost < budget ? budget - cost : 0;
        keep = knot_ctx_history_count(budget);

        note_none(found);
    }

    close_system();

    knot_ctx_hits(g_found, found);

    knot_ctx_history(keep);

    if (g_tool_nudge)
        knot_ctx_lit(",{\"role\":\"user\",\"content\":\"This turn called nothing. "
                     "If the glass should change, call screen now. "
                     "Do not say it changed unless that call returned. "
                     "Otherwise answer without claiming an action.\"}");

    if (g_image_note[0]) {
        knot_ctx_lit(IMAGE_OPEN);
        knot_ctx_mem(g_image_note, strlen(g_image_note));
        knot_ctx_lit("\"}");
    }

    knot_ctx_lit(USER_OPEN);
    knot_ctx_mem(c->question, c->question_len);

    knot_ctx_lit("\"}");

    if (g_exchange_len > 0)
        knot_ctx_raw(g_exchange, g_exchange_len);

    /* A segment that did not fit is a hole in the message: the literal that
     * closes a JSON string may be the one missing. Refuse the turn instead of
     * sending half a body - and say which list ran out, because the next turn
     * would otherwise fail on the same budget with no clue. */
    if (!knot_ctx_ok()) {
        fail(KNOT_FAIL_INTERNAL, "prompt: the segment list is full");
        return;
    }

    knot_log(KNOT_LOG_DEBUG, "loop: assembled about %u bytes", (unsigned)knot_ctx_bytes());
    /* Where this round's words begin. A round that ends in a call is narration,
     * and `keep_last_round` needs to know where the narration stopped. */
    c->round_start = c->answer_len;
    g_assemble_ms += knot_time_mono_ms() - since;
    enter(KNOT_STATE_REQUEST);
}

/* ---- transport ---- */

static knot_net_sink_t g_sink;

static void on_delta(const char *bytes, size_t len, void *user)
{
    (void)user;
    knot_model_sse_feed(bytes, len);
}

static void on_done(int status, void *user)
{
    (void)user;
    knot_core.net_status = status;
    knot_core.net_done = true;
    res_give(&g_wire_res);
}

/* The one place a failed start becomes words. Each reason names a different
 * thing to fix, which is the whole point of telling them apart. */
static knot_fail_t start_fail(int rc, const char **why)
{
    switch (rc) {
    case KNOT_NET_BUSY:
        *why = "a request is already open";
        return KNOT_FAIL_INTERNAL;
    case KNOT_NET_NO_CLOCK:
        *why = "no clock: set the network and wait for a fix";
        return KNOT_FAIL_OFFLINE;
    case KNOT_NET_NO_LINK:
        *why = "no link: no address yet";
        return KNOT_FAIL_OFFLINE;
    case KNOT_NET_NO_ROUTE:
        /* The board can send; this host cannot be found. A wrong URL and a host
         * that is down look the same from here, and both are "try again later". */
        *why = "no answer: the host could not be reached";
        return KNOT_FAIL_UNREACHABLE;
    case KNOT_NET_BAD_URL:
        *why = "llm.base will never become a request";
        return KNOT_FAIL_MODEL;
    default:
        *why = "transport start failed";
        return KNOT_FAIL_OFFLINE;
    }
}

static void request(void)
{
    knot_core_t *c = &knot_core;
    const bool canvas = knot_app_is_canvas();
    const char *block = NULL;

    /* This request's words are not the previous round's. A stream of those
     * words is dropped, and the next answer may open its own. The canvas never
     * speaks, so it does not arm the speaker. */
    voice_reset();
    if (!canvas)
        knot_voice_arm();

    /* A turn outranks the page's connection test: the test is cancelled rather
     * than making the question wait for a ping. */
    knot_probe_cancel();
    knot_fail_t kind = turn_block(&block);

    if (kind != KNOT_FAIL_NONE) {
        fail(kind, block);
        return;
    }

    g_sink.on_delta = on_delta;
    g_sink.on_done = on_done;
    g_sink.user = c;

    /* A turn offers the table; a condensation and a forced answer do not. The
     * canvas offers exactly the one `screen` tool, whatever the turn's flags. */
    bool offering = c->mode == KNOT_MODE_TURN && !g_force_answer;

    if (canvas)
        knot_model_begin_only(KNOT_SCREEN_TOOL_NAME);
    else
        knot_model_begin(offering);

    /* The prompt as this request carries it: the messages the assembler built
     * plus the table the model reads before them. The envelope is fixed and is
     * not the part a budget decision moves. */
    g_turn_requests++;
    g_prompt_bytes = knot_ctx_bytes() +
                     (canvas
                          ? (uint32_t)knot_model_offered_bytes()
                          : (offering ? (uint32_t)knot_model_tools_len() : 0u));

    /* A follow-up request after tools carries exchange, not the first hop's
     * stray content tokens; the answer buffer is only the final reply. */
    if (c->rounds > 0) {
        c->answer_len = 0;
        c->answer[0] = '\0';
    }

    /* Where this round's words begin, re-stated: the reset above moved the text
     * this offset indexes. */
    c->round_start = c->answer_len;
    c->round_at = knot_time_mono_ms();
    g_wait_note_at = KNOT_WAIT_NOTE_MS;

    c->net_done = false;
    c->net_status = 0;
    c->sse.len = 0;
    c->sse.discard = false;
    c->cut_by_length = false;
    c->n_calls = 0;
    c->cur_call = 0;

    int rc = knot_net_post(c->cfg.url, c->cfg.auth, "application/json",
                           knot_model_source, c, &g_sink);

    if (rc != KNOT_NET_STARTED) {
        const char *why = NULL;
        fail(start_fail(rc, &why), why);
        return;
    }
    res_take(&g_wire_res, knot_app_name(), KNOT_RES_WIRE);
    enter(KNOT_STATE_STREAMING);
}

/* The host a refusal belongs to. A key refused by one address says nothing about
 * the key - the address is the other half a person edits - and the panel's
 * sentence alone sent one to re-provision a credential that was never wrong. */
static const char *refused_by(void)
{
    static char text[160];
    const char *url = knot_core.cfg.url;
    const char *at = strstr(url, "://");
    size_t n = 0;

    at = at ? at + 3 : url;

    while (at[n] && at[n] != '/' && at[n] != ':' && n < 64)
        n++;

    if (n == 0)
        return "no answer: llm.key was refused";

    snprintf(text, sizeof text, "no answer: %.*s refused llm.key", (int)n, at);
    return text;
}

/* A request that ends with nothing to show names what ended it: the kind the
 * person is told about and the sentence the log keeps. */
static knot_fail_t end_fail(int status, const char **why)
{
    char body[160];

    knot_net_last_error(body, sizeof body);

    knot_fail_t kind = KNOT_FAIL_OFFLINE;

    if (knot_http_fail(status, body, &kind, why))
        return kind;

    switch (status) {
    case KNOT_NET_END_NO_ROOM:
        /* The board's own bytes, not the peer's: named as such, because the two
         * are waited out and freed in opposite ways. */
        *why = "no answer: this board was short of memory to connect";
        return KNOT_FAIL_MEMORY;
    case KNOT_NET_END_EARLY:
        *why = "no answer: the connection ended early";
        return KNOT_FAIL_OFFLINE;
    case KNOT_NET_END_STALL:
        /* No byte in either direction for a minute: the socket is up and the
         * peer is not speaking, which waiting out does not fix and freeing
         * memory does not either. The link carried the request, so the link is
         * not what to look at - the server is.
         *
         * This one is reported rather than retried: the second attempt would
         * spend another minute waiting on the same silence, and the person has
         * been holding a panel that said nothing for the first one. */
        *why = "no answer: the peer stopped answering";
        return KNOT_FAIL_STALL;
    case 401:
    case 403:
        /* The board knows whether it sent a credential at all, and an endpoint
         * refusing a key it never received is a different thing to fix from one
         * refusing a key that was wrong. */
        *why = knot_core.cfg.auth[0] ? refused_by()
                                     : "no answer: llm.key is not set";
        return KNOT_FAIL_KEY;
    case 404:
        *why = "no answer: llm.base points nowhere";
        return KNOT_FAIL_MODEL;
    default:
        if (status >= 500) {
            *why = "no answer: the endpoint failed";
            return KNOT_FAIL_SERVER;
        }
        *why = "no answer: the endpoint refused the request";
        return KNOT_FAIL_INTERNAL;
    }
}

/* The stream's view of the answer starts over: nothing fed, and the say
 * filter back at the beginning of the next answer. */
static void voice_reset(void)
{
    g_voiced = 0;
    g_said_len = 0;
    knot_text_say_filter_init(&g_speak_say, KNOT_SAY_SPEAK);
}

/* The say the model has written since the last offer. Only the say is fed, so
 * the detail never reaches the speaker. A refusal sticks for this request: the
 * commit speaks the say on a new socket, and retrying each delta would open a
 * stream that had already missed its beginning. A socket that died after
 * accepting a prefix is different: the queue is gone, so the next offer starts
 * again from the first byte. */
static void offer_voice(void)
{
    knot_core_t *c = &knot_core;
    char say_chunk[128];

    if (c->mode != KNOT_MODE_TURN || g_greet)
        return;
    if (knot_voice_unstick())
        voice_reset();

    while (c->answer_len > g_voiced) {
        size_t part = c->answer_len - g_voiced;
        size_t sayn;

        if (part > sizeof say_chunk)
            part = sizeof say_chunk;

        sayn = knot_text_say_filter_feed(&g_speak_say, c->answer + g_voiced,
                                         part, say_chunk);
        g_voiced = (uint16_t)(g_voiced + part);

        for (size_t fed = 0; fed < sayn;) {
            size_t n = knot_voice_feed(say_chunk + fed, sayn - fed);

            if (n == 0) {
                /* Refused: the mouth is off or the queue is gone, so nothing
                 * more will feed this request. The rest drops with the turn. */
                g_voiced = c->answer_len;
                return;
            }
            fed += n;
            g_said_len = (uint16_t)(g_said_len + n);
        }
    }

    /* The say is whole before the detail is: finish the stream the moment the
     * speaker's words are complete, instead of waiting for the turn to end.
     * A short answer's audio runs out while its detail is still being
     * written, and the player pads that gap with silence. The call is
     * idempotent - the commit below finishes a stream that is already
     * finished - and a model that forgot the tag (state stays 0) or never
     * closed it (state 1) still waits for the turn, exactly as before. */
    if (g_speak_say.state == 2 && knot_voice_streaming())
        (void)knot_voice_finish(g_said_len);
}

static void stream(void)
{
    long moved = knot_net_poll();

    /* A reasoning model can think for minutes before its first token, and a panel
     * that has said nothing for that long reads as a board that stopped. The wait
     * is announced once, then again at each interval, so the person knows the turn
     * is alive without the board narrating every second of it. */
    /* A fold and a seal are the board's own requests. The wait caption belongs
     * to a question a person asked. */
    if (knot_core.mode == KNOT_MODE_TURN &&
        knot_core.answer_len == 0 && moved >= 0) {
        uint32_t waited = knot_time_mono_ms() - knot_core.round_at;

        if (waited >= g_wait_note_at) {
            char note[64];

            snprintf(note, sizeof note, "Waiting for a reply... %u s",
                     (unsigned)(waited / 1000u));
            knot_view_note(note);
            g_wait_note_at = waited + KNOT_WAIT_NOTE_MS;
        }
    }

    if (moved < 0) {
        fail(KNOT_FAIL_OFFLINE, "transport error");
        return;
    }
    if (knot_core.net_done) {
        /* An error page is not speech, and neither is a socket that died: a
         * stream that stopped before its end is not an answer either, and the
         * empty chunk is the mark of a whole one. Committing a sentence cut in
         * the middle would hand the app, and the journal, a fact the model never
         * finished saying; the reason is what the turn owes instead. */
        if (knot_core.net_status != 200) {
            const char *why = NULL;
            fail(end_fail(knot_core.net_status, &why), why);
            return;
        }

        /* A 200 is the peer saying it answered, but the body ends when the
         * stream says it does. A connection that closed over half an event is
         * the same failure as a socket that died: the words are kept and the
         * turn is asked again, rather than half an answer being written down
         * and read back on every prompt afterwards. */
        if (!knot_core.saw_done && !knot_core.saw_finish) {
            fail(KNOT_FAIL_OFFLINE,
                 "no answer: the stream ended before its terminator");
            return;
        }
        offer_voice();
        enter(KNOT_STATE_DECIDE);
        return;
    }
    offer_voice();
}

/* ---- tools ---- */

static size_t cat(char *buf, size_t cap, size_t used, const char *fmt, ...)
{
    if (used >= cap)
        return cap;

    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + used, cap - used, fmt, ap);
    va_end(ap);

    if (n < 0)
        return cap;
    return (size_t)n + used < cap ? (size_t)n + used : cap;
}

static size_t cat_escaped(char *buf, size_t cap, size_t used,
                          const char *src, size_t len)
{
    if (used >= cap)
        return cap;

    size_t room = cap - used - 1;
    size_t n = knot_escape(buf + used, room, src, len);

    if (n == room && len > 0)
        return cap;
    return used + n;
}

/* Drops the oldest whole round, and answers whether there was one to drop. The
 * turn keeps its newest rounds and the model is told that evidence was lost. */
static bool drop_oldest_round(void)
{
    const char *next = strstr(g_exchange + 1, ROUND_OPEN);

    if (!next)
        return false;

    size_t cut = (size_t)(next - g_exchange);

    memmove(g_exchange, next, (size_t)g_exchange_len - cut);
    g_exchange_len = (uint16_t)(g_exchange_len - cut);
    g_exchange[g_exchange_len] = '\0';
    g_evidence_dropped = true;
    return true;
}

/* Appends one round after the ones already captured, and answers whether it fit
 * whole. A round that did not is rolled back with its predecessor intact: half a
 * message is not a message, and the request would be rejected. */
static bool capture_round(void)
{
    knot_core_t *c = &knot_core;
    const size_t cap = sizeof g_exchange - 1u;   /* one byte stays for the terminator */
    const size_t base = g_exchange_len;
    size_t used = base;

    /* The request pairs every tool message with the call it answers, so the
     * calls go in first and what is left is divided equally between the
     * answers: one long result must not silence the other three.
     *
     * Only the calls that were made go in. A slot the stream left unnamed is a
     * hole an index left, and replaying it would put a tool call with no name and
     * no id in the assistant message, which no endpoint can pair an answer to -
     * and is refused outright by one that validates the round. */
    const knot_call_t *live[KNOT_CALLS_MAX];
    int live_n = 0;

    for (uint8_t i = 0; i < c->n_calls; i++)
        if (c->calls[i].name[0] != '\0')
            live[live_n++] = &c->calls[i];

    used = cat(g_exchange, cap, used, ROUND_OPEN);

    for (int i = 0; i < live_n && used < cap; i++) {
        const knot_call_t *call = live[i];

        used = cat(g_exchange, cap, used, "%s{\"id\":\"", i ? "," : "");
        used = cat_escaped(g_exchange, cap, used, call->id, strlen(call->id));
        used = cat(g_exchange, cap, used, "\",\"type\":\"function\",\"function\":{\"name\":\"");
        used = cat_escaped(g_exchange, cap, used, call->name, strlen(call->name));
        used = cat(g_exchange, cap, used, "\",\"arguments\":\"");

        /* A call whose arguments were cut is answered with a refusal, and the
         * prefix it kept is not valid JSON. It is a string here, so this request
         * would still parse - but an endpoint that reads the string back refuses
         * the round, and the model is told nothing by half an argument list. */
        if (call->args_cut)
            used = cat(g_exchange, cap, used, "{}");
        else
            used = cat_escaped(g_exchange, cap, used, call->args, call->args_len);

        used = cat(g_exchange, cap, used, "\"}}");
    }

    if (live_n == 0)
        goto rollback;

    used = cat(g_exchange, cap, used, "]}");

    /* A message costs its id and its wrappers before any answer text does, and
     * what each answer needs is known before a byte is written: its escaped
     * result, or the sentence a failed one is given, plus its own frame. */
    const size_t head = used;
    const size_t room = cap - head;
    size_t need[KNOT_CALLS_MAX];
    size_t total = 0;

    for (int i = 0; i < live_n; i++) {
        const knot_call_t *call = live[i];

        need[i] = LEN(",{\"role\":\"tool\",\"tool_call_id\":\"") +
                  strlen(call->id) + LEN("\",\"content\":\"") + LEN("\"}");

        if (call->failed && call->result_len == 0)
            need[i] += LEN(FAILED_SILENT);
        else
            need[i] += knot_escape_len(call->result, call->result_len);

        /* The escaped copy reserves a byte for the terminator it never writes
         * into the wire, and `cat_escaped` reports "cut" when it fills its room
         * exactly - it cannot see that the source ended there. Two bytes of
         * slack keep an answer that exactly fits from being replaced by the
         * marker that says it did not. */
        need[i] += 2u;

        total += need[i];
    }

    /* A round whose bare messages do not fit cannot be carried at all; one whose
     * answers do not fit is carried with every answer cut in proportion. */
    if (total > room && room < (size_t)live_n * EXCHANGE_MESSAGE)
        goto rollback;

    size_t left = room;
    size_t left_need = total;

    for (int i = 0; i < live_n; i++) {
        const knot_call_t *call = live[i];
        const size_t before = used;
        size_t allow;

        if (total <= room) {
            allow = need[i];
        } else if (i + 1 == live_n) {
            allow = left;          /* the last takes what the others left */
        } else {
            allow = left_need ? left * need[i] / left_need : 0;

            /* Enough for the frame and the marker, or the message cannot be
             * written at all. */
            if (allow < EXCHANGE_MESSAGE)
                allow = EXCHANGE_MESSAGE;
            if (allow > left)
                allow = left;
        }

        size_t limit = used + allow;

        if (limit > cap)
            limit = cap;

        const size_t tail = limit - LEN("\"}");

        used = cat(g_exchange, limit, used, ",{\"role\":\"tool\",\"tool_call_id\":\"");
        used = cat_escaped(g_exchange, limit, used, call->id, strlen(call->id));
        used = cat(g_exchange, limit, used, "\",\"content\":\"");

        size_t body = used;

        /* A call that failed without a word would arrive as an empty answer,
         * which reads as a tool that found nothing. The console already says so
         * to a person at the cable; the model is the other reader of the same
         * fact and is told the same sentence. */
        if (call->failed && call->result_len == 0)
            used = cat(g_exchange, tail, used, FAILED_SILENT);
        else
            used = cat_escaped(g_exchange, tail, used, call->result, call->result_len);

        /* The marker replaces the tail of an answer that did not fit, so the
         * JSON stays whole and the model knows there was more. */
        if (used >= tail) {
            /* The result did not fit its share: roll the body back to where it
             * started and leave the marker instead. The marker is written at
             * `body` and the offset follows it - written without moving `used`,
             * the closing quote would land on top of it and the model would read
             * an empty result, which is the one thing this branch exists to
             * avoid. */
            used = cat(g_exchange, tail, body, " [...]");
        } else if (call->truncated) {
            used = cat(g_exchange, tail, used, " [...]");
        }

        used = cat(g_exchange, limit, used, "\"}");

        left -= used - before;
        left_need -= need[i];
    }

    g_exchange[used] = '\0';
    g_exchange_len = (uint16_t)used;
    return true;

rollback:
    g_exchange[base] = '\0';
    g_exchange_len = (uint16_t)base;
    return false;
}

/* One round of a turn's work, appended to the rounds before it. The buffer is
 * fixed, so room comes from dropping the oldest round: the round about to be
 * written is the one the next answer turns on. */
static void capture_exchange(void)
{
    bool named = false;

    /* A round the stream left unnamed is nothing to replay: a slot with no name
     * is a hole an index left, not a call. Sending it would be a round with no
     * calls in it, refused rather than read. */
    for (uint8_t i = 0; i < knot_core.n_calls && !named; i++)
        named = knot_core.calls[i].name[0] != '\0';

    if (!named)
        return;

    while (!capture_round()) {
        if (!drop_oldest_round()) {
            /* Even alone, this round is past what the buffer carries. */
            g_evidence_dropped = true;
            return;
        }
    }
}

/* Appends to the call's own answer, so a tool that stopped early keeps what it
 * had already said and the reason it stopped is read in the same message. */
static void call_note(knot_call_t *call, const char *text)
{
    size_t len = strlen(text);
    size_t room = KNOT_RESULT_MAX - call->result_len;

    if (len > room) {
        len = room;
        call->truncated = true;
    }
    memcpy(call->result + call->result_len, text, len);
    call->result_len = (uint16_t)(call->result_len + len);
    call->result[call->result_len] = '\0';
}

/* A line shaped like the receipt, whatever it says: the two words one starts
 * with, after any indent. */
static bool receipt_shaped(const char *line, size_t len)
{
    while (len > 0 && (*line == ' ' || *line == '\t')) {
        line++;
        len--;
    }
    return (len >= 8u && memcmp(line, "[called:", 8u) == 0) ||
           (len >= 9u && memcmp(line, "[refused:", 9u) == 0);
}

/* Drops the receipt lines a model writes into its own answer, claiming a call it
 * did not make. Nothing in the record marks a call, so a claimed receipt that
 * survived would be read back by every later turn as the board's own account
 * that a tool ran: the answer is the one place it cannot be left to stand.
 *
 * Returns whether it dropped anything, which is a question the turn asks before it
 * decides as well as here: a model that writes a receipt has already decided it
 * acted, and the answer that follows is about a glass it never read. */
static bool drop_false_receipts(char *answer, uint16_t *len)
{
    size_t used = 0;
    size_t at = 0;
    bool dropped = false;

    while (at < *len) {
        const char *line = answer + at;
        size_t n = 0;

        while (at + n < *len && line[n] != '\n')
            n++;

        size_t take = (at + n < *len) ? n + 1u : n;   /* the newline goes with it */

        if (receipt_shaped(line, n)) {
            dropped = true;
        } else {
            memmove(answer + used, line, take);
            used += take;
        }
        at += take;
    }

    while (used > 0 && (answer[used - 1] == '\n' || answer[used - 1] == ' ' ||
                        answer[used - 1] == '\t'))
        used--;
    answer[used] = '\0';   /* the say goes by the string, not by the length */
    *len = (uint16_t)used;

    if (dropped)
        knot_log(KNOT_LOG_DEBUG, "loop: answer wrote its own receipt; dropped");
    return dropped;
}

static void exec_step(void)
{
    knot_core_t *c = &knot_core;

    if (c->cur_call >= c->n_calls) {
        capture_exchange();
        enter(KNOT_STATE_ASSEMBLE);
        return;
    }

    knot_call_t *call = &c->calls[c->cur_call];

    /* A slot the stream never named is a hole an index left, not something the
     * model asked for. Refusing it would put a `no tool named ""` in front of the
     * next round for a call that was never made. */
    if (call->name[0] == '\0') {
        c->cur_call++;
        return;
    }

    const knot_tool_t *tool = knot_tools_find(call->name, strlen(call->name));

    if (!tool) {
        /* Told only that the call failed, the next round is a guess in the same
         * shape as the mistake. The names it could have chosen are what turns
         * that round into a correction, so the refusal carries them. */
        char wanted[KNOT_NAME_MAX + 1];
        char listed[KNOT_TOOL_LIST_MAX];
        char why[KNOT_RESULT_MAX];

        memcpy(wanted, call->name, sizeof wanted);
        wanted[sizeof wanted - 1] = '\0';
        knot_tools_names(listed, sizeof listed);

        int n = snprintf(why, sizeof why,
                         "no tool named \"%s\"; this board offers %s",
                         wanted, listed);
        if (n < 0)
            n = 0;
        call->result_len = (uint16_t)((size_t)n < sizeof why ? (size_t)n
                                                             : sizeof why - 1u);
        memcpy(call->result, why, call->result_len);
        call->result[call->result_len] = '\0';
        call->failed = true;
        if ((size_t)n >= sizeof why)
            call->truncated = true;
        /* The call failed, not the turn, and the cable says so with the call's
         * own row. `err` naming the turn means the turn was dropped: a listener
         * that left on it asked its next question into a turn that was still
         * running, and every question after that was refused `busy`. */
        knot_log(KNOT_LOG_WARN, "loop: tool %s: no such row", wanted);
        knot_wire_emit("tool", c->turn_id, why);
        c->cur_call++;
        return;
    }

    /* The turn reached for this row; the next round carries it even when the
     * table is wider than a request. */
    knot_tools_select_pin_tail(tool->name);

    if (call->args_cut) {
        call_note(call, ARGS_CUT);
        call->failed = true;
        knot_log(KNOT_LOG_WARN, "loop: tool %s refused: the arguments were cut", tool->name);
        knot_wire_emit("tool", c->turn_id,
                       "refused: the arguments were cut at the response limit\n");
        c->cur_call++;
        return;
    }

    /* A stream that ended in the middle of an argument leaves a prefix that the
     * lenient reader still parses. Running it would carry out a different call
     * - half a file written, half a path searched - and answer as though the
     * whole one had been made. A call with no arguments is a tool that takes
     * none; only a non-empty object is checked. */
    if (call->args_len > 0 &&
        !knot_json_object_whole(call->args, call->args_len)) {
        call_note(call, " (the arguments were not a complete JSON object, so "
                        "nothing was done)");
        call->failed = true;
        knot_log(KNOT_LOG_WARN, "loop: tool %s refused: the arguments were not one object",
                 tool->name);
        knot_wire_emit("tool", c->turn_id,
                       "refused: the arguments were not a complete JSON object\n");
        c->cur_call++;
        return;
    }

    knot_args_t args = { call->args, call->args_len };
    knot_tool_rc_t rc;

    /* The sink is the call record itself, so what the tool says is what the
     * exchange will carry - and it is set here rather than looked up inside
     * `knot_tool_emit`, which would tie a tool to the turn that is running. */
    knot_tools_sink(call->result, KNOT_RESULT_MAX, &call->result_len,
                    &call->truncated, c->turn_id);

    if (!call->started) {
        call->started = true;
        g_turn_tools++;
        g_call_start = knot_time_mono_ms();
        /* Which tool a turn chose is not on the cable otherwise: the state names
         * say `execute`, never which call it was, so a coverage run could not
         * tell a tool that ran from one the model described having run. The
         * arguments are published through `knot_tools_redact`: a credential the
         * model was handed is not the board's to repeat. */
        char shown[256];
        size_t shown_len = knot_tools_redact(call->args, call->args_len, shown,
                                             sizeof shown);

        knot_log(KNOT_LOG_DEBUG, "loop: call %s %.*s", tool->name,
                 (int)(shown_len > 160 ? 160 : shown_len), shown);
        rc = tool->start(&args, call);
    } else {
        rc = tool->poll ? tool->poll(call) : KNOT_TOOL_DONE;
    }

    knot_tools_sink(NULL, 0, NULL, NULL, NULL);

    if (rc == KNOT_TOOL_RUNNING) {
        /* A tool past its deadline is a tool that failed slowly, and the turn is
         * not the thing to spend on it: what it said so far stays in its own
         * result and the note after it is what the model reads, so it can say
         * what happened instead of the device going quiet. */
        if (knot_time_mono_ms() - g_call_start < KNOT_TOOL_DEADLINE_MS)
            return;

        knot_log(KNOT_LOG_WARN, "loop: tool %s still running after %u ms", tool->name,
                 (unsigned)(knot_time_mono_ms() - g_call_start));
        call_note(call, " (the tool did not finish in time)");
        call->failed = true;
    } else if (rc == KNOT_TOOL_FAILED) {
        call->failed = true;
    }
    c->cur_call++;

    /* A failed call's reason is part of the diagnosis, not just a byte count.
     * Keep it on one bounded log line; successful results still belong to the
     * turn and are not duplicated here. */
    if (call->failed) {
        char reason[161];
        size_t n = call->result_len < sizeof reason - 1u
                       ? call->result_len : sizeof reason - 1u;

        for (size_t i = 0; i < n; i++) {
            const char ch = call->result[i];
            reason[i] = ch == '\r' || ch == '\n' || ch == '\t' ? ' ' : ch;
        }
        reason[n] = '\0';
        knot_log(KNOT_LOG_WARN, "loop: tool %s failed, %u B in %u ms: %s", tool->name,
                 (unsigned)call->result_len,
                 (unsigned)(knot_time_mono_ms() - g_call_start), reason);
    } else {
        knot_log(KNOT_LOG_DEBUG, "loop: tool %s done, %u B in %u ms", tool->name,
                 (unsigned)call->result_len,
                 (unsigned)(knot_time_mono_ms() - g_call_start));
    }

    /* The stop waited for this boundary: nothing is mid-flight now. */
    if (g_cancel)
        cancel_turn();
}

/* ---- the turn ---- */

/* Whether a run of words carries one. A body that arrived with only spacing is
 * the same nothing as one that arrived empty, and both would otherwise be
 * committed as a turn the person can read: a blank line that the next prompt
 * quotes back as something the board said. */
static bool has_words(const char *s, uint16_t len)
{
    for (uint16_t i = 0; i < len; i++) {
        char ch = s[i];

        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n')
            return true;
    }
    return false;
}

static bool answer_blank(const knot_core_t *c)
{
    return !has_words(c->answer, c->answer_len);
}

/* A round that yields to a call is the model thinking aloud: it wrote about a
 * glass it had not read yet, and the call is how it went to read it. The answer
 * is what the last round said, after the last result. What came before is kept
 * only when the last round said nothing, so a model that narrates its way to a
 * silent ending still leaves the person the words it wrote. */
static void keep_last_round(knot_core_t *c)
{
    uint16_t from = c->round_start;

    if (from == 0 || from >= c->answer_len ||
        !has_words(c->answer + from, c->answer_len - from))
        return;

    uint16_t n = c->answer_len - from;

    memmove(c->answer, c->answer + from, n);
    c->answer_len = n;
}

static void decide(void)
{
    knot_core_t *c = &knot_core;

    if (c->cut_by_length) {
        fail(KNOT_FAIL_INTERNAL, "finish_reason length: arguments may be cut");
        return;
    }

    /* A receipt the board did not write is the model deciding it acted. Asking it
     * once more costs one request; committing the answer costs a turn that reports
     * a glass nobody looked at, and every later turn reads that as the record.
     *
     * An empty answer is not that: nothing came back to answer from, and the same
     * request asked again is the cheaper repair, so a wordless turn falls through
     * to the retry below instead of buying a second prompt. */
    const bool claimed = c->mode == KNOT_MODE_TURN && c->n_calls == 0 &&
                         drop_false_receipts(c->answer, &c->answer_len);
    /* A glass sentence answered with no call is the same record as a forged
     * receipt: the next turn will read it as something the board did. */
    const bool uncalled = c->mode == KNOT_MODE_TURN && c->n_calls == 0 &&
                          c->rounds == 0 &&
                          knot_page_needs_a_call(c->question, c->question_len,
                                                 c->answer, c->answer_len);

    /* The stream was fed the text before a false claim was removed.
     * What remains is spoken whole. A second answer is the one the person
     * hears: dropping it here would throw away the reply the nudge asked for. */
    if (claimed || (uncalled && !g_tool_nudge))
        knot_voice_drop();

    if (c->mode == KNOT_MODE_TURN && c->n_calls == 0 && c->rounds == 0 &&
        !g_tool_nudge && (claimed || uncalled)) {
        /* The words are a row in the next request, not a wire field: a
         * reasoning endpoint refuses `tool_choice` outright. */
        knot_log(KNOT_LOG_INFO, "ask: no call, asking once more");
        g_tool_nudge = true;
        c->answer_len = 0;
        c->cut_by_length = false;
        c->sse.len = 0;
        c->sse.discard = false;

        /* Those words were a first step, not an answer: the panel and the cable
         * are told to forget them before the second step streams over them. */
        knot_wire_emit("drop", c->turn_id, "");
        knot_voice_drop();
        voice_reset();

        enter(KNOT_STATE_ASSEMBLE);
        return;
    }
    /* A condensation and a close are asked for prose, not for calls: a stream
     * that names one anyway is not a turn reaching its cap, and acting on it
     * would put a tool round inside a fold. */
    if (c->n_calls > 0 && c->mode == KNOT_MODE_TURN) {
        if (c->rounds >= c->cfg.max_tool_rounds) {
            /* The round cap is a promise about this board, not a sentence on the
             * question. The rounds are spent, so the next request goes out with
             * no tool table and the model answers from what it has already read:
             * one more exchange, which the person waits for, instead of a turn
             * whose whole evidence is thrown away. The flag is what keeps the
             * second answer from being forced forever - a model that calls
             * anyway, after a request that offered nothing to call, has failed
             * the round rather than reached its cap. */
            if (!g_force_answer) {
                g_force_answer = true;
                c->n_calls = 0;
                c->cur_call = 0;

                knot_log(KNOT_LOG_WARN,
                         "loop: turn %s: tool rounds spent; answering without tools",
                         c->turn_id);
                knot_wire_emit("drop", c->turn_id, "");
                knot_voice_drop();
                voice_reset();
                enter(KNOT_STATE_ASSEMBLE);
                return;
            }

            fail(KNOT_FAIL_STEPS, "tool rounds exhausted");
            return;
        }
        c->rounds++;
        c->cur_call = 0;
        knot_voice_drop();
        voice_reset();
        enter(KNOT_STATE_EXECUTE);
        return;
    }

    /* A 200 is the peer saying it answered, and an answer with no words in it is
     * not one: the person asked a question and would watch an empty screen while
     * the volume took a turn that says nothing - which the next prompt then
     * quotes back as the board's own reply. A gateway that answers junk lands
     * here too, because a body no frame survived in is the same nothing. The
     * question stays held, so an ask with no words is this question asked
     * again. */
    if (c->mode == KNOT_MODE_TURN && answer_blank(c)) {
        fail(KNOT_FAIL_EMPTY, "no words: the answer was empty");
        return;
    }

    enter(KNOT_STATE_COMMIT);
}

/* A value the board holds as a secret never reaches a record. A summary and a
 * resume are re-sent on every prompt after they are written, so a model that
 * repeated a credential would otherwise keep it on the volume for good - and the
 * text is logged on the way in, which is the second publication. The provider
 * key travels in `auth` as `Bearer <key>`.
 *
 * Values shorter than eight bytes are not used as needles: one would match
 * inside ordinary words and the record would come back unreadable. */
static uint16_t scrub_secret(char *text, uint16_t len)
{
    static const char PREFIX[] = "Bearer ";
    const char *key = knot_core.cfg.auth;

    if (strncmp(key, PREFIX, sizeof PREFIX - 1) != 0)
        return len;

    key += sizeof PREFIX - 1;

    size_t key_len = strlen(key);

    if (key_len < 8)
        return len;

    size_t read = 0;
    size_t write = 0;

    while (read < len) {
        if (read + key_len <= len && memcmp(text + read, key, key_len) == 0) {
            text[write++] = '*';
            text[write++] = '*';
            text[write++] = '*';
            read += key_len;
            continue;
        }
        text[write++] = text[read++];
    }

    text[write] = '\0';             /* the record is logged as a string */
    return (uint16_t)write;
}

/* A summary or a resume is at most `KNOT_SUMMARY_MAX` bytes, and the cut lands
 * on a character edge: a half character in the seed is sent back as text on every
 * prompt of the next session, and the endpoint refuses the whole request.
 * `wanted` answers what the condenser actually wrote, so the caller can say that
 * the node is full instead of logging the cap as if it were the whole answer. */
static uint16_t summary_bytes(uint16_t *wanted)
{
    knot_core_t *c = &knot_core;

    *wanted = c->answer_len;

    uint16_t len = c->answer_len > KNOT_SUMMARY_MAX ? KNOT_SUMMARY_MAX
                                                    : c->answer_len;

    return (uint16_t)knot_text_whole(c->answer, len);
}

/* The condensation becomes a record, and the turns it absorbed stop being the
 * window's business. The originals stay: the index only moves its floor. */
static void commit_summary(void)
{
    knot_core_t *c = &knot_core;

    /* The fold this request was for is taken, whatever the band turns out to
     * be: a failed one is not retried until a new turn is written. */
    g_fold_asked = false;

    c->answer_len = scrub_secret(c->answer, c->answer_len);

    uint16_t wanted = 0;
    uint16_t len = summary_bytes(&wanted);

    /* A node is what the prompt carries in place of the band. With nothing to
     * carry, the fold has not happened: the turns stay where they are and the
     * next turn tries again, rather than a record that stands for nothing costing
     * a slot in every prompt that follows. */
    if (len == 0) {
        knot_log(KNOT_LOG_WARN,
                 "summary: the condensation said nothing over %u turns; the "
                 "window stays", (unsigned)c->summary_span);
        turn_stats("fold");
        reset_exchange();

        if (c->has_question && c->turn_pending)
            begin_held_turn();
        if (!c->has_question)
            g_turn_start = 0;
        enter(c->has_question ? KNOT_STATE_ASSEMBLE : KNOT_STATE_IDLE);
        return;
    }

    char file[KNOT_SESSION_NAME_MAX + 1];
    knot_write_t wrote = knot_memory_fold(c->answer, len, c->summary_span, wanted,
                                          file, sizeof file);

    if (wrote != KNOT_WRITE_OK) {
        knot_log(KNOT_LOG_WARN, "loop: summary append failed; turns stay in the window");
    } else {
        if (wanted > len)
            knot_log(KNOT_LOG_WARN, "loop: seed cut: %u of %u bytes",
                     (unsigned)len, (unsigned)wanted);
        /* A node is what the prompt will carry in place of these turns, so a
         * condensation of a few bytes replaces a band with nothing. The band is
         * still on the volume and the turns are still indexed, but the person
         * reading the log should see that the memory got thinner rather than
         * fuller. */
        if (len < CONDENSE_MIN)
            knot_log(KNOT_LOG_WARN,
                     "loop: condensation is %u bytes for %u turns; the band stays "
                     "reachable, the node carries almost nothing",
                     (unsigned)len, (unsigned)c->summary_span);
        knot_log(KNOT_LOG_INFO, "loop: remembered %u bytes over %u turns%s%s",
                 (unsigned)len, (unsigned)c->summary_span,
                 file[0] ? ", kept in " : "", file);
        knot_log(KNOT_LOG_INFO, "%s", c->answer);
    }

    turn_stats("fold");
    reset_exchange();
    /* A fold taken from idle had no question behind it, and the clock it was
     * given ends with it: the next question starts its own ceiling. */
    if (!c->has_question)
        g_turn_start = 0;
    enter(KNOT_STATE_IDLE);
}

/* A close is a turn that does not speak. Its answer becomes the resume the next
 * session starts from, and the window it covered stops being anyone's - which
 * is what makes a boundary cost bytes rather than turns. */
static void commit_close(void)
{
    knot_core_t *c = &knot_core;

    /* A seal takes over the whole window, so a fold that was owed it is moot:
     * what the fold would have written as a node is what the resume now covers. */
    g_fold_asked = false;

    c->answer_len = scrub_secret(c->answer, c->answer_len);

    uint16_t wanted = 0;
    uint16_t len = summary_bytes(&wanted);
    char file[KNOT_SESSION_NAME_MAX + 1];

    knot_write_t wrote = knot_memory_seal(c->answer, len, c->summary_span, wanted,
                                          file, sizeof file);

    /* Sealing empties the window and the resume is the only thing that crosses
     * it, so a seal that carries nothing is a refusal rather than a boundary: the
     * session stays open and the turns stay reachable. */
    if (wrote == KNOT_WRITE_UNCOVERED || wrote == KNOT_WRITE_EMPTY) {
        knot_log(KNOT_LOG_WARN,
                 "close: the resume says nothing about the turns it covers "
                 "(%u bytes); the session stays open", (unsigned)len);
        knot_log(KNOT_LOG_WARN, "%s", c->answer);
        g_close_failed = true;
    } else if (wrote != KNOT_WRITE_OK) {
        knot_log(KNOT_LOG_WARN, "loop: session close failed; the window stays open");
        g_close_failed = true;
    } else {
        if (wanted > len)
            knot_log(KNOT_LOG_WARN, "loop: seed cut: %u of %u bytes",
                     (unsigned)len, (unsigned)wanted);
        knot_log(KNOT_LOG_INFO, "loop: session %lu sealed: %u bytes%s%s",
                 (unsigned long)knot_memory_epoch(), (unsigned)len,
                 file[0] ? ", kept in " : "", file);
        knot_log(KNOT_LOG_INFO, "%s", c->answer);

        /* The new session has not answered anything yet, so there is no silence
         * to measure from until it does. */
        g_turn_ended = 0;
    }

    turn_stats("close");
    reset_exchange();

    /* A question that arrived while the seal held the wire was held without a
     * turn of its own; this is where the boundary ends and its turn begins. The
     * id and the clock are taken here, not where the words arrived, because
     * taking them there would have truncated the answer the seal was writing. */
    if (c->turn_pending)
        begin_held_turn();

    /* The question that tripped the boundary is still owed an answer, and it is
     * now the first question of the session that just opened. A boundary nobody
     * asked a question behind ends the clock with it. */
    if (!c->has_question)
        g_turn_start = 0;
    enter(c->has_question ? KNOT_STATE_ASSEMBLE : KNOT_STATE_IDLE);
}

static void commit(void)
{
    knot_core_t *c = &knot_core;
    const bool canvas = knot_app_is_canvas();

    /* A turn, a band and a resume all go back into a prompt, so all three are
     * prose: a call envelope the wire never carried reads on every later prompt
     * as something this board did. */
    uint16_t prose = (uint16_t)knot_text_prose(c->answer, c->answer_len);
    bool speak_stream = false;

    /* An envelope is not part of what was fed. Drop the stream before the
     * cut so the block that remains is spoken whole. The canvas never speaks,
     * so it has no stream to drop. */
    if (!canvas && knot_voice_streaming() && prose != c->answer_len)
        knot_voice_drop();

    if (prose < c->answer_len) {
        knot_log(KNOT_LOG_WARN,
                 "%s: a call envelope the wire did not carry; %u bytes kept",
                 c->mode == KNOT_MODE_TURN ? "turn" : "condensation",
                 (unsigned)prose);
        c->answer_len = prose;
    }

    /* What is left of a turn matters: a model that wrote only a call has not
     * answered, and an empty turn is the failure that says so. A condensation
     * decides for itself below, because its window is still the person's. */
    if (c->mode == KNOT_MODE_TURN && answer_blank(c)) {
        fail(KNOT_FAIL_EMPTY, "no words: the answer was only a call envelope");
        return;
    }

    if (c->mode == KNOT_MODE_SUMMARY) {
        commit_summary();
        return;
    }
    if (c->mode == KNOT_MODE_CLOSE) {
        commit_close();
        return;
    }

    keep_last_round(c);

    /* Read once: the greeting is the one turn the panel shows and the journal
     * does not keep - it is the board saying hello, not a conversation. The
     * canvas has none of this: it shows the answer and says nothing. */
    const bool greet = g_greet;
    if (!canvas) {
        if (greet) {
            /* The greeting is text: whatever the stream already fed the speaker
             * is taken back, and none of it is spoken. */
            knot_voice_drop();
        } else if (drop_false_receipts(c->answer, &c->answer_len))
            knot_voice_drop();
        else if (knot_voice_streaming())
            speak_stream = knot_voice_finish(g_said_len);
    }

    /* The say span is read before the strip, because the strip moves the detail
     * up over the tag and the offsets no longer hold. */
    size_t say_start = 0;
    size_t say_len = 0;
    knot_text_say_span(c->answer, c->answer_len, &say_start, &say_len);

    /* The same words, said out loud - only the say, and only when the stream
     * did not already carry it. The queue is copied here because `reset_turn`
     * below is about to take the buffer away. */
    if (!canvas && !greet && !knot_voice_chosen() && !speak_stream)
        (void)knot_voice_say(c->answer + say_start, say_len);

    /* The panel and the page see the answer without the tag; the glass also
     * learns which run of it the speaker reads, because the strip is the only
     * place that fact survives and the frame that follows carries the words
     * alone. A greeting and a canvas turn are shown and never spoken, so
     * neither marks a run the speaker does not say. */
    size_t said_at = 0;
    size_t said_len = 0;
    c->answer_len = (uint16_t)knot_text_say_strip_marked(c->answer, c->answer_len,
                                                         &said_at, &said_len);

    const bool spoken = !greet && !canvas;
    knot_view_say_mark(spoken ? said_at : 0, spoken ? said_len : 0);
    knot_wire_emit("say", c->turn_id, c->answer);

    /* The empty row ends the answer, the way `view` and `tool` end theirs: a
     * reader stops there instead of guessing how many chunks an answer took.
     * It leaves before the append, so a host learns the words are whole without
     * being made to wait on the flash. */
    knot_wire_emit("say", c->turn_id, "");

    /* A photograph's turn is the moment the photograph becomes a fact: the
     * agent answered the question that carried it, so its answer is filed in
     * the card's index and in the journal as the visual memory a later recall
     * finds. The held path is cleared here too - the photograph is no longer
     * temporary, and the next press has nothing to replace. A photograph
     * captured but never asked about is not here, because no turn answered it.
     * The canvas takes no photographs. */
    if (!canvas && c->answer_len && strncmp(g_image_path, "photos/", 7) == 0) {
        (void)knot_vision_photo_index_add(g_image_path, c->answer);
        knot_vision_photo_remember(g_image_path, KNOT_VISION_PHOTO_SNAP,
                                   c->answer);
        g_pending_photo[0] = '\0';
    }

    /* Unless this turn chose its words, `voice say` already queued them and
     * speaking the answer on top would say two things at once. The answer still
     * leaves as text, because a screen is not a mouth - only the voice is
     * decided, and only for this turn. */
    if (!canvas)
        knot_voice_unchoose();

    /* The greeting is the model's own sentence and the ordinary answer row
     * already shows it; only the voice is skipped. A canvas turn is not a turn
     * of the conversation: the picture is the record, so nothing is written to
     * the journal. */
    if (!canvas && !greet && c->question_len > 0) {
        /* The glass already shows the short ask, and the voice has the answer.
         * A photograph's file is the one extra the journal keeps, so the next
         * turn can hand that path to an upload. */
        const char *q = c->question;
        uint16_t qn = c->question_len;
        char filed[192];

        if (strncmp(g_image_path, "photos/", 7) == 0) {
            size_t n = knot_vision_photo_record(c->question, g_image_path,
                                         filed, sizeof filed);

            if (n > 0 && n <= 0xFFFFu) {
                q = filed;
                qn = (uint16_t)n;
            }
        }

        if (knot_memory_turn(q, qn, c->answer, c->answer_len))
            g_close_failed = false;   /* new material: a seal is worth trying */
        else
            knot_log(KNOT_LOG_WARN, "loop: turn not kept; the journal refused it");
    }

    g_turn_ended = knot_time_mono_ms();
    g_greet = false;

    /* A seal the model asked for is taken here: after its answer is out and
     * written, because the boundary belongs to the state machine and the turn it
     * crosses must be whole first. The canvas never seals. */
    bool seal = g_seal_asked;

    /* The turn is whole here: the words left, the record is written and the
     * clock is still the turn's. */
    turn_stats(NULL);
    turn_snapshot("ok", NULL, NULL);

    reset_turn();

    /* A canvas turn is one spent instruction: it drops the page's engagement,
     * so the microphone does not stay open and the next instruction wants the
     * A key again. The handover a page switch carried in is the one turn that
     * may follow straight away, and it re-engages on its own. */
    if (canvas)
        knot_canvas_voice_disengage();

    /* `reset_turn` clears the person's request too, so this sets it again
     * deliberately: the model asked for a boundary nobody is waiting behind.
     * The boundary is taken from `idle`, like one a person asked for, so the
     * cable sees the turn that asked for it close before the seal's own request
     * begins. */
    if (seal)
        g_close_asked = true;

    enter(KNOT_STATE_IDLE);
}

static void idle(void)
{
    knot_core_t *c = &knot_core;
    const bool agent = knot_app_is_agent();
    const bool canvas = knot_app_is_canvas();
    /* The agenda runs a turn too: its A key invites an ordinary chat, and that
     * question takes the wire the way the agent's does. It has none of the
     * agent's housekeeping - no window to bound, no fold - so it is let through
     * to the agent's turn start below rather than given its own branch. */
    const bool agenda = knot_app_is_agenda();
    /* The app may be up before the station has an address. Local work (the
     * panel, the card, a key) does not wait for it; every request on the wire
     * does. The board polls the radio on its own step. */
    const bool net_up = knot_board_net_up();

    /* A link that just dropped strands the recognizer's socket: with net_up
     * false the loop no longer polls it, so its own auto-reconnect would keep
     * redialing a dead network. Close it on the falling edge. */
    if (g_was_net_up && !net_up)
        knot_asr_interrupt();
    g_was_net_up = net_up;

    /* The canvas's handover is a sentence that already arrived: it takes the
     * wire the way a question does, and it is not made to wait behind a
     * microphone the page just opened. */
    size_t handover_len = 0;
    const char *handover =
        canvas ? knot_app_input(&handover_len) : NULL;

    /* A silence that has elapsed is a boundary the board takes by itself, and it
     * outranks a listening microphone and a speaking answer: it is decided before
     * the speech work and takes the same branch a close a person asked for takes.
     * Decided after that work, it never ran at all on a board whose ear was open -
     * the busy return came first, and the boundary waited for a quiet the board
     * was using. The canvas never seals: it has no window to bound. */
    if (agent && !dialogue_listening() && !c->has_question && !g_close_asked &&
        !c->retry_at && !g_close_failed && !knot_wire_page_busy() &&
        knot_window_turns() > 0 &&
        session_silent())
        g_close_asked = true;

    /* The wire has one owner at a time. A question, a boundary or a retry
     * takes it from the ear before anything else speaks. While none of those
     * is waiting, the between-turn work runs in this order: the answer being
     * spoken, the recognizer, the sentence it produced, the meeting's own
     * take, then a reading that has no identity. A reading that leaves a
     * question is taken up on the next step, so this one does not build a
     * prompt in the same breath. A page that is not a turn-runner keeps its
     * own microphone; a question is not a reason to close that session. The
     * canvas runs turns, so its question takes the wire the way the agent's
     * does. */
    if ((agent || canvas || agenda) &&
        (c->has_question || g_close_asked || c->retry_at ||
         (handover && handover_len > 0))) {
        knot_voice_interrupt();
        knot_asr_interrupt();
    } else if (net_up) {
        knot_voice_poll();
        knot_asr_poll();
        knot_intake_poll();
        knot_meeting_poll();
        knot_transform_poll();
        knot_translate_poll();
        const bool had_question = c->has_question;
        knot_wire_page_poll();
        if (!agent && !canvas && !agenda)
            return;
        if (!had_question && c->has_question)
            return;
        if (agent) {
            /* The settings page's connection test: one minimal request, and
             * only while nothing else is on the wire. */
            knot_probe_poll();
        }

        if (knot_voice_busy())
            return;

        if (knot_asr_busy())
            return;

        if (knot_transform_busy())
            return;
    }

    /* The canvas is a turn with no housekeeping behind it: no picture to
     * describe, no schedule, no retry, no fold. Its handover - the sentence a
     * page switch carried in - becomes its first question, and a question that
     * followed starts a turn the same way the agent's does. */
    if (canvas) {
        if (handover && handover_len > 0 && !c->has_question && net_up) {
            /* The handover is one sentence, read once. It is cleared only when
             * it actually opened a turn - a wire that is still busy keeps the
             * sentence for the next step, rather than dropping the person's
             * first words on a page they just reached. */
            if (knot_wire_ask_held(handover, handover_len))
                knot_app_input_clear();
            else
                knot_log(KNOT_LOG_WARN, "canvas: the handover did not open");
            return;
        }

        if (c->has_question && net_up) {
            if (c->turn_pending)
                begin_held_turn();
            if (g_turn_start == 0) {
                g_turn_start = knot_time_mono_ms();
                turn_stats_reset();
            }
            enter(KNOT_STATE_ASSEMBLE);
        }

        /* The page listens for a follow-up once a turn has engaged it. A cold
         * page keeps the microphone shut, so the room's noise cannot open a
         * turn; the intake also refuses a sentence that arrives before that
         * first turn. */
        if (knot_canvas_wants_voice())
            (void)knot_rec_enable(true);
        return;
    }

    /* Translate and meeting stay here. A turn, a lookup and a scheduled call
     * are the agent's, and they take the same wire the app is using. The agenda
     * runs its invited turn on the agent's path too: it has no window and no
     * fold, but the question takes the wire and the tool table the same way. */
    if (!agent && !agenda)
        return;

    /* A picture that came with the question is described before anything else
     * takes the wire, and before the prompt is built around its text. */
    if (c->has_question && !image_ready())
        return;

    /* The schedule runs here and nowhere else: between turns is the only moment
     * the core is free of a question. A tool it started is finished before one is
     * taken up, because two tools in flight at once is what the sink and every
     * tool's own static state cannot carry. */
    if (net_up && knot_beat_poll())
        return;

    /* An attempt that failed in a way that could end differently waits here, and
     * then takes the question back as its own: the words the person said are the
     * ones being retried, so nothing is asked of them. A question newer than the
     * attempt cancels it - waiting out a retry while somebody is asking something
     * else is the board serving the failure rather than the person. */
    if (c->retry_at) {
        if (c->has_question) {
            /* A newer question is not the failed one retried: the counters and
             * the forced-answer flag belong to the turn that ended. */
            c->retry_at = 0;
            c->attempts = 0;
            g_force_answer = false;
            /* The failed turn's clock and reading belong to it, not to the
             * question that replaced it. */
            g_turn_start = 0;
        } else if (knot_time_mono_ms() < c->retry_at) {
            return;
        } else {
            c->retry_at = 0;
            c->has_question = c->question_held;
            c->question_held = false;
        }
    }

    /* A fold a turn owed. No question is waiting, so this is the moment it costs
     * nobody anything: a question that arrives while it runs is held and
     * answered from the session the fold leaves behind. */
    if (!c->has_question && !g_close_asked && g_fold_asked) {
        c->mode = KNOT_MODE_SUMMARY;
        turn_stats_reset();
        g_turn_start = knot_time_mono_ms();
        enter(KNOT_STATE_ASSEMBLE);
        return;
    }

    /* A question, or a boundary a person asked for. Both start a turn; the
     * second is a turn that will not speak. */
    if ((c->has_question || g_close_asked) && net_up) {
        /* Words that arrived while a boundary held the wire have no turn of
         * their own yet: the id and the counters are taken here, where the
         * boundary has ended. */
        if (c->turn_pending)
            begin_held_turn();

        /* A retry keeps the clock the question was taken up with; a new turn
         * starts one, and a new reading. A retry is the same turn, so its
         * attempts stay in the same request count. */
        if (g_turn_start == 0) {
            g_turn_start = knot_time_mono_ms();
            turn_stats_reset();
        }
        enter(KNOT_STATE_ASSEMBLE);
    }
}

uint32_t knot_turn_elapsed_ms(void)
{
    if (g_turn_start == 0)
        return 0;
    if (knot_core.state == KNOT_STATE_IDLE && !knot_core.has_question)
        return 0;
    return knot_time_mono_ms() - g_turn_start;
}

void knot_agent_status(knot_agent_status_t *out)
{
    if (!out)
        return;

    knot_core_t *c = &knot_core;
    uint32_t now = knot_time_mono_ms();
    const char *phase = "idle";

    memset(out, 0, sizeof *out);
    snprintf(out->state, sizeof out->state, "%s", knot_state_name(c->state));
    snprintf(out->mode, sizeof out->mode, "%s",
             c->mode == KNOT_MODE_SUMMARY ? "fold" :
             c->mode == KNOT_MODE_CLOSE ? "close" : "turn");
    snprintf(out->model, sizeof out->model, "%s", c->cfg.model ? c->cfg.model : "");
    out->busy = knot_turn_busy() || g_turn_start != 0 || c->retry_at != 0;
    /* The failure is a fact of the turn in flight. Once the board is idle the
     * last turn's own copy (`last`) carries it, and a stale code here would read
     * as "still failing" when nothing is running. */
    if (out->busy) {
        snprintf(out->error_code, sizeof out->error_code, "%s", g_turn_error_code);
        snprintf(out->error, sizeof out->error, "%s", g_turn_error);
    }
    out->elapsed_ms = out->busy && g_turn_start ? now - g_turn_start : 0;
    out->retry_in_ms = c->retry_at > now ? c->retry_at - now : 0;
    out->prompt_bytes = g_prompt_bytes;
    out->requests = g_turn_requests;
    out->rounds = c->rounds;
    out->tools = g_turn_tools;
    out->attempts = c->attempts;
    out->last = g_last_turn;
    out->journal = g_agent_journal;
    if (out->last.result[0] == '\0')
        snprintf(out->last.result, sizeof out->last.result, "none");

    if (c->retry_at) {
        phase = "retry wait";
    } else if (c->state != KNOT_STATE_IDLE && c->mode == KNOT_MODE_SUMMARY) {
        phase = "folding context";
    } else if (c->state != KNOT_STATE_IDLE && c->mode == KNOT_MODE_CLOSE) {
        phase = "closing session";
    } else {
        switch (c->state) {
        case KNOT_STATE_IDLE:      phase = c->has_question ? "queued" : "idle"; break;
        case KNOT_STATE_ASSEMBLE:  phase = "assembling prompt"; break;
        case KNOT_STATE_REQUEST:   phase = "opening request"; break;
        case KNOT_STATE_STREAMING: phase = c->answer_len ? "streaming" : "waiting for model"; break;
        case KNOT_STATE_DECIDE:    phase = "reading response"; break;
        case KNOT_STATE_EXECUTE:   phase = "running tool"; break;
        case KNOT_STATE_COMMIT:    phase = "saving turn"; break;
        }
    }
    snprintf(out->phase, sizeof out->phase, "%s", phase);

    if (c->state == KNOT_STATE_EXECUTE && c->cur_call < c->n_calls)
        snprintf(out->tool, sizeof out->tool, "%s", c->calls[c->cur_call].name);
}

void knot_loop_advance(void)
{
    knot_core.steps++;
    knot_session_pump();           /* the link drains every step, not only between turns */
    if (!knot_tts_task_on())
        knot_tts_poll();           /* the host; the board's own task drains it */
    knot_app_poll();           /* a key's page, once a turn is out of the way */
    knot_vision_photo_poll();         /* the photo key: a sensor, a card, one turn */

    /* A stop is taken between states, never inside one. `STREAMING` can be
     * stopped on demand because the transport has a cancel of its own; `EXECUTE`
     * cannot, because a tool is mid-flight there and the check waits for the
     * poll it is in, bounded by the tool's own deadline. */
    if (g_cancel && knot_core.state != KNOT_STATE_EXECUTE) {
        if (knot_core.state == KNOT_STATE_STREAMING)
            knot_net_cancel();
        cancel_turn();
        return;
    }

    /* The turn's own ceiling, taken at the same boundary a stop is: a tool
     * mid-flight is never interrupted, and everything else can be. The request
     * in the wire is cancelled first for the reason a stop cancels it — the
     * answer to it is no longer wanted, and leaving it open would hold the
     * transport for the turn that comes next. */
    if (turn_past_ceiling() && knot_core.state != KNOT_STATE_EXECUTE) {
        if (knot_core.state == KNOT_STATE_REQUEST ||
            knot_core.state == KNOT_STATE_STREAMING || g_image_open)
            knot_net_cancel();
        if (g_image_open)
            knot_vision_abandon();
        g_image_open = false;
        fail(KNOT_FAIL_SLOW, "no answer: the turn ran past its ceiling");
        return;
    }

    switch (knot_core.state) {
    case KNOT_STATE_IDLE:      idle();     break;
    case KNOT_STATE_ASSEMBLE:  assemble(); break;
    case KNOT_STATE_REQUEST:   request();  break;
    case KNOT_STATE_STREAMING: stream();   break;
    case KNOT_STATE_DECIDE:    decide();   break;
    case KNOT_STATE_EXECUTE:   exec_step(); break;
    case KNOT_STATE_COMMIT:    commit();   break;
    }

    /* SPEAKER is the spoken answer: taken while the speech transport is
     * carrying an utterance, given back when it drains. The one busy edge
     * covers every entrance (the answer, a call's words, a stream) and every
     * exit (finish, drop, interrupt, stop), wherever a poll or an interrupt
     * moved it this step. */
    {
        const bool busy = knot_voice_busy();

        if (busy && g_speak_res.mask == 0)
            res_take(&g_speak_res, knot_app_name(), KNOT_RES_SPEAKER);
        else if (!busy && g_speak_res.mask != 0)
            res_give(&g_speak_res);
    }
}
