/* L0: /v1/tools/tts, from one JSON request to 24 kHz PCM playback. */

#include "asr/asr.h"

#include "knot/audio.h"
#include "knot/audio_mem.h"
#include "knot/config.h"
#include "knot/log.h"
#include "knot/net.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/tool.h"
#include "knot/tts.h"
#include "knot/ws.h"
#include "knot_internal.h"
#include "tts/tts.h"
#include "voice/voice.h"

#include "host.h"

#include <stdbool.h>
#include <stdint.h>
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

static bool boot(void)
{
    snprintf(g_root, sizeof g_root, "/tmp/knot-tts-XXXXXX");
    if (!mkdtemp(g_root)) {
        fprintf(stderr, "tts: temp dir failed\n");
        return false;
    }
    knot_host_set_root(g_root);
    knot_host_speaker_attach(true);
    knot_host_clock_skip(0);

    knot_store_t *flash = knot_store_open();

    if (!flash || knot_log_init(flash) != 0)
        return false;
    if (knot_settings_open(knot_host_kv()) != 0)
        return false;
    knot_rec_set_root(g_root);
    knot_play_set_root(g_root);
    knot_caps_note(KNOT_CAP_SPEAKER);
    if (knot_play_prepare() != 0)
        return false;
    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;

    return knot_settings_set("tools.base", "http://127.0.0.1") == KNOT_SET_OK &&
           knot_settings_set("voice.format", "pcm") == KNOT_SET_OK;
}

static void drain(void)
{
    for (unsigned i = 0; i < 4000u; i++) {
        knot_tts_poll();
        knot_play_pump();
        knot_play_view_t v;
        bool playing = knot_play_view(&v) && v.state == KNOT_PLAY_PLAYING;

        if (!knot_tts_busy() && knot_tts_waiting() == 0 && !playing)
            return;
    }
}

static void drain_with_slow_player(void)
{
    for (unsigned i = 0; i < 4000u; i++) {
        for (unsigned j = 0; j < 16u; j++)
            knot_tts_poll();
        knot_play_pump();
        knot_play_view_t v;
        bool playing = knot_play_view(&v) && v.state == KNOT_PLAY_PLAYING;

        if (!knot_tts_busy() && knot_tts_waiting() == 0 && !playing)
            return;
    }
}

static long file_size(void)
{
    char path[320];

    snprintf(path, sizeof path, "%s/voice/play/tts.wav", g_root);
    FILE *f = fopen(path, "rb");

    if (!f)
        return -1;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long n = ftell(f);

    fclose(f);
    return n;
}

static bool arm_pcm(const char *name, unsigned samples, unsigned responses)
{
    char path[320];

    snprintf(path, sizeof path, "%s/%s", g_root, name);
    FILE *f = fopen(path, "wb");

    if (!f)
        return false;
    for (unsigned r = 0; r < responses; r++) {
        for (unsigned i = 0; i < samples; i++) {
            uint8_t pcm[2] = {
                (uint8_t)((i & 7u) + 1u),
                (uint8_t)(((i * 3u) & 7u) + 1u)
            };

            fwrite(pcm, 1, sizeof pcm, f);
        }
        if (r + 1u < responses)
            fputs("\n---\n", f);
    }
    fclose(f);
    knot_host_net_reload();
    return setenv("KNOT_FIXTURE", path, 1) == 0;
}

