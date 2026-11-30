/* L0: a meeting, from a fed frame to a line of minutes.
 *
 * The three modules this rests on are each tested alone - the recorder opens and
 * closes a take, the transcription turns a file into words, the meeting writes a
 * line - and this is the one probe that says they are wired to each other: a
 * sequence of frames a person could have spoken becomes a sentence on the card,
 * and no turn is opened on the way.
 *
 * The board in this test has a microphone, a card and a service, and no turn
 * ever runs. That is the whole shape of what a meeting is. */

#include "asr/asr.h"
#include "knot/audio.h"
#include "knot/capture.h"
#include "knot/meeting.h"
#include "voice/ear.h"
#include "voice/intake.h"
#include "knot/settings.h"
#include "knot/store.h"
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

static void probe(const char *name, bool ok)
{
    g_checks++;

    if (ok)
        return;

    g_failures++;
    fprintf(stderr, "  %s\n", name);
}

#define T0 1794479400
#define SPEECH 8000

static bool boot(void)
{
    snprintf(g_root, sizeof g_root, "/tmp/knot-meet-XXXXXX");

    if (!mkdtemp(g_root)) {
        fprintf(stderr, "meeting voice: temp dir failed\n");
        return false;
    }

    knot_host_set_root(g_root);
    knot_host_clock_set(T0);
    knot_host_mic_attach(true);

    knot_store_t *flash = knot_store_open();

    if (!flash || knot_log_init(flash) != 0)
        return false;
    if (knot_settings_open(knot_host_kv()) != 0)
        return false;

    knot_rec_set_root(g_root);

    if (knot_rec_prepare() != 0)
        return false;

    knot_wire_init();
    knot_loop_reset();
    knot_core.state = KNOT_STATE_IDLE;
    knot_core.ready = true;

    if (knot_settings_set("tools.base", "http://127.0.0.1") != KNOT_SET_OK)
        return false;
    knot_host_ws_reply("the room agreed");
    return true;
}

static bool write_fixture(void)
{
    char path[320];

    snprintf(path, sizeof path, "%s/fixture.txt", g_root);

    FILE *f = fopen(path, "wb");

    if (!f)
        return false;

    fputs("{\"text\":\"the room agreed\"}\n---\n", f);
    fclose(f);

    return setenv("KNOT_FIXTURE", path, 1) == 0;
}

/* A square wave, because the VAD's DC blocker is a high pass: a level that
 * never alternates is silence with an offset on it. */
static void offer(int16_t amp, unsigned ms)
{
    for (unsigned i = 0; i < KNOT_AUDIO_FRAME; i++)
        g_frame[i] = ((i / 40u) & 1u) ? (int16_t)-amp : amp;

    for (unsigned t = 0; t < ms; t += KNOT_AUDIO_FRAME_MS) {
        if (!knot_host_mic_feed(g_frame, KNOT_AUDIO_FRAME))
            return;

        for (unsigned i = 0; i < 4u && knot_host_mic_left() > 0; i++) {
            knot_rec_pump();
            knot_asr_poll();
            knot_intake_poll();
        }
    }
}

static size_t read_back(const char *path, char *out, size_t cap)
{
    knot_file_t *f = knot_file_open(path);

    if (!f)
        return 0;

    long n = knot_file_read(f, 0, out, cap - 1u);

    knot_file_close(f);

    if (n < 0)
        return 0;

    out[n] = '\0';
    return (size_t)n;
}

static void a_spoken_sentence_becomes_a_line(void)
{
    char said[160];
    size_t n = 0;

    probe("the microphone arms", knot_rec_enable(true));
    probe("a meeting opens", knot_meeting_open(said, sizeof said, &n));
    probe("it says where", strstr(said, "/voice/meet/") != NULL);

    /* The recorder publishes its state when it is pumped, and the live session
     * opens on the next intake step after that. */
    for (unsigned i = 0; i < 40u && !knot_asr_capturing(); i++) {
        offer(SPEECH, KNOT_AUDIO_FRAME_MS);
        knot_asr_poll();
        knot_intake_poll();
        knot_meeting_poll();
    }

    probe("the session is listening", knot_asr_capturing());
    offer(SPEECH, 300);

    char folder[160];

    snprintf(folder, sizeof folder, "%s", knot_meeting_where());
    probe("closing asks the session to finish", (knot_meeting_close(), true));

    for (unsigned i = 0; i < 400u && knot_meeting_on(); i++) {
        knot_asr_poll();
        knot_intake_poll();
        knot_meeting_poll();
    }

    probe("the meeting closed", !knot_meeting_on());
    for (unsigned i = 0; i < 64u && knot_capture_active(); i++)
        knot_rec_pump();
    probe("the microphone is closed after stop", !knot_capture_active());

    /* The clock is pinned, so the line is named for 10:30:00. A second line in
     * that same second takes the next suffix. The next case wants the names
     * clear, so this one reads its line and then removes it. */
    static const char *const names[] = {
        "103000.txt", "103000-2.txt", "103000-3.txt", "103000-4.txt"
    };
    char line[512];
    char path[256];
    bool found = false;

    for (unsigned i = 0; i < 4u; i++) {
        snprintf(path, sizeof path, "%s/%s", folder, names[i]);
        if (read_back(path, line, sizeof line) > 0 &&
            strstr(line, "the room agreed") != NULL) {
            found = true;
            break;
        }
    }

    probe("the line is on the card", found);
    probe("the line carries the words", found);
    probe("the words did not become a question", !knot_core.has_question);

    for (unsigned i = 0; i < 4u; i++) {
        snprintf(path, sizeof path, "%s/%s", folder, names[i]);
        knot_file_remove(path);
    }
}

