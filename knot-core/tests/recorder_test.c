/* L0: the recorder, with a microphone the host can fill.
 *
 * The recorder has one contract: a take opens with the microphone (the key)
 * and closes with it, and the storage ceiling splits a long take. The VAD never
 * gates a take - it only reports the room, and the app layer reads that report
 * when it needs a silence fallback. Silence is audio too: a take stays open
 * through a quiet stretch until the switch ends it.
 *
 * The host had no microphone, so none of this was ever exercised outside a
 * board. These probes feed frames through the same capture ring the board uses,
 * then read the card the way a reader would. */

#include "knot/audio.h"
#include "knot/capture.h"
#include "knot/config.h"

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
static int16_t g_frame[KNOT_AUDIO_FRAME];

static void probe(const char *name, bool ok)
{
    g_checks++;

    if (ok)
        return;

    g_failures++;
    fprintf(stderr, "  %s\n", name);
}

/* 2026-11-12T10:30:00Z, so a take lands under a day rather than `noclock`. */
#define T0 1794479400

/* Well over the speech threshold and well under the silence one: the VAD's
 * defaults are -38 and -46 dBFS, and this is about -12. */
#define SPEECH 8000

/* Silence long enough for the VAD's release to run out: the speech the
 * high-pass step still carries after the voice stops, plus a frame of margin.
 * The recorder no longer closes a take on it; the app layer reads the same
 * signal when it wants a silence fallback. */
#define RELEASE_MS (KNOT_VAD_T0_MS + 2u * KNOT_AUDIO_FRAME_MS)

/* A time rounded up to whole frames, the way the view reports it. */
static uint32_t frames_ms(uint32_t ms)
{
    return (ms + KNOT_AUDIO_FRAME_MS - 1u) / KNOT_AUDIO_FRAME_MS *
           KNOT_AUDIO_FRAME_MS;
}

static bool boot(void)
{
    snprintf(g_root, sizeof g_root, "/tmp/knot-rec-XXXXXX");

    if (!mkdtemp(g_root)) {
        fprintf(stderr, "recorder: temp dir failed\n");
        return false;
    }

    knot_host_set_root(g_root);
    knot_host_clock_set(T0);
    knot_host_mic_attach(true);
    knot_host_speaker_attach(true);

    knot_rec_set_root(g_root);

    if (knot_rec_prepare() != 0) {
        fprintf(stderr, "recorder: the port did not answer\n");
        return false;
    }

    /* The same arena holds the player. Preparing both is what proves the host
     * budget is still a budget and not a number that happens to fit one half. */
    if (knot_play_prepare() != 0) {
        fprintf(stderr, "recorder: the player did not get its buffers\n");
        return false;
    }

    return true;
}

/* `ms` of a constant level, a frame at a time, pumping the recorder until the
 * feed is drained: the port is a room, and a room is read as it is offered. */
static void offer(int16_t amp, unsigned ms)
{
    /* A square wave, not a constant: the VAD's DC blocker is a high pass, and
     * a level that never alternates is silence with an offset on it. */
    for (unsigned i = 0; i < KNOT_AUDIO_FRAME; i++)
        g_frame[i] = ((i / 40u) & 1u) ? (int16_t)-amp : amp;

    for (unsigned t = 0; t < ms; t += KNOT_AUDIO_FRAME_MS) {
        if (!knot_host_mic_feed(g_frame, KNOT_AUDIO_FRAME))
            return;

        for (unsigned i = 0; i < 4u && knot_host_mic_left() > 0; i++)
            knot_rec_pump();
    }
}

/* Stop the microphone, drain what the capture ring still holds, and reset the
 * feed. Without this a case that never reopens the microphone leaves samples
 * in the host's five-second room and the next case overflows it. */
static void quiet(void)
{
    knot_rec_enable(false);

    for (unsigned i = 0; i < 64u; i++) {
        if (!knot_capture_active() && knot_capture_pending() == 0)
            break;
        knot_rec_pump();
    }

    knot_host_mic_attach(true);
}

/* The file a take view names, as a path this suite can stat: the view carries
 * the card-relative name and the volume is rooted at `g_root`. */
static bool take_file(const char *name, long *size)
{
    struct stat st;
    char full[512];

    if (!name || !name[0])
        return false;

    snprintf(full, sizeof full, "%s%s", g_root, name);

    if (stat(full, &st) != 0)
        return false;

    if (size)
        *size = (long)st.st_size;

    return true;
}

static bool wav_head(const char *name, char *out, size_t cap)
{
    char full[512];

    snprintf(full, sizeof full, "%s%s", g_root, name);

    FILE *f = fopen(full, "rb");

    if (!f)
        return false;

    size_t n = fread(out, 1, cap, f);

    fclose(f);
    return n >= 12u;
}