static void pcm_is_played_and_saved(void)
{
    const unsigned samples = 4800u;
    size_t sent_len = 0;
    const char *sent;
    size_t before = knot_host_speaker_taken();

    probe("the PCM response is armed", arm_pcm("speech.bin", samples, 12u));
    probe("voice.save on is accepted",
          knot_settings_set("voice.save", "on") == KNOT_SET_OK);
    probe("the block queues", knot_tts_say("say", 3));
    drain();

    sent = knot_host_net_body(&sent_len);
    probe("the request uses the tools PCM contract",
          sent && strstr(sent, "\"format\":\"pcm\"") != NULL &&
              strstr(sent, "\"voice_id\":\"vivian\"") != NULL &&
              strstr(sent, "\"filter_markdown\":true") != NULL);
    probe("the text is posted once", sent && strstr(sent, "\"text\":\"say\"") != NULL);
    probe("every sample reached the speaker",
          knot_host_speaker_taken() - before == samples);
    probe("the card copy is a WAV", file_size() == (long)(44u + samples * 2u));

    char path[320];
    uint8_t h[44];
    uint32_t rate = 0;
    uint32_t data = 0;

    snprintf(path, sizeof path, "%s/voice/play/tts.wav", g_root);
    FILE *f = fopen(path, "rb");

    if (f) {
        if (fread(h, 1, sizeof h, f) == sizeof h) {
            rate = (uint32_t)h[24] | (uint32_t)h[25] << 8 |
                   (uint32_t)h[26] << 16 | (uint32_t)h[27] << 24;
            data = (uint32_t)h[40] | (uint32_t)h[41] << 8 |
                   (uint32_t)h[42] << 16 | (uint32_t)h[43] << 24;
        }
        fclose(f);
    }
    probe("the copy names 24 kHz", rate == 24000u);
    probe("the copy length is exact", data == samples * 2u);
    probe("the block finished cleanly", knot_tts_last()[0] == '\0');
}

static void a_second_block_plays_without_saving(void)
{
    size_t before = knot_host_speaker_taken();
    long saved = file_size();

    probe("voice.save off is accepted",
          knot_settings_set("voice.save", "off") == KNOT_SET_OK);
    probe("another block queues", knot_tts_say("second", 6));
    drain();
    probe("the second block reached the speaker",
          knot_host_speaker_taken() - before == 4800u);
    probe("the existing copy was not rewritten", file_size() == saved);
    probe("the second block finished cleanly", knot_tts_last()[0] == '\0');
}

static void speak_off_is_the_answer_not_the_module(void)
{
    probe("voice.speak off is accepted",
          knot_settings_set("voice.speak", "off") == KNOT_SET_OK);
    probe("the answer's voice refuses", !knot_voice_say("answer", 6));
    probe("a direct request still queues", knot_tts_say("direct", 6));
    probe("one sentence is waiting", knot_tts_waiting() == 1);
    knot_tts_cancel();
    probe("cancel drops it", knot_tts_waiting() == 0);
    probe("voice.speak on is accepted",
          knot_settings_set("voice.speak", "on") == KNOT_SET_OK);
}

/* The capability, not the answer policy: `tts.enable` off is a board that
 * never speaks. No block is accepted for any caller, the reason names the key,
 * and a block already queued is taken back by the next poll - the same edge a
 * person reading the settings page expects, independent of `asr.enable`. */
static void a_capability_off_is_no_request(void)
{
    char why[160];

    probe("tts.enable off is accepted",
          knot_settings_set("tts.enable", "off") == KNOT_SET_OK);
    probe("a direct block is refused", !knot_tts_say("direct", 6));
    snprintf(why, sizeof why, "%s", knot_tts_last());
    probe("the refusal names the service",
          strstr(why, "TTS service") != NULL);
    probe("the answer's voice refuses", !knot_voice_say("answer", 6));
    probe("the speech socket refuses a stream", knot_tts_feed("x", 1) == 0);
    probe("voice.speak reads off through the capability",
          !knot_settings_voice_speak());
    probe("nothing is waiting", knot_tts_waiting() == 0 && !knot_tts_busy());

    probe("tts.enable on is accepted",
          knot_settings_set("tts.enable", "on") == KNOT_SET_OK);
    probe("a direct block queues again", knot_tts_say("direct", 6));
    probe("one sentence is waiting again", knot_tts_waiting() == 1);
    knot_tts_cancel();

    /* Queued while on, then the switch moves: the poll must free the block
     * rather than post it on the wire the person just turned off. */
    probe("a block queues before the switch moves",
          knot_tts_say("queued", 6));
    probe("tts.enable off is accepted mid-block",
          knot_settings_set("tts.enable", "off") == KNOT_SET_OK);
    knot_tts_poll();
    probe("the poll drops what the switch stranded",
          knot_tts_waiting() == 0 && !knot_tts_busy());
    probe("tts.enable on is accepted again",
          knot_settings_set("tts.enable", "on") == KNOT_SET_OK);
}

