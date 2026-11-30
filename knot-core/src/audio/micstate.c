#include "knot/audio.h"

#include "knot/rtos.h"

/* The one place the recorder task and the readers meet. The block is small
 * enough that a copy under the lock costs less than a seqlock's bookkeeping,
 * and the lock is recursive because a holder may log. */
static struct {
    bool present;
    knot_mic_view_t view;
} g;

bool knot_mic_view(knot_mic_view_t *out)
{
    bool present;

    if (!out)
        return false;

    knot_lock();
    present = g.present;
    if (present)
        *out = g.view;
    knot_unlock();

    return present;
}

bool knot_listening(void)
{
    knot_mic_view_t mic;

    return knot_mic_view(&mic) && mic.state != KNOT_MIC_OFF;
}

void knot_mic_publish(const knot_mic_view_t *v)
{
    if (!v)
        return;

    knot_lock();
    g.view = *v;
    g.present = true;
    knot_unlock();
}

/* The last capture block's per-channel peaks. The K10 wires one microphone and
 * leaves the other slot silent; this is how the status says which is which. */
static volatile int s_left_peak, s_right_peak;

void knot_mic_channel_peaks(int left, int right)
{
    s_left_peak = left;
    s_right_peak = right;
}

void knot_mic_last_peaks(int *left, int *right)
{
    if (left)
        *left = s_left_peak;
    if (right)
        *right = s_right_peak;
}
