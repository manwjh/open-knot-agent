/* L0: what a turn does when the board already knows it cannot send one.
 *
 * The handshake buffers are the largest runs this board asks for, so they are
 * taken once at boot, before anything splits the heap. Nothing after that gives
 * them back: a boot that could not build a session is a board that will not make
 * a request until it is reset. A turn that does not ask first assembles a whole
 * prompt and only then finds out, which is the attempt this scan is about - the
 * refusal has to happen before the prompt is built, not after it is spent.
 *
 * Nothing here drives the transport. The fake on the host is told to refuse, and
 * the assertion is that the loop never reached the assembler. */

#include "knot/app.h"
#include "knot/card.h"
#include "knot/frame.h"
#include "knot/knot.h"
#include "knot/log.h"
#include "knot/prompt.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot_internal.h"
#include "json/json.h"
#include "tools/fstool.h"

#include "host.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

/* Whether the newest record the volume holds carries `needle` anywhere in its
 * payload: a turn is one record, and what it holds is what a later prompt reads
 * back as the conversation. */
static bool volume_newest_holds(const char *needle)
{
    static char words[KNOT_Q_MAX + KNOT_A_MAX + 8];
    long off = 0;
    uint16_t rec = 0;
    uint32_t epoch = 0;

    if (knot_log_turn(0, &off, &rec) != 0 || rec == 0)
        return false;

    uint16_t head = knot_log_turn_head(off, rec, &epoch);

    if (head == 0 || rec <= head || rec > sizeof words)
        return false;
    if (knot_log_read(off + (long)head, words, (size_t)(rec - head)) !=
        (long)(rec - head))
        return false;

    words[rec - head] = '\0';
    return strstr(words, needle) != NULL;
}

/* Enough of a boot for a turn: a volume to append to, settings a turn would not
 * be blocked on, and the flag the wire sets once the core is up. */
static bool boot(void)
{
    knot_store_t *flash = knot_store_open();

    if (!flash || knot_log_init(flash) != 0)
        return false;
    if (knot_settings_open(knot_host_kv()) != 0)
        return false;
    if (knot_settings_set("wifi.ssid", "bench") != KNOT_SET_OK)
        return false;
    if (knot_settings_set("llm.key", "k-1") != KNOT_SET_OK)
        return false;

    knot_tools_register_shared();
    knot_wire_init();
    knot_loop_reset();
    /* The endpoint a turn would use. It is https because that is the case the
     * handshake buffers exist for; the test below turns it into a bench stub to
     * prove a plain request is not refused for a session it never needed. */
    knot_core.cfg.url = "https://bench.invalid/v1/chat";
    knot_core.cfg.auth = "";
    knot_core.cfg.model = "bench";
    /* A turn may call: the bench skips the settings walk that fills this in. */
    knot_core.cfg.max_tool_rounds = KNOT_TOOL_ROUNDS;
    knot_core.cfg.prompt_budget = KNOT_PROMPT_DEFAULT;
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;
    return true;
}

static void ask(const char *words)
{
    char line[256];
    size_t n = knot_frame_encode(line, sizeof line, "ask", NULL, "t1", words);

    knot_wire_feed(line, n);

    /* A short sentence is read before it is a turn. Waiting it out here leaves
     * the turn begun and idle, which is where an ask used to return. */
    for (int i = 0; i < 40 && knot_wire_page_busy(); i++)
        knot_loop_advance();
}

/* One step into the assembler: idle turns the held question into a turn, and the
 * assembler is where the gate is asked. */
static void enter_assemble(void)
{
    knot_loop_advance();
}

static void run_assemble(void)
{
    knot_loop_advance();
}

/* What a turn needs on the wire is the address, not the row that names the
 * network. A board joined through its own saved list is on the wire with
 * `wifi.ssid` empty, and one whose row names a network it never joined is not on
 * the wire at all - the row is what the next boot tries, not what is true now. */
static knot_tool_rc_t big_start(const knot_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;
    knot_tool_emit("big", 3);
    return KNOT_TOOL_DONE;
}

static void scan_the_address_is_what_a_turn_needs(void)
{
    knot_host_kv_reset();
    probe("settings: a table with no network row opens",
          knot_settings_open(knot_host_kv()) == 0);

    if (knot_settings_set("llm.key", "k-1") != KNOT_SET_OK)
        probe("settings: the key the scan needs", false);

    probe("settings: a joined board is provisioned with no ssid row",
          knot_settings_ready() == KNOT_READY_OK);

    knot_host_net_linked(false);
    probe("settings: a link without an address is the network gap",
          knot_settings_ready() == KNOT_READY_NO_NETWORK);

    knot_host_io_capture(true);
    knot_host_io_clear();
    ask("what is the time");
    enter_assemble();

    /* The last attempt, so the refusal is said rather than waited out: a link
     * that went away is worth trying again, and the words are what this scan is
     * reading. */
    knot_core.attempts = KNOT_TURN_ATTEMPTS;
    run_assemble();

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("turn: no address is refused in the board's own words",
          out != NULL && strstr(out, "\"t\":\"err\"") && strstr(out, "no link"));
    probe("turn: and the prompt was never built for it", knot_ctx_bytes() == 0);

    knot_host_net_linked(true);
    knot_host_io_capture(false);
    probe("settings: the same table is provisioned once the address is back",
          knot_settings_ready() == KNOT_READY_OK);

    /* Put the bench back the way `boot` left it. */
    knot_settings_set("wifi.ssid", "bench");
    knot_core.question_len = 0;
    knot_core.question_held = false;
    knot_core.has_question = false;
    knot_loop_reset();
}

static void scan_refuses_before_the_prompt(void)
{
    knot_host_net_block("no answer: this heap cannot hold one handshake");
    knot_host_io_capture(true);
    knot_host_io_clear();

    ask("what is the time");
    enter_assemble();
    run_assemble();

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("turn: the reason reaches the cable",
          out && strstr(out, "\"t\":\"err\"") && strstr(out, "handshake"));
    /* The whole point: the answer is the board's own, and the prompt that would
     * have been built to carry it was never built. */
    probe("turn: no prompt was assembled", knot_ctx_bytes() == 0);
    probe("turn: the turn is over, not waiting",
          knot_core.state == KNOT_STATE_IDLE && !knot_core.has_question);
    probe("turn: the words are kept for a retry", knot_core.question_held);

    knot_host_net_block(NULL);
}

/* A board with no handshake keeps the words but does not try them again: the
 * buffers were taken at boot and are not coming back, so a second attempt spends
 * the prompt to learn what the first one already said. */
static void scan_a_hopeless_failure_is_not_tried_again(void)
{
    knot_host_net_block("no answer: this heap cannot hold one handshake");
    knot_host_io_clear();

    ask("what is the time");
    enter_assemble();
    run_assemble();

    probe("turn: a hopeless reason leaves nothing to retry",
          knot_core.retry_at == 0 && knot_core.attempts == 0);
    probe("turn: and the words are still kept", knot_core.question_held);

    knot_core.question_len = 0;
    knot_core.question_held = false;
    knot_host_net_block(NULL);
    knot_loop_reset();
}

/* An endpoint that dropped the socket is worth saying the same words into again,
 * and the person is not asked to do it: the board keeps the question, waits, and
 * takes it back as its own. */
static void scan_a_dropped_socket_says_the_words_again(void)
{
    knot_host_net_block(NULL);
    knot_host_io_clear();

    ask("what is the time");
    knot_core.answer_len = 0;
    knot_core.state = KNOT_STATE_STREAMING;
    knot_core.net_done = true;
    knot_core.net_status = KNOT_NET_END_EARLY;

    knot_loop_advance();   /* the stream ends, and the failure is named */

    probe("turn: a dropped socket is retried without being asked",
          knot_core.retry_at != 0 && knot_core.attempts == 1);
    probe("turn: the board holds the words while it waits",
          knot_core.question_held && !knot_core.has_question);

    /* The wait elapses and the same question opens a turn of its own. */
    knot_host_clock_skip(KNOT_RETRY_FIRST_MS + 1000u);
    knot_loop_advance();

    probe("turn: the words come back as the board's own attempt",
          knot_core.has_question && !knot_core.question_held);
    probe("turn: and the attempt counts", knot_core.attempts == 1);

    knot_core.state = KNOT_STATE_IDLE;
    knot_loop_reset();
}

/* Patience is bounded. A board out of attempts owes the person the reason, and
 * the reason starts with the word a host can translate without parsing English.
 *
 * A peer that stops answering is not a link that went away, and it is the one
 * failure said once rather than retried: the request reached the sender, so the
 * kind names the silence, and the words the panel puts in front of a person send
 * them to the right thing without spending another minute on the same peer. */