static void a_deadline_frees_the_block(void)
{
    char path[320];
    unsigned char zeros[256];

    snprintf(path, sizeof path, "%s/late.bin", g_root);
    FILE *f = fopen(path, "wb");

    probe("the long fixture is written", f != NULL);
    if (f) {
        memset(zeros, 0, sizeof zeros);
        for (int i = 0; i < 40; i++)
            fwrite(zeros, 1, sizeof zeros, f);
        fclose(f);
        knot_host_net_reload();
        setenv("KNOT_FIXTURE", path, 1);
    }
    knot_host_clock_skip(0);
    probe("the block is accepted", knot_tts_say("late", 4));
    probe("the next waits for this conversion", !knot_tts_say("next", 4));
    knot_tts_poll();
    probe("it holds the wire", knot_tts_busy());
    knot_host_clock_skip(KNOT_TTS_DEADLINE_MS + 1u);
    knot_tts_poll();
    probe("the deadline names itself",
          strstr(knot_tts_last(), "did not finish") != NULL);
    probe("the deadline is a stall", knot_tts_fail() == KNOT_FAIL_STALL);
    probe("the block is free again",
          knot_tts_waiting() == 0 && !knot_tts_busy());
    knot_tts_cancel();
    knot_host_clock_skip(0);
}

static void a_large_response_keeps_every_sample(void)
{
    const unsigned samples = 12000u;
    size_t before = knot_host_speaker_taken();

    probe("the large PCM response is armed", arm_pcm("large.bin", samples, 1u));
    probe("voice.save on is accepted for the large response",
          knot_settings_set("voice.save", "on") == KNOT_SET_OK);
    probe("the large block queues", knot_tts_say("large", 5));
    drain_with_slow_player();
    probe("every large-response sample reached the speaker",
          knot_host_speaker_taken() - before == samples);
    probe("the saved copy has every sample",
          file_size() == (long)(44u + samples * 2u));
    probe("the large response finished cleanly", knot_tts_last()[0] == '\0');
    probe("voice.save returns off",
          knot_settings_set("voice.save", "off") == KNOT_SET_OK);
}

static void a_non_pcm_response_is_rejected_before_playback(void)
{
    size_t before = knot_host_speaker_taken();

    probe("the wrong-type response is armed", arm_pcm("wrong-type.bin", 480u, 1u));
    knot_host_net_content_type("application/json");
    probe("the wrong-type block queues", knot_tts_say("wrong", 5));
    drain();
    knot_host_net_content_type("audio/pcm");
    probe("no JSON byte reached the speaker", knot_host_speaker_taken() == before);
    probe("the wrong type is named",
          strstr(knot_tts_last(), "non-PCM") != NULL);
    probe("the wrong type is a server fault", knot_tts_fail() == KNOT_FAIL_SERVER);
}

static void an_empty_audio_response_is_an_error(void)
{
    char path[320];
    size_t before = knot_host_speaker_taken();

    snprintf(path, sizeof path, "%s/empty.pcm", g_root);
    FILE *f = fopen(path, "wb");

    probe("the empty response is armed", f != NULL);
    if (f) {
        fputc(1, f);
        fclose(f);
        knot_host_net_reload();
        setenv("KNOT_FIXTURE", path, 1);
    }
    probe("the empty block queues", knot_tts_say("empty", 5));
    drain();
    probe("an incomplete sample is not playback", knot_host_speaker_taken() == before);
    probe("empty audio is named", strstr(knot_tts_last(), "no audio") != NULL);
}

static void odd_transport_slices_do_not_stall(void)
{
    const unsigned samples = 4800u;
    size_t before = knot_host_speaker_taken();

    probe("the odd-slice PCM response is armed", arm_pcm("odd.bin", samples, 1u));
    knot_host_net_step(97u);
    probe("the odd-slice block queues", knot_tts_say("odd", 3));
    drain();
    knot_host_net_step(96u);
    probe("odd slices reached the speaker in full",
          knot_host_speaker_taken() - before == samples);
    probe("odd slices did not stall the block",
          !knot_tts_busy() && knot_tts_waiting() == 0 && knot_tts_last()[0] == '\0');
}

