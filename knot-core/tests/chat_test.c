/* L0: the chat key, without a key or a board.
 *
 * The press itself is the panel's business; what this holds is what the press
 * means. A person at the board says "talk to me" and the microphone opens and a
 * recognized take is meant as a question; the next press closes capture and
 * explicitly confirms it, and once the room has held speech and gone quiet the
 * VAD closes the ear on its own. The refusals are here too,
 * because a key that does nothing is the one fault nobody can read off the
 * glass: no volume and no microphone both leave the state off, and both say
 * which one it was.
 *
 * The host's microphone is a feed, so the microphone is observed through the
 * same view the bar reads rather than through a private back door. */

#include "asr/asr.h"
#include "voice/chat.h"
#include "voice/ear.h"
#include "voice/intake.h"

#include "card/store_route.h"

#include "knot/view.h"
#include "view/face.h"

#include "knot/audio.h"
#include "knot/capture.h"
#include "knot/log.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/translate.h"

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

/* Silence long enough for the VAD's release to run out after held speech, so it
 * closes the key's ear and confirms its sentence. */
#define RELEASE_MS (KNOT_VAD_T0_MS + 2u * KNOT_AUDIO_FRAME_MS)

static void probe(const char *name, bool ok)
{
    g_checks++;

    if (ok)
        return;

    g_failures++;
    fprintf(stderr, "  %s\n", name);
}

static size_t read_back(const char *rel, char *out, size_t cap)
{
    char full[512];
    FILE *f;

    out[0] = '\0';
    if (!knot_path_abs(rel, full, sizeof full))
        return 0;
    f = fopen(full, "rb");
    if (!f)
        return 0;
    size_t n = fread(out, 1, cap - 1u, f);
    out[n] = '\0';
    fclose(f);
    return n;
}

static bool boot(void)
{
    snprintf(g_root, sizeof g_root, "/tmp/knot-chat-XXXXXX");

    if (!mkdtemp(g_root)) {
        fprintf(stderr, "chat: temp dir failed\n");
        return false;
    }

    knot_host_set_root(g_root);
    knot_host_mic_attach(true);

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
    knot_host_ws_reply("hello");

    knot_rec_set_root(g_root);

    if (knot_rec_prepare() != 0) {
        fprintf(stderr, "chat: the port did not answer\n");
        return false;
    }

    return true;
}

/* A quiet room, read frame by frame: enough for the recorder to make the
 * intention the view reports true. */
static void room(unsigned ms)
{
    memset(g_frame, 0, sizeof g_frame);

    for (unsigned t = 0; t < ms; t += KNOT_AUDIO_FRAME_MS) {
        if (!knot_host_mic_feed(g_frame, KNOT_AUDIO_FRAME))
            return;

        for (unsigned i = 0; i < 4u && knot_host_mic_left() > 0; i++)
            knot_rec_pump();
    }
}

/* The same room, with the loop's own three audio steps: the recorder, the
 * transcription and the one that decides where the words go. */
static void pump_all(void)
{
    knot_rec_pump();
    knot_asr_poll();
    knot_intake_poll();
}

static void feed(int16_t amp, unsigned ms)
{
    for (unsigned i = 0; i < KNOT_AUDIO_FRAME; i++)
        g_frame[i] = ((i / 40u) & 1u) ? (int16_t)-amp : amp;

    for (unsigned t = 0; t < ms; t += KNOT_AUDIO_FRAME_MS) {
        if (!knot_host_mic_feed(g_frame, KNOT_AUDIO_FRAME))
            return;

        for (unsigned i = 0; i < 4u && knot_host_mic_left() > 0; i++)
            pump_all();
    }
}

/* The key is the only gate: turning it on opens the session and uploads the
 * room from that moment; no VAD decision starts or ends the upload. */
