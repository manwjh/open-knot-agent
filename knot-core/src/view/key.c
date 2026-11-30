#include "key.h"

#include <stddef.h>

static bool emit(knot_key_event_t *out, unsigned key, knot_key_gesture_t gesture,
                 uint32_t now, uint32_t epoch)
{
    out->key = key;
    out->gesture = gesture;
    out->at = now;
    out->epoch = epoch;
    return true;
}

void knot_key_reset(knot_key_state_t *state)
{
    if (state)
        *state = (knot_key_state_t){0};
}

bool knot_key_sample(knot_key_state_t *state, const knot_key_profile_t *profile,
                     unsigned key, bool down, uint32_t now, uint32_t epoch,
                     knot_key_event_t *out)
{
    if (!state || !profile || !out)
        return false;

    /* A click whose window has passed is confirmed before anything the key is
     * doing now. A press in this same sample belongs to the next gesture and is
     * left for the next sample, so one click is still one event. */
    if (state->pending && !state->second &&
        (uint32_t)(now - state->pending_at) > profile->double_ms) {
        state->pending = false;
        return emit(out, key, KNOT_KEY_CLICK, now, state->epoch);
    }

    /* A press. If a click is waiting, this is its second press: the window is
     * measured from the first release to this press, and the answer waits for
     * the release. */
    if (down && !state->down) {
        state->down = true;
        state->down_at = now;
        state->long_fired = false;

        if (state->pending)
            state->second = true;
        else
            state->epoch = epoch;

        return false;
    }

    /* Held to the threshold. A long on the second press spends the first click:
     * the person held this press, so the gesture is the long, not a double and
     * then a long. */
    if (state->down && !state->long_fired && profile->long_ms > 0 &&
        (uint32_t)(now - state->down_at) >= profile->long_ms) {
        state->long_fired = true;
        state->pending = false;
        state->second = false;
        return emit(out, key, KNOT_KEY_LONG, now, state->epoch);
    }

    /* The release. A long already fired; a second press makes the double; a
     * first click waits for its window. */
    if (!down && state->down) {
        state->down = false;

        if (state->long_fired) {
            state->long_fired = false;
            state->pending = false;
            state->second = false;
            return false;
        }

        if (state->second) {
            state->second = false;
            state->pending = false;
            return emit(out, key, KNOT_KEY_DOUBLE, now, state->epoch);
        }

        if (profile->double_ms == 0)
            return emit(out, key, KNOT_KEY_CLICK, now, state->epoch);

        state->pending = true;
        state->pending_at = now;
        return false;
    }

    return false;
}
