#include "knot_internal.h"

#include "bus/bus.h"
#include "channel/channel.h"
#include "knot/session.h"
#include "knot/app.h"
#include "knot/canvasapp.h"
#include "knot/meeting.h"
#include "knot/settings.h"
#include "knot/transform.h"
#include "knot/view.h"
#include "asr/asr.h"
#include "voice/voice.h"
#include "text/text.h"

#include <stdio.h>
#include <string.h>

#ifndef KNOT_SPEECH
#define KNOT_SPEECH 1
#endif

/* The session: what a turn is, and the words that open and end one.
 *
 * Which face carried a line, and how a frame reaches the faces it should reach,
 * is `channel.h`. What is left here is the layer a person is talking to: `ask`
 * becomes a turn with an identity, `cancel` stops it, `close` ends the band it
 * belongs to. A turn belongs to the core rather than to the link, so this file
 * only says what arrived and lets the loop decide.
 *
 * The panel reads the same conversation - told what was said, never asked
 * anything. It is fed from the emit that carries a turn, because what a
 * `delta` continues and what a `say` closes is vocabulary, and the transport
 * has none. A refusal of a frame is not that conversation.
 *
 * A sentence the page rules do not know, and that is still one short sentence,
 * is read once before it becomes a turn. The reading carries the sentence and
 * the page's own prompt, nothing of the board's memory. The line that comes
 * back is decided by the page, not here. A long sentence is a question and is
 * not read. */

/* A frame value is capped at 768 B; deltas longer than that are split so the
 * app concatenates pieces it can never mistake for separate turns. The count
 * takes its width from TEXT_UNIT - the least common multiple of ASCII, GBK and
 * Chinese UTF-8 - so a cut on this count lands on a character edge far more
 * often than not. `leave_whole` makes that a guarantee rather than odds,
 * because "far more often than not" is still a lost chunk when it misses. */
#define EMIT_CHUNK (TEXT_UNIT * 64u)

static uint32_t g_turn;
static char g_chan[9] = "c0";
static knot_session_app_t g_app;

/* A page command is one short sentence. Past this it is a question, and a
 * reading would stand in front of every long ask. Counted after punctuation
 * and space are gone, in characters, not bytes. Four bytes is the longest
 * UTF-8 character, so the slot holds one such sentence and no more. */
#define PAGE_CHARS 48u
#define PAGE_BYTES (PAGE_CHARS * 4u)

#if KNOT_SPEECH
static struct {
    bool open;
    bool posted;                  /* the transform has the sentence */
    char text[PAGE_BYTES + 1u];
    uint16_t len;
    char chan[9];
} g_page;

#endif

void knot_wire_init(void)
{
    g_turn = 0;
    memcpy(g_chan, "c0", 3);

#if KNOT_SPEECH
    g_page.open = false;
    g_page.posted = false;
    g_page.len = 0;
    g_page.text[0] = '\0';
    g_page.chan[0] = '\0';
#endif

    knot_channel_init();
    knot_channel_on_line(knot_wire_feed);
}

void knot_session_on_app(knot_session_app_t handler)
{
    g_app = handler;
}

bool knot_session_ask(const char *text, size_t len)
{
    return knot_wire_ask_text(text, len);
}

void knot_session_cancel(void)
{
    knot_loop_cancel();
}

void knot_session_emit(const char *t, const char *k, const char *id, const char *v)
{
    /* Settings, the microphone, the player and a refusal of a frame leave
     * through this door. None of them is the conversation, so the glass is
     * not a reader of it. A turn's own frames go out through knot_wire_emit.
     * The bus hears both, and a semantic reader decides what it wants. */
    knot_bus_event_emit(t, id, v, strlen(v));
    knot_channel_frame(t, k, id, v);
}

/* The session drains its own channel, so an app that has to serve a cable before
 * the loop exists - to be provisioned, say - calls one verb and not a transport's
 * armful. */
void knot_session_pump(void)
{
    knot_channel_pump();
}

/* A chunk that ends inside a multi-byte character is two frames that are each
 * invalid UTF-8, and a reader that decodes strictly drops both - so the value
 * disappears rather than arriving in pieces. The tail a cut gives up here is
 * sent at the head of the next chunk. */
static size_t leave_whole(const char *v, size_t take, size_t len)
{
    if (take >= len)
        return take;

    size_t cut = knot_text_whole(v, take);

    /* No character begins in this chunk: send it as it stands rather than
     * emit an empty frame and stall on the same cut forever. */
    return cut > 0 ? cut : take;
}