static void the_key_starts_the_upload(void)
{
    knot_mic_view_t mic;

    knot_host_ws_clear();
    probe("key: the key turns the ear on", knot_chat_set(true));

    feed(0, 6000);

    probe("key: a live session opened at the key", knot_asr_busy());
    probe("key: it captures from the key", knot_asr_capturing());
    probe("key: the quiet room is uploaded", knot_host_ws_audio() > 0);
    probe("key: a long silence drops nothing",
          knot_asr_dropped() == 0);

    feed(8000, 900);

    probe("key: speech keeps the same session", knot_asr_capturing());
    probe("key: speech reached the wire", knot_host_ws_audio() > 0);
    probe("key: the take is open",
          knot_mic_view(&mic) && mic.state == KNOT_MIC_RECORDING);

    size_t rows_before = knot_view_count();

    knot_host_ws_event("{\"event\":\"text\",\"text\":\"第一\"}");
    for (unsigned i = 0; i < 8u; i++)
        pump_all();
    probe("key: the live words are the gray note",
          view_note_line() && strcmp(view_note_line(), "第一") == 0);
    probe("key: the live words take no row", knot_view_count() == rows_before);

    /* A sentence can settle while the person is still talking. That is one
     * sentence of the question, not the question. */
    knot_host_ws_event("{\"event\":\"finish_text\",\"text\":\"第一句。\"}");
    for (unsigned i = 0; i < 20u; i++)
        pump_all();
    probe("key: a sentence mid-speech is not a question", !knot_core.has_question);

    /* VAD silence after held speech is the key's automatic confirmation: the
     * room going quiet closes the ear and hands the settled sentence over, so a
     * sentence is a question once its silence runs out. */
    feed(0, RELEASE_MS);
    for (unsigned i = 0; i < 40u && !knot_core.has_question; i++)
        pump_all();

    probe("key: silence closes the ear", !knot_chat_on());
    probe("key: silence confirms the settled sentence",
          knot_core.has_question &&
          knot_core.question_len == strlen("第一句。") &&
          memcmp(knot_core.question, "第一句。", strlen("第一句。")) == 0);

    knot_asr_interrupt();
}

/* The key coming down drops the pool's window, so arming it again uploads from
 * the new audio rather than replaying the tail of the last round. The capture
 * path runs a DC block over every frame, so the assertion compares the two
 * rounds against each other instead of against a raw sample. */
static void arming_again_starts_at_the_new_audio(void)
{
    const uint8_t *head;
    size_t head_n = 0;
    int old_first, new_first;

    knot_asr_interrupt();
    knot_core.has_question = false;
    knot_core.state = KNOT_STATE_IDLE;
    knot_asr_drain_pool();
    knot_host_ws_clear();

    /* First round: a loud feed. */
    probe("rearm: the key turns the ear on", knot_chat_set(true));
    feed(8000, 300);
    head = knot_host_ws_audio_head(&head_n);
    old_first = head_n >= 2 ? (int16_t)((head[1] << 8) | head[0]) : 0;
    probe("rearm: the first round was uploaded", old_first != 0);

    probe("rearm: the key comes down",
          knot_chat_set(false) && !knot_chat_on());
    for (unsigned i = 0; i < 8u; i++)
        pump_all();

    /* A real microphone restarts empty; the host's feed keeps what the
     * recorder did not drain, so drop it for the second round. */
    knot_host_mic_attach(false);
    knot_host_mic_attach(true);
    knot_host_ws_clear();

    probe("rearm: the key arms again", knot_chat_set(true));
    feed(4000, 120);
    for (unsigned i = 0; i < 40u && knot_host_ws_audio() == 0; i++)
        pump_all();

    head = knot_host_ws_audio_head(&head_n);
    new_first = head_n >= 2 ? (int16_t)((head[1] << 8) | head[0]) : 0;
    /* The quieter second round uploads its own audio: the preroll must not
     * step back into the louder first round. */
    probe("rearm: the upload starts at the new audio",
          new_first != 0 && new_first != old_first && new_first < old_first);

    knot_chat_set(false);
    knot_asr_interrupt();
}

/* A breath the recognizer writes down is not a question, and an empty snapshot
 * takes a real draft back off the glass. */
