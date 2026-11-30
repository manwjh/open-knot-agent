/* The host's audio buffers: a static arena, because the L0 scan watches the
 * core for an allocator and a host backend is where the rule is enforced at
 * its edge rather than worked around. The blocks live for the run. */
#include "knot/audio_mem.h"

#include "knot/config.h"

#include <stddef.h>
#include <stdint.h>

/* The capture ring is the one allocation the old budget forgot: eight items,
 * each a frame plus its VAD metadata. Sixteen bytes of slack per item covers
 * the fields a capture_item_t carries without exposing a private struct. */
#define HOST_CAPTURE_FRAMES 8u
#define HOST_CAPTURE_ITEM (KNOT_AUDIO_FRAME * sizeof(int16_t) + 16u)

/* The host models the board this speech path runs on - the one with PSRAM and
 * the thirty-second ring. A host that modelled the no-PSRAM board instead made
 * every buffer here a twentieth of its real size, so a suite that said "every
 * sample reached the speaker" was saying it about a ring the device does not
 * have. 1.5 MB of static array on a developer's machine is the cheaper trade. */
static _Alignas(16) unsigned char g_arena[320u * 1024u];
static size_t g_used;

_Static_assert(HOST_CAPTURE_FRAMES * HOST_CAPTURE_ITEM +
                   KNOT_AUDIO_PREROLL * KNOT_AUDIO_FRAME * sizeof(int16_t) +
                   KNOT_AUDIO_FRAME * sizeof(int16_t) + KNOT_AUDIO_STAGE +
                   KNOT_PLAY_STREAM_PSRAM * sizeof(int16_t) +
                   (KNOT_PLAY_CHUNK / 2u) * sizeof(int16_t) <=
               sizeof g_arena,
               "the host audio arena no longer holds capture, recorder and player");

size_t knot_audio_stream_samples(void)
{
    return KNOT_PLAY_STREAM_PSRAM;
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
