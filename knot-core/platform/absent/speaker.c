#include "knot/speaker.h"

/* A board with no speaker: built when `KNOT_SPEAKER` is off. The player asks,
 * is told no, and the playback rows, the prompt line and the task never appear
 * - the same answer a board with a broken codec gives. */

int knot_speaker_open(uint32_t rate)
{
    (void)rate;
    return -1;
}

long knot_speaker_write(const int16_t *pcm, size_t samples)
{
    (void)pcm;
    (void)samples;
    return -1;
}

void knot_speaker_close(void)
{
}
