#ifndef KNOT_ASR_H
#define KNOT_ASR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/fail.h"

/* One `/v1/tools/asr` WebSocket session. The module sends binary audio and
 * returns `text` and `finish_text` through the sink.
 *
 * The audio comes from an always-on uplink pool, fed by the capture task with
 * every frame. A session is a reader on that timeline: `begin` starts it at
 * the current sample and `end` drains to that moment. Nothing is copied
 * between sessions, so a take that starts while the previous one drains is
 * simply the next part of the same pool.
 *
 * The server's `finish_text` settles sentences; only `knot_asr_end` closes
 * the session with one `finish_audio`. The VAD is not consulted here. */
typedef enum {
    KNOT_ASR_PCM16 = 0,
    KNOT_ASR_PCM_STREAM
} knot_asr_fmt_t;

typedef struct {
    /* The current sentence as a snapshot: a later non-final text replaces it,
     * it does not append. `final` is one finished sentence; one take may
     * finish several. */
    void (*on_text)(const char *utf8, size_t n, bool final, void *user);
    void (*on_end)(int status, const char *note, void *user);
    void *user;
} knot_asr_sink_t;

bool knot_asr_open(knot_asr_fmt_t fmt, const knot_asr_sink_t *sink);
bool knot_asr_begin(void);

/* `begin`, then step back over the frames the recorder already keeps before
 * speech. The samples have to still be in the pool, which they are while the
 * microphone stayed open. */
bool knot_asr_begin_preroll(void);

/* Read a 16-bit mono WAV at 16 or 24 kHz. A 24 kHz file is decimated to
 * 16 kHz; only its PCM data is sent on the same WebSocket as a live take. */
bool knot_asr_open_file(const char *path, knot_asr_fmt_t fmt,
                        const knot_asr_sink_t *sink);

/* Feed one frame. Called for every frame, open session or not. */
void knot_asr_write(const int16_t *pcm, size_t samples);
void knot_asr_end(void);

void knot_asr_poll(void);
void knot_asr_interrupt(void);

/* The ear's falling edge: discard the uplink window so a later preroll cannot
 * step back over audio that was already heard. */
void knot_asr_drain_pool(void);

/* The same two endings, asked for from a task other than the loop. The request
 * is one flag; `knot_asr_poll` applies it on the task that owns the socket and
 * the sink, so the WebSocket is never closed from under a send and `on_end`
 * is never called twice. An interrupt wins over an end. */
void knot_asr_interrupt_async(void);
void knot_asr_end_async(void);

bool knot_asr_busy(void);
bool knot_asr_capturing(void);
bool knot_asr_ending(void);
const char *knot_asr_last(void);
const char *knot_asr_note(void);
knot_fail_t knot_asr_fail(void);

/* The language the service named for the last take, or "". */
const char *knot_asr_language(void);
void knot_asr_explain(const char *why);
/* Frames the live reader lost since the current `begin`. A growing count
 * fails the session, and the take is transcribed from the WAV instead. */
uint32_t knot_asr_dropped(void);

typedef enum {
    KNOT_ASR_PHASE_IDLE = 0,
    KNOT_ASR_PHASE_CONNECT,
    KNOT_ASR_PHASE_AUDIO,
    KNOT_ASR_PHASE_WAIT
} knot_asr_phase_t;

knot_asr_phase_t knot_asr_phase(void);
const char *knot_asr_take(void);
size_t knot_asr_status(char *out, size_t cap);

#endif