static void a_filler_is_not_a_question(void)
{
    const char *kept = "请回答";

    knot_host_ws_clear();
    knot_core.has_question = false;
    knot_core.state = KNOT_STATE_IDLE;
    probe("filler: the key turns the ear on", knot_chat_set(true));

    feed(8000, 600);
    knot_host_ws_event("{\"event\":\"text\",\"text\":\"今天\"}");
    for (unsigned i = 0; i < 8u; i++)
        pump_all();
    probe("filler: a real draft is the gray note",
          view_note_line() && strcmp(view_note_line(), "今天") == 0);

    knot_host_ws_event("{\"event\":\"text\",\"text\":\"\"}");
    for (unsigned i = 0; i < 8u; i++)
        pump_all();
    probe("filler: an empty snapshot clears the draft", view_note_line() == NULL);

    knot_host_ws_event("{\"event\":\"text\",\"text\":\"嗯。\"}");
    for (unsigned i = 0; i < 8u; i++)
        pump_all();
    probe("filler: a breath is not painted", view_note_line() == NULL);

    knot_host_ws_event("{\"event\":\"finish_text\",\"text\":\"嗯。\"}");
    feed(0, RELEASE_MS);
    for (unsigned i = 0; i < 20u; i++)
        pump_all();
    probe("filler: a breath is not a question", !knot_core.has_question);

    knot_host_ws_event("{\"event\":\"finish_text\",\"text\":\"嗯，请回答\"}");
    for (unsigned i = 0; i < 40u && !knot_core.has_question; i++)
        pump_all();
    probe("filler: real words confirm on silence",
          !knot_chat_on() && knot_core.has_question &&
          knot_core.question_len == strlen(kept) &&
          memcmp(knot_core.question, kept, strlen(kept)) == 0);

    knot_asr_interrupt();
}

/* Leaving the translate page gives the microphone back: without it the board
 * keeps recording takes to the card from the agent page. The page itself opens
 * idle - the A key is what opens the ear. */
static void leaving_translate_closes_the_microphone(void)
{
    knot_mic_view_t mic;

    knot_translate_start();
    probe("translate: the page opens idle",
          knot_mic_view(&mic) && mic.state == KNOT_MIC_OFF);

    probe("translate: the A key opens the ear", knot_translate_input(true));
    feed(0, 200);

    probe("translate: the ear opened the microphone",
          knot_mic_view(&mic) && mic.state != KNOT_MIC_OFF);

    knot_translate_stop();
    feed(0, 300);

    probe("translate: leaving the page closed the microphone",
          knot_mic_view(&mic) && mic.state == KNOT_MIC_OFF);

    knot_asr_interrupt();
}

/* Confirmation belongs to the translate page too. The last recognizer final
 * arrives after the key closes capture, and must join the translation rather
 * than fall through to the agent's ordinary question path. */
static void translate_confirmation_waits_for_the_recognizer(void)
{
    char src[64] = "";

    knot_host_ws_clear();
    knot_translate_start();
    probe("translate confirm: languages are ready",
          knot_translate_lang_own_set("English") &&
          knot_translate_lang_other_set("Chinese"));
    probe("translate confirm: the ear opens", knot_translate_input(true));
    feed(8000, 600);

    knot_host_ws_event("{\"event\":\"text\",\"text\":\"hel\"}");
    for (unsigned i = 0; i < 8u; i++)
        pump_all();

    knot_host_ws_reply("hello");
    probe("translate confirm: the key closes capture",
          knot_translate_input(false) && !knot_translate_listening());
    probe("translate confirm: typed text waits in its own slot",
          knot_translate_type("later", 5));

    for (unsigned i = 0; i < 200u && !knot_core.has_question; i++) {
        pump_all();
        knot_translate_poll();
    }

    probe("translate confirm: the recognizer's final is the source",
          knot_translate_rows() == 2 &&
          knot_translate_row(0, src, sizeof src, NULL, 0) > 0 &&
          strcmp(src, "hello") == 0);
    memset(src, 0, sizeof src);
    probe("translate confirm: the typed sentence is not dropped",
          knot_translate_row(1, src, sizeof src, NULL, 0) > 0 &&
          strcmp(src, "later") == 0);
    probe("translate confirm: no agent question opens", !knot_core.has_question);

    knot_translate_stop();
    knot_asr_interrupt();
    knot_core.has_question = false;
    knot_core.question_len = 0;
    knot_core.state = KNOT_STATE_IDLE;
}

