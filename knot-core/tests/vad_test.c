/* L0: the energy VAD on its own, without a microphone or a card.
 *
 * The recorder suite proves a take opens and closes; this is the unit below it,
 * where the hysteresis is counted in frames and a threshold is a number rather
 * than a consequence. The frames are a square wave because the DC blocker is a
 * high pass: a level that never alternates is an offset, not a voice. */

#include "audio/vad.h"

#include "knot/config.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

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

/* One frame of a square wave at `amp`, alternating every 40 samples so the
 * high pass lets it through. Amp 8000 is about -12 dBFS, 300 is the -42 dB
 * hysteresis band, and 100 is below the -46 dB release. */
static void feed(knot_vad_t *v, int16_t amp, unsigned frames, bool *last)
{
    int16_t pcm[KNOT_AUDIO_FRAME];

    for (unsigned f = 0; f < frames; f++) {
        for (unsigned i = 0; i < KNOT_AUDIO_FRAME; i++)
            pcm[i] = ((i / 40u) & 1u) ? (int16_t)-amp : amp;

        *last = knot_vad_frame(v, pcm, KNOT_AUDIO_FRAME);
    }
}

/* A time rounded up to whole frames, the same way knot_vad_tune counts. */
static unsigned frames_of(uint32_t ms)
{
    return (ms + KNOT_AUDIO_FRAME_MS - 1u) / KNOT_AUDIO_FRAME_MS;
}

static void attack_takes_exactly_t1_frames(void)
{
    knot_vad_t v;
    bool speech = true;
    unsigned t1 = frames_of(KNOT_VAD_T1_MS);

    knot_vad_init(&v, KNOT_VAD_THR0_DB, KNOT_VAD_THR1_DB,
                  KNOT_VAD_T0_MS, KNOT_VAD_T1_MS);

    feed(&v, 8000, t1 - 1u, &speech);
    probe("a frame short of the attack is not speech", !speech);
    feed(&v, 8000, 1, &speech);
    probe("the attack frame is speech", speech);
    probe("the frame's level is the square wave's",
          v.level_db > -20 && v.level_db < -5);
}

static void release_takes_exactly_t0_frames(void)
{
    knot_vad_t v;
    bool speech = false;
    unsigned t0 = frames_of(KNOT_VAD_T0_MS);

    knot_vad_init(&v, KNOT_VAD_THR0_DB, KNOT_VAD_THR1_DB,
                  KNOT_VAD_T0_MS, KNOT_VAD_T1_MS);

    feed(&v, 8000, frames_of(KNOT_VAD_T1_MS), &speech);
    probe("speech opened", speech);

    /* t0 frames under thr0 close it. The frame that changes the level still
     * carries the step through the high pass, so the count starts on the frame
     * after it: feed t0 frames (one short of the count) then one more. */
    feed(&v, 100, t0, &speech);
    probe("a frame short of the release keeps the take open", speech);
    feed(&v, 100, 1, &speech);
    probe("the release frame closes it", !speech);
}

static void the_band_between_the_thresholds_holds(void)
{
    knot_vad_t v;
    bool speech = true;

    knot_vad_init(&v, KNOT_VAD_THR0_DB, KNOT_VAD_THR1_DB,
                  KNOT_VAD_T0_MS, KNOT_VAD_T1_MS);

    /* -42 dBFS is over thr0 and under thr1: it cannot open a take ... */
    feed(&v, 300, 20, &speech);
    probe("a level in the band does not open speech", !speech);

    /* ... and it cannot close one that the louder level opened. */
    feed(&v, 8000, 6, &speech);
    probe("a louder level opens it", speech);
    feed(&v, 300, 40, &speech);
    probe("the band does not close it", speech);
}

static void the_attack_window_does_not_raise_the_floor(void)
{
    knot_vad_t v;
    bool speech = true;

    knot_vad_init(&v, KNOT_VAD_THR0_DB, KNOT_VAD_THR1_DB,
                  KNOT_VAD_T0_MS, KNOT_VAD_T1_MS);

    feed(&v, 0, 20, &speech);
    probe("a silent room has no floor to track yet", v.floor_db == -96);

    /* Five frames over thr1, one short of the attack: each used to raise the
     * floor a decibel before the hysteresis even called it speech. */
    feed(&v, 8000, 5, &speech);
    probe("the attack window leaves the floor alone", v.floor_db == -96);
}

static void tune_keeps_the_measured_room(void)
{
    knot_vad_t v;
    bool speech = true;

    knot_vad_init(&v, KNOT_VAD_THR0_DB, KNOT_VAD_THR1_DB,
                  KNOT_VAD_T0_MS, KNOT_VAD_T1_MS);
    feed(&v, 0, 20, &speech);

    int16_t floor = v.floor_db;

    knot_vad_tune(&v, -40, -30, 300, 90);
    probe("tuning keeps the floor", v.floor_db == floor);
    probe("tuning takes the new thresholds", v.thr0_db == -40 && v.thr1_db == -30);
    probe("tuning rounds the times up to frames",
          v.t0 == 10 && v.t1 == 3);
}

/* The release threshold must sit above (louder than) the floor it was measured
 * from: a quiet room sits AT the floor, and a threshold at or below it can
 * never be crossed, so the gate latches into speech and never returns. The
 * attack sits further out still. */
