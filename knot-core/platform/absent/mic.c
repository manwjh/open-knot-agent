#include "knot/mic.h"

/* A board with no microphone: built when `KNOT_MIC` is off, so the recorder
 * asks, is told no, and the row, the prompt line and the task never appear.
 * Nothing above this file knows the difference between a board that has no
 * microphone and one whose microphone failed to open. */

int knot_mic_open(uint32_t rate)
{
    (void)rate;
    return -1;
}

bool knot_mic_probe(uint32_t rate)
{
    (void)rate;
    return false;
}

long knot_mic_read(int16_t *out, size_t frames)
{
    (void)out;
    (void)frames;
    return -1;
}

void knot_mic_close(void)
{
}