static void scan_patience_runs_out_with_a_reason(void)
{
    knot_host_net_block(NULL);
    knot_host_io_clear();

    ask("what is the time");
    knot_core.attempts = KNOT_TURN_ATTEMPTS;   /* the last attempt already spent */
    knot_core.answer_len = 0;
    knot_core.state = KNOT_STATE_STREAMING;
    knot_core.net_done = true;
    knot_core.net_status = KNOT_NET_END_STALL;

    knot_loop_advance();

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("turn: the last attempt ends with the reason",
          out != NULL && strstr(out, "\"t\":\"err\""));
    probe("turn: and the reason leads with its kind",
          out != NULL && strstr(out, "\"v\":\"stall "));
    probe("turn: nothing is left to retry",
          knot_core.retry_at == 0 && knot_core.attempts == 0);

    knot_core.state = KNOT_STATE_IDLE;
    knot_loop_reset();
}

/* The same silence on a board that still has an attempt left: the person is told
 * now instead of after another minute of it, so the turn ends here and no retry
 * is armed. */
static void scan_a_silent_peer_ends_the_turn(void)
{
    knot_host_net_block(NULL);
    knot_host_io_clear();

    ask("what is the time");
    knot_core.attempts = 0;
    knot_core.answer_len = 0;
    knot_core.state = KNOT_STATE_STREAMING;
    knot_core.net_done = true;
    knot_core.net_status = KNOT_NET_END_STALL;

    knot_loop_advance();

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("turn: a silent peer is reported on the first stall",
          out != NULL && strstr(out, "\"v\":\"stall "));
    probe("turn: with no attempt kept back",
          knot_core.retry_at == 0 && knot_core.attempts == 0);

    knot_core.state = KNOT_STATE_IDLE;
    knot_loop_reset();
}

/* The first scan above, with the same ask on a board that can send it. */
static void scan_builds_when_the_wire_can_carry(void)
{
    knot_host_io_clear();

    ask("what is the time");
    enter_assemble();
    run_assemble();

    probe("turn: a turn that can be sent builds its prompt", knot_ctx_bytes() > 0);
    probe("turn: and stops at the request", knot_core.state == KNOT_STATE_REQUEST);

    /* The turn is left mid-request on purpose, so it is torn down here rather
     * than left to spend a request the suite is not about. */
    knot_wire_feed("{\"t\":\"cancel\"}\n", 15);
    knot_loop_advance();
    probe("turn: a stop ends it", knot_core.state == KNOT_STATE_IDLE);
}

/* A board that could not build a session can still talk to a stub on the bench,
 * and that is the endpoint someone uses to find out whether their key works. The
 * heap is only the question for a request that has a handshake to build. */
static void scan_a_plain_request_ignores_the_handshake(void)
{
    knot_host_net_block("no answer: this heap cannot hold one handshake");
    knot_core.cfg.url = "http://bench.invalid/v1/chat";

    ask("what is the time");
    enter_assemble();
    run_assemble();

    probe("turn: a plain request is not refused for a handshake",
          knot_ctx_bytes() > 0);

    knot_core.cfg.url = "https://bench.invalid/v1/chat";
    knot_host_net_block(NULL);

    knot_wire_feed("{\"t\":\"cancel\"}\n", 15);
    knot_loop_advance();
}

/* A committed answer leaves as chunks and an empty frame that ends them, before
 * the record is appended: a host learns the words are whole without waiting on
 * the flash, and a reader never has to count chunks to know where the answer
 * stopped. The ordering matters as much as the frame - a terminator emitted
 * after the append would buy nothing over the `idle` it precedes. */
static void scan_a_committed_answer_ends_with_an_empty_say(void)
{
    size_t records = knot_log_count();

    knot_host_io_capture(true);
    knot_host_io_clear();

    ask("what is the time");
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "the board is up");
    knot_core.answer_len = (uint16_t)strlen(knot_core.answer);
    knot_core.state = KNOT_STATE_COMMIT;

    knot_loop_advance();

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);
    const char *answer = out ? strstr(out, "\"v\":\"the board is up\"") : NULL;
    const char *ending = answer ? strstr(answer, "\"t\":\"say\"") : NULL;
    const char *closed = ending ? strstr(ending, "\"v\":\"\"") : NULL;
    const char *idle = closed ? strstr(closed, "\"idle") : NULL;

    probe("turn: the answer is said", answer != NULL);
    probe("turn: an empty say ends it", closed != NULL);
    probe("turn: the end of the answer precedes the idle", idle != NULL);
    probe("turn: the record is written behind it",
          knot_log_count() == records + 1);
    probe("turn: the loop is idle with nothing owed",
          knot_core.state == KNOT_STATE_IDLE && !knot_core.has_question);
}

/* Words that stopped mid-sentence are not an answer: the empty chunk is the mark
 * of a whole one, so a cut stream must never carry it. Committing what arrived
 * would put a half-sentence in front of the person and in the journal, with
 * nothing that says it is half. */
static void scan_a_cut_stream_is_not_an_answer(void)
{
    knot_host_io_capture(true);
    knot_host_io_clear();

    ask("write me a paragraph");
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "the first half of a");
    knot_core.answer_len = (uint16_t)strlen(knot_core.answer);
    knot_core.net_status = KNOT_NET_END_EARLY;
    knot_core.net_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("turn: a cut stream is not said", out != NULL && !strstr(out, "\"t\":\"say\""));
    /* A connection that ended is the endpoint's moment, not the person's: the
     * board says the same words again instead of handing back a failure it can
     * absorb. A peer that is still connected and silent is the different case,
     * and the one below reports it at once. */
    probe("turn: a cut stream is tried again rather than reported",
          out != NULL && !strstr(out, "\"t\":\"err\"") && knot_core.retry_at != 0);
    probe("turn: a cut stream leaves nothing open", knot_core.state == KNOT_STATE_IDLE);
    probe("turn: the question is kept for another try", knot_core.question_held);

    knot_core.retry_at = 0;
    knot_core.attempts = 0;
    knot_loop_reset();
}

/* A connection that closes cleanly - status 200 - after a partial SSE event is
 * still a cut stream. The transport cannot tell the difference (there is no
 * declared length), so the loop asks the stream whether it reached its own end. */
static void scan_a_200_without_a_terminator_is_still_cut(void)
{
    size_t records = knot_log_count();

    knot_host_io_capture(true);
    knot_host_io_clear();

    ask("write me a paragraph");
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s",
             "the first half of a");
    knot_core.answer_len = (uint16_t)strlen(knot_core.answer);
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = false;
    knot_core.saw_finish = false;
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("turn: a 200 with no terminator is not said",
          out != NULL && !strstr(out, "\"t\":\"say\""));
    probe("turn: a 200 with no terminator writes no record",
          knot_log_count() == records);
    probe("turn: a 200 with no terminator is asked again",
          knot_core.retry_at != 0 && knot_core.state == KNOT_STATE_IDLE);
    probe("turn: the question is kept for the retry",
          knot_core.question_held);

    knot_core.retry_at = 0;
    knot_core.attempts = 0;
    knot_loop_reset();
}

/* The ceiling belongs to the question. A retry is the same question asked
 * again, so the clock does not restart: at 301 s after the turn was taken up,
 * even a retry that started at 200 s is over the turn's ceiling. */
static void scan_a_retry_does_not_get_a_fresh_ceiling(void)
{
    knot_host_clock_skip(0);
    knot_loop_reset();

    knot_host_io_capture(true);
    knot_host_io_clear();

    ask("write me a paragraph");
    knot_loop_advance();          /* idle takes the question up */

    knot_core.net_status = KNOT_NET_END_EARLY;
    knot_core.net_done = true;
    knot_core.state = KNOT_STATE_STREAMING;
    knot_loop_advance();          /* the cut fails the attempt, not the turn */

    probe("clock: a cut attempt is retried", knot_core.attempts == 1 &&
                                                  knot_core.retry_at != 0);

    /* The retry's wait passes and the words are sent again. */
    knot_host_clock_skip(200000);
    knot_loop_advance();

    probe("clock: the retry is taken up", knot_core.state == KNOT_STATE_ASSEMBLE);

    /* The turn is now past its 300 s ceiling, counted from the question. */
    knot_host_clock_skip(301000);
    knot_loop_advance();

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("clock: a retry does not restart the ceiling",
          knot_core.state == KNOT_STATE_IDLE && out != NULL &&
              strstr(out, "\"t\":\"err\"") != NULL &&
              strstr(out, "slow") != NULL);
    probe("clock: the question is kept for the person",
          knot_core.question_held && knot_core.retry_at == 0);

    knot_host_clock_skip(0);
    knot_loop_reset();
}

