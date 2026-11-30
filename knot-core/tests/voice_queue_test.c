/* L0: one block of speech, with a device the host can count.
 *
 * The caller submits one block. A second submission while that conversion is
 * still in flight is refused. The answer replaces the block in flight. A copy
 * on the card is optional and off here, so the run proves the voice without a
 * file. */

#include "knot/app.h"
#include "knot/audio.h"
#include "knot/log.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/tool.h"
#include "knot_internal.h"
#include "voice/voice.h"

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
    snprintf(g_root, sizeof g_root, "/tmp/knot-queue-XXXXXX");

    if (!mkdtemp(g_root)) {
        fprintf(stderr, "queue: temp dir failed\n");
        return false;
    }

    knot_host_set_root(g_root);
    knot_host_speaker_attach(true);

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

    if (knot_settings_set("voice.speak", "on") != KNOT_SET_OK)
        return false;
    if (knot_settings_set("tools.base", "http://127.0.0.1") != KNOT_SET_OK)
        return false;
    if (knot_settings_set("voice.save", "off") != KNOT_SET_OK)
        return false;

    return true;
}

/* Six 24 kHz samples, played at that rate. The newline the fixture splitter
 * keeps is one leftover byte and makes no sample. */
static bool write_fixture(void)
{
    char path[320];
    unsigned char pcm[12];

    snprintf(path, sizeof path, "%s/fixture.bin", g_root);

    FILE *f = fopen(path, "wb");

    if (!f)
        return false;

    memset(pcm, 0, sizeof pcm);

    for (unsigned i = 0; i < 8u; i++) {
        fwrite(pcm, 1, sizeof pcm, f);
        fputs("\n---\n", f);
    }

    fclose(f);

    return setenv("KNOT_FIXTURE", path, 1) == 0;
}

static void drain(void)
{
    uint8_t pcm[2000u * 2u];
    bool pushed = false;

    memset(pcm, 1, sizeof pcm);
    knot_host_ws_clear();

    for (unsigned i = 0; i < 400u; i++) {
        knot_voice_poll();

        if (!pushed) {
            size_t n = 0;
            const char *sent = knot_host_ws_sent(&n);

            if (sent && strstr(sent, "\"event\":\"finish_text\"") != NULL) {
                knot_host_ws_binary(pcm, sizeof pcm);
                knot_host_ws_event(
                    "{\"event\":\"finish\",\"code\":\"success\",\"message\":\"\"}");
                pushed = true;
            }
        }

        knot_voice_poll();
        knot_play_pump();

        knot_play_view_t v;
        bool playing = knot_play_view(&v) && v.state == KNOT_PLAY_PLAYING;
        char line[128];

        knot_voice_status(line, sizeof line);

        if (pushed && !knot_voice_busy() && strstr(line, "stream,") == NULL &&
            !playing)
            return;
    }
}

static bool file_has(const char *name)
{
    struct stat st;
    char full[512];

    snprintf(full, sizeof full, "%s%s", g_root, name);

    return stat(full, &st) == 0 && st.st_size > 0;
}

static void one_block_is_accepted(void)
{
    probe("the block is accepted", knot_voice_say_chosen("one", 3));
    probe("the next waits for this conversion", !knot_voice_say_chosen("two", 3));

    char line[128];

    knot_voice_status(line, sizeof line);
    probe("status says the socket is open", strstr(line, "stream") != NULL);
}

static void the_run_speaks_without_a_file(void)
{
    size_t before = knot_host_speaker_taken();

    {
        char path[320];
        FILE *f;

        snprintf(path, sizeof path, "%s/speech.pcm", g_root);
        f = fopen(path, "wb");
        probe("the PCM fixture is written", f != NULL);
        if (f) {
            for (unsigned i = 0; i < 4800u; i++) {
                unsigned char pcm[2] = { 1, 1 };

                fwrite(pcm, 1, sizeof pcm, f);
            }
            fclose(f);
            knot_host_net_reload();
            setenv("KNOT_FIXTURE", path, 1);
        }
    }
    drain();

    probe("the speaker took the block",
          knot_host_speaker_taken() > before);
    probe("voice.save off leaves no file", !file_has("/voice/play/tts.wav"));

    char line[128];

    knot_voice_status(line, sizeof line);
    probe("the block finished", strstr(line, "waiting") == NULL);
}

static void the_answer_replaces_the_block(void)
{
    probe("a block is accepted", knot_voice_say_chosen("first", 5));

    char line[128];

    knot_voice_status(line, sizeof line);
    probe("it is on the socket", strstr(line, "stream") != NULL);

    probe("an answer replaces it", knot_voice_say("the answer", 10));

    knot_voice_status(line, sizeof line);
    probe("and the answer is the block in flight", strstr(line, "stream, 10 B") != NULL);

    drain();
}

static void the_boot_greeting_never_opens_speech(void)
{
    unsigned before = knot_host_ws_opens();

    probe("the boot greeting is accepted", knot_loop_greet());
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "hello");
    knot_core.answer_len = 5;
    knot_core.mode = KNOT_MODE_TURN;
    knot_core.state = KNOT_STATE_STREAMING;
    knot_core.net_done = false;
    knot_loop_advance();

    probe("the boot greeting does not open a speech socket",
          knot_host_ws_opens() == before);

    knot_core.state = KNOT_STATE_COMMIT;
    knot_loop_advance();
    knot_voice_arm();
    snprintf(knot_core.answer, sizeof knot_core.answer, "%s", "hello");
    knot_core.answer_len = 5;
    knot_core.mode = KNOT_MODE_TURN;
    knot_core.state = KNOT_STATE_STREAMING;
    knot_core.net_done = false;
    knot_loop_advance();

    probe("an ordinary answer still opens a speech socket",
          knot_host_ws_opens() == before + 1u);
    knot_voice_interrupt();
    knot_loop_reset();
}

