#ifndef KNOT_CAPTURE_H
#define KNOT_CAPTURE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/config.h"

/* Continuous microphone capture. Starting opens the microphone; silence never
 * closes it. VAD is metadata, not a gate. The small ring always contains the
 * newest frames, and `dropped` counts older frames a slow reader lost. */
typedef enum {
    KNOT_CAPTURE_QUIET = 0,
    KNOT_CAPTURE_SPEECH
} knot_capture_vad_t;

typedef struct {
    const int16_t *pcm;       /* valid until the next knot_capture_read */
    size_t samples;           /* KNOT_AUDIO_FRAME */
    knot_capture_vad_t vad;   /* state after this frame, with hysteresis */
    int16_t level_db;         /* this frame, dBFS */
    int16_t floor_db;         /* tracked room floor after this frame */
    uint32_t sequence;        /* monotonically increasing capture frame number */
} knot_capture_frame_t;

typedef struct {
    bool active;              /* microphone is open and producing frames */
    knot_capture_vad_t vad;
    int16_t level_db;
    int16_t floor_db;
    int16_t thr0_db;          /* below this for t0_ms changes speech to quiet */
    int16_t thr1_db;          /* above this for t1_ms changes quiet to speech */
    uint32_t t0_ms;
    uint32_t t1_ms;
    uint32_t quiet_ms;       /* since the last frame at or over thr1 */
    size_t pending;           /* frames the reader can still take */
    uint32_t sequence;        /* newest produced frame, zero before the first */
    uint32_t dropped;         /* oldest frames overwritten since prepare */
} knot_capture_status_t;

/* Probe and allocate once, before knot_init. A port that runs tasks starts the
 * task; a single-thread port calls `knot_capture_pump` instead. Two readers on
 * one microphone steal each other's samples, so the pump skips the read once
 * `knot_capture_task_on` is true. */
int knot_capture_prepare(void);
int knot_capture_start_task(void);
bool knot_capture_task_on(void);
bool knot_capture_pump(void);

/* Start is synchronous: false means the microphone could not open. Stop asks
 * the capture task to close it within one frame. Buffered frames remain readable
 * after stop, so a consumer can finish its own file or session cleanly. */
bool knot_capture_start(void);
void knot_capture_stop(void);
bool knot_capture_active(void);

/* Take the oldest buffered frame, or false when none is waiting. The PCM pointer
 * refers to the ring, not to storage owned by the caller. */
bool knot_capture_read(knot_capture_frame_t *out);
size_t knot_capture_pending(void);
void knot_capture_status(knot_capture_status_t *out);

/* The fast consumer of the same frame: called on the capture task after the
 * VAD, before the frame is queued for the recorder. It is
 * how the speech socket gets its audio without standing behind the card: the
 * callback runs on the real-time side, so it must copy and return, never wait
 * on a file or a socket. One listener; NULL clears it. */
typedef void (*knot_capture_frame_fn)(const int16_t *pcm, size_t samples);
void knot_capture_listen(knot_capture_frame_fn fn);

/* VAD tuning is independent of the capture switch. `thr0` is the quiet release
 * threshold, `thr1` the speech attack threshold. t0 must be >= t1 and both at
 * least one frame. Changes take effect on the next captured frame. */
bool knot_capture_config(int thr0_db, int thr1_db, uint32_t t0_ms, uint32_t t1_ms);

/* Measure a quiet room without closing capture. Speech cancels the measurement;
 * otherwise thresholds are derived from the measured floor. */
void knot_capture_calibrate(void);

/* Reset the VAD's speech flag and its hysteresis counters, so a new ear starts
 * from a quiet room rather than the tail of the previous round's speech. The
 * floor and thresholds are kept: they describe the room, not the round. */
void knot_capture_reset_vad(void);

/* Turn the microphone's automatic gain on or off. It takes effect on the next
 * captured frame. Off is the factory: the samples leave the front-end untouched
 * past the DC blocker. */
void knot_capture_agc(bool on);

#endif