static void the_key_opens_the_take_immediately(void)
{
    knot_mic_view_t v;
    long size = 0;

    quiet();
    probe("the microphone arms", knot_rec_enable(true));
    offer(0, 120);

    knot_capture_status_t capture;

    knot_capture_status(&capture);
    probe("quiet audio opens a take immediately", knot_mic_view(&v) &&
          v.state == KNOT_MIC_RECORDING && v.file[0] != '\0');
    probe("the VAD reports quiet", capture.vad == KNOT_CAPTURE_QUIET);

    char opened[KNOT_MIC_FILE_MAX + 1u];

    snprintf(opened, sizeof opened, "%s", v.file);

    offer(SPEECH, 900);
    offer(0, RELEASE_MS);

    probe("speech and silence stay in the same take", knot_mic_view(&v) &&
          v.state == KNOT_MIC_RECORDING && strcmp(v.file, opened) == 0);

    probe("the switch disarms", knot_rec_enable(false));
    knot_rec_pump();

    probe("the microphone is off", knot_mic_view(&v) && v.state == KNOT_MIC_OFF);
    probe("the closed take is the one it opened", strcmp(v.last, opened) == 0);
    probe("the take is on the volume", take_file(v.last, &size));
    probe("the take is longer than a header", size > 44);

    char head[12];

    probe("the take is a WAV",
          wav_head(v.last, head, sizeof head) &&
          memcmp(head, "RIFF", 4) == 0 && memcmp(head + 8, "WAVE", 4) == 0);
}

static void configuration_refuses_what_cannot_work(void)
{
    quiet();

    probe("config: thr0 must be under thr1",
          !knot_rec_config(-30, -40, 600, 180));
    probe("config: the release must not be quicker than the attack",
          !knot_rec_config(-46, -38, 180, 600));
    probe("config: a time shorter than a frame is refused",
          !knot_rec_config(-46, -38, 10, 30));
    probe("config: a threshold under the meter is refused",
          !knot_rec_config(-100, -38, 600, 180));
    probe("config: a workable pair is accepted",
          knot_rec_config(KNOT_VAD_THR0_DB, KNOT_VAD_THR1_DB,
                          KNOT_VAD_T0_MS, KNOT_VAD_T1_MS));
}

/* The calibration measures the room and places the pair above it. Recording is
 * independent; only the VAD metadata changes here. */
static void calibration_places_the_band_around_the_floor(void)
{
    knot_mic_view_t v;

    quiet();
    probe("calibration: the microphone arms", knot_rec_enable(true));

    /* About -50 dBFS: below thr1 and above thr0, so the VAD stays quiet long
     * enough for the floor to climb to it and the 3 s window to finish. */
    knot_rec_calibrate();
    offer(100, 3600);

    probe("calibration: the view has a microphone", knot_mic_view(&v));
    probe("calibration: the attack is above the floor", v.thr1_db > v.floor_db);
    probe("calibration: the release is above the floor", v.thr0_db > v.floor_db);
    probe("calibration: the band is the fourteen and six",
          v.thr1_db == v.floor_db + 14 && v.thr0_db == v.floor_db + 6);
    probe("calibration: the times are untouched",
          v.t0_ms == frames_ms(KNOT_VAD_T0_MS) &&
          v.t1_ms == frames_ms(KNOT_VAD_T1_MS));

    probe("calibration: the default pair is back",
          knot_rec_config(KNOT_VAD_THR0_DB, KNOT_VAD_THR1_DB,
                          KNOT_VAD_T0_MS, KNOT_VAD_T1_MS));
    quiet();
}

static void a_short_take_is_kept(void)
{
    knot_mic_view_t v;
    unsigned before;

    quiet();
    probe("the click microphone arms", knot_rec_enable(true));

    knot_mic_view(&v);
    before = v.takes;

    /* A click is a take now: the key opened it and the switch keeps it. The
     * VAD's release no longer decides whether a short take survives. */
    offer(SPEECH, 120);
    offer(0, 180);

    probe("a click still records", knot_mic_view(&v) &&
          v.state == KNOT_MIC_RECORDING);

    probe("the switch disarms", knot_rec_enable(false));
    knot_rec_pump();

    probe("the click became a take", knot_mic_view(&v) &&
          v.takes == before + 1u);
    probe("the click is the last take", take_file(v.last, NULL));
}

static void a_long_voice_splits_at_the_ceiling(void)
{
    knot_mic_view_t v;
    unsigned before;

    quiet();
    probe("the long microphone arms", knot_rec_enable(true));
    offer(SPEECH, 300);
    knot_mic_view(&v);
    before = v.takes;

    offer(SPEECH, KNOT_AUDIO_MAX_MS + 1000);

    knot_mic_view(&v);
    probe("a continuous voice splits at the ceiling", v.takes > before);
    probe("and it is still recording", v.state == KNOT_MIC_RECORDING);
    probe("the closed take is named", v.last[0] != '\0');
    probe("the closed take is on the volume", take_file(v.last, NULL));

    /* Silence is audio: the piece after the split stays open until the switch. */
    offer(0, RELEASE_MS);
    probe("silence does not close the piece", knot_mic_view(&v) &&
          v.state == KNOT_MIC_RECORDING);

    probe("the switch closes it", knot_rec_enable(false));
    knot_rec_pump();
    probe("it is kept too", knot_mic_view(&v) && v.takes > before);
}