static void underruns_are_measured(void)
{
    int16_t pcm[4800] = { 0 };

    pcm[0] = 1000;
    probe("a measured stream opens", knot_play_stream_open(24000u));
    probe("its real samples fit", knot_play_stream_write(pcm, 4800u) == 4800);
    knot_play_stream_commit();
    for (unsigned i = 0; i < 40u; i++)
        knot_play_pump();

    uint32_t underruns = knot_play_stream_underruns();
    uint32_t silence = knot_play_stream_silence();

    probe("underruns are counted", underruns > 0);
    probe("silence uses the short quantum", silence == underruns * 240u);
    probe("real samples are checksummed", knot_play_stream_checksum() != UINT32_C(2166136261));
    probe("silence is ramped without a larger jump", knot_play_stream_max_delta() == 1000u);
    uint32_t checksum = knot_play_stream_checksum();
    knot_play_stream_close();
    for (unsigned i = 0; i < 40u; i++)
        knot_play_pump();
    probe("the longest gap is measured", knot_play_stream_max_gap_ms() >= 10u);
    probe("metrics survive the close", knot_play_stream_underruns() == underruns &&
          knot_play_stream_silence() == silence &&
          knot_play_stream_checksum() == checksum);
}

static bool g_foreign_done;
static int g_foreign_status;

static size_t empty_source(void *ctx, char *out, size_t cap)
{
    (void)ctx;
    (void)out;
    (void)cap;
    return 0;
}

static void foreign_delta(const char *bytes, size_t len, void *user)
{
    (void)bytes;
    (void)len;
    (void)user;
}

static void foreign_done(int status, void *user)
{
    (void)user;
    g_foreign_status = status;
    g_foreign_done = true;
}

static const knot_net_sink_t FOREIGN_SINK = {
    foreign_delta, foreign_done, NULL, false
};

static void cancel_leaves_another_request_alone(void)
{
    g_foreign_done = false;
    g_foreign_status = 0;
    int rc = knot_net_post("http://127.0.0.1/foreign", NULL, "application/json",
                           empty_source, NULL, &FOREIGN_SINK);

    probe("a foreign request starts", rc == KNOT_NET_STARTED);
    knot_tts_cancel();
    for (unsigned i = 0; i < 200u && !g_foreign_done; i++)
        (void)knot_net_poll();
    probe("an idle cancel leaves the foreign request alone",
          g_foreign_done && g_foreign_status == 200);
}

static void an_answer_is_posted_whole(void)
{
    const char *sent;
    size_t sent_len = 0;

    probe("the PCM response is armed again", arm_pcm("whole.bin", 480u, 8u));
    knot_host_net_body_clear();
    probe("two sentences are accepted",
          knot_tts_say("left side. right side", 21));
    drain();
    sent = knot_host_net_body(&sent_len);
    probe("both sentences went in one body",
          sent && strstr(sent, "left side. right side") != NULL);

    char block[KNOT_TTS_QUEUE_MAX + 1u];

    memset(block, 'a', sizeof block);
    knot_host_net_body_clear();
    probe("a full block is accepted", knot_tts_say(block, KNOT_TTS_QUEUE_MAX));
    drain();
    sent = knot_host_net_body(&sent_len);
    const char *in = sent ? strstr(sent, "\"text\":\"") : NULL;
    size_t n = 0;

    if (in) {
        in += 8;
        while (in[n] == 'a')
            n++;
    }
    probe("the whole cap is posted", n == KNOT_TTS_QUEUE_MAX);

    knot_host_net_body_clear();
    probe("one extra byte is still taken", knot_tts_say(block, sizeof block));
    drain();
    sent = knot_host_net_body(&sent_len);
    in = sent ? strstr(sent, "\"text\":\"") : NULL;
    n = 0;
    if (in) {
        in += 8;
        while (in[n] == 'a')
            n++;
    }
    probe("the extra byte stays off the wire", n == KNOT_TTS_QUEUE_MAX);
}

static void on_asr_text(const char *text, size_t n, bool final, void *user)
{
    (void)text;
    (void)n;
    (void)final;
    (void)user;
}

static void on_asr_end(int status, const char *note, void *user)
{
    (void)status;
    (void)note;
    (void)user;
}

static const knot_asr_sink_t ASR_SINK = { on_asr_text, on_asr_end, NULL };

/* `owner.lang` unset speaks in the language the last take was heard in, as the
 * speech service named it. A transcript on its own does not name one, so the
 * voice stays the built-in language. */
