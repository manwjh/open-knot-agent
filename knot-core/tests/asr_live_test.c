/* L0: live /v1/tools/asr sessions, binary PCM in and events back. */

#include "asr/asr.h"
#include "knot/asr.h"

#include "knot/audio.h"
#include "knot/config.h"
#include "knot/log.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "text/text.h"
#include "knot_internal.h"

#include "host.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned g_checks;
static unsigned g_failures;
static char g_root[256];
static int16_t g_frame[KNOT_AUDIO_FRAME];
static char g_part[256];
static char g_final[256];
static char g_take[512];
static unsigned g_finals;
static int g_end = 2;

static void on_text(const char *text, size_t n, bool final, void *user)
{
    (void)user;
    if (!text || n == 0)
        return;
    if (final) {
        size_t keep = n < sizeof g_final - 1u ? n : sizeof g_final - 1u;
        size_t have = strlen(g_take);

        memcpy(g_final, text, keep);
        g_final[keep] = '\0';
        if (have + n < sizeof g_take) {
            memcpy(g_take + have, text, n);
            g_take[have + n] = '\0';
        }
        g_finals++;
        return;
    }
    /* A draft is a snapshot: a later one replaces it. */
    size_t keep = n < sizeof g_part - 1u ? n : sizeof g_part - 1u;

    memcpy(g_part, text, keep);
    g_part[keep] = '\0';
}

static void on_end(int status, const char *note, void *user)
{
    (void)note;
    (void)user;
    g_end = status;
}

static const knot_asr_sink_t SINK = { on_text, on_end, NULL };

static void reset_sink(void)
{
    g_part[0] = '\0';
    g_final[0] = '\0';
    g_take[0] = '\0';
    g_finals = 0;
    g_end = 2;
}

static bool open_fmt(knot_asr_fmt_t fmt)
{
    reset_sink();
    return knot_asr_open(fmt, &SINK) && knot_asr_begin();
}

static void probe(const char *name, bool ok)
{
    g_checks++;
    if (ok)
        return;
    g_failures++;
    fprintf(stderr, "  %s\n", name);
}

static bool boot(void)
{
    snprintf(g_root, sizeof g_root, "/tmp/knot-live-XXXXXX");
    if (!mkdtemp(g_root)) {
        fprintf(stderr, "live: temp dir failed\n");
        return false;
    }
    knot_host_set_root(g_root);
    knot_store_t *flash = knot_store_open();

    if (!flash || knot_log_init(flash) != 0)
        return false;
    if (knot_settings_open(knot_host_kv()) != 0)
        return false;
    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;
    if (knot_settings_set("tools.base", "http://127.0.0.1") != KNOT_SET_OK)
        return false;
    for (unsigned i = 0; i < KNOT_AUDIO_FRAME; i++)
        g_frame[i] = ((i / 40u) & 1u) ? (int16_t)-8000 : 8000;
    return true;
}

static void finish(void)
{
    knot_asr_end();
    for (unsigned i = 0; i < 400u && knot_asr_busy(); i++)
        knot_asr_poll();
}

static void a_session_sends_binary_pcm(void)
{
    probe("a live session opens", open_fmt(KNOT_ASR_PCM16));
    probe("it is capturing", knot_asr_capturing());
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    for (unsigned i = 0; i < 10u; i++) {
        knot_asr_write(g_frame, KNOT_AUDIO_FRAME);
        for (unsigned p = 0; p < 4u; p++)
            knot_asr_poll();
    }
    probe("every frame reached the socket",
          knot_host_ws_audio() == 10u * KNOT_AUDIO_FRAME * 2u);
    probe("nothing was dropped on the way", knot_asr_dropped() == 0);
    probe("the uplink is PCM", strcmp(knot_host_ws_format(), "pcm") == 0);

    size_t head_n = 0;
    const uint8_t *head = knot_host_ws_audio_head(&head_n);

    probe("the first bytes are the first sample",
          head_n >= 2u && head[0] == 0x40 && head[1] == 0x1f);
    finish();
    probe("the session ends", !knot_asr_busy() && g_end == 0);
    probe("the finished words came back", strcmp(g_final, "hello") == 0);
    size_t len = 0;
    const char *sent = knot_host_ws_sent(&len);

    probe("the close is finish_audio",
          sent && strstr(sent, "{\"event\":\"finish_audio\"}") != NULL);
    probe("only one finish was sent", knot_host_ws_commits() == 1u);
}