static void continuous_mode_is_the_only_mode(void)
{
    knot_mic_view_t v;
    unsigned before;

    quiet();
    probe("the meeting microphone arms", knot_rec_enable(true));
    offer(0, 120);

    knot_mic_view(&v);
    probe("quiet audio opens a take immediately",
          v.state == KNOT_MIC_RECORDING && v.file[0] != '\0');

    char opened[KNOT_MIC_FILE_MAX + 1u];

    snprintf(opened, sizeof opened, "%s", v.file);
    before = v.takes;

    offer(SPEECH, 900);
    offer(0, 1200);

    probe("speech and silence stay in the same take",
          knot_mic_view(&v) && v.state == KNOT_MIC_RECORDING &&
          strcmp(v.file, opened) == 0);
    probe("silence did not close a file", v.takes == before);

    /* The ceiling is still a storage boundary, not an utterance boundary. */
    offer(0, KNOT_AUDIO_MAX_MS + 1000);

    probe("the continuous take still splits at the ceiling", knot_mic_view(&v) &&
          v.takes > before && v.state == KNOT_MIC_RECORDING);
    probe("the split file is named", v.last[0] != '\0');

    offer(0, 120);

    probe("there is no VAD gate to return to", knot_mic_view(&v) &&
          v.state == KNOT_MIC_RECORDING);
    probe("the continuous take is kept", take_file(v.last, NULL));

    probe("the microphone disarms", knot_rec_enable(false));
    knot_rec_pump();
}

static void closing_the_microphone_ends_the_take(void)
{
    knot_mic_view_t v;
    unsigned before;

    quiet();
    probe("the switch microphone arms", knot_rec_enable(true));
    offer(0, 120);

    knot_mic_view(&v);
    before = v.takes;

    probe("the microphone disarms", knot_rec_enable(false));
    knot_rec_pump();

    probe("the microphone is off", knot_mic_view(&v) && v.state == KNOT_MIC_OFF);
    probe("the open take was kept", v.takes == before + 1u);
    probe("the kept take is on the volume", take_file(v.last, NULL));
}

static void capture_judges_without_gating_audio(void)
{
    knot_capture_status_t status;

    quiet();
    probe("capture starts", knot_rec_enable(true));
    offer(0, 120);
    knot_capture_status(&status);
    probe("quiet frames still mean active capture",
          status.active && status.vad == KNOT_CAPTURE_QUIET && status.sequence > 0);

    offer(SPEECH, 300);
    knot_capture_status(&status);
    probe("VAD reports speech without closing capture",
          status.active && status.vad == KNOT_CAPTURE_SPEECH);

    offer(0, RELEASE_MS);
    knot_capture_status(&status);
    probe("VAD returns to quiet while capture stays on",
          status.active && status.vad == KNOT_CAPTURE_QUIET);

    knot_rec_enable(false);
    knot_capture_pump();
    knot_capture_status(&status);
    probe("stop closes the microphone", !status.active);
}

static void capture_ring_drops_oldest_and_drains_after_stop(void)
{
    quiet();
    probe("capture restarts", knot_rec_enable(true));

    for (unsigned i = 0; i < 20; i++) {
        for (unsigned j = 0; j < KNOT_AUDIO_FRAME; j++)
            g_frame[j] = ((i / 40u) & 1u) ? (int16_t)-8000 : 8000;

        probe("a frame can be offered", knot_host_mic_feed(g_frame, KNOT_AUDIO_FRAME));
        probe("capture produces without a consumer", knot_capture_pump());
    }

    knot_capture_status_t status;

    knot_capture_status(&status);
    probe("the small ring is bounded", status.pending == 8u);
    probe("overwritten frames are counted", status.dropped >= 12u);

    knot_rec_enable(false);
    knot_capture_pump();

    knot_capture_frame_t frame;
    uint32_t previous = 0;
    unsigned count = 0;

    while (knot_capture_read(&frame)) {
        probe("drained sequences increase", frame.sequence > previous);
        previous = frame.sequence;
        count++;
    }
    probe("all retained frames drain after stop", count == 8u);
    probe("the last retained frame is the newest", previous == status.sequence);
    probe("the ring is empty", knot_capture_pending() == 0);
}

int main(void)
{
    if (!boot()) {
        fprintf(stderr, "recorder: boot failed\n");
        return 1;
    }

    the_key_opens_the_take_immediately();
    configuration_refuses_what_cannot_work();
    calibration_places_the_band_around_the_floor();
    a_short_take_is_kept();
    a_long_voice_splits_at_the_ceiling();
    continuous_mode_is_the_only_mode();
    closing_the_microphone_ends_the_take();
    capture_judges_without_gating_audio();
    capture_ring_drops_oldest_and_drains_after_stop();

    if (g_failures) {
        fprintf(stderr, "recorder: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("recorder: %u checks passed\n", g_checks);
    return 0;
}