void knot_wire_emit_n(const char *t, const char *id, const char *v, size_t len)
{
    char chunk[EMIT_CHUNK + 1];

    /* The whole value is one semantic event, before the transport splits it:
     * a reader that draws a complete answer (the glass) or stores a turn's
     * words (a log) wants the value it says, never the chunks a carrier had
     * to cut it into. What it keeps is the reader's business - the view
     * subscribes and keeps only the conversation. */
    knot_bus_event_emit(t, id, v, len);

    do {
        size_t take = leave_whole(v, len < EMIT_CHUNK ? len : EMIT_CHUNK, len);

        memcpy(chunk, v, take);
        chunk[take] = '\0';
        knot_channel_frame(t, NULL, id, chunk);

        v += take;
        len -= take;
    } while (len > 0);
}

void knot_wire_emit(const char *t, const char *id, const char *v)
{
    knot_wire_emit_n(t, id, v, strlen(v));
}

void knot_wire_emit_state(const char *name)
{
    char v[48];
    snprintf(v, sizeof v, "%s %u", name, (unsigned)knot_core.steps);
    knot_wire_emit("state", knot_core.turn_id, v);
}

/* Everything a turn starts from, and nothing about the words: the question is
 * already held in `knot_core`, which is why every source - a cable row, a page's
 * ask, the board's own microphone - can open a turn here and get the same glass.
 * A retry does not come through this path. */
static void begin_turn(bool shown)
{
    knot_core_t *c = &knot_core;

    /* A question being taken up is a new turn, even when the words were already
     * waiting under a boundary: the ceiling belongs to the question, not to the
     * seal that held the wire, so it starts again here. A retry does not come
     * through this path. */
    knot_loop_turn_begun();

    /* The one place the person's own line reaches the glass. It is the question
     * the core actually holds, not the bytes a transport happened to carry, so
     * a cut, a refusal or a held turn all read the same way - and it is one
     * colour, whichever source asked. */
    /* A short sentence read by the page first already printed its own row, so
     * `shown` keeps it from being printed twice when that reading opens the
     * turn. */
    /* The boot's greeting is the board's own question: it takes a turn, but it
     * is not a thing the person said, so it does not print as one. The canvas
     * has no conversation to print into: its question is held on the bottom of
     * the picture so the person can check the instruction against the drawing. */
    if (!shown && !knot_loop_greeting()) {
        if (knot_app_is_canvas())
            knot_view_canvas_question(c->question, c->question_len);
        else
            knot_view_input(c->question, c->question_len);
    }

    c->answer_len = 0;
    c->n_calls = 0;
    c->cur_call = 0;
    c->rounds = 0;
    c->cut_by_length = false;

    snprintf(c->turn_id, sizeof c->turn_id, "%s:%u", g_chan, (unsigned)g_turn++);
    c->has_question = true;
    c->question_held = false;
    c->turn_pending = false;
    c->attempts = 0;
    c->retry_at = 0;
}

/* The turn a held question was waiting for. See `knot_wire_begin_turn` in
 * `knot_internal.h` for why it is not taken where the words arrive. */
void knot_wire_begin_turn(void)
{
    begin_turn(false);
}

/* The words, and the channel they were asked on, without the turn: a question
 * that arrived under a boundary turn is stored here and given its own turn when
 * the boundary ends. The channel is optional because speech has none: it came
 * from the board's own microphone, not from a face of the link. */
static bool hold_text(const char *value, size_t len, const char *chan)
{
    knot_core_t *c = &knot_core;

    if (!value || len == 0)
        return false;

    if (len >= KNOT_Q_MAX)
        len = knot_text_whole(value, KNOT_Q_MAX - 1);

    /* A question is bytes off a cable or a socket, and the prompt escapes it as
     * UTF-8. A line that is not valid UTF-8 has no one prompt to be: rejecting
     * it here is the same answer as a bad frame, and it keeps a malformed byte
     * from being charged as one and emitted as three. */
    if (len == 0 || !knot_text_valid_utf8(value, len))
        return false;

    memcpy(c->question, value, len);
    c->question[len] = '\0';
    c->question_len = (uint16_t)len;

    if (chan && chan[0]) {
        size_t n = strlen(chan) < sizeof g_chan - 1 ? strlen(chan) : sizeof g_chan - 1;
        memcpy(g_chan, chan, n);
        g_chan[n] = '\0';
    }

    /* `has_question` is not set here. It is the fact that turns a question into
     * the `THINK` the panel shows, and the question's own row (`> ...`) must
     * reach the glass first - `begin_turn` sets it after `knot_view_input`.
     * A question held under a boundary has no turn yet, so its caller sets the
     * flag after this succeeds. `turn_pending` says "words held, no id yet". */
    c->turn_pending = true;
    return true;
}