/* A reader that does not drain the pool loses frames, is counted, and the live
 * session fails so the caller can use the WAV instead of asking a sentence with
 * a hole in it. */
static void a_slow_socket_drops_frames_and_says_so(void)
{
    knot_host_ws_clear();
    reset_sink();
    probe("a session opens before the stall", open_fmt(KNOT_ASR_PCM16));
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();

    const unsigned frames = KNOT_ASR_POOL_SAMPLES / KNOT_AUDIO_FRAME + 40u;

    for (unsigned i = 0; i < frames; i++)
        knot_asr_write(g_frame, KNOT_AUDIO_FRAME);
    probe("the pool has a bound", knot_asr_dropped() > 0);

    for (unsigned i = 0; i < 20u && knot_asr_busy(); i++)
        knot_asr_poll();
    probe("the degraded live session ended", !knot_asr_busy());
    probe("the reason names the loss",
          strstr(knot_asr_note(), "lost") != NULL);
}

/* The service sends the current sentence as a snapshot and settles it with
 * `finish_text`; one take may settle several sentences. A turn joins them;
 * the sink sees each draft as a replacement, never as another piece. */
static void text_is_a_snapshot_and_finish_text_settles(void)
{
    knot_host_ws_clear();
    reset_sink();
    probe("snapshot: a session opens", open_fmt(KNOT_ASR_PCM_STREAM));
    knot_asr_write(g_frame, KNOT_AUDIO_FRAME);
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();

    knot_host_ws_event("{\"event\":\"text\",\"text\":\"今天\"}");
    knot_host_ws_event("{\"event\":\"text\",\"text\":\"今天天气不错。\"}");
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    probe("snapshot: the later draft replaced the earlier one",
          strcmp(g_part, "今天天气不错。") == 0);

    knot_host_ws_event("{\"event\":\"finish_text\",\"text\":\"今天天气不错。\"}");
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    probe("snapshot: the sentence settled",
          strcmp(g_final, "今天天气不错。") == 0);

    knot_host_ws_event("{\"event\":\"text\",\"text\":\"我们\"}");
    knot_host_ws_event("{\"event\":\"text\",\"text\":\"我们出去走走。\"}");
    knot_host_ws_event("{\"event\":\"finish_text\",\"text\":\"我们出去走走。\"}");
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    probe("snapshot: the new draft starts after the settled one",
          strcmp(g_part, "我们出去走走。") == 0);
    probe("snapshot: both sentences settled", g_finals == 2u);
    probe("snapshot: the take is their join",
          strcmp(g_take, "今天天气不错。我们出去走走。") == 0);

    finish();
    probe("snapshot: the session ends cleanly", g_end == 0);
}

/* A capped log preview must not cut a UTF-8 character in half: the page reads
 * the trace as text, and a torn sequence renders as a replacement glyph. */
static void a_trace_preview_keeps_characters_whole(void)
{
    static const char sentence[] =
        "黄世勋本身呢，只有英伟达百分之三点二几的股份，并不是他的全部。";
    char event[256];
    knot_asr_trace_t lines[64];
    uint32_t cursor = 0;
    bool lost = false;

    probe("preview: a snapshot session opens", open_fmt(KNOT_ASR_PCM_STREAM));
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    snprintf(event, sizeof event,
             "{\"event\":\"finish_text\",\"text\":\"%s\"}", sentence);
    knot_host_ws_event(event);
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    probe("preview: the sentence settled", strcmp(g_final, sentence) == 0);

    unsigned n = knot_asr_trace_read(0, lines, 64, &cursor, &lost);
    bool seen = false;
    bool whole = true;

    for (unsigned i = 0; i < n; i++) {
        if (strstr(lines[i].text, "asr: finish_text") == NULL)
            continue;
        seen = true;
        whole = knot_text_valid_utf8(lines[i].text, strlen(lines[i].text));
    }
    probe("preview: the finish_text line is in the trace", seen);
    probe("preview: it ends on a character boundary", whole);
    knot_asr_interrupt();
}