/* A model that writes the board's own receipt has decided it acted; the paragraph
 * that follows reports a glass it never looked at, and a turn committed on it
 * teaches every later turn that the board ran a tool it did not run. One more
 * request is cheaper than that record, so the turn is asked again - once, because
 * a model that will not call still owes the person an answer. */
static void scan_a_claimed_receipt_is_asked_again(void)
{
    size_t records = knot_log_count();

    knot_host_io_capture(true);
    knot_host_io_clear();

    ask("bring the picture back to the front");
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s",
             "it is in front now\n[called: screen, screen]");
    knot_core.answer_len = (uint16_t)strlen(knot_core.answer);
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;     /* the fixture streams a whole answer */
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();   /* the stream ends */
    knot_loop_advance();   /* the turn is decided */

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("turn: a receipt it wrote itself is not said",
          out != NULL && !strstr(out, "\"t\":\"say\""));
    probe("turn: a receipt it wrote itself is not committed",
          knot_log_count() == records);
    probe("turn: the turn is asked again, not ended",
          knot_core.state == KNOT_STATE_ASSEMBLE);
    probe("turn: and the words it claimed with are gone",
          knot_core.answer_len == 0);

    /* The second claim is answered, not asked again: the nudge is once per turn,
     * and the receipt that survives is stripped before the person reads it. */
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s",
             "still in front\n[called: screen]");
    knot_core.answer_len = (uint16_t)strlen(knot_core.answer);
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;     /* the fixture streams a whole answer */
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();
    knot_loop_advance();
    knot_loop_advance();   /* the commit, which is where the words are said */

    out = knot_host_io_captured(&len);
    probe("turn: a second claim is answered",
          out != NULL && strstr(out, "\"t\":\"say\""));
    probe("turn: the claimed receipt never reaches the cable",
          out != NULL && !strstr(out, "[called:"));
    probe("turn: and the turn is over", knot_core.state == KNOT_STATE_IDLE);
    probe("turn: the answer is on the volume", knot_log_count() == records + 1);
}

/* "画好了" with no call is the same record as a forged receipt: the next turn
 * would read a house that was never drawn. One more request, then the answer
 * stands, because a model that will not call still owes the person the words. */
static void scan_a_glass_claim_with_no_call_is_asked_again(void)
{
    size_t records = knot_log_count();

    knot_host_io_capture(true);
    knot_host_io_clear();

    ask("房子好了吗");
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s",
             "房子画好了：墙、屋顶、门、两扇窗，五个图形。");
    knot_core.answer_len = (uint16_t)strlen(knot_core.answer);
    knot_core.n_calls = 0;
    knot_core.rounds = 0;
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();
    knot_loop_advance();

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("turn: a glass claimed with no call is not said",
          out != NULL && !strstr(out, "\"t\":\"say\""));
    probe("turn: a glass claimed with no call is not committed",
          knot_log_count() == records);
    probe("turn: the glass claim is asked again",
          knot_core.state == KNOT_STATE_ASSEMBLE);
    probe("turn: the claimed picture is not kept",
          knot_core.answer_len == 0);

    snprintf(knot_core.answer, sizeof knot_core.answer, "%s",
             "房子画好了：五个图形。");
    knot_core.answer_len = (uint16_t)strlen(knot_core.answer);
    knot_core.n_calls = 0;
    knot_core.rounds = 0;
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();
    knot_loop_advance();
    knot_loop_advance();

    out = knot_host_io_captured(&len);
    probe("turn: a second glass claim is answered",
          out != NULL && strstr(out, "房子画好了"));
    probe("turn: the second claim ends the turn",
          knot_core.state == KNOT_STATE_IDLE);
}

/* "记好了" with no call is the same record for a person never added to the
 * book: the next turn reads the name as a contact the board wrote. One more
 * request, then the answer stands, because a model that will not call still
 * owes the person the words. */
static void scan_a_write_claim_with_no_call_is_asked_again(void)
{
    size_t records = knot_log_count();

    knot_host_io_capture(true);
    knot_host_io_clear();

    ask("把新同事陈晨记到通讯录");
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s",
             "记好了：陈晨，同事。");
    knot_core.answer_len = (uint16_t)strlen(knot_core.answer);
    knot_core.n_calls = 0;
    knot_core.rounds = 0;
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();
    knot_loop_advance();

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("turn: a write claimed with no call is not said",
          out != NULL && !strstr(out, "\"t\":\"say\""));
    probe("turn: a write claimed with no call is not committed",
          knot_log_count() == records);
    probe("turn: the write claim is asked again",
          knot_core.state == KNOT_STATE_ASSEMBLE);
    probe("turn: the claimed write is not kept",
          knot_core.answer_len == 0);
}

/* A turn that answered without reading is a turn describing a glass it last saw:
 * under `required` the board asks once more for a call before it commits, and
 * under `auto` it takes the answer as it stands. Both modes are pinned here,
 * because the difference between them is a board that reports the reading and one
 * that reports its own memory of it. */
static void stream_answer(const char *words)
{
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", words);
    knot_core.answer_len = (uint16_t)strlen(knot_core.answer);
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;     /* the fixture streams a whole answer */
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();   /* the stream ends */
    knot_loop_advance();   /* the turn is decided */
}

static void scan_a_turn_that_called_nothing_is_said(void)
{
    size_t records = knot_log_count();

    knot_host_io_capture(true);
    knot_host_io_clear();

    ask("what is on the glass");
    stream_answer("a yellow square");
    knot_loop_advance();   /* the commit, which is where the words are said */

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("turn: an answer with no call is said at once",
          out != NULL && strstr(out, "\"t\":\"say\""));
    probe("turn: and the turn is over", knot_core.state == KNOT_STATE_IDLE);
    probe("turn: the answer is on the volume", knot_log_count() == records + 1);

    knot_host_io_capture(false);
}

/* A round that ends in a call is the model on its way to read something. What it
 * wrote on the way is a guess - the panel bank was answered with "one shape,
 * behind" one line before the reading that showed none - and once both are in the
 * same paragraph the person cannot tell the guess from the answer. The answer is
 * what the last round said, after the last result. */
static void scan_a_round_that_calls_keeps_its_last_words(void)
{
    static const char guess[] = "the panel holds one shape, behind\n";

    knot_host_io_capture(true);
    knot_host_io_clear();

    ask("read the panel");
    knot_loop_advance();   /* the turn opens and waits for its request */

    /* Round one: the guess, and the call that goes to read the glass. */
    knot_core.answer_len = (uint16_t)strlen(guess);
    memcpy(knot_core.answer, guess, strlen(guess));
    memset(knot_core.calls, 0, sizeof knot_core.calls);
    snprintf(knot_core.calls[0].name, sizeof knot_core.calls[0].name, "%s",
             "no_such_tool");
    knot_core.n_calls = 1;
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;     /* the fixture streams a whole answer */
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();   /* the stream ends */
    knot_loop_advance();   /* the turn is decided: the call is taken */

    while (knot_core.state == KNOT_STATE_EXECUTE ||
           knot_core.state == KNOT_STATE_ASSEMBLE)
        knot_loop_advance();

    probe("turn: the call opens another round", knot_core.state == KNOT_STATE_REQUEST);

    /* Round two: what the reading showed, written where the stream would have
     * appended it. */
    const char *read_back = "0 shapes, stopped, paper k";
    size_t more = strlen(read_back);

    memcpy(knot_core.answer + knot_core.answer_len, read_back, more);
    knot_core.answer_len = (uint16_t)(knot_core.answer_len + more);
    memset(knot_core.calls, 0, sizeof knot_core.calls);
    knot_core.n_calls = 0;
    knot_core.cur_call = 0;
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;     /* the fixture streams a whole answer */
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();
    knot_loop_advance();
    knot_loop_advance();   /* the commit, which is where the words are said */

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("turn: the reading is said", out != NULL && strstr(out, "0 shapes"));
    probe("turn: the guess written before the call is not",
          out != NULL && !strstr(out, "one shape"));
    probe("turn: the record holds the words and no receipt",
          volume_newest_holds("0 shapes") && !volume_newest_holds("[refused:") &&
          !volume_newest_holds("[called:"));
    probe("turn: and the turn is over", knot_core.state == KNOT_STATE_IDLE);
}