static bool hold_question(const knot_frame_t *f)
{
    if (!hold_text(f->v, strlen(f->v), f->k)) {
        knot_wire_emit("err", f->id, "bad frame: not UTF-8");
        return false;
    }
    return true;
}

#if KNOT_SPEECH
static bool page_body(const char *text, size_t len, char *out, size_t cap,
                      size_t *used)
{
    int n = snprintf(out, cap, "[{\"role\":\"system\",\"content\":\"");
    size_t at;
    size_t wrote;

    if (n < 0 || (size_t)n >= cap)
        return false;
    at = (size_t)n;

    wrote = knot_escape(out + at, cap - at, knot_page_reading(),
                       strlen(knot_page_reading()));
    if (wrote >= cap - at)
        return false;
    at += wrote;

    n = snprintf(out + at, cap - at, "\"},{\"role\":\"user\",\"content\":\"");
    if (n < 0 || (size_t)n >= cap - at)
        return false;
    at += (size_t)n;

    wrote = knot_escape(out + at, cap - at, text, len);
    if (wrote >= cap - at)
        return false;
    at += wrote;

    n = snprintf(out + at, cap - at, "\"}]");
    if (n < 0 || (size_t)n >= cap - at)
        return false;

    *used = at + (size_t)n;
    return true;
}

static void page_clear(void)
{
    g_page.open = false;
    g_page.posted = false;
    g_page.len = 0;
    g_page.text[0] = '\0';
    g_page.chan[0] = '\0';
}

/* Keep the sentence. The transform starts in `page_post`, which waits until
 * the ear and the speaker have left the wire. */
static bool page_store(const char *text, size_t len, const char *chan)
{
    if (g_page.open || !text || len == 0 || len > PAGE_BYTES)
        return false;
    if (!knot_text_valid_utf8(text, len))
        return false;

    memcpy(g_page.text, text, len);
    g_page.text[len] = '\0';
    g_page.len = (uint16_t)len;
    g_page.chan[0] = '\0';
    g_page.posted = false;

    if (chan && chan[0]) {
        size_t n = strlen(chan);

        if (n >= sizeof g_page.chan)
            n = sizeof g_page.chan - 1u;
        memcpy(g_page.chan, chan, n);
        g_page.chan[n] = '\0';
    }

    g_page.open = true;
    return true;
}

static bool page_post(void)
{
    char body[KNOT_TRANSFORM_REQ_MAX];
    size_t body_len = 0;

    if (!g_page.open || g_page.posted)
        return g_page.posted;
    if (!page_body(g_page.text, g_page.len, body, sizeof body, &body_len))
        return false;
    if (!knot_transform_ask(body, body_len))
        return false;

    g_page.posted = true;
    return true;
}

/* The utterance is finished. The live session is what made the last attempt
 * refuse, so it leaves before the reading asks for the same wire. */
static void page_release_ear(void)
{
    if (knot_asr_busy() && !knot_asr_ending())
        knot_asr_interrupt();
}

/* The reading is a request on the HTTP wire. The speaker is a local transport
 * and not that wire: it has already been told to stop by the barge-in before
 * this is asked, and waiting for it to fall silent made a typed question wait
 * out the previous answer's whole utterance. What this still waits for is the
 * recognizer's socket landing its close - a voice ask interrupts it just
 * before - and the speech transport releasing a block of its own. */
static bool page_wire_free(void)
{
    return !knot_asr_busy() && !knot_voice_busy();
}

static void open_held(const char *text, size_t len, const char *chan)
{
    /* The agent, the canvas and the agenda all run turns. A reading that
     * leaves a question does so on whichever of the three is up: a `canvas
     * ask` moved the page to the canvas and left the sentence there, so it is
     * the canvas's question to open; the agenda's A-key chat leaves its short
     * command here the same way. */
    if (!knot_core.ready || knot_core.has_question ||
        knot_core.state != KNOT_STATE_IDLE || !knot_app_runs_turn())
        return;
    if (!hold_text(text, len, chan))
        return;

    /* The sentence already printed its row when the reading was taken; the turn
     * opens now without a second one. */
    begin_turn(true);
    knot_log(KNOT_LOG_INFO, "ask: %u B, the reading left it a question",
             (unsigned)len);
}