/* The word "language" is transcript text, not a header: a snapshot that
 * contains it is delivered whole, and a settled sentence that contains it is
 * kept whole. */
static void the_word_language_is_kept(void)
{
    probe("a mixed snapshot opens", open_fmt(KNOT_ASR_PCM_STREAM));
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    knot_host_ws_event("{\"event\":\"text\",\"text\":\"The \"}");
    knot_host_ws_event("{\"event\":\"text\",\"text\":\"The language\"}");
    knot_host_ws_event(
        "{\"event\":\"text\",\"text\":\"The language design is hard\"}");
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    probe("the word \"language\" is kept in a snapshot",
          strcmp(g_part, "The language design is hard") == 0);
    knot_asr_interrupt();

    probe("a mixed final opens", open_fmt(KNOT_ASR_PCM_STREAM));
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    knot_host_ws_event(
        "{\"event\":\"finish_text\",\"text\":\"这个 language 参数是 important\"}");
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    probe("the final is kept whole",
          strcmp(g_final, "这个 language 参数是 important") == 0);
    probe("the transcript names no language", knot_asr_language()[0] == '\0');
    knot_asr_interrupt();
}

/* A settled sentence that names its language fills the ASR language the TTS
 * `owner.lang`-unset path reads back. */
static void the_named_language_is_kept(void)
{
    knot_host_ws_clear();
    reset_sink();
    probe("lang: a stream opens", open_fmt(KNOT_ASR_PCM_STREAM));
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    knot_host_ws_event(
        "{\"event\":\"finish_text\",\"text\":\"hello\",\"language\":\"English\"}");
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    probe("lang: the named language is kept",
          strcmp(knot_asr_language(), "English") == 0);
    knot_asr_interrupt();
}

/* A stream may end on the English word "language". It is already part of the
 * snapshot; finish only closes the session. */
static void a_finish_keeps_the_snapshot(void)
{
    probe("a stream opens on a last word", open_fmt(KNOT_ASR_PCM_STREAM));
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    knot_host_ws_event(
        "{\"event\":\"text\",\"text\":\"Do you speak language\"}");
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    probe("the last word is already on the line",
          strcmp(g_part, "Do you speak language") == 0);
    knot_host_ws_event("{\"event\":\"finish\",\"code\":\"success\"}");
    for (unsigned i = 0; i < 8u && knot_asr_busy(); i++)
        knot_asr_poll();
    probe("the finished stream still has words", g_end == 0);
}

/* A session starts where the caller begins it, at the current sample; the
 * pool is uploaded from there, not from a VAD edge. */
static void a_session_begins_where_the_caller_says(void)
{
    knot_host_ws_clear();
    reset_sink();
    probe("a key opens a session", knot_asr_open(KNOT_ASR_PCM16, &SINK));
    probe("the key starts it", knot_asr_begin());
    probe("it is capturing at once", knot_asr_capturing());
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();

    for (unsigned i = 0; i < 8u; i++)
        knot_asr_write(g_frame, KNOT_AUDIO_FRAME);

    for (unsigned i = 0; i < 200u && knot_host_ws_audio() == 0; i++)
        knot_asr_poll();
    probe("the pool uploads from the begin", knot_host_ws_audio() > 0);
    probe("the pool kept the frames", knot_asr_dropped() == 0);

    finish();
    probe("the session ended at the caller", g_end == 0 &&
          strcmp(g_final, "hello") == 0);
}

/* A live turn steps back over the preroll. The first sample uploaded is the
 * oldest of those frames, not the sample written after begin. */