/* A round carries four calls and one buffer. The exchange divides what is left
 * equally, so a result that does not fit its share has to be cut - and a cut
 * result the model cannot see is worse than a shorter one, because "the tool
 * found nothing" and "the tool found more than fits" are different facts about
 * the world. The marker is what tells them apart, so this reads the request the
 * next round is built from: the fake keeps the body of the last POST. */
/* One fixture for the scans that let a request leave the board. The fake loads
 * it once per process and keeps it, so the second scan to ask for it gets the
 * same bytes rather than a second file. */
static bool bench_fixture(void)
{
    static int once = 0;
    static char path[] = "/tmp/knot-turn-fixture-XXXXXX";

    if (once != 0)
        return once > 0;

    int fd = mkstemp(path);

    if (fd < 0)
        return (once = -1) > 0;

    FILE *f = fdopen(fd, "w");

    if (!f) {
        close(fd);
        return (once = -1) > 0;
    }

    fputs("data: {\"choices\":[{\"delta\":{\"content\":\"ok\"}}]}\n\n"
          "data: [DONE]\n", f);
    fclose(f);
    setenv("KNOT_FIXTURE", path, 1);

    once = 1;
    return true;
}

static void scan_a_result_that_misses_its_share_is_marked(void)
{
    probe("turn: the bench can hold a fixture", bench_fixture());

    if (!bench_fixture())
        return;

    ask("read three things");
    knot_loop_advance();   /* the turn opens and waits for its request */

    /* Three calls, each with a result larger than a third of the room left. */
    memset(knot_core.calls, 0, sizeof knot_core.calls);
    memset(knot_core.answer, 0, sizeof knot_core.answer);
    knot_core.answer_len = 0;
    knot_core.n_calls = 3;

    for (int i = 0; i < 3; i++) {
        snprintf(knot_core.calls[i].id, sizeof knot_core.calls[i].id, "call_%d", i);
        snprintf(knot_core.calls[i].name, sizeof knot_core.calls[i].name, "%s", "fs");
        /* Wide arguments are what leaves too little room for the answers: a
         * round can carry four calls and one buffer, and it is the whole round
         * that has to fit, not the results alone. */
        knot_core.calls[i].args_len = 700;
        memset(knot_core.calls[i].args, 'a', 700);
        memset(knot_core.calls[i].result, 'x', KNOT_RESULT_MAX - 1);
        knot_core.calls[i].result[KNOT_RESULT_MAX - 1] = '\0';
        knot_core.calls[i].result_len = (uint16_t)(KNOT_RESULT_MAX - 1);
        knot_core.calls[i].started = true;   /* the result is already in place */
    }

    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();   /* the stream ends at DECIDE */

    /* Decide, run the three calls, and assemble the round that answers with what
     * they said - the prompt this scan is about. */
    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_REQUEST; i++)
        knot_loop_advance();

    probe("turn: the round with three results reaches its request",
          knot_core.state == KNOT_STATE_REQUEST);

    knot_loop_advance();   /* the request, which is where the body is sent */

    size_t len = 0;
    const char *body = knot_host_net_body(&len);
    int marks = 0;

    for (const char *p = body ? body : ""; (p = strstr(p, " [...]")) != NULL; p += 6)
        marks++;

    /* `"content":"` is eleven bytes; the twelfth is the first of the words, or
     * the quote that closes an empty one. */
    const char *tool = body ? strstr(body, "\"role\":\"tool\"") : NULL;
    const char *words = tool ? strstr(tool, "\"content\":\"") : NULL;

    (void)len;

    probe("turn: a result cut to its share says so", marks >= 1);
    probe("turn: a cut result is not an empty answer",
          words != NULL && words[11] != '"');
    probe("turn: and every call is still answered",
          body != NULL && strstr(body, "tool_call_id") != NULL);

    /* Leave the core where the next scan expects it: a turn that ends. */
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "done");
    knot_core.answer_len = 4;
    knot_core.n_calls = 0;
    knot_core.cur_call = 0;
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_IDLE; i++)
        knot_loop_advance();
}

/* Four full pages in one round are what a long post receipt asks for: a 3.5 KB
 * JSON read as four 924-byte `fs` pages. The old 3 KB exchange replaced every
 * one of them with `[...]`, which is how the board told a model it had found
 * nothing. The budget now has to hold four results and their frames at once. */
static void scan_four_full_pages_fit(void)
{
    if (!bench_fixture())
        return;

    knot_host_net_body_clear();
    ask("read four pages");
    knot_loop_advance();

    memset(knot_core.calls, 0, sizeof knot_core.calls);
    memset(knot_core.answer, 0, sizeof knot_core.answer);
    knot_core.answer_len = 0;
    knot_core.n_calls = 4;

    for (int i = 0; i < 4; i++) {
        snprintf(knot_core.calls[i].id, sizeof knot_core.calls[i].id, "call_%d", i);
        snprintf(knot_core.calls[i].name, sizeof knot_core.calls[i].name, "%s", "fs");
        knot_core.calls[i].args_len = 2;
        memcpy(knot_core.calls[i].args, "{}", 2);
        knot_core.calls[i].started = true;

        memset(knot_core.calls[i].result, 'x', KNOT_RESULT_MAX - 1);
        char mark[6];
        snprintf(mark, sizeof mark, "END-%d", i);
        memcpy(knot_core.calls[i].result + KNOT_RESULT_MAX - 1 - 5, mark, 5);
        knot_core.calls[i].result[KNOT_RESULT_MAX - 1] = '\0';
        knot_core.calls[i].result_len = (uint16_t)(KNOT_RESULT_MAX - 1);
    }

    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_REQUEST; i++)
        knot_loop_advance();

    probe("turn: four pages reach their request", knot_core.state == KNOT_STATE_REQUEST);

    knot_loop_advance();

    size_t len = 0;
    const char *body = knot_host_net_body(&len);
    int marks = 0;

    for (const char *p = body ? body : ""; (p = strstr(p, " [...]")) != NULL; p += 6)
        marks++;

    (void)len;

    probe("turn: four full pages are carried whole", marks == 0);
    probe("turn: every page's end is present",
          body != NULL && strstr(body, "END-0") && strstr(body, "END-1") &&
              strstr(body, "END-2") && strstr(body, "END-3"));

    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "done");
    knot_core.answer_len = 4;
    knot_core.n_calls = 0;
    knot_core.cur_call = 0;
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_IDLE; i++)
        knot_loop_advance();
}

/* The exchange is a budget, not a promise of equal space. An answer that came
 * back in forty bytes used to be given the same quarter of the buffer as one
 * that came back in a kilobyte, and the three hundred bytes it did not need came
 * back as nothing: with four calls, every page was cut to about six hundred
 * bytes even when one of the four was a sentence. This scan reads the round that
 * does fit - three one-word answers and one full page - and holds both halves:
 * the short answers are not padded to a quarter they did not need, and the page
 * is carried whole rather than cut to the same size as the words. */
static void scan_the_exchange_pays_each_answer_what_it_needs(void)
{
    if (!bench_fixture())
        return;

    knot_host_net_body_clear();
    ask("read four things");
    knot_loop_advance();   /* the turn opens and waits for its request */

    memset(knot_core.calls, 0, sizeof knot_core.calls);
    memset(knot_core.answer, 0, sizeof knot_core.answer);
    knot_core.answer_len = 0;
    knot_core.n_calls = 4;

    for (int i = 0; i < 4; i++) {
        snprintf(knot_core.calls[i].id, sizeof knot_core.calls[i].id, "call_%d", i);
        snprintf(knot_core.calls[i].name, sizeof knot_core.calls[i].name, "%s", "fs");
        knot_core.calls[i].args_len = 2;
        memcpy(knot_core.calls[i].args, "{}", 2);
        knot_core.calls[i].started = true;   /* the result is already in place */

        if (i < 3) {
            snprintf(knot_core.calls[i].result, sizeof knot_core.calls[i].result,
                     "tiny-%d", i);
            knot_core.calls[i].result_len =
                (uint16_t)strlen(knot_core.calls[i].result);
        } else {
            memset(knot_core.calls[i].result, 'x', KNOT_RESULT_MAX - 1);
            memcpy(knot_core.calls[i].result + KNOT_RESULT_MAX - 1 - 8,
                   "END-LONG", 8);
            knot_core.calls[i].result[KNOT_RESULT_MAX - 1] = '\0';
            knot_core.calls[i].result_len = (uint16_t)(KNOT_RESULT_MAX - 1);
        }
    }

    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();   /* the stream ends at DECIDE */

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_REQUEST; i++)
        knot_loop_advance();

    probe("turn: four calls reach their request", knot_core.state == KNOT_STATE_REQUEST);

    knot_loop_advance();   /* the request, which is where the body is sent */

    size_t len = 0;
    const char *body = knot_host_net_body(&len);
    int marks = 0;

    for (const char *p = body ? body : ""; (p = strstr(p, " [...]")) != NULL; p += 6)
        marks++;

    (void)len;

    probe("turn: the short answers are carried whole",
          body != NULL && strstr(body, "tiny-0") != NULL &&
              strstr(body, "tiny-2") != NULL);
    probe("turn: the full page is carried whole",
          body != NULL && strstr(body, "END-LONG") != NULL);
    probe("turn: nothing in a round that fits is cut", marks == 0);

    /* Leave the core where the next scan expects it: a turn that ends. */
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "done");
    knot_core.answer_len = 4;
    knot_core.n_calls = 0;
    knot_core.cur_call = 0;
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_IDLE; i++)
        knot_loop_advance();
}