/* A four-second file split belongs to the card, not to the sentence. A
 * non-meeting live session must stay on one socket across it; only the VAD's
 * falling edge (or the switch) ends the take. */
static void a_split_does_not_end_a_non_meeting_take(void)
{
    probe("the ear takes a turn", knot_ear_set(KNOT_EAR_TURN, NULL));
    probe("the non-meeting microphone arms", knot_rec_enable(true));

    knot_host_ws_clear();
    knot_host_ws_reply("the room agreed");

    for (unsigned i = 0; i < 40u && !knot_asr_capturing(); i++) {
        offer(SPEECH, KNOT_AUDIO_FRAME_MS);
        knot_asr_poll();
        knot_intake_poll();
    }

    probe("the non-meeting session captures", knot_asr_capturing());

    /* Cross the recorder's ceiling while speech continues. The recorder stays
     * in RECORDING, so the split is not an utterance boundary. */
    for (unsigned t = 0; t < KNOT_AUDIO_MAX_MS + 1000u; t += KNOT_AUDIO_FRAME_MS) {
        offer(SPEECH, KNOT_AUDIO_FRAME_MS);
        knot_asr_poll();
        knot_intake_poll();
    }

    probe("the split did not end the live session", knot_asr_capturing());
    probe("the split did not open a second socket", knot_host_ws_opens() == 1);
    probe("the split did not swallow the live audio", knot_host_ws_audio() > 0);

    knot_asr_interrupt();
    knot_rec_enable(false);
    for (unsigned i = 0; i < 64u; i++) {
        if (!knot_capture_active() && knot_capture_pending() == 0)
            break;
        knot_rec_pump();
    }
    knot_ear_set(KNOT_EAR_KEEP, NULL);
    knot_host_mic_attach(true);
    knot_core.has_question = false;
    knot_core.state = KNOT_STATE_IDLE;
}

/* A meeting is one continuous ASR take. Quiet gaps do not close it; the clock
 * commits while the room is quiet, and only the person's stop closes the take. */
static void a_live_meeting_writes_what_it_hears(void)
{
    char said[160];
    size_t n = 0;
    char dir[128];
    char path[256];
    char line[512];

    probe("the settings take a socket",
          knot_settings_set("tools.base", "http://127.0.0.1") == KNOT_SET_OK);

    knot_host_mic_attach(true);
    knot_host_ws_clear();
    knot_host_ws_reply("the room agreed");

    probe("the microphone is armed", knot_rec_enable(true));
    probe("a live meeting opens", knot_meeting_open(said, sizeof said, &n));

    snprintf(dir, sizeof dir, "%s", knot_meeting_where());

    offer(SPEECH, KNOT_AUDIO_FRAME_MS);
    for (unsigned i = 0; i < 8u; i++) {
        knot_asr_poll();
        knot_intake_poll();
        knot_meeting_poll();
    }

    probe("capture starts without waiting for speech", knot_asr_capturing());

    offer(SPEECH, 900);
    offer(0, 1200);
    probe("the first quiet gap does not end capture", knot_asr_capturing());

    offer(SPEECH, 900);
    offer(0, 1200);
    offer(SPEECH, 900);
    offer(0, 1200);

    for (unsigned i = 0; i < 400u; i++) {
        knot_asr_poll();
        knot_intake_poll();
        knot_meeting_poll();
    }

    probe("quiet meeting audio kept streaming", knot_host_ws_audio() > 0);
    probe("no finish was sent before stop", knot_host_ws_commits() == 0);
    probe("the take is still open", knot_asr_capturing());

    snprintf(path, sizeof path, "%s/103000.txt", dir);
    probe("no line is written before stop", read_back(path, line, sizeof line) == 0);

    probe("closing asks the continuous take to finish", (knot_meeting_close(), true));

    for (unsigned i = 0; i < 400u && knot_meeting_on(); i++) {
        knot_asr_poll();
        knot_intake_poll();
        knot_meeting_poll();
    }

    probe("the meeting closed", !knot_meeting_on());
    probe("the close finished outstanding work", knot_host_ws_commits() >= 1);
    probe("one socket carried the whole meeting", knot_host_ws_opens() == 1);
    probe("the line was written at close", read_back(path, line, sizeof line) > 0);
    probe("it holds the final text", strstr(line, "the room agreed") != NULL);
}