static void auto_language_follows_the_take(void)
{
    size_t sent_len = 0;
    const char *sent;

    probe("the sound bench is armed", arm_pcm("auto-language.bin", 4800u, 12u));
    probe("owner.lang accepts empty",
          knot_settings_set("owner.lang", "") == KNOT_SET_OK);
    probe("the fallback block queues", knot_tts_say("say", 3));
    drain();
    sent = knot_host_net_body(&sent_len);
    probe("unset without a take is the built-in language",
          sent && strstr(sent, "\"language\":\"Chinese\"") != NULL);

    probe("the ASR bench answers",
          knot_settings_set("tools.base", "http://127.0.0.1") == KNOT_SET_OK);
    probe("a plain take opens",
          knot_asr_open(KNOT_ASR_PCM_STREAM, &ASR_SINK));
    for (unsigned i = 0; i < 8u; i++)
        knot_asr_poll();
    knot_host_ws_event("{\"event\":\"done\",\"text\":\"hello\"}");
    knot_host_ws_event("{\"event\":\"finish\",\"code\":\"success\"}");
    for (unsigned i = 0; i < 8u && knot_asr_busy(); i++)
        knot_asr_poll();
    probe("the transcript names no language", knot_asr_language()[0] == '\0');

    knot_host_net_body_clear();
    probe("the answer queues", knot_tts_say("answer", 6));
    drain();
    sent = knot_host_net_body(&sent_len);
    probe("unset without a named language stays Chinese",
          sent && strstr(sent, "\"language\":\"Chinese\"") != NULL);

    probe("the setting is put back",
          knot_settings_reset("owner.lang") == KNOT_SET_OK);
}

/* DeepSeek's streaming contract: text events, then finish_text, then PCM
 * frames. A whole block is refused until this utterance is released. */
static void a_stream_plays_pcm_frames(void)
{
    enum { SAMPLES = 2000 };
    uint8_t pcm[SAMPLES * 2u];
    size_t before;
    size_t sent_len = 0;
    const char *sent;
    const char *url;

    for (unsigned i = 0; i < SAMPLES; i++) {
        pcm[i * 2u] = (uint8_t)((i & 7u) + 1u);
        pcm[i * 2u + 1u] = (uint8_t)(((i * 3u) & 7u) + 1u);
    }
    knot_host_ws_clear();
    before = knot_host_speaker_taken();
    probe("the stream takes the first piece", knot_tts_feed("Hello ", 6) == 6);
    probe("a whole block waits for the stream", !knot_tts_say("no", 2));
    probe("the stream takes the rest", knot_tts_feed("there.", 6) == 6);
    probe("the stream is finished", knot_tts_finish(12));
    for (unsigned i = 0; i < 8u; i++)
        knot_tts_poll();
    sent = knot_host_ws_sent(&sent_len);
    url = knot_host_ws_url();
    probe("the socket is the speech path",
          url && strstr(url, "ws://127.0.0.1/v1/tools/tts?") == url &&
              strstr(url, "voice_id=vivian") != NULL &&
              strstr(url, "format=pcm") != NULL &&
              strstr(url, "filter_markdown=true") != NULL &&
              strstr(url, "language=Chinese") != NULL);
    probe("text is sent and then finished",
          sent && strstr(sent, "\"event\":\"text\"") != NULL &&
              strstr(sent, "Hello ") != NULL &&
              strstr(sent, "there.") != NULL &&
              strstr(sent, "\"event\":\"finish_text\"") != NULL);
    knot_host_ws_binary(pcm, sizeof pcm);
    knot_host_ws_event("{\"event\":\"finish\",\"code\":\"success\",\"message\":\"\"}");
    drain();
    probe("every streamed sample reached the speaker",
          knot_host_speaker_taken() - before == SAMPLES);
    probe("the stream finished cleanly", knot_tts_last()[0] == '\0');
}

/* A blank line between two sentences is not speech, and it must not hold the
 * sentence behind it: the first goes out, the gap is skipped, and the second
 * goes out before the stream is finished. The old fault left the cursor on the
 * blank line and spoke the second sentence only with `finish_text`. */