static void a_preroll_is_the_start_of_the_session(void)
{
    int16_t frame[KNOT_AUDIO_FRAME];
    const uint8_t *head;
    size_t head_n = 0;

    memset(frame, 0, sizeof frame);
    knot_host_ws_clear();
    reset_sink();
    for (unsigned i = 0; i < KNOT_AUDIO_PREROLL; i++) {
        frame[0] = (int16_t)(1000 + i);
        knot_asr_write(frame, KNOT_AUDIO_FRAME);
    }
    probe("a preroll session opens", knot_asr_open(KNOT_ASR_PCM16, &SINK));
    probe("the preroll begins behind the cursor", knot_asr_begin_preroll());
    frame[0] = 2000;
    knot_asr_write(frame, KNOT_AUDIO_FRAME);
    for (unsigned i = 0; i < 40u && knot_host_ws_audio() == 0; i++)
        knot_asr_poll();
    head = knot_host_ws_audio_head(&head_n);
    probe("the preroll reached the socket",
          head_n >= 2u && head[0] == 0xe8 && head[1] == 0x03);
    knot_asr_interrupt();
}

/* Putting the ear down discards the pool's window: the next session's preroll
 * steps back only to the drop, never over audio that was already heard. */
static void a_preroll_does_not_reach_before_the_last_drop(void)
{
    int16_t frame[KNOT_AUDIO_FRAME];
    const uint8_t *head;
    size_t head_n = 0;

    memset(frame, 0, sizeof frame);
    knot_host_ws_clear();
    reset_sink();

    /* The last round's audio, which the ear came down over. */
    for (unsigned i = 0; i < KNOT_AUDIO_PREROLL; i++) {
        frame[0] = (int16_t)(1000 + i);
        knot_asr_write(frame, KNOT_AUDIO_FRAME);
    }

    /* The ear is put down: the window and its floor move to now. */
    knot_asr_drain_pool();

    /* The ear is armed again; less than a preroll of new audio has arrived. */
    frame[0] = 2000;
    knot_asr_write(frame, KNOT_AUDIO_FRAME);

    probe("drop: a session opens", knot_asr_open(KNOT_ASR_PCM16, &SINK));
    probe("drop: the preroll begins", knot_asr_begin_preroll());
    frame[0] = 3000;
    knot_asr_write(frame, KNOT_AUDIO_FRAME);
    for (unsigned i = 0; i < 40u && knot_host_ws_audio() == 0; i++)
        knot_asr_poll();
    head = knot_host_ws_audio_head(&head_n);
    probe("drop: the preroll stays after the drop",
          head_n >= 2u && head[0] == 0xd0 && head[1] == 0x07);
    knot_asr_interrupt();
}

static void a_partial_sample_is_sent_whole(void)
{
    int16_t one = 1000;

    knot_host_ws_clear();
    reset_sink();
    probe("a session opens for one sample",
          knot_asr_open(KNOT_ASR_PCM16, &SINK) && knot_asr_begin());
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    knot_asr_write(&one, 1);
    finish();
    probe("the one sample reached the socket", knot_host_ws_audio() == 2u);
    size_t head_n = 0;
    const uint8_t *head = knot_host_ws_audio_head(&head_n);

    probe("the sample bytes are unchanged",
          head_n == 2u && head[0] == 0xe8 && head[1] == 0x03);
    probe("the partial utterance produced words", g_end == 0);
}

static void end_before_begin_is_not_an_utterance(void)
{
    knot_host_ws_clear();
    reset_sink();
    probe("a session opens without a VAD", knot_asr_open(KNOT_ASR_PCM16, &SINK));
    knot_asr_end();
    probe("the session is over", !knot_asr_busy() && g_end == -1);
    probe("nothing was sent as an utterance", knot_host_ws_audio() == 0);
    probe("no finish was sent", knot_host_ws_commits() == 0u);
}

static void a_stream_does_not_finish_early(void)
{
    knot_host_ws_clear();
    reset_sink();
    probe("a continuous stream opens", open_fmt(KNOT_ASR_PCM_STREAM));
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    probe("no finish is sent before audio", knot_host_ws_commits() == 0u);
    for (unsigned i = 0; i < 180u; i++) {
        knot_asr_write(g_frame, KNOT_AUDIO_FRAME);
        knot_asr_poll();
    }
    probe("continuous audio sends no finish", knot_host_ws_commits() == 0u);
    probe("the take is still open", knot_asr_capturing());
    finish();
    probe("stop sends one finish", knot_host_ws_commits() == 1u);
    probe("the take ended cleanly", g_end == 0 && !knot_asr_capturing());
}

