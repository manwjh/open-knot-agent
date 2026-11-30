/* Audio buffers on the chip with no PSRAM.
 *
 * A static arena, not the heap: the heap is where the TLS handshake finds its
 * room, and these blocks are a fixed size for the life of the board. The arena
 * is exactly the player's and recorder's buffers, so the DRAM cost is the same
 * as the arrays it replaces and the handshake loses nothing.
 */
#include "knot/audio_mem.h"

#include "knot/config.h"

#include <stddef.h>
#include <stdint.h>

/* The player's ring sizes live beside the player; the two that matter here are
 * the stream ring (`KNOT_PLAY_STREAM` samples) and the chunk. */
#define ARENA_BYTES \
    (KNOT_AUDIO_PREROLL * KNOT_AUDIO_FRAME * sizeof(int16_t) + \
     KNOT_AUDIO_FRAME * sizeof(int16_t) + \
     KNOT_AUDIO_STAGE + \
     KNOT_PLAY_STREAM * sizeof(int16_t) + \
     (KNOT_PLAY_CHUNK / 2u) * sizeof(int16_t))

static _Alignas(16) unsigned char g_arena[ARENA_BYTES];
static size_t g_used;

size_t knot_audio_stream_samples(void)
{
    return KNOT_PLAY_STREAM;
}

void *knot_audio_mem_alloc(size_t size)
{
    size = (size + 15u) & ~(size_t)15u;

    if (size == 0 || g_used + size > sizeof g_arena)
        return NULL;

    void *p = g_arena + g_used;
    g_used += size;
    return p;
}

void knot_audio_mem_release(void *p, size_t size)
{
    (void)p;
    (void)size;
}