bool knot_wire_page_busy(void)
{
    return g_page.open;
}

void knot_wire_page_drop(void)
{
    char sink[4];

    if (!g_page.open)
        return;

    /* A sentence still waiting has not touched the transform. Taking it would
     * collect an answer that belongs to someone else. */
    if (g_page.posted) {
        if (knot_transform_busy())
            knot_transform_cancel();
        else
            (void)knot_transform_take(sink, sizeof sink, NULL);
    }

    page_clear();
}

void knot_wire_page_poll(void)
{
    char out[64];
    char text[PAGE_BYTES + 1u];
    char chan[9];
    char script[160];
    const char *mode = NULL;
    bool only = true;
    size_t used = 0;
    size_t len;
    int rc;

    if (!g_page.open)
        return;

    if (!g_page.posted) {
        page_release_ear();
        if (!page_wire_free())
            return;
        if (!page_post()) {
            len = g_page.len;
            memcpy(text, g_page.text, len + 1u);
            memcpy(chan, g_page.chan, sizeof chan);
            page_clear();
            open_held(text, len, chan[0] ? chan : NULL);
        }
        return;
    }

    if (knot_transform_busy())
        return;

    rc = knot_transform_take(out, sizeof out, &used);
    len = g_page.len;
    memcpy(text, g_page.text, len + 1u);
    memcpy(chan, g_page.chan, sizeof chan);
    page_clear();

    if (rc == 1 && knot_page_from_line(out, &mode, &only, script, sizeof script) &&
        mode && strcmp(mode, "none") != 0 &&
        knot_page_act(mode, only, script[0] ? script : NULL) > 0) {
        /* The sentence was shown to the page as an ask. No turn follows, so
         * the page is told the ask is over. A voice sentence has no such ask
         * on the page; an idle with nothing open is ignored there. */
        knot_wire_emit_state("idle");
        return;
    }

    open_held(text, len, chan[0] ? chan : NULL);
}
#else
bool knot_wire_page_busy(void)
{
    return false;
}

void knot_wire_page_drop(void)
{
}

void knot_wire_page_poll(void)
{
}
#endif

/* 2 when the rules acted and the sentence is done, 1 when a reading is in
 * flight, 0 when the caller still has a question to open. */
static int page_consider(const char *text, size_t len, const char *chan)
{
    const char *mode = NULL;
    bool only = false;

    if (knot_page_from_words(text, len, &mode, &only)) {
        if (knot_page_take(text, len) > 0)
            return 2;
        return 0;
    }

#if KNOT_SPEECH
    {
        size_t span = knot_page_span(text, len);

        /* The wire is one request. A boundary turn is already on it, so the
         * sentence waits as a question instead of being read behind that turn.
         * A board that already cannot send — no address, no key, no handshake —
         * does not spend the reading to learn that: the turn says it. */
        if (knot_core.state == KNOT_STATE_IDLE && span > 0 && span <= PAGE_CHARS &&
            knot_settings_ready() == KNOT_READY_OK &&
            knot_net_linked() && knot_net_block(knot_core.cfg.url) == NULL &&
            page_store(text, len, chan)) {
            /* The person's line does not wait on the reading: it reaches the
             * glass now, and the turn - if the reading leaves one - opens later
             * without printing it again. A sentence the reading turns out to
             * be a page command keeps its row: the words were said, and the
             * conversation keeps them. */
            knot_view_input(text, len);
            /* Voice asks while the recognizer still holds the wire. Starting
             * the reading then fails, and the failure used to open a turn
             * that can only talk. The sentence stays a reading: the ear
             * leaves, and the poll sends it once the wire is free. */
            page_release_ear();
            /* A new question supersedes the answer still being spoken. Half
             * duplex is not a property of the microphone alone: a typed line
             * that arrives while the previous answer is sounding would
             * otherwise wait out the whole utterance (the page's wire check
             * below reads the speaker), which is the difference between a
             * board that answers the person and one that finishes a sentence
             * nobody is listening to any more. */
            knot_voice_barge_in();
            if (!page_wire_free()) {
                knot_log(KNOT_LOG_INFO,
                         "ask: a short sentence is waiting for the wire");
                return 1;
            }
            if (!page_post()) {
                page_clear();
                /* The reading could not start, but the row is already on the
                 * glass: open the turn right here, so the caller does not print
                 * it a second time. */
                if (hold_text(text, len, chan)) {
                    begin_turn(true);
                    knot_log(KNOT_LOG_INFO,
                             "ask: the reading could not start, a turn opened");
                }
                return 2;
            }
            knot_log(KNOT_LOG_INFO, "ask: a short sentence is being read");
            return 1;
        }
    }
#else
    (void)chan;
#endif

    return 0;
}

