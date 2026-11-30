#ifndef KNOT_AUDIO_VAD_H
#define KNOT_AUDIO_VAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* An energy VAD with hysteresis. A frame above `thr1` for `t1` frames opens
 * speech; a frame below `thr0` for `t0` frames closes it. The two thresholds and
 * two times are what keep a level hovering on one number from becoming one file
 * per breath, and the counts are frames rather than milliseconds so a suite can
 * drive the whole thing without a clock.
 *
 * The filter belongs to the judgement. A PDM microphone has a DC offset, so
 * every frame is high-passed in place before its energy is taken: what the VAD
 * measured and what the card keeps are then the same samples, and a silent room
 * with a large offset cannot read as loud.
 *
 * `quiet` is not the hysteresis: it counts every frame that has stayed under
 * `thr1`, the attack threshold, so an app can read "how long since the person
 * stopped" even while the `speech` flag is still held open by its release
 * time. It is the raw material the confirmation policy works on, kept here
 * beside the levels rather than re-derived by the app from a boolean.
 *
 * The AGC is the other half of the condition stage, after the DC blocker and
 * before the judgement. Off it is unity gain and the samples leave untouched.
 * On, it is gated by the *previous* frame's `speech`, so the gain and the
 * judgement never chase each other within one frame: while speech is held the
 * gain climbs toward "floor + boost", and while quiet it eases back to unity,
 * so the floor keeps measuring raw room noise. */
typedef struct {
    int32_t  dc_x1;       /* the DC blocker's previous input */
    int32_t  dc_y1;       /* its previous output */

    bool     agc_on;
    int8_t   agc_gain_db;    /* current gain, whole dB, 0..agc_max_db */
    int8_t   agc_boost_db;   /* target: floor plus this, dB */
    int8_t   agc_max_db;     /* the gain ceiling, dB (<= 24) */
    int8_t   agc_attack_db;  /* dB/frame toward target while speech */
    int8_t   agc_release_db; /* dB/frame back to 0 while quiet */

    int16_t  floor_db;    /* the room as tracked, dBFS */
    int16_t  level_db;    /* the last frame, dBFS */
    int8_t   thr0_db;
    int8_t   thr1_db;
    uint16_t t0;          /* frames under thr0 that close speech */
    uint16_t t1;          /* frames over thr1 that open it */
    uint16_t under;       /* frames under thr0 in a row */
    uint16_t over;        /* frames over thr1 in a row */
    uint16_t quiet;       /* frames since the last frame at or over thr1 */
    bool     speech;
} knot_vad_t;

/* The defaults come from config.h; a caller that has been told otherwise passes
 * its own. A time is rounded up, so a value shorter than a frame still costs
 * one frame rather than none. */
void knot_vad_init(knot_vad_t *v, int thr0_db, int thr1_db, uint32_t t0_ms,
                   uint32_t t1_ms);

/* Change the four numbers under a running judgement. The measured room and the
 * filter stay, because a calibration that threw them away would have to learn
 * the room again before its own result meant anything. */
void knot_vad_tune(knot_vad_t *v, int thr0_db, int thr1_db, uint32_t t0_ms,
                   uint32_t t1_ms);

/* Place the two thresholds for a measured floor, so a quiet room reads quiet
 * and a voice reads speech. Both sit above the floor - the release just above,
 * the attack further out - because a release at or below the floor can never
 * be crossed and the gate latches into speech. `floor` is held to the trusted
 * band first. */
void knot_vad_place(int floor, int *thr0, int *thr1);

/* Filter one frame in place and judge it. True when the frame is speech. */
bool knot_vad_frame(knot_vad_t *v, int16_t *pcm, size_t frames);

#endif