static void a_blank_line_does_not_hold_the_next_sentence(void)
{
    enum { SAMPLES = 2000 };
    uint8_t pcm[SAMPLES * 2u];
    size_t sent_len = 0;
    const char *sent;

    for (unsigned i = 0; i < SAMPLES; i++) {
        pcm[i * 2u] = (uint8_t)((i & 7u) + 1u);
        pcm[i * 2u + 1u] = (uint8_t)(((i * 3u) & 7u) + 1u);
    }
    knot_host_ws_clear();
    probe("the stream takes prose with a blank line",
          knot_tts_feed("First sentence.\n\nSecond sentence.", 33) == 33);
    for (unsigned i = 0; i < 8u; i++)
        knot_tts_poll();
    sent = knot_host_ws_sent(&sent_len);
    probe("the first sentence goes out",
          sent && strstr(sent, "First sentence.") != NULL);
    probe("the sentence after the blank line goes out before finish",
          sent && strstr(sent, "Second sentence.") != NULL);
    probe("the stream is not finished yet",
          sent && strstr(sent, "\"event\":\"finish_text\"") == NULL);

    probe("the stream is finished", knot_tts_finish(33));
    knot_host_ws_binary(pcm, sizeof pcm);
    knot_host_ws_event("{\"event\":\"finish\",\"code\":\"success\",\"message\":\"\"}");
    drain();
    probe("the stream finished cleanly", knot_tts_last()[0] == '\0');
}

/* The ring is the buffer now, not the cushion. A burst is taken until the ring
 * cannot hold another slice and the rest waits on the socket - where the old
 * gate stopped at the cushion itself, leaving one slice of slack between the
 * speaker and a service that never sends a slice twice. */
static void a_burst_fills_the_ring_not_the_cushion(void)
{
    enum { SAMPLES = 1440, FRAMES = 24, WAVE = 8 };
    uint8_t pcm[SAMPLES * 2u];
    size_t cap;
    size_t prime;
    uint32_t queued;

    for (unsigned i = 0; i < SAMPLES; i++) {
        pcm[i * 2u] = (uint8_t)((i & 7u) + 1u);
        pcm[i * 2u + 1u] = (uint8_t)(((i * 3u) & 7u) + 1u);
    }
    knot_host_ws_clear();
    probe("the paced stream takes the sentence",
          knot_tts_feed("Hold the cushion.", 17) == 17 &&
              knot_tts_finish(17));
    for (unsigned i = 0; i < 8u; i++)
        knot_tts_poll();
    /* The port's queue holds a step's worth of parcels (eight slices), so a
     * burst longer than the cushion arrives in waves: each wave fills the
     * queue, and a step of polls drains it into the ring. Three waves of eight
     * is 1440 ms, past the cushion and still nowhere near the ring's wall. */
    for (unsigned wave = 0; wave < FRAMES / WAVE; wave++) {
        for (unsigned i = 0; i < WAVE; i++)
            knot_host_ws_binary(pcm, sizeof pcm);
        for (unsigned i = 0; i < 8u; i++)
            knot_tts_poll();
    }
    {
        knot_tts_trace_t lines[16];
        uint32_t since = 0;
        uint32_t cursor = 0;
        bool lost = false;
        bool saw = false;

        for (unsigned k = 0; k < 8u && !saw; k++) {
            unsigned n = knot_tts_trace_read(since, lines, 16, &cursor, &lost);

            for (unsigned i = 0; i < n; i++) {
                if (strstr(lines[i].text, "tts: stream opened") != NULL)
                    saw = true;
            }
            if (n == 0 || cursor == since)
                break;
            since = cursor;
        }
        probe("the page can read the stream open line", saw);
    }
    cap = knot_audio_stream_samples();
    prime = 24000u * KNOT_SPEECH_PRIME_MS / 1000u;
    if (cap > 2u && prime > cap / 2u)
        prime = cap / 2u;
    queued = knot_play_stream_queued();
    probe("a burst is taken whole, not capped at the cushion",
          knot_tts_last()[0] == '\0' && knot_tts_busy() &&
              queued == (uint32_t)SAMPLES * FRAMES &&
              queued > (uint32_t)prime);
    probe("the courier lost nothing", knot_ws_dropped() == 0);
    knot_host_ws_event("{\"event\":\"finish\",\"code\":\"success\",\"message\":\"\"}");
    drain();
    probe("the bursted block still finished cleanly", knot_tts_last()[0] == '\0');
}