static void calibration_places_thresholds_above_the_floor(void)
{
    for (int floor = KNOT_VAD_CAL_FLOOR_MIN_DB;
         floor <= KNOT_VAD_CAL_FLOOR_MAX_DB; floor++) {
        int thr0 = 0, thr1 = 0;

        knot_vad_place(floor, &thr0, &thr1);
        probe("calibration: the release sits above the floor", thr0 > floor);
        probe("calibration: the attack sits above the release", thr1 > thr0);
    }

    /* A floor outside the trusted band is held to its nearest edge, so the
     * thresholds never leave the range a voice can still reach. */
    int thr0 = 0, thr1 = 0;

    knot_vad_place(-80, &thr0, &thr1);
    probe("calibration: a too-quiet floor is held to the band",
          thr0 == KNOT_VAD_CAL_FLOOR_MIN_DB + KNOT_VAD_CAL_RELEASE_DB &&
          thr1 == KNOT_VAD_CAL_FLOOR_MIN_DB + KNOT_VAD_CAL_ATTACK_DB);
    knot_vad_place(-20, &thr0, &thr1);
    probe("calibration: a too-loud floor is held to the band",
          thr1 == KNOT_VAD_CAL_FLOOR_MAX_DB + KNOT_VAD_CAL_ATTACK_DB);
}

/* `quiet` is the stopwatch under the flag, not the flag itself: it counts every
 * frame that stays under thr1, and only a frame at or over thr1 resets it. A
 * level in the band between the thresholds is not a voice, so it keeps the
 * count running - an app reading it learns how long the voice has been gone
 * even while the hysteresis still holds `speech` open. */
static void quiet_counts_frames_since_the_attack_threshold(void)
{
    knot_vad_t v;
    bool speech = true;

    knot_vad_init(&v, KNOT_VAD_THR0_DB, KNOT_VAD_THR1_DB,
                  KNOT_VAD_T0_MS, KNOT_VAD_T1_MS);

    feed(&v, 0, 3, &speech);
    probe("quiet counts up through silence", v.quiet == 3);

    feed(&v, 300, 3, &speech);
    probe("a level in the band does not reset it", v.quiet == 6);

    feed(&v, 8000, 2, &speech);
    probe("a voice frame resets the stopwatch", v.quiet == 0);

    /* The first quiet frame still carries the voice's step through the high
     * pass - the same one the release test counts around - so it reads loud and
     * resets once; the three true silences after it count. */
    feed(&v, 0, 4, &speech);
    probe("quiet resumes after the voice", v.quiet == 3);
}

/* Fix the previous frame the AGC reads, so one call is one clean decision. The
 * AGC is gated by the *previous* frame's speech, level and floor, so a test
 * drives it by naming those three and feeding a single frame. */
static void agc_prev(knot_vad_t *v, int floor_db, int level_db, bool speech)
{
    v->floor_db = floor_db;
    v->level_db = level_db;
    v->speech = speech;
}

/* The automatic gain: off is unity, speech climbs toward "floor + boost" in
 * whole-dB steps, a hopelessly quiet frame is held to the ceiling, and quiet
 * eases the gain back to unity. */
static void agc_off_climbs_caps_and_releases(void)
{
    knot_vad_t v;
    bool speech = false;

    knot_vad_init(&v, KNOT_VAD_THR0_DB, KNOT_VAD_THR1_DB,
                  KNOT_VAD_T0_MS, KNOT_VAD_T1_MS);

    /* Off is the factory: whatever is heard, the gain stays at unity. */
    feed(&v, 8000, 6, &speech);
    probe("agc: off keeps unity gain", v.agc_gain_db == 0);

    v.agc_on = true;
    v.agc_boost_db = 20;
    v.agc_max_db = 20;
    v.agc_attack_db = 4;
    v.agc_release_db = 1;

    /* Soft speech at -50 over a -57 floor: the target is 13 dB, and the gain
     * climbs one whole-dB step of four per frame. */
    agc_prev(&v, -57, -50, true);
    feed(&v, 300, 1, &speech);
    probe("agc: one step toward the target", v.agc_gain_db == 4);

    agc_prev(&v, -57, -50, true);
    feed(&v, 300, 1, &speech);
    probe("agc: a second step", v.agc_gain_db == 8);

    agc_prev(&v, -57, -50, true);
    feed(&v, 300, 1, &speech);
    probe("agc: a third step", v.agc_gain_db == 12);

    agc_prev(&v, -57, -50, true);
    feed(&v, 300, 1, &speech);
    probe("agc: the fourth step lands on the target", v.agc_gain_db == 13);

    /* A hopelessly quiet frame wants more than the ceiling, and is held to it. */
    agc_prev(&v, -57, -90, true);
    feed(&v, 300, 1, &speech);
    probe("agc: it climbs toward the ceiling", v.agc_gain_db == 17);

    agc_prev(&v, -57, -90, true);
    feed(&v, 300, 1, &speech);
    probe("agc: it stops at the ceiling", v.agc_gain_db == 20);

    agc_prev(&v, -57, -90, true);
    feed(&v, 300, 1, &speech);
    probe("agc: it never passes the ceiling", v.agc_gain_db == 20);

    /* Quiet eases the gain back toward unity, one release step per frame. */
    agc_prev(&v, -57, -50, false);
    feed(&v, 0, 1, &speech);
    probe("agc: quiet steps down", v.agc_gain_db == 19);
}

int main(void)
{
    attack_takes_exactly_t1_frames();
    release_takes_exactly_t0_frames();
    the_band_between_the_thresholds_holds();
    the_attack_window_does_not_raise_the_floor();
    tune_keeps_the_measured_room();
    calibration_places_thresholds_above_the_floor();
    quiet_counts_frames_since_the_attack_threshold();
    agc_off_climbs_caps_and_releases();

    if (g_failures) {
        fprintf(stderr, "vad: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("vad: %u checks passed\n", g_checks);
    return 0;
}
