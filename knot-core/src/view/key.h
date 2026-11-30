#ifndef KNOT_VIEW_KEY_H
#define KNOT_VIEW_KEY_H

#include <stdbool.h>
#include <stdint.h>

#include "knot/view.h"      /* knot_key_gesture_t */

/* One key's gestures, as one piece of arithmetic.
 *
 * A press is not an action yet. A short press is the release, held for the
 * double window in case a second press is coming; a second press inside that
 * window makes a double, and a press held to the long threshold is a long. The
 * single is what is left when the window passes with no second press.
 *
 * The numbers are the profile, not the state: A's long press comes back to the
 * conversation and can be shorter than B's, whose hold walks the pages; B's
 * double window is shorter because its single press is the interrupt and a
 * delayed interrupt is felt.
 *
 * `now` is the board's monotonic clock and `epoch` is the page the sample was
 * taken on. The epoch is kept with the gesture from its first press: a click
 * that waited out its window on one page is not the next page's to answer. */

typedef struct {
    uint32_t long_ms;     /* 0: this key has no long press */
    uint32_t double_ms;   /* 0: this key has no double press */
} knot_key_profile_t;

typedef struct {
    unsigned key;
    knot_key_gesture_t gesture;
    uint32_t at;          /* when the gesture was confirmed */
    uint32_t epoch;       /* the page its first press was on */
} knot_key_event_t;

typedef struct {
    bool down;
    bool long_fired;
    bool pending;         /* a click held for the double window */
    bool second;          /* that click's second press is down */
    uint32_t down_at;
    uint32_t pending_at;
    uint32_t epoch;       /* the page the gesture began on */
} knot_key_state_t;

void knot_key_reset(knot_key_state_t *state);

/* One sample of one key. Returns true and fills `out` when the sample confirms a
 * gesture. At most one gesture per sample: a press that arrives after a pending
 * click's window has passed is left for the next sample, so the click it
 * follows is still one event. */
bool knot_key_sample(knot_key_state_t *state, const knot_key_profile_t *profile,
                     unsigned key, bool down, uint32_t now, uint32_t epoch,
                     knot_key_event_t *out);

#endif