/* The round cap is the board's promise about its own wire, not a sentence on the
 * question. A model that calls on the last round the loop will send used to end
 * the turn with nothing, and everything it had read was thrown away. It is asked
 * once more instead, with no tool table, and this scan reads that request: a turn
 * that reaches its cap still answers. */
static void scan_the_last_round_is_answered_without_tools(void)
{
    if (!bench_fixture())
        return;

    knot_core.cfg.max_tool_rounds = 1;
    knot_host_net_body_clear();

    ask("read it");
    knot_loop_advance();   /* the turn opens and waits for its request */

    memset(knot_core.calls, 0, sizeof knot_core.calls);
    memset(knot_core.answer, 0, sizeof knot_core.answer);
    knot_core.answer_len = 0;
    knot_core.n_calls = 1;
    knot_core.cur_call = 0;
    knot_core.rounds = 1;   /* the one round the setting allows is spent */
    snprintf(knot_core.calls[0].id, sizeof knot_core.calls[0].id, "call_a");
    snprintf(knot_core.calls[0].name, sizeof knot_core.calls[0].name, "%s", "fs");
    knot_core.calls[0].args_len = 2;
    memcpy(knot_core.calls[0].args, "{}", 2);

    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();   /* the stream ends at DECIDE */
    knot_loop_advance();   /* the cap is met: ASSEMBLE, not a failed turn */

    probe("turn: a call on the last round is not a failed turn",
          knot_core.state == KNOT_STATE_ASSEMBLE);

    for (int i = 0; i < 20 && knot_core.state != KNOT_STATE_REQUEST; i++)
        knot_loop_advance();

    probe("turn: the forced answer reaches its request",
          knot_core.state == KNOT_STATE_REQUEST);

    knot_loop_advance();   /* the request is sent */

    probe("turn: the forced answer offers no tool table",
          !knot_core.offered_tools);

    /* Leave the bench as the next scan expects to find it. */
    knot_core.cfg.max_tool_rounds = KNOT_TOOL_ROUNDS;
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "done");
    knot_core.answer_len = 4;
    knot_core.n_calls = 0;
    knot_core.cur_call = 0;
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_IDLE; i++)
        knot_loop_advance();
}


/* What the model actually reads. The scans above judge the state machine; this
 * one reads the request body - the one artefact the loop exists to build - and
 * holds its shape: one JSON object, the system message first, and the question
 * as the user's words with its own quotes escaped rather than closing the JSON
 * string around them. */
static void scan_the_request_reads_as_one_object(void)
{
    if (!bench_fixture())
        return;

    knot_host_net_body_clear();

    ask("who said \"hello\" to 小明?");
    knot_loop_advance();   /* idle -> assemble */
    knot_loop_advance();   /* assemble -> request */
    knot_loop_advance();   /* request(), which is where the body goes out */

    size_t len = 0;
    const char *body = knot_host_net_body(&len);

    /* The host's fake keeps the first 16 KiB of a body; a prompt that grows past
     * that is the thing this check should report, not a truncation it mistakes
     * for a broken object. The real ceiling is `KNOT_PROMPT_DEFAULT`, so a
     * prompt far inside it must still read whole here. */
    probe("prompt: the request is one whole JSON object",
          body != NULL && len < 16000 && knot_json_object_whole(body, len));
    probe("prompt: the first message is the system's",
          body != NULL && strstr(body, "\"messages\":[{\"role\":\"system\"") != NULL);
    probe("prompt: the question rides as the user's words",
          body != NULL && strstr(body, "\"role\":\"user\"") != NULL);
    probe("prompt: a quote in the question is escaped, not raw",
          body != NULL && strstr(body, "\\\"hello\\\"") != NULL);
    probe("prompt: and the characters outside ASCII survive",
          body != NULL && strstr(body, "小明") != NULL);

    knot_wire_feed("{\"t\":\"cancel\"}\n", 15);
    knot_loop_advance();
}

/* A 200 is the peer claiming it answered. A body it sent nothing usable in is
 * not an answer, whether the frames were junk or the model wrote only spacing:
 * committing it would put a blank line in front of the person and in the
 * journal, and the next prompt would quote that blank back as something the
 * board had said. The ending has to be the one a failed request gets. */
static void scan_a_stream_with_no_words_is_not_an_answer(void)
{
    size_t records = knot_log_count();

    knot_host_io_capture(true);
    knot_host_io_clear();

    ask("say something");
    knot_core.answer_len = 0;
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;     /* the fixture streams a whole answer */
    knot_core.state = KNOT_STATE_STREAMING;

    /* The stream ends, and then the turn is decided: two steps, because the end
     * of a stream is a state of its own. */
    knot_loop_advance();
    knot_loop_advance();

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("turn: a stream with no words is not said",
          out != NULL && !strstr(out, "\"t\":\"say\""));
    probe("turn: a 200 with no words is asked again, not reported",
          out != NULL && !strstr(out, "\"t\":\"err\"") && knot_core.retry_at != 0);
    probe("turn: the volume takes no record", knot_log_count() == records);
    probe("turn: the words are kept for another try", knot_core.question_held);
    probe("turn: the loop is idle with nothing owed",
          knot_core.state == KNOT_STATE_IDLE && !knot_core.has_question);

    knot_core.retry_at = 0;
    knot_core.attempts = 0;
    knot_loop_reset();
}

/* Spacing is not a word either, and a model that answers a newline has said as
 * little as one that answered nothing. */
static void scan_spacing_is_not_a_word(void)
{
    knot_host_io_capture(true);
    knot_host_io_clear();

    ask("say something");
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", " \n\t ");
    knot_core.answer_len = (uint16_t)strlen(knot_core.answer);
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;     /* the fixture streams a whole answer */
    knot_core.state = KNOT_STATE_STREAMING;

    knot_loop_advance();
    knot_loop_advance();

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("turn: spacing alone is not an answer",
          out != NULL && !strstr(out, "\"t\":\"say\"") && knot_core.retry_at != 0);
    probe("turn: spacing alone leaves the question held", knot_core.question_held);

    knot_core.retry_at = 0;
    knot_core.attempts = 0;
    knot_loop_reset();
}

/* A boundary turn - a seal, a condensation - runs with no question behind it, and
 * it streams an answer of its own. A question that arrives under one is the
 * person's next turn, not a reason to reset the exchange: taking the turn where
 * the words arrive would truncate the answer the boundary is still writing, and
 * the id on the cable would change mid-answer. The words wait, and their turn is
 * taken when the boundary lands in `idle`. */
static void scan_a_question_under_a_boundary_waits_for_it(void)
{
    char boundary_id[KNOT_ID_MAX];

    knot_host_io_capture(true);
    knot_host_io_clear();

    /* A seal in flight: the mode is CLOSE, no question is held, and the stream
     * has already written part of its answer. */
    knot_core.mode = KNOT_MODE_CLOSE;
    knot_core.has_question = false;
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "the band says");
    knot_core.answer_len = (uint16_t)strlen(knot_core.answer);
    snprintf(boundary_id, sizeof boundary_id, "%s", knot_core.turn_id);
    knot_core.state = KNOT_STATE_STREAMING;

    ask("what is the time");

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("boundary: the answer in flight is not reset",
          knot_core.answer_len == strlen("the band says"));
    probe("boundary: the turn id does not change mid-answer",
          strcmp(boundary_id, knot_core.turn_id) == 0);
    probe("boundary: the words are held for the turn after it",
          knot_core.has_question && knot_core.turn_pending);
    probe("boundary: the question is not refused as busy",
          out == NULL || !strstr(out, "busy"));

    /* The boundary ends and the held words get their own turn there: the id and
     * the counters are taken when `idle` runs, not when the words arrived. */
    knot_core.state = KNOT_STATE_IDLE;
    knot_loop_advance();

    probe("boundary: the held question opens a turn of its own",
          strcmp(boundary_id, knot_core.turn_id) != 0);
    probe("boundary: the turn is the held question",
          strcmp(knot_core.question, "what is the time") == 0);
    probe("boundary: nothing is still pending",
          !knot_core.turn_pending && knot_core.state == KNOT_STATE_ASSEMBLE);

    /* Leave the bench as the next scan expects to find it. */
    knot_core.question_len = 0;
    knot_core.has_question = false;
    knot_core.answer_len = 0;
    knot_core.state = KNOT_STATE_IDLE;
    knot_loop_reset();
}