/* A question that did not arrive on a face: the microphone transcribed a take,
 * or a page in a browser read the board's frames and asked back. It takes a turn
 * only when the board is between turns; words that arrived while a turn was open
 * are refused rather than becoming a second question. */
/* The canvas's handover, fed as a plain question: no page reading, no page
 * words to recognise, because the sentence already left the page switch behind
 * and what is left is the drawing request itself. */
bool knot_wire_ask_held(const char *text, size_t len)
{
    if (!knot_core.ready || knot_core.has_question ||
        knot_core.state != KNOT_STATE_IDLE || knot_wire_page_busy())
        return false;

    if (!hold_text(text, len, NULL))
        return false;

    begin_turn(false);
    knot_canvas_voice_engage();
    return true;
}

bool knot_wire_ask_text(const char *text, size_t len)
{
    int decided;

    if (!knot_core.ready || knot_core.has_question ||
        knot_core.state != KNOT_STATE_IDLE || knot_wire_page_busy())
        return false;

    if (!knot_app_runs_turn()) {
        knot_log(KNOT_LOG_INFO, "ask: the %s page has the board",
                 knot_app_name());
        return false;
    }

    /* On the canvas the sentence is a drawing instruction, not a page command:
     * leaving, clearing and a shape the words already name are the board's own
     * acts and run without a turn; everything else opens the canvas's turn.
     * `draw` is the shape the words name outright (a circle, a box, a bar), and
     * it draws here the same way it does on the agent page - without a turn -
     * so a spoken "draw a circle" lands on the board instead of waiting on the
     * model. */
    if (knot_app_is_canvas()) {
        const char *mode = NULL;
        bool only = false;

        if (knot_page_from_words(text, len, &mode, &only) &&
            (strcmp(mode, "away") == 0 || strcmp(mode, "clear") == 0 ||
             strcmp(mode, "draw") == 0)) {
            if (knot_page_take(text, len) > 0) {
                /* A page act the words named ran without a turn. It is one
                 * spent instruction: the engagement drops, so the next one
                 * wants the A key again. (away already left the page, where
                 * `knot_canvas_stop` drops it too.) */
                knot_canvas_voice_disengage();
                return true;
            }
        }

        if (!hold_text(text, len, NULL)) {
            knot_log(KNOT_LOG_WARN, "ask: the words are not a question");
            return false;
        }

        begin_turn(false);
        knot_canvas_voice_engage();
        knot_log(KNOT_LOG_INFO, "ask: %u B, on the canvas",
                 (unsigned)knot_core.question_len);
        return true;
    }

    /* A named page is the board's own act. It is not waiting on a tool call,
     * and a sentence that was only the page never becomes a question. A short
     * sentence the rules do not know is read once, and that reading is the act
     * for now: the turn, if the reading leaves one, opens when the word comes
     * back. */
    decided = page_consider(text, len, NULL);
    if (decided == 2)
        knot_log(KNOT_LOG_INFO, "ask: the words changed the page");
    if (decided > 0)
        return true;

    if (!hold_text(text, len, NULL)) {
        knot_log(KNOT_LOG_WARN, "ask: the words are not a question");
        return false;
    }

    begin_turn(false);
    knot_log(KNOT_LOG_INFO, "ask: %u B, from a voice or a page",
             (unsigned)knot_core.question_len);
    return true;
}

static void open_turn(const knot_frame_t *f)
{
    if (hold_question(f))
        begin_turn(false);
}

