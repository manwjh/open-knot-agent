/* L0: a WAV take becomes a question through /v1/tools/asr. */

#include "asr/asr.h"
#include "voice/intake.h"
#include "voice/voice.h"

#include "knot/audio.h"
#include "knot/config.h"
#include "knot/log.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot_internal.h"

#include "host.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
    snprintf(g_root, sizeof g_root, "/tmp/knot-asr-XXXXXX");
    if (!mkdtemp(g_root)) {
        fprintf(stderr, "asr: temp dir failed\n");
        return false;
    }
    knot_host_set_root(g_root);
    knot_store_t *flash = knot_store_open();

    if (!flash || knot_log_init(flash) != 0)
        return false;
    if (knot_settings_open(knot_host_kv()) != 0)
        return false;
    knot_rec_set_root(g_root);
    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;
    return true;
}

static bool dirs(void)
{
    char path[320];

    snprintf(path, sizeof path, "%s/voice", g_root);
    if (mkdir(path, 0755) != 0)
        return false;
    snprintf(path, sizeof path, "%s/voice/rec", g_root);
    return mkdir(path, 0755) == 0;
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)((v >> 16) & 0xff);
    p[3] = (uint8_t)((v >> 24) & 0xff);
}

static bool put_wav_take_declared(const char *name, uint32_t rate,
                                  unsigned samples, unsigned declared)
{
    char path[320];
    char rel[KNOT_MIC_FILE_MAX];
    uint8_t h[44];
    uint32_t bytes = declared * 2u;
    knot_mic_view_t view;

    memset(h, 0, sizeof h);
    memcpy(h, "RIFF", 4);
    wr32(h + 4, 36u + bytes);
    memcpy(h + 8, "WAVE", 4);
    memcpy(h + 12, "fmt ", 4);
    wr32(h + 16, 16u);
    wr16(h + 20, 1u);
    wr16(h + 22, 1u);
    wr32(h + 24, rate);
    wr32(h + 28, rate * 2u);
    wr16(h + 32, 2u);
    wr16(h + 34, 16u);
    memcpy(h + 36, "data", 4);
    wr32(h + 40, bytes);

    snprintf(rel, sizeof rel, "/voice/rec/%s", name);
    snprintf(path, sizeof path, "%s%s", g_root, rel);
    FILE *f = fopen(path, "wb");

    if (!f)
        return false;
    fwrite(h, 1, sizeof h, f);
    for (unsigned i = 0; i < samples; i++) {
        uint8_t s[2];

        wr16(s, (uint16_t)(int16_t)(i * 100));
        fwrite(s, 1, sizeof s, f);
    }
    fclose(f);
    memset(&view, 0, sizeof view);
    view.state = KNOT_MIC_LISTENING;
    view.card = true;
    snprintf(view.last, sizeof view.last, "%s", rel);
    knot_mic_publish(&view);
    return true;
}

static bool put_wav_take(const char *name, uint32_t rate, unsigned samples)
{
    return put_wav_take_declared(name, rate, samples, samples);
}

static void idle_again(void)
{
    knot_core.has_question = false;
    knot_core.state = KNOT_STATE_IDLE;
}

static void pump(void)
{
    knot_intake_poll();
    for (unsigned i = 0; i < 400u && knot_asr_busy(); i++)
        knot_asr_poll();
}

/* A finished take asks once the VAD's silence has run out; the release time
 * is the whole hold, so one more poll is what commits it. */
static void ask_settles(void)
{
    pump();
    knot_intake_poll();
}

static void scan_status_off(void)
{
    char line[160];

    knot_settings_reset("asr.on");
    knot_intake_status(line, sizeof line);
    probe("status: off by default", strcmp(line, "off") == 0);
}