/* A fold is not taken in front of the question. A window that overflows the
 * budget answers from the newest turns it can carry - the band is still on the
 * volume and the lookup still finds it - and the fold happens on the first idle
 * step after the turn ends. This scan reads both halves: the over-budget turn's
 * request is a turn, and the step after it opens a condensation with no question
 * behind it and no tool table on its request. */
static void scan_a_fold_is_taken_from_idle(void)
{
    char question[32];
    char answer[KNOT_A_MAX];

    if (!bench_fixture())
        return;

    memset(answer, 'y', 300);
    answer[300] = '\0';

    /* The shipped prompt files and the tool table take most of the default
     * budget, so a few dozen short turns are what overflow it. */
    for (unsigned i = 0; i < 60u; i++) {
        snprintf(question, sizeof question, "turn %u", i);
        (void)knot_memory_turn(question, (uint16_t)strlen(question), answer, 300u);
    }

    knot_host_net_body_clear();
    ask("what did we say");
    knot_loop_advance();   /* idle -> assemble */
    knot_loop_advance();   /* assemble -> request, with no fold in front of it */

    probe("turn: an over-budget question is answered rather than folded first",
          knot_core.state == KNOT_STATE_REQUEST &&
          knot_core.mode == KNOT_MODE_TURN);

    /* End the turn: one sentence and a terminator. */
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "an answer");
    knot_core.answer_len = (uint16_t)strlen("an answer");
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_IDLE; i++)
        knot_loop_advance();

    /* The first idle step after it: the fold the turn owed, with no question
     * behind it. */
    knot_loop_advance();

    probe("turn: the fold the turn owed is opened from idle",
          knot_core.mode == KNOT_MODE_SUMMARY &&
          knot_core.state == KNOT_STATE_ASSEMBLE);

    knot_loop_advance();   /* the band's prompt is built */
    probe("turn: the fold reaches its request",
          knot_core.state == KNOT_STATE_REQUEST);

    knot_loop_advance();   /* the fold's request is sent */

    probe("turn: a fold offers no tool table", !knot_core.offered_tools);

    /* End the fold, so the bench is idle for whoever runs next. */
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "a band");
    knot_core.answer_len = (uint16_t)strlen("a band");
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_IDLE; i++)
        knot_loop_advance();

    /* The turn after a fold must read the node it wrote, not a system message
     * cached before the node existed: the cache's key includes the node chain,
     * and this is what catches a key that forgot it. */
    knot_host_net_body_clear();
    ask("what do you remember");
    for (int i = 0; i < 6 && knot_core.state != KNOT_STATE_REQUEST; i++)
        knot_loop_advance();
    knot_loop_advance();   /* the request is sent */

    size_t len = 0;
    const char *body = knot_host_net_body(&len);

    (void)len;

    probe("turn: the node a fold wrote reaches the next prompt",
          body != NULL && strstr(body, "a band") != NULL);

    /* Leave the turn whole. */
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "done");
    knot_core.answer_len = 4;
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_IDLE; i++)
        knot_loop_advance();
}

/* A session boundary is a silence between turns, and it is taken from idle now.
 * A board that waits for the next question to seal puts a whole request in front
 * of the person who asked it; a board that seals when the silence elapses puts
 * the same request where nobody is waiting. The host clock can be moved instead
 * of waited out, so this reads the whole path: no seal before the interval, a
 * close opened from idle after it, and a window that is empty when the resume is
 * written. */
static void scan_the_seal_is_taken_from_idle(void)
{
    if (!bench_fixture())
        return;

    probe("seal: session.idle can be shortened",
          knot_settings_set("session.idle", "1") == KNOT_SET_OK);

    ask("tell me about the lighthouse");
    knot_loop_advance();   /* the turn opens and waits for its request */

    snprintf(knot_core.answer, sizeof knot_core.answer, "%s",
             "a beacon on the coast");
    knot_core.answer_len = (uint16_t)strlen("a beacon on the coast");
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_IDLE; i++)
        knot_loop_advance();

    /* The interval has not passed: idle must not seal. */
    knot_loop_advance();
    probe("seal: a short silence does not close the session",
          knot_core.mode == KNOT_MODE_TURN && knot_core.state == KNOT_STATE_IDLE);

    /* Move the monotonic clock past the setting. */
    knot_host_clock_skip(61000u);

    knot_loop_advance();   /* idle sees the silence and opens the close */
    probe("seal: the silence opens a close from idle",
          knot_core.state == KNOT_STATE_ASSEMBLE);

    knot_loop_advance();   /* the close's prompt is built */
    probe("seal: the close reaches its request",
          knot_core.state == KNOT_STATE_REQUEST &&
          knot_core.mode == KNOT_MODE_CLOSE);

    knot_loop_advance();   /* the close's request is sent */

    size_t len = 0;
    const char *body = knot_host_net_body(&len);

    (void)len;

    probe("seal: a close offers no tool table",
          body != NULL && strstr(body, "\"tools\":") == NULL);

    /* End the seal: its answer is the resume the next session starts from. */
    /* The resume has to say something about the turns it covers: the memory
     * refuses one that shares no word with them, which is the guard this scan
     * would otherwise trip over. */
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s",
             "we discussed the lighthouse and the coast");
    knot_core.answer_len = (uint16_t)strlen(
        "we discussed the lighthouse and the coast");
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_IDLE; i++)
        knot_loop_advance();

    probe("seal: the seal empties the window", knot_window_turns() == 0);

    probe("seal: session.idle is restored",
          knot_settings_set("session.idle", "10") == KNOT_SET_OK);
}

/* A silence that reaches a board which cannot send must end the boundary, not
 * re-arm it. A close refused before it became a close used to be read as a
 * failed turn, so the silence stayed armed and the board put an `err` on the
 * cable every other step, for ever. */
static void scan_a_close_that_cannot_be_sent_is_not_retried(void)
{
    if (!bench_fixture())
        return;

    probe("seal: session.idle can be shortened for the retry scan",
          knot_settings_set("session.idle", "1") == KNOT_SET_OK);

    ask("a turn before the silence");
    knot_loop_advance();

    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "an answer");
    knot_core.answer_len = (uint16_t)strlen("an answer");
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_IDLE; i++)
        knot_loop_advance();

    /* The silence is real, and the board cannot build a handshake. */
    knot_host_clock_skip(122000u);   /* absolute: the previous scan left 61000 */
    knot_host_net_block("no answer: this heap cannot hold one handshake");

    knot_loop_advance();   /* idle sees the silence and opens the close */
    probe("seal: the refused close is opened once",
          knot_core.state == KNOT_STATE_ASSEMBLE);

    int assembles = 0;

    for (int i = 0; i < 20; i++) {
        knot_loop_advance();

        if (knot_core.state == KNOT_STATE_ASSEMBLE)
            assembles++;
    }

    probe("seal: a close it cannot send is not retried", assembles == 0);
    probe("seal: the board waits for the next question", knot_core.state == KNOT_STATE_IDLE);

    /* The question that never was must leave no clock running: a leaked
     * `g_turn_start` here used to keep `/api/sys` busy until the ceiling fired
     * a slow failure on an idle board. */
    knot_agent_status_t st;

    knot_agent_status(&st);
    probe("seal: a refused close leaves no turn clock", !st.busy && st.elapsed_ms == 0);

    knot_host_net_block(NULL);
    knot_settings_set("session.idle", "10");
    knot_loop_reset();
}

/* A question that arrives between the step that queued a fold and the step that
 * builds it used to be answered under the previous turn's id: the held question
 * was never minted, and `say` went out naming a turn that had already closed. */