/* The translate page's silence fallback confirms only after the room has held
 * speech. A recognizer draft that arrives while the gate never opened - a soft
 * or distant speaker - must not be cut off by a quiet room: the ear stays open
 * and the A key is the only end. The same fallback fires once speech has really
 * happened and then fallen silent. */
static void translate_silence_confirms_only_after_speech(void)
{
    knot_host_ws_clear();
    knot_translate_start();
    probe("gate: languages are ready",
          knot_translate_lang_own_set("English") &&
          knot_translate_lang_other_set("Chinese"));
    probe("gate: the ear opens", knot_translate_input(true));

    /* A draft arrives while the room has never opened the gate. */
    feed(0, 600);
    knot_host_ws_event("{\"event\":\"finish_text\",\"text\":\"soft\"}");
    for (unsigned i = 0; i < 8u; i++)
        pump_all();
    feed(0, RELEASE_MS);
    for (unsigned i = 0; i < 20u; i++)
        pump_all();
    knot_translate_poll();

    probe("gate: a quiet room with a draft does not close the ear",
          knot_translate_listening());

    /* Speech opens the gate; silence then closes it. */
    feed(8000, 600);
    for (unsigned i = 0; i < 8u; i++)
        pump_all();
    knot_translate_poll();

    feed(0, RELEASE_MS);
    for (unsigned i = 0; i < 20u; i++)
        pump_all();
    knot_translate_poll();

    probe("gate: speech then silence closes the ear",
          !knot_translate_listening());

    knot_translate_stop();
    knot_asr_interrupt();
    knot_core.has_question = false;
    knot_core.question_len = 0;
    knot_core.state = KNOT_STATE_IDLE;
}

static void cancelling_drops_the_unconfirmed_input(void)
{
    knot_host_ws_clear();
    knot_core.has_question = false;
    knot_core.state = KNOT_STATE_IDLE;
    probe("cancel: the key turns the ear on", knot_chat_set(true));
    feed(8000, 600);
    knot_host_ws_event("{\"event\":\"finish_text\",\"text\":\"不要提交\"}");
    for (unsigned i = 0; i < 8u; i++)
        pump_all();

    probe("cancel: leaving is not a confirmation",
          knot_chat_set(false) && !knot_chat_on());
    for (unsigned i = 0; i < 20u; i++)
        pump_all();
    probe("cancel: the words were dropped", !knot_core.has_question);
    probe("cancel: the recognizer was interrupted", !knot_asr_busy());
}

static void confirmation_keeps_its_original_destination(void)
{
    char lines[64];
    static const char path[] = "notes/not-the-question.txt";

    knot_host_ws_clear();
    knot_core.has_question = false;
    knot_core.state = KNOT_STATE_IDLE;
    probe("pin: a path ear is waiting underneath",
          knot_ear_set(KNOT_EAR_PATH, path));
    probe("pin: the key takes the ear", knot_chat_set(true));
    feed(8000, 600);
    knot_host_ws_event("{\"event\":\"finish_text\",\"text\":\"仍是一句话\"}");
    for (unsigned i = 0; i < 8u; i++)
        pump_all();

    knot_host_ws_reply("仍是一句话");
    probe("pin: the key confirms", knot_chat_confirm() && !knot_chat_on());
    for (unsigned i = 0; i < 200u && !knot_core.has_question; i++)
        pump_all();

    probe("pin: the ASR tail joined the question",
          knot_core.has_question &&
          knot_core.question_len == strlen("仍是一句话") &&
          memcmp(knot_core.question, "仍是一句话", strlen("仍是一句话")) == 0);
    probe("pin: the restored path did not steal the tail",
          read_back(path, lines, sizeof lines) == 0);

    knot_core.has_question = false;
    knot_core.question_len = 0;
    knot_ear_set(KNOT_EAR_KEEP, NULL);
    knot_asr_interrupt();
}