static void an_async_interrupt_is_applied_by_the_poll(void)
{
    knot_host_ws_clear();
    reset_sink();
    probe("async: a session opens", open_fmt(KNOT_ASR_PCM16));
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    knot_asr_write(g_frame, KNOT_AUDIO_FRAME);

    knot_asr_interrupt_async();
    probe("async: the requesting task does not close the socket itself",
          knot_asr_busy());

    knot_asr_poll();
    probe("async: the poll applied the cancel", !knot_asr_busy() && g_end == -1);
    probe("async: the cancel is not a success", strcmp(knot_asr_note(), "cancelled") == 0);
}

/* Neither speech nor silence in the pool ends the session; only the caller's
 * `knot_asr_end` does, with one `finish_audio`. */
static void only_the_caller_ends_the_session(void)
{
    knot_host_ws_clear();
    reset_sink();
    probe("a session opens", open_fmt(KNOT_ASR_PCM16));
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();

    for (unsigned i = 0; i < 8u; i++)
        knot_asr_write(g_frame, KNOT_AUDIO_FRAME);
    for (unsigned i = 0; i < 200u; i++)
        knot_asr_poll();
    probe("the audio did not end it", knot_asr_busy() && knot_asr_capturing());
    probe("no finish was sent", knot_host_ws_commits() == 0u);

    finish();
    probe("the caller's end closed it", g_end == 0);
    probe("exactly one finish was sent", knot_host_ws_commits() == 1u);
}

static void a_service_failure_is_reported(void)
{
    knot_host_ws_clear();
    knot_host_ws_reply(NULL);
    reset_sink();
    probe("a failure session opens", open_fmt(KNOT_ASR_PCM16));
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    knot_asr_write(g_frame, KNOT_AUDIO_FRAME);
    knot_asr_write(g_frame, KNOT_AUDIO_FRAME);
    knot_asr_end();
    for (unsigned i = 0; i < 20u && knot_host_ws_commits() == 0; i++)
        knot_asr_poll();
    for (unsigned i = 0; i < 20u && knot_asr_busy(); i++) {
        knot_host_ws_event("{\"event\":\"finish\",\"code\":\"service_error\",\"message\":\"backend down\"}");
        knot_asr_poll();
    }
    probe("the failure closes the session", !knot_asr_busy() && g_end == -1);
    /* The note names the host that refused, so a caller can tell this service
     * from the board's other endpoints; the reason itself is kept verbatim. */
    probe("the failure reason is kept",
          strcmp(knot_asr_note(), "backend down (127.0.0.1)") == 0);
    probe("the failure is a server fault", knot_asr_fail() == KNOT_FAIL_SERVER);
}

static void an_http_endpoint_is_not_a_session(void)
{
    probe("a ws base is refused (the asr row switches the scheme itself)",
          knot_settings_set("tools.base", "ws://127.0.0.1") == KNOT_SET_INVALID);
    probe("the socket url remains", strstr(knot_settings_asr_url(), "/v1/tools/asr") != NULL);
}

int main(void)
{
    if (!boot()) {
        fprintf(stderr, "live: boot failed\n");
        return 1;
    }
    knot_host_ws_reply("hello");
    a_session_sends_binary_pcm();
    a_slow_socket_drops_frames_and_says_so();
    text_is_a_snapshot_and_finish_text_settles();
    a_trace_preview_keeps_characters_whole();
    the_word_language_is_kept();
    the_named_language_is_kept();
    a_finish_keeps_the_snapshot();
    a_stream_does_not_finish_early();
    a_session_begins_where_the_caller_says();
    a_preroll_is_the_start_of_the_session();
    a_preroll_does_not_reach_before_the_last_drop();
    an_async_interrupt_is_applied_by_the_poll();
    a_partial_sample_is_sent_whole();
    end_before_begin_is_not_an_utterance();
    only_the_caller_ends_the_session();
    a_service_failure_is_reported();
    an_http_endpoint_is_not_a_session();

    if (g_failures) {
        fprintf(stderr, "live: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }
    printf("live: %u checks passed\n", g_checks);
    return 0;
}