static void scan_a_question_during_a_fold_gets_its_own_turn_id(void)
{
    char question[32];
    char answer[KNOT_A_MAX];
    char before[KNOT_ID_MAX + 1];

    if (!bench_fixture())
        return;

    memset(answer, 'y', 300);
    answer[300] = '\0';

    for (unsigned i = 0; i < 60u; i++) {
        snprintf(question, sizeof question, "turn %u", i);
        (void)knot_memory_turn(question, (uint16_t)strlen(question), answer, 300u);
    }

    ask("the question before the fold");

    /* Two steps: idle opens the turn, and the assembler runs - which is where
     * the over-budget window is noticed and the fold is queued. */
    for (int i = 0; i < 4 && knot_core.state != KNOT_STATE_REQUEST; i++)
        knot_loop_advance();

    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "an answer");
    knot_core.answer_len = (uint16_t)strlen("an answer");
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_IDLE; i++)
        knot_loop_advance();

    /* The window is over budget, so idle queues the fold and stops. */
    knot_loop_advance();
    probe("turn: a fold is waiting to be built",
          knot_core.state == KNOT_STATE_ASSEMBLE &&
          knot_core.mode == KNOT_MODE_SUMMARY);

    snprintf(before, sizeof before, "%s", knot_core.turn_id);

    /* A question arrives before that step. */
    ask("the question under the fold");
    knot_loop_advance();

    probe("turn: a question under a fold gets its own turn id",
          strcmp(before, knot_core.turn_id) != 0);
    probe("turn: and it is not left pending", !knot_core.turn_pending);
    probe("turn: it is a turn, not the fold",
          knot_core.mode == KNOT_MODE_TURN &&
          knot_core.state == KNOT_STATE_REQUEST);

    /* Taking over the fold must also take a fresh clock: without it this turn
     * has no ceiling at all. */
    knot_host_io_capture(true);
    knot_host_io_clear();
    knot_core.attempts = KNOT_TURN_ATTEMPTS;
    knot_host_clock_skip(423000);   /* absolute: the close scan left 122000 */
    knot_loop_advance();

    size_t len = 0;
    const char *out = knot_host_io_captured(&len);

    probe("turn: a question that pre-empts a fold keeps its deadline",
          knot_core.state == KNOT_STATE_IDLE && out != NULL &&
          strstr(out, "slow") != NULL);

    knot_host_clock_skip(0);
    knot_loop_reset();
    knot_core.has_question = false;
    knot_core.state = KNOT_STATE_IDLE;
}

/* A table wider than one request used to mean the tail of the capability was
 * lost. Now the shared vocabulary and a `tool` row are offered, and the row a
 * turn asks for is pinned into the next round: this scan builds a table that
 * cannot fit, reads the offered array, calls `tool`, and reads it again. */
static void scan_a_table_wider_than_one_request(void)
{
    static char schema[1100];
    static char names[6][8];
    static knot_tool_t rows[6];
    static const char head[] =
        "{\"type\":\"object\",\"properties\":{\"x\":{\"type\":\"string\","
        "\"description\":\"";
    static const char tail[] = "\"}}}";
    size_t at = 0;

    if (!bench_fixture())
        return;

    memcpy(schema, head, sizeof head - 1);
    at = sizeof head - 1;
    memset(schema + at, 'a', 800);
    at += 800;
    memcpy(schema + at, tail, sizeof tail);

    for (int i = 0; i < 6; i++) {
        snprintf(names[i], sizeof names[i], "big%d", i);
        rows[i] = (knot_tool_t){
            .name = names[i],
            .summary = "A row only this scan needs.",
            .schema = schema,
            .caps = 0,
            .start = big_start,
        };
    }

    knot_tools_register(rows, 6);
    knot_tools_set_observed(KNOT_CAP_PANEL | KNOT_CAP_CARD | KNOT_CAP_MIC |
                            KNOT_CAP_SPEAKER | KNOT_CAP_CAMERA);

    probe("tools: a table wider than a request is noticed",
          knot_tools_selecting());

    ask("what can you do");
    for (int i = 0; i < 4 && knot_core.state != KNOT_STATE_REQUEST; i++)
        knot_loop_advance();

    uint16_t tlen = 0;
    const char *table = knot_model_tools(&tlen);

    probe("tools: the tail is not in the offered array",
          table != NULL && strstr(table, "\"big0\"") == NULL);
    probe("tools: the way back is offered", table != NULL &&
          strstr(table, "\"tool\"") != NULL);

    /* The model asks for the row it cannot see. */
    memset(knot_core.calls, 0, sizeof knot_core.calls);
    knot_core.n_calls = 1;
    knot_core.cur_call = 0;
    snprintf(knot_core.calls[0].id, sizeof knot_core.calls[0].id, "m1");
    snprintf(knot_core.calls[0].name, sizeof knot_core.calls[0].name, "%s", "tool");
    snprintf(knot_core.calls[0].args, sizeof knot_core.calls[0].args,
             "%s", "{\"name\":\"big0\"}");
    knot_core.calls[0].args_len = (uint16_t)strlen(knot_core.calls[0].args);
    knot_core.state = KNOT_STATE_EXECUTE;

    for (int i = 0; i < 20 && knot_core.state != KNOT_STATE_REQUEST; i++)
        knot_loop_advance();

    probe("tools: the schema came back",
          strstr(knot_core.calls[0].result, "\"type\":\"object\"") != NULL);

    table = knot_model_tools(&tlen);
    probe("tools: asking for a row pins it into the next request",
          table != NULL && strstr(table, "\"big0\"") != NULL);

    /* Leave the turn whole. */
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "done");
    knot_core.answer_len = 4;
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_IDLE; i++)
        knot_loop_advance();
}

static const char *asked_body(const char *question, size_t *len)
{
    knot_host_net_body_clear();
    ask(question);

    for (int i = 0; i < 8 && knot_core.state != KNOT_STATE_REQUEST; i++)
        knot_loop_advance();
    knot_loop_advance();
    return knot_host_net_body(len);
}

static void finish_a_request(void)
{
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "done");
    knot_core.answer_len = 4;
    knot_core.net_status = 200;
    knot_core.net_done = true;
    knot_core.saw_done = true;
    knot_core.state = KNOT_STATE_STREAMING;

    for (int i = 0; i < 40 && knot_core.state != KNOT_STATE_IDLE; i++)
        knot_loop_advance();
}

static bool policy_call(const char *op, const char *text)
{
    char json[768];
    char out[KNOT_FS_TEXT_MAX];
    size_t used = 0;

    if (text) {
        snprintf(json, sizeof json,
                 "{\"op\":\"%s\",\"path\":\"%s\",\"text\":\"%s\"}", op,
                 KNOT_PROMPT_AGENTS_PATH, text);
    } else {
        snprintf(json, sizeof json, "{\"op\":\"%s\",\"path\":\"%s\"}", op,
                 KNOT_PROMPT_AGENTS_PATH);
    }

    knot_tool_rc_t rc = knot_fs_run(json, strlen(json), out, sizeof out, &used);

    return rc == KNOT_TOOL_DONE && knot_card_settle();
}

/* A policy edit is visible on the very next request, and a removal is visible
 * too. The writes travel through the real file tool and its deferred settle,
 * which is where the cache's generation has to move. The host's POSIX file tool
 * and its in-memory prompt backend are mirrored without calling the audit: on a
 * board both paths address the same filesystem. */
static void scan_policy_edits_invalidate_the_system_cache(void)
{
    char root[] = "/tmp/knot-turn-policy-XXXXXX";

    if (!bench_fixture() || !mkdtemp(root))
        return;

    knot_host_set_root(root);

    probe("prompt: the original policy is planted",
          knot_file_write(KNOT_PROMPT_AGENTS_PATH, "ORIGINAL_POLICY",
                          sizeof "ORIGINAL_POLICY" - 1u) ==
              (long)(sizeof "ORIGINAL_POLICY" - 1u));
    (void)knot_prompt_audit();

    size_t len = 0;
    const char *body = asked_body(
        "policy one, kept long so it is a question and not a page reading", &len);

    probe("prompt: the first request caches the original policy",
          body && strstr(body, "ORIGINAL_POLICY") != NULL);
    finish_a_request();

    probe("prompt: the host backend mirrors the replacement",
          knot_file_write(KNOT_PROMPT_AGENTS_PATH, "UPDATED_POLICY",
                          sizeof "UPDATED_POLICY" - 1u) ==
              (long)(sizeof "UPDATED_POLICY" - 1u));
    probe("prompt: the replacement is written",
          policy_call("write", "UPDATED_POLICY"));
    body = asked_body(
        "policy two, kept long so it is a question and not a page reading", &len);

    probe("prompt: a settled write invalidates the cached system message",
          body && strstr(body, "UPDATED_POLICY") != NULL &&
          strstr(body, "ORIGINAL_POLICY") == NULL);
    finish_a_request();

    probe("prompt: the host backend mirrors the removal",
          knot_file_remove(KNOT_PROMPT_AGENTS_PATH));
    probe("prompt: the policy is removed", policy_call("rm", NULL));
    body = asked_body(
        "policy three, kept long so it is a question and not a page reading", &len);

    probe("prompt: a removal invalidates the cached system message",
          body && strstr(body, "UPDATED_POLICY") == NULL &&
          !knot_prompt_policy_loads(1));
    finish_a_request();

    char path[256];
    snprintf(path, sizeof path, "%s/prompt", root);
    (void)rmdir(path);
    (void)rmdir(root);
    knot_host_set_root("/");
    (void)knot_prompt_audit();
}

