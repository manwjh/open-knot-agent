/* Audio buffers: PSRAM first, internal RAM only when the board has no PSRAM to
 * give. The internal fallback keeps a build without PSRAM working at the cost
 * of exactly the RAM the TLS handshake wants. */
#include "knot/audio_mem.h"

#include "knot/config.h"

#include "esp_heap_caps.h"

#include <stddef.h>

/* This chip's audio buffers come from PSRAM, so the stream ring is the long
 * one. It is thirty seconds at the 24 kHz clock the speaker is already
 * running. The loop keeps writing the sentence while that clock drains it. */
size_t knot_audio_stream_samples(void)
{
    return KNOT_PLAY_STREAM_PSRAM;
}

void *knot_audio_mem_alloc(size_t size)
{
    void *p = heap_caps_aligned_alloc(16, size,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    if (!p)
        p = heap_caps_aligned_alloc(16, size,
                                    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    return p;
}

void knot_audio_mem_release(void *p, size_t size)
{
    (void)size;
    heap_caps_free(p);
}