static void a_press_arms_and_one_ends_it(void)
{
    knot_mic_view_t mic;
    char line[192];

    probe("chat: off until the key is pressed", !knot_chat_on());

    probe("chat: the key turns it on", knot_chat_set(true) && knot_chat_on());

    room(120);

    probe("chat: the microphone is recording",
          knot_mic_view(&mic) && mic.state == KNOT_MIC_RECORDING);

    knot_intake_status(line, sizeof line);
    probe("chat: the transcription line names the key",
          strstr(line, "chat key") != NULL);

    probe("chat: one press turns it off", !knot_chat_toggle() && !knot_chat_on());
    for (unsigned i = 0; i < 8u; i++)
        pump_all();

    room(120);

    probe("chat: the microphone is closed",
          knot_mic_view(&mic) && mic.state == KNOT_MIC_OFF);

    knot_intake_status(line, sizeof line);
    probe("chat: the line is back to off", strcmp(line, "off") == 0);
}

static void the_agent_arms_the_ear_and_the_mouth(void)
{
    char line[192];
    char full[320];
    char got[32];
    FILE *f;

    probe("ear: quiet until somebody arms it", knot_ear_armed() == KNOT_EAR_KEEP);

    probe("ear: a turn is accepted", knot_ear_set(KNOT_EAR_TURN, NULL));
    knot_intake_status(line, sizeof line);
    probe("ear: the line names the agent", strstr(line, "on, agent") != NULL);

    probe("ear: keep is accepted", knot_ear_set(KNOT_EAR_KEEP, NULL));
    knot_intake_status(line, sizeof line);
    probe("ear: keep is visible", strcmp(line, "keep, agent") == 0);

    probe("ear: a path that climbs out is refused",
          !knot_ear_set(KNOT_EAR_PATH, "../x"));
    probe("ear: a card path is accepted",
          knot_ear_set(KNOT_EAR_PATH, "notes/heard.txt"));
    probe("ear: the sentence is a line", knot_ear_keep_line("hello", 5));
    probe("ear: the file can be named",
          knot_path_abs("notes/heard.txt", full, sizeof full));

    f = fopen(full, "rb");
    probe("ear: the file opened", f != NULL);
    if (f) {
        size_t n = fread(got, 1, sizeof got, f);

        fclose(f);
        got[n < sizeof got ? n : sizeof got - 1u] = '\0';
        probe("ear: the line is the sentence", strcmp(got, "hello\n") == 0);
    }

    probe("ear: the cable is back", knot_ear_set(KNOT_EAR_ABSENT, NULL));
    knot_intake_status(line, sizeof line);
    probe("ear: off again", strcmp(line, "off") == 0);

    knot_mouth_set(0);
    probe("mouth: the agent can close it", !knot_mouth_speak());
    knot_mouth_set(1);
    probe("mouth: and open it", knot_mouth_speak());
    knot_mouth_set(-1);
    probe("mouth: the cable has it again",
          knot_mouth_speak() == knot_settings_voice_speak());
}

/* A sentence that starts while the previous session is still draining is in
 * the pool: the next session begins at its speech edge and transcribes it
 * live, without a WAV fallback. */