/* A node's prose is stable across a zone change, but the date in front of it is
 * not. Fixed at 06:00 UTC, +08:00 and -12:00 fall on different days. */
static void scan_a_zone_change_invalidates_seed_dates(void)
{
    char file[KNOT_SESSION_NAME_MAX + 1];

    knot_host_clock_set(1794722400);
    probe("memory: the dated bench resets", knot_memory_reset() == 0);

    const char q[] = "date question";
    const char a[] = "date answer";
    const char summary[] = "dated memory";

    probe("memory: a dated node is written",
          knot_memory_turn(q, sizeof q - 1u, a, sizeof a - 1u) &&
          knot_memory_fold(summary, sizeof summary - 1u, 1, sizeof summary - 1u,
                           file, sizeof file) == KNOT_WRITE_OK);

    size_t len = 0;
    const char *body = asked_body(
        "timezone one, kept long so it is a question and not a page reading", &len);

    probe("memory: the initial zone dates the node",
          body && strstr(body, "[2026-11-15]") != NULL);
    finish_a_request();

    probe("memory: the zone changes",
          knot_settings_set("time.utc_offset", "-12:00") == KNOT_SET_OK);
    body = asked_body(
        "timezone two, kept long so it is a question and not a page reading", &len);

    probe("memory: the next prompt uses the new zone's date",
          body && strstr(body, "[2026-11-14]") != NULL &&
          strstr(body, "[2026-11-15]") == NULL);
    finish_a_request();

    (void)knot_settings_set("time.utc_offset", "");
    knot_host_clock_none(true);
    knot_loop_reset();
}

/* The owner layer: five settings, one derived block in the system message. A
 * board that was never told sends the prompt it always did; once told, the
 * block rides the prompt with its values escaped; a later settings write
 * rebuilds the cached prefix, so the next turn reads the new facts. */
static void scan_the_owner_layer_holds(void)
{
    if (!bench_fixture())
        return;

    size_t len = 0;
    const char *body;

    /* Empty is the honest "not set", and it is accepted rather than refused. */
    probe("settings: an owner field accepts empty as unset",
          knot_settings_set("owner.name", "") == KNOT_SET_OK);

    /* The shape is enforced at the door, like every other row. */
    probe("settings: a name past its cap is refused",
          knot_settings_set("owner.name",
                            "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
                            "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx") ==
              KNOT_SET_INVALID);

    /* Unset, the prompt is byte-for-byte the one it always was. */
    body = asked_body(
        "owner one, kept long so it is a question and not a page reading", &len);
    probe("prompt: no owner block while nothing is set",
          body && strstr(body, "Who you work for") == NULL);
    finish_a_request();

    probe("settings: the owner and the board's mailbox are set",
          knot_settings_set("owner.name", "王\"x") == KNOT_SET_OK &&
          knot_settings_set("owner.city", "深圳") == KNOT_SET_OK &&
          knot_settings_set("agentmail.user", "knot@example.com") == KNOT_SET_OK);

    body = asked_body(
        "owner two, kept long so it is a question and not a page reading", &len);
    probe("prompt: the block names the person",
          body && strstr(body, "Who you work for") != NULL);
    probe("prompt: the name's quote is escaped, not raw",
          body && strstr(body, "王\\\"x") != NULL);
    probe("prompt: and the characters outside ASCII survive",
          body && strstr(body, "深圳") != NULL);
    probe("prompt: the block names the agent's own mailbox",
          body && strstr(body, "mail: knot@example.com") != NULL);
    finish_a_request();

    /* A settings write between two turns rebuilds the cached prefix. */
    probe("settings: the owner's name changes",
          knot_settings_set("owner.name", "李四") == KNOT_SET_OK);

    body = asked_body(
        "owner three, kept long so it is a question and not a page reading", &len);
    probe("prompt: the next turn reads the new name",
          body && strstr(body, "李四") != NULL &&
          strstr(body, "王\\\"x") == NULL);
    finish_a_request();

    /* Leave the bench as the next scan expects: no owner at all, and a loop
     * freshly reset the way a test that drove turns owes its successor. */
    (void)knot_settings_reset("owner.name");
    (void)knot_settings_reset("owner.city");
    (void)knot_settings_reset("agentmail.user");
    knot_loop_reset();
}

/* The turn is the core's shared work, and each of the three resources it takes
 * is claimed at the moment the work starts and given back the moment it stops.
 * The agent (`tui`) is the one app this bench runs, and it declares all three,
 * so its holdings are read straight off the registry: the turn while a turn is
 * open, the wire while a request is in flight, and the speaker while the answer
 * is being said. */
static void scan_a_turn_claims_the_resources_it_uses(void)
{
    if (!bench_fixture())
        return;

    probe("res: an idle agent holds neither the turn nor the wire",
          (knot_app_held("tui") & (KNOT_RES_TURN | KNOT_RES_WIRE)) == 0);

    ask("tell me about the lighthouse");
    knot_loop_advance();   /* the turn opens: idle -> assemble */

    probe("res: the opened turn claims the turn",
          (knot_app_held("tui") & KNOT_RES_TURN) != 0);

    knot_loop_advance();   /* assemble -> request */
    knot_loop_advance();   /* request() sends the body and takes the wire */

    probe("res: the request in flight holds the wire",
          (knot_app_held("tui") & KNOT_RES_WIRE) != 0);

    finish_a_request();

    probe("res: the finished turn releases the wire",
          (knot_app_held("tui") & KNOT_RES_WIRE) == 0);
    probe("res: and releases the turn",
          (knot_app_held("tui") & KNOT_RES_TURN) == 0);
}

int main(void)
{
    if (!boot()) {
        fprintf(stderr, "turn: the bench did not boot\n");
        return 1;
    }

    scan_the_address_is_what_a_turn_needs();
    scan_refuses_before_the_prompt();
    scan_a_hopeless_failure_is_not_tried_again();
    scan_a_dropped_socket_says_the_words_again();
    scan_patience_runs_out_with_a_reason();
    scan_a_silent_peer_ends_the_turn();
    scan_builds_when_the_wire_can_carry();
    scan_a_plain_request_ignores_the_handshake();
    scan_a_committed_answer_ends_with_an_empty_say();
    scan_a_cut_stream_is_not_an_answer();
    scan_a_200_without_a_terminator_is_still_cut();
    scan_a_retry_does_not_get_a_fresh_ceiling();
    scan_a_claimed_receipt_is_asked_again();
    scan_a_glass_claim_with_no_call_is_asked_again();
    scan_a_write_claim_with_no_call_is_asked_again();
    scan_a_turn_that_called_nothing_is_said();
    scan_a_round_that_calls_keeps_its_last_words();
    scan_a_result_that_misses_its_share_is_marked();
    scan_four_full_pages_fit();
    scan_the_exchange_pays_each_answer_what_it_needs();
    scan_the_last_round_is_answered_without_tools();
    scan_the_request_reads_as_one_object();
    scan_a_stream_with_no_words_is_not_an_answer();
    scan_spacing_is_not_a_word();
    scan_a_question_under_a_boundary_waits_for_it();
    scan_the_seal_is_taken_from_idle();
    scan_a_fold_is_taken_from_idle();
    scan_a_close_that_cannot_be_sent_is_not_retried();
    scan_a_question_during_a_fold_gets_its_own_turn_id();
    scan_a_table_wider_than_one_request();
    scan_policy_edits_invalidate_the_system_cache();
    scan_a_zone_change_invalidates_seed_dates();
    scan_the_owner_layer_holds();
    scan_a_turn_claims_the_resources_it_uses();

    if (g_failures) {
        fprintf(stderr, "turn: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("turn: %u checks passed\n", g_checks);
    return 0;
}