/* The speaker is the spoken answer: claimed while the transport carries it and
 * released once it stops. The loop reads the one busy edge every step, so the
 * claim follows the voice itself rather than any particular turn state. */
static void the_answer_holds_the_speaker_while_spoken(void)
{
    probe("the speaker is free before any answer",
          (knot_app_held("tui") & KNOT_RES_SPEAKER) == 0);

    probe("an answer is accepted", knot_voice_say("the answer", 10));
    knot_loop_advance();   /* the busy edge claims the speaker */

    probe("the spoken answer holds the speaker",
          (knot_app_held("tui") & KNOT_RES_SPEAKER) != 0);

    knot_voice_interrupt();   /* the stream stops here, not on the wire */
    knot_loop_advance();      /* the quiet edge releases it */

    probe("the stopped answer releases the speaker",
          (knot_app_held("tui") & KNOT_RES_SPEAKER) == 0);
}

/* The direction is one three-valued fact: idle until the speaker sounds, then
 * SPEAKING even though the microphone stays warm, then idle again. The app
 * layer reads this instead of assembling play state by hand. */
static void the_direction_is_one_state(void)
{
    knot_play_view_t play;

    probe("the path starts quiet", knot_voice_quiet());
    probe("the direction starts idle", knot_voice_dir() == KNOT_VOICE_IDLE);
    probe("nothing is speaking", !knot_speaking());

    memset(&play, 0, sizeof play);
    play.state = KNOT_PLAY_PLAYING;
    snprintf(play.file, sizeof play.file, "an answer");
    knot_play_publish(&play);

    probe("speaking mirrors listening", knot_speaking());
    probe("the direction is SPEAKING", knot_voice_dir() == KNOT_VOICE_SPEAKING);
    probe("a sounding speaker is not quiet", !knot_voice_quiet());

    memset(&play, 0, sizeof play);
    play.state = KNOT_PLAY_IDLE;
    knot_play_publish(&play);

    probe("the direction returns to idle", knot_voice_dir() == KNOT_VOICE_IDLE);
    probe("and the path is quiet again", knot_voice_quiet());
}

/* Half duplex, the listen side: opening the microphone stops the answer that is
 * sounding. The rule is one named call every microphone owner makes - the chat
 * key, the translate page, a meeting - so this locks the rule itself rather
 * than any one app's copy of it. */
static void the_listen_side_barges_in(void)
{
    probe("barge: an answer opens", knot_play_stream_open(24000u));
    probe("barge: it is sounding", knot_speaking());

    knot_voice_barge_in();
    knot_play_pump();
    probe("barge: the rule stops it", !knot_speaking());
}

/* The rule is inside the one listen intent, so a microphone owner cannot miss
 * it: `knot_voice_listen(true)` stops the answer that is sounding before it
 * asks the recorder to open. The recorder's own answer (this host has no
 * microphone) does not matter to the half-duplex half. */
static void the_listen_intent_barges_in(void)
{
    probe("intent: an answer opens", knot_play_stream_open(24000u));
    probe("intent: it is sounding", knot_speaking());

    (void)knot_voice_listen(true);
    knot_play_pump();
    probe("intent: the one entry stops it", !knot_speaking());
}

/* Half duplex, the text side: a typed question stops the answer that is
 * sounding too, and the reading that follows is posted instead of waiting the
 * utterance out. The page's wire check used to read the speaker, so a short
 * question sat at "waiting for the wire" for as long as the answer played. */
static void the_text_question_barges_in(void)
{
    size_t blen = 0;
    const char *body;

    knot_core.cfg.url = "http://127.0.0.1/v1/chat";
    knot_core.cfg.auth = "";
    knot_core.cfg.model = "bench";
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.has_question = false;
    knot_settings_set("llm.key", "k-1");
    knot_host_net_linked(true);
    knot_host_net_body_clear();

    probe("text: an answer is sounding", knot_play_stream_open(24000u));
    probe("text: it is being spoken", knot_speaking());

    probe("text: a short question is accepted",
          knot_wire_ask_text("hello", 5));
    knot_play_pump();

    probe("text: the question stops the answer", !knot_speaking());

    body = knot_host_net_body(&blen);
    probe("text: the reading is posted, not held",
          body && blen > 0 && strstr(body, "hello") != NULL);

    knot_wire_page_drop();
    knot_loop_reset();
    knot_host_net_linked(false);
}

int main(void)
{
    if (!boot() || !write_fixture()) {
        fprintf(stderr, "queue: boot failed\n");
        return 1;
    }

    one_block_is_accepted();
    the_run_speaks_without_a_file();
    the_answer_replaces_the_block();
    the_boot_greeting_never_opens_speech();
    the_answer_holds_the_speaker_while_spoken();
    the_direction_is_one_state();
    the_listen_side_barges_in();
    the_listen_intent_barges_in();
    the_text_question_barges_in();

    if (g_failures) {
        fprintf(stderr, "queue: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("queue: %u checks passed\n", g_checks);
    return 0;
}