/* The recorder's file split is not an ASR boundary. A long take and its quiet
 * tail stay on one socket until the meeting is explicitly closed. */
static void a_long_take_is_one_stream(void)
{
    char said[160];
    size_t n = 0;
    char dir[128];
    char path[256];
    char line[512];

    probe("the settings take a socket again",
          knot_settings_set("tools.base", "http://127.0.0.1") == KNOT_SET_OK);

    knot_host_mic_attach(true);
    knot_host_ws_clear();
    knot_host_ws_reply("one long take");

    probe("the microphone is armed again", knot_rec_enable(true));
    probe("a long-take meeting opens", knot_meeting_open(said, sizeof said, &n));
    snprintf(dir, sizeof dir, "%s", knot_meeting_where());

    for (unsigned i = 0; i < 8u; i++) {
        knot_asr_poll();
        knot_intake_poll();
        knot_meeting_poll();
    }

    for (unsigned t = 0; t < 10000u; t += KNOT_AUDIO_FRAME_MS) {
        offer(SPEECH, KNOT_AUDIO_FRAME_MS);
        knot_asr_poll();
        knot_intake_poll();
        knot_meeting_poll();
    }

    probe("the long take is still capturing", knot_asr_capturing());
    probe("the long take is one WebSocket session",
          knot_host_ws_opens() == 1);
    probe("the long take streamed PCM",
          knot_host_ws_audio() > 0);

    offer(0, 1200);
    probe("silence still does not close the take", knot_asr_capturing());

    snprintf(path, sizeof path, "%s/103000-2.txt", dir);
    probe("the long line is not written early", read_back(path, line, sizeof line) == 0);

    (void)knot_meeting_close();

    for (unsigned i = 0; i < 400u && knot_meeting_on(); i++) {
        knot_asr_poll();
        knot_intake_poll();
        knot_meeting_poll();
    }

    probe("the long take ended at stop", !knot_meeting_on());
    probe("the long take's sentence is one line",
          read_back(path, line, sizeof line) > 0);
    probe("the long line holds its sentence",
          strstr(line, "one long take") != NULL);
}

static void an_empty_meeting_leaves_no_empty_wav(void)
{
    char said[160];
    size_t n = 0;
    const char *path = "/voice/rec/20261112/103000.wav";

    knot_file_remove(path);
    probe("a meeting without audio opens", knot_meeting_open(said, sizeof said, &n));
    knot_meeting_close();
    for (unsigned i = 0; i < 64u; i++)
        knot_rec_pump();

    knot_file_t *f = knot_file_open(path);
    probe("an empty meeting leaves no empty WAV", f == NULL);
    if (f)
        knot_file_close(f);
}

static void microphone_off_closes_the_live_socket(void)
{
    knot_mic_view_t mic = { 0 };

    mic.state = KNOT_MIC_LISTENING;
    mic.card = true;
    knot_ear_set(KNOT_EAR_TURN, NULL);
    knot_mic_publish(&mic);
    knot_intake_poll();
    probe("a live socket opens for the close check", knot_asr_busy());

    mic.state = KNOT_MIC_OFF;
    knot_mic_publish(&mic);
    knot_intake_poll();
    probe("microphone off closes the live socket", !knot_asr_busy());
    knot_intake_poll();
    knot_intake_poll();
    probe("microphone off does not reopen a file session", !knot_asr_busy());
    knot_ear_set(KNOT_EAR_KEEP, NULL);
}

int main(void)
{
    if (!boot() || !write_fixture()) {
        fprintf(stderr, "meeting voice: boot failed\n");
        return 1;
    }

    a_split_does_not_end_a_non_meeting_take();
    a_spoken_sentence_becomes_a_line();
    a_live_meeting_writes_what_it_hears();
    a_long_take_is_one_stream();
    an_empty_meeting_leaves_no_empty_wav();
    microphone_off_closes_the_live_socket();

    if (g_failures) {
        fprintf(stderr, "meeting voice: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("meeting voice: %u checks passed\n", g_checks);
    return 0;
}