/* The service says each slice once and never waits, so audio that could not be
 * played when it arrived is stale. The player passes over it and keeps the live
 * edge rather than replaying it late and staying behind for the rest of the
 * answer. Nothing is both heard and skipped. */
static void a_late_stream_is_skipped_not_replayed(void)
{
    enum { CHUNK = 1024u, EXTRA = 2048u };
    int16_t pcm[CHUNK];
    size_t cap = knot_audio_stream_samples();
    size_t prime = 24000u * KNOT_SPEECH_PRIME_MS / 1000u;
    size_t budget = 24000u * KNOT_SPEECH_BUFFER_MS / 1000u;
    size_t frame = 24000u * 60u / 1000u;
    size_t total;
    size_t written = 0;
    size_t before = knot_host_speaker_taken();

    if (cap > 2u && prime > cap / 2u)
        prime = cap / 2u;
    if (cap > 2u && budget > cap / 2u)
        budget = cap / 2u;
    if (budget < prime)
        budget = prime;
    total = budget + EXTRA;

    for (size_t i = 0; i < CHUNK; i++)
        pcm[i] = (int16_t)(200 + (i & 7u));

    probe("the late stream opens", knot_play_stream_open(24000u));
    while (written < total) {
        size_t n = total - written < CHUNK ? total - written : CHUNK;
        long w = knot_play_stream_write(pcm, n);

        if (w <= 0)
            break;
        written += (size_t)w;
    }
    probe("the whole late burst went in", written == total);
    knot_play_stream_close();
    for (unsigned i = 0; i < (unsigned)(total / CHUNK) + 16u; i++)
        knot_play_pump();

    {
        uint32_t skipped = knot_play_stream_skipped();
        size_t inserted = knot_play_stream_silence();
        size_t heard = knot_host_speaker_taken() - before - inserted;

        probe("audio that went stale is passed over", skipped > 0);
        /* Trimmed a frame below the budget, not onto it: the headroom is what
         * stops the next arrival of jitter from trimming again. */
        probe("the skipped samples are not heard", heard == budget - frame);
        probe("every written sample is played or skipped",
              heard + skipped == written);
    }
}

/* A socket that is up, a sentence whose text has all gone out, and no audio:
 * ten seconds of that is a stream that has stopped, not a service that is
 * slow. The block owes the reason instead of padding silence until the
 * deadline three minutes later. */
static void a_silent_stream_names_itself(void)
{
    knot_host_ws_clear();
    probe("the quiet block opens",
          knot_tts_feed("Wait for the words.", 19) == 19);
    probe("the quiet block is whole", knot_tts_finish(19));
    for (unsigned i = 0; i < 8u; i++)
        knot_tts_poll();
    probe("a stream with nothing to play holds", knot_tts_busy());

    knot_host_clock_skip(11000);
    knot_tts_poll();
    probe("a dry stream names itself",
          strstr(knot_tts_last(), "stopped arriving") != NULL);
    probe("a dry stream is a stall", knot_tts_fail() == KNOT_FAIL_STALL);
    probe("a dry stream frees the block",
          knot_tts_waiting() == 0 && !knot_tts_busy());
    knot_host_clock_skip(0);
}

int main(void)
{
    if (!boot()) {
        fprintf(stderr, "tts: boot failed\n");
        return 1;
    }
    pcm_is_played_and_saved();
    a_second_block_plays_without_saving();
    speak_off_is_the_answer_not_the_module();
    a_capability_off_is_no_request();
    a_deadline_frees_the_block();
    a_large_response_keeps_every_sample();
    a_non_pcm_response_is_rejected_before_playback();
    an_empty_audio_response_is_an_error();
    odd_transport_slices_do_not_stall();
    underruns_are_measured();
    an_answer_is_posted_whole();
    cancel_leaves_another_request_alone();
    auto_language_follows_the_take();
    a_stream_plays_pcm_frames();
    a_blank_line_does_not_hold_the_next_sentence();
    a_burst_fills_the_ring_not_the_cushion();
    a_late_stream_is_skipped_not_replayed();
    a_silent_stream_names_itself();

    if (g_failures) {
        fprintf(stderr, "tts: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }
    printf("tts: %u checks passed\n", g_checks);
    return 0;
}