static void scan_request_and_turn(void)
{
    char line[256];
    size_t blen = 0;
    const char *body;

    knot_host_ws_clear();
    knot_host_ws_reply("hello");
    probe("boot: a take is on the card", put_wav_take("one.wav", 16000u, 6));
    ask_settles();
    probe("turn: the words became a question", knot_core.has_question);
    probe("turn: the question is the transcript",
          knot_core.question_len == 5u && memcmp(knot_core.question, "hello", 5) == 0);
    probe("status: the last transcript is kept", strcmp(knot_asr_last(), "hello") == 0);
    knot_intake_status(line, sizeof line);
    probe("status: the line says what was heard", strstr(line, "heard \"hello\"") != NULL);
    probe("status: the note keeps the outcome", strstr(knot_asr_note(), "heard 5 B") != NULL);

    body = knot_host_ws_sent(&blen);
    probe("wire: the utterance ends with finish_audio",
          body && strstr(body, "{\"event\":\"finish_audio\"}") != NULL);
    probe("wire: the take is binary PCM",
          knot_host_ws_audio() == 12u && strcmp(knot_host_ws_format(), "pcm") == 0);

    idle_again();
    knot_mic_view_t quiet = { 0 };

    knot_mic_publish(&quiet);
    knot_host_ws_clear();
    pump();
    knot_host_ws_sent(&blen);
    probe("one shot: the same take is not sent again", blen == 0);
    probe("one shot: no second question", !knot_core.has_question);

    knot_host_ws_reply("\xe4\xbd\xa0\xe5\xa5\xbd");
    probe("boot: a second take", put_wav_take("two.wav", 16000u, 6));
    ask_settles();
    probe("turn: UTF-8 is a question too",
          knot_core.has_question && knot_core.question_len == 6u &&
          memcmp(knot_core.question, "\xe4\xbd\xa0\xe5\xa5\xbd", 6) == 0);

    idle_again();
    char big[3000];

    memset(big, 'a', sizeof big - 1u);
    big[sizeof big - 1u] = '\0';
    knot_host_ws_reply(big);
    probe("boot: a third take", put_wav_take("three.wav", 16000u, 6));
    pump();
    probe("cut: no question from a cut answer", !knot_core.has_question);
    knot_intake_status(line, sizeof line);
    probe("cut: the status names the cut", strstr(line, "cut") != NULL);
}

static void scan_half_duplex(void)
{
    char line[160];
    knot_play_view_t view;

    probe("settings: voice.speak on", knot_settings_set("voice.speak", "on") == KNOT_SET_OK);
    memset(&view, 0, sizeof view);
    view.state = KNOT_PLAY_PLAYING;
    snprintf(view.file, sizeof view.file, "a live stream");
    knot_play_publish(&view);
    probe("boot: a take while the speaker is playing",
          put_wav_take("parked.wav", 16000u, 6));
    knot_host_ws_clear();
    knot_host_ws_reply("hello");
    pump();
    size_t blen = 0;

    knot_host_ws_sent(&blen);
    probe("half duplex: nothing is uploaded while the speaker plays", blen == 0);
    probe("half duplex: no question is asked", !knot_core.has_question);
    knot_intake_status(line, sizeof line);
    probe("half duplex: the status says why",
          strstr(line, "waits for voice.speak off") != NULL);
    memset(&view, 0, sizeof view);
    view.state = KNOT_PLAY_IDLE;
    knot_play_publish(&view);
    probe("settings: voice.speak off again",
          knot_settings_set("voice.speak", "off") == KNOT_SET_OK);
}

static void scan_a_playing_speaker(void)
{
    knot_play_view_t view;
    size_t blen = 0;

    memset(&view, 0, sizeof view);
    view.state = KNOT_PLAY_PLAYING;
    snprintf(view.file, sizeof view.file, "a live stream");
    knot_play_publish(&view);
    probe("boot: a take while a file is playing",
          put_wav_take("playing.wav", 16000u, 6));
    knot_host_ws_clear();
    knot_host_ws_reply("hello");
    pump();
    knot_host_ws_sent(&blen);
    probe("speaker: nothing starts while a file is playing", blen == 0);
    probe("speaker: no question from the room's own voice", !knot_core.has_question);
    memset(&view, 0, sizeof view);
    view.state = KNOT_PLAY_IDLE;
    knot_play_publish(&view);
}

static void scan_a_file_from_the_cable(void)
{
    knot_host_ws_reply("queued");
    probe("boot: a file for the cable", put_wav_take("cable.wav", 16000u, 6));
    knot_core.state = KNOT_STATE_ASSEMBLE;
    probe("file: refused while a turn owns the core",
          !knot_intake_file("/voice/rec/cable.wav"));
    probe("file: the refusal says a turn owns the core", strstr(knot_asr_note(), "turn") != NULL);
    knot_core.state = KNOT_STATE_IDLE;
    probe("file: a missing take is refused", !knot_intake_file("/voice/rec/missing.wav"));
    probe("file: the refusal names the file", strstr(knot_asr_note(), "missing.wav") != NULL);
    probe("file: the cable op is accepted", knot_intake_file("/voice/rec/cable.wav"));
    ask_settles();
    probe("file: the file became a question",
          knot_core.has_question && knot_core.question_len == 6u &&
          memcmp(knot_core.question, "queued", 6) == 0);
    char line[160];

    knot_intake_status(line, sizeof line);
    probe("file: the status names the take", strstr(line, "/voice/rec/cable.wav") != NULL);
}