static void a_take_that_starts_during_the_drain_is_still_transcribed(void)
{
    knot_mic_view_t mic;

    knot_asr_interrupt();
    knot_core.has_question = false;
    knot_core.state = KNOT_STATE_IDLE;
    knot_host_ws_clear();
    knot_host_ws_reply("carry");
    probe("carry: the ear writes lines",
          knot_ear_set(KNOT_EAR_PATH, "notes/carry.txt"));
    probe("carry: the microphone opens", knot_rec_enable(true));

    char lines[256];

    feed(8000, 900);
    feed(0, RELEASE_MS);
    knot_host_ws_event("{\"event\":\"finish_text\",\"text\":\"carry one\"}");
    for (unsigned i = 0; i < 200u; i++)
        pump_all();
    size_t n = read_back("notes/carry.txt", lines, sizeof lines);
    probe("carry: the first sentence reached the ear",
          n > 0 && strstr(lines, "carry one") != NULL);

    feed(8000, 1200);
    probe("carry: the second take is recording",
          knot_mic_view(&mic) && mic.state == KNOT_MIC_RECORDING);
    feed(0, RELEASE_MS);
    knot_host_ws_event("{\"event\":\"finish_text\",\"text\":\"carry two\"}");
    for (unsigned i = 0; i < 600u; i++)
        pump_all();

    n = read_back("notes/carry.txt", lines, sizeof lines);
    probe("carry: both sentences reached the ear",
          n > 0 && strstr(lines, "carry one") != NULL &&
          strstr(lines, "carry two") != NULL);
    probe("carry: neither needed a file", knot_asr_take()[0] == '\0');

    knot_ear_set(KNOT_EAR_KEEP, NULL);
    knot_asr_interrupt();
    knot_rec_enable(false);
    for (unsigned i = 0; i < 64u && knot_capture_active(); i++)
        knot_rec_pump();
}

/* A sentence whose words were spoken under one path keeps it even when the
 * ear is re-aimed before the recogniser's finish_text comes back. The
 * `hear to=path` fixtures hold two clauses; the harness re-arms once the first
 * line lands, so the second clause's finish must not leak onto the next path. */
static void a_re_aimed_ear_keeps_the_sentence_it_was_spoken_under(void)
{
    char lines[256];
    size_t n;

    knot_asr_interrupt();
    knot_core.has_question = false;
    knot_core.state = KNOT_STATE_IDLE;
    knot_host_ws_clear();
    knot_host_ws_reply("carry");
    probe("cross: the ear writes lines",
          knot_ear_set(KNOT_EAR_PATH, "notes/cross-a.txt"));
    probe("cross: the microphone opens", knot_rec_enable(true));

    /* The sentence is spoken: its first words pin the path now. */
    feed(8000, 900);
    knot_host_ws_event("{\"event\":\"text\",\"text\":\"你好\"}");
    for (unsigned i = 0; i < 8u; i++)
        pump_all();

    /* The ear is re-aimed while the sentence is still in flight. */
    probe("cross: the ear is re-aimed",
          knot_ear_set(KNOT_EAR_PATH, "notes/cross-b.txt"));

    /* The finish_text arrives after the re-aim: it belongs to A. */
    knot_host_ws_event("{\"event\":\"finish_text\",\"text\":\"你好\"}");
    for (unsigned i = 0; i < 8u; i++)
        pump_all();

    n = read_back("notes/cross-a.txt", lines, sizeof lines);
    probe("cross: A received the line",
          n > 0 && strstr(lines, "你好") != NULL);

    n = read_back("notes/cross-b.txt", lines, sizeof lines);
    probe("cross: B was not written", n == 0);

    knot_ear_set(KNOT_EAR_KEEP, NULL);
    knot_asr_interrupt();
    knot_rec_enable(false);
    for (unsigned i = 0; i < 64u && knot_capture_active(); i++)
        knot_rec_pump();
}

/* An answer leaves the microphone open, so the next sentence can step back
 * over frames already captured. The cable, and a released key, stay shut. */
