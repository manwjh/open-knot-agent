#ifndef AUDIO_RING_H
#define AUDIO_RING_H

#include "knot/audio.h"
#include "knot/rtos.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* The transition log both halves of the voice path keep: one task writes, the
 * loop reads, and every access is under the core lock. A task that published
 * from under the card lock would race the loop for the link, so a transition
 * waits here instead.
 *
 * A full ring gives up its oldest entry rather than its newest. A listener one
 * state behind still hears where the sound is; one that hears a file start only
 * after it ended does not. The capacity is the caller's, because the two halves
 * have a different number of states to report. */
typedef struct {
    knot_audio_event_t *item;
    uint8_t cap;
    uint8_t head;
    uint8_t tail;
} audio_ring_t;

static inline void audio_ring_set(audio_ring_t *r, knot_audio_event_t *item,
                                  uint8_t cap)
{
    r->item = item;
    r->cap = cap;
    r->head = 0;
    r->tail = 0;
}

/* A transition becomes true in one place, so the loop hears about every one of
 * them exactly once: the state already in `view` is not news and is dropped
 * here rather than spoken twice. */
static inline void audio_ring_enter(audio_ring_t *r, uint8_t *view,
                                    uint8_t state, const char *file)
{
    if (*view == state)
        return;

    *view = state;

    knot_lock();

    const uint8_t next = (uint8_t)((r->head + 1u) % r->cap);

    if (next == r->tail)
        r->tail = (uint8_t)((r->tail + 1u) % r->cap);

    r->item[r->head].state = state;
    snprintf(r->item[r->head].file, sizeof r->item[0].file, "%s", file);
    r->head = next;

    knot_unlock();
}

/* The oldest transition still queued, or false when the loop has heard them
 * all. */
static inline bool audio_ring_take(audio_ring_t *r, knot_audio_event_t *out)
{
    bool any = false;

    if (!out)
        return false;

    knot_lock();
    if (r->tail != r->head) {
        *out = r->item[r->tail];
        r->tail = (uint8_t)((r->tail + 1u) % r->cap);
        any = true;
    }
    knot_unlock();

    return any;
}

#endif