static void scan_tools_socket(void)
{
    idle_again();
    probe("settings: the tools URL",
          knot_settings_set("tools.base", "http://bench.invalid")
              == KNOT_SET_OK);
    knot_host_ws_clear();
    knot_host_ws_reply("hello");
    probe("ws: a 16 kHz take", put_wav_take("ws16.wav", 16000u, 6));
    ask_settles();
    probe("ws: the words became a question",
          knot_core.has_question && knot_core.question_len == 5u);
    probe("ws: six 16 kHz samples are twelve bytes", knot_host_ws_audio() == 12u);

    idle_again();
    knot_host_ws_clear();
    knot_host_ws_reply("hello");
    probe("ws: a 24 kHz take", put_wav_take("ws24.wav", 24000u, 6));
    ask_settles();
    probe("ws: six 24 kHz samples become four 16 kHz samples",
          knot_host_ws_audio() == 8u);
    probe("ws: the second take is a question too",
          knot_core.has_question && knot_core.question_len == 5u);
}

/* A header that promises more bytes than the card holds is a real file: a
 * power cut leaves one, and a reader that keeps waiting for the rest holds the
 * session until its deadline and then reports a timeout nobody can act on. The
 * bytes that are there are the take. */
static void a_truncated_wav_ends_with_what_it_has(void)
{
    idle_again();
    knot_host_ws_clear();
    knot_host_ws_reply("hello");
    probe("truncated: a take whose data is shorter than its header",
          put_wav_take_declared("short.wav", 16000u, 4u, 100u));
    pump();
    probe("truncated: the session did not hang", !knot_asr_busy());
    probe("truncated: only the bytes on the card went up",
          knot_host_ws_audio() == 8u);
    probe("truncated: the words still came back",
          strcmp(knot_asr_last(), "hello") == 0);
}

static void scan_an_interrupted_request(void)
{
    idle_again();
    knot_host_ws_reply("hello");
    probe("interrupt: a take", put_wav_take("five.wav", 16000u, 6));
    probe("interrupt: the request started", knot_intake_file("/voice/rec/five.wav"));
    probe("interrupt: the wire is carrying it", knot_asr_busy());
    knot_asr_interrupt();
    probe("interrupt: the wire is free", !knot_asr_busy());
    pump();
    probe("interrupt: no question was asked", !knot_core.has_question);
}

static void a_capability_off_opens_no_session(void)
{
    char note[160];

    idle_again();
    knot_host_ws_clear();

    /* The capability is independent of the recording policy: even with
     * asr.on left on, asr.enable off reads off and no session opens. */
    probe("settings: asr.on is on before the capability moves",
          knot_settings_set("asr.on", "on") == KNOT_SET_OK);
    probe("settings: asr.enable off",
          knot_settings_set("asr.enable", "off") == KNOT_SET_OK);
    probe("the always-listening policy reads off through the capability",
          !knot_settings_asr_on());
    probe("a file session is refused",
          !knot_asr_open_file("/voice/rec/one.wav", KNOT_ASR_PCM16, NULL));
    snprintf(note, sizeof note, "%s", knot_asr_note());
    probe("the refusal names the service",
          strstr(note, "ASR service") != NULL);
    probe("the microphone does not open for speech", !knot_voice_listen(true));
    probe("the status says not configured",
          knot_asr_status(note, sizeof note) > 0 &&
          strstr(note, "not configured") != NULL);

    probe("settings: asr.enable on",
          knot_settings_set("asr.enable", "on") == KNOT_SET_OK);
    probe("the always-listening policy follows the row again",
          knot_settings_asr_on());
    knot_settings_reset("asr.on");
}

int main(void)
{
    if (!boot() || !dirs()) {
        fprintf(stderr, "asr: the bench did not boot\n");
        return 1;
    }
    char url[160] = "";

    knot_settings_reset("tools.base");
    snprintf(url, sizeof url, "%s", knot_settings_asr_url());
    probe("settings: the default speech wire is /v1/tools/asr",
          strcmp(url, "wss://llmworld.net/v1/tools/asr?format=pcm&rate=16000") == 0);
    scan_status_off();
    probe("settings: asr.on", knot_settings_set("asr.on", "on") == KNOT_SET_OK);
    probe("settings: the tools socket",
          knot_settings_set("tools.base", "http://bench.invalid")
              == KNOT_SET_OK);
    probe("settings: voice.speak off", knot_settings_set("voice.speak", "off") == KNOT_SET_OK);

    scan_request_and_turn();
    scan_half_duplex();
    scan_a_playing_speaker();
    scan_a_file_from_the_cable();
    scan_tools_socket();
    a_truncated_wav_ends_with_what_it_has();
    scan_an_interrupted_request();
    a_capability_off_opens_no_session();

    if (g_failures) {
        fprintf(stderr, "asr: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }
    printf("asr: %u checks passed\n", g_checks);
    return 0;
}