static void an_answer_leaves_the_microphone_open(void)
{
    knot_mic_view_t mic;
    int16_t pcm[2048];
    knot_play_view_t play;

    memset(pcm, 0, sizeof pcm);
    pcm[0] = 1000;
    knot_host_speaker_attach(true);
    knot_play_set_root(g_root);
    probe("answer: the speaker prepares", knot_play_prepare() == 0);
    probe("answer: a call arms the ear", knot_ear_set(KNOT_EAR_TURN, NULL));
    probe("answer: the microphone opens", knot_rec_enable(true));
    room(90);
    probe("answer: the call is listening", knot_capture_active());

    probe("answer: the reply opens", knot_play_stream_open(24000u));
    knot_play_answer(true);
    for (unsigned i = 0; i < 4u; i++)
        knot_rec_pump();
    probe("answer: the reply leaves the microphone open", knot_capture_active());
    probe("answer: the reply is accepted",
          knot_play_stream_write(pcm, 2048u) == 2048);
    knot_play_stream_commit();
    knot_play_stream_close();
    for (unsigned i = 0; i < 64u; i++)
        knot_play_pump();
    probe("answer: the reply finished",
          knot_play_view(&play) && play.state != KNOT_PLAY_PLAYING);
    probe("answer: the call hears the next sentence", knot_capture_active());
    room(90);
    probe("answer: the ear is open again",
          knot_mic_view(&mic) && mic.state != KNOT_MIC_OFF);

    knot_ear_set(KNOT_EAR_ABSENT, NULL);
    knot_rec_enable(false);
    for (unsigned i = 0; i < 64u && knot_capture_active(); i++)
        knot_rec_pump();
    probe("answer: the cable is quiet", !knot_capture_active());
    probe("answer: another reply opens", knot_play_stream_open(24000u));
    knot_play_answer(true);
    probe("answer: the cable reply is accepted",
          knot_play_stream_write(pcm, 2048u) == 2048);
    knot_play_stream_commit();
    knot_play_stream_close();
    for (unsigned i = 0; i < 64u; i++)
        knot_play_pump();
    probe("answer: the cable stays shut", !knot_capture_active());

    probe("answer: the key opens the chat", knot_chat_set(true) && knot_chat_on());
    probe("answer: the key's reply opens", knot_play_stream_open(24000u));
    knot_play_answer(true);
    for (unsigned i = 0; i < 4u; i++)
        knot_rec_pump();
    probe("answer: the key's reply leaves the microphone open", knot_capture_active());
    probe("answer: the key's reply is accepted",
          knot_play_stream_write(pcm, 2048u) == 2048);
    knot_play_stream_commit();
    knot_play_stream_close();
    for (unsigned i = 0; i < 64u; i++)
        knot_play_pump();
    probe("answer: the key hears the next sentence", knot_capture_active());
    probe("answer: the key is released", knot_chat_set(false) && !knot_chat_on());
    for (unsigned i = 0; i < 64u && knot_capture_active(); i++)
        knot_rec_pump();
    probe("answer: releasing the key leaves the microphone shut",
          !knot_capture_active());
}

static void a_board_with_no_volume_refuses(void)
{
    knot_rec_set_root(NULL);

    probe("chat: no volume refuses the press",
          !knot_chat_set(true) && !knot_chat_on());
    probe("chat: a refused press does not toggle on",
          !knot_chat_toggle() && !knot_chat_on());

    knot_rec_set_root(g_root);
    room(120);

    probe("chat: the volume comes back", knot_chat_set(true) && knot_chat_on());
    probe("chat: and off again", knot_chat_set(false) && !knot_chat_on());
}

int main(void)
{
    if (!boot()) {
        fprintf(stderr, "chat: boot failed\n");
        return 1;
    }

    a_press_arms_and_one_ends_it();
    leaving_translate_closes_the_microphone();
    the_key_starts_the_upload();
    arming_again_starts_at_the_new_audio();
    a_filler_is_not_a_question();
    cancelling_drops_the_unconfirmed_input();
    confirmation_keeps_its_original_destination();
    the_agent_arms_the_ear_and_the_mouth();
    a_take_that_starts_during_the_drain_is_still_transcribed();
    a_re_aimed_ear_keeps_the_sentence_it_was_spoken_under();
    translate_confirmation_waits_for_the_recognizer();
    translate_silence_confirms_only_after_speech();
    an_answer_leaves_the_microphone_open();
    a_board_with_no_volume_refuses();

    if (g_failures) {
        fprintf(stderr, "chat: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("chat: %u checks passed\n", g_checks);
    return 0;
}
