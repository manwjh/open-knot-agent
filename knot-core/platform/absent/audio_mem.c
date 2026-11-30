/* A board with neither a microphone nor a speaker: nothing on it is going to
 * hold a ring of samples, so the arena the two drivers share is not there.
 *
 * This is the one absent backend that is not a hardware fact. The arena is the
 * player's and the recorder's blocks, and it is 17 KB of internal RAM on the
 * chip that has no PSRAM, which is the same RAM the TLS handshake stands on. A
 * board that turned both devices off - because it has the devices and no room
 * for the speech path above them - gets that RAM back by not linking this file's
 * sibling.
 *
 * NULL is the same answer a full arena gives, so a caller that reaches a
 * prepare anyway fails the way it would on a board that had run out. */
#include "knot/audio_mem.h"

#include "knot/config.h"

#include <stddef.h>

size_t knot_audio_stream_samples(void)
{
    return KNOT_PLAY_STREAM;
}

void *knot_audio_mem_alloc(size_t size)
{
    (void)size;
    return NULL;
}

void knot_audio_mem_release(void *p, size_t size)
{
    (void)p;
    (void)size;
}