void knot_wire_feed(const char *line, size_t len)
{
    knot_core_t *c = &knot_core;
    knot_frame_t f;
    bool boundary;

    if (len == 0)
        return;

    if (!knot_frame_decode(line, len, &f)) {
        /* The line itself is the only evidence of what went wrong, and without
         * it a field report says only "bad frame". A length and the first bytes
         * separate a truncated line from a mangled one. */
        size_t head = len < 48 ? len : 48;

        knot_log(KNOT_LOG_WARN, "link: bad frame, %u bytes: %.*s",
                 (unsigned)len, (int)head, line);
        knot_wire_emit("err", NULL, "bad frame");
        return;
    }

    if (strcmp(f.t, "cancel") == 0) {
        /* A stop is a session row like `ask` - the core owns the turn, so the
         * core decides where it ends. Silence when nothing is open, because a
         * button pressed twice is not something to complain about. */
        knot_loop_cancel();
        return;
    }

    if (strcmp(f.t, "close") == 0) {
        /* A boundary the person named. The core seals the session the same way
         * silence would, so `close` is not a second kind of memory: it is the
         * same record begun on purpose. Silence when there is nothing to seal,
         * for the same reason a second stop is silent. */
        knot_loop_close();
        return;
    }

    if (strcmp(f.t, "meeting") == 0) {
        /* The meeting is both a page and a folder. `start` enters the page and
         * opens the folder, `stop` closes the folder and leaves the page up so
         * the same key can start it again. The answer is the state after the
         * request; a start is taken by the loop's next step, so a host that
         * needs the page to have changed asks `meeting` again. */
        char status[160];
        size_t n;

        if (f.v[0] == '\0' || strcmp(f.v, "status") == 0) {
            /* read only */
        } else if (strcmp(f.v, "on") == 0 || strcmp(f.v, "start") == 0) {
            (void)knot_app_meeting_start();
        } else if (strcmp(f.v, "off") == 0 || strcmp(f.v, "stop") == 0) {
            (void)knot_app_meeting_stop();
        } else if (strcmp(f.v, "toggle") == 0) {
            (void)knot_app_meeting_toggle();
        } else {
            knot_wire_emit("err", f.id, "meeting: say on, off, toggle or status");
            return;
        }

        n = knot_meeting_status(status, sizeof status);
        if (n >= sizeof status)
            n = sizeof status - 1u;

        const char *suffix = NULL;

        if (knot_app_meeting_stopping())
            suffix = ", closing";
        else if (knot_app_state("meeting") == KNOT_APP_STARTING)
            suffix = ", starting";

        if (suffix && n + strlen(suffix) < sizeof status) {
            memcpy(status + n, suffix, strlen(suffix));
            n += strlen(suffix);
            status[n] = '\0';
        }

        knot_session_emit("meeting", "meeting", NULL, status);
        return;
    }

    if (strcmp(f.t, "ask") != 0) {
        /* The app owns a vocabulary the core has no business knowing: settings
         * arrive here, and a frame nobody claims is what is unknown. */
        if (g_app && g_app(&f))
            return;

        knot_wire_emit("err", f.id, "unknown type");
        return;
    }

    if (!knot_core.ready) {
        knot_wire_emit("err", f.id, "not ready");
        return;
    }

    if (!knot_app_is_agent()) {
        knot_wire_emit("err", f.id, "the panel is not on the agent");
        return;
    }

    if (c->has_question || knot_wire_page_busy()) {
        knot_wire_emit("err", f.id, "busy");
        return;
    }

    /* A boundary turn - a seal, a condensation - holds the wire without holding
     * a question, so what arrives under one is the person's next question, not a
     * second turn. Its turn is taken when the boundary ends: taking it here would
     * reset the counters of an answer that is still streaming. */
    boundary = c->state != KNOT_STATE_IDLE;

    if (f.v[0] == '\0') {
        /* A wordless ask is "again". Words a failed turn kept are still the
         * person's, and retyping a sentence on a watch is not a thing to ask of
         * them; a turn that failed before the model saw it is the ordinary case
         * on a board whose network comes and goes.
         *
         * It is refused when nothing is held, because an empty ask that started a
         * turn would be a model asked nothing. */
        if (!c->question_held) {
            knot_wire_emit("err", f.id, "empty question");
            return;
        }
        if (boundary) {
            c->has_question = true;
            c->turn_pending = true;
            return;
        }
        begin_turn(false);
        return;
    }

    /* The same split as a voice or a page: the words move the glass before a
     * turn exists, and a sentence that was only a page does not open one. A
     * short sentence the rules do not know is held for one reading instead. */
    if (page_consider(f.v, strlen(f.v), f.k) > 0)
        return;

    if (boundary) {
        if (hold_question(&f))
            c->has_question = true;   /* held words: no turn yet, but the board is taken */
        return;
    }
    open_turn(&f);
}
