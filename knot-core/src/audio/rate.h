#ifndef AUDIO_RATE_H
#define AUDIO_RATE_H

#include <stddef.h>
#include <stdint.h>

/* 24 kHz mono down to the 16 kHz the speaker and the uplink already use.
 *
 * Three samples become two: the first is kept, the other two are averaged.
 * That is the whole rule. A caller that is still assembling a group across a
 * socket chunk keeps the leftover itself; this only converts groups it has.
 *
 * `in` and `out` may be the same buffer. The write moves forward, and a group
 * is copied out before it is stored, so a sample is never read after it has
 * been replaced. A tail shorter than three samples is left unconsumed.
 * The return is how many samples were written. */

static inline void knot_pcm_24_to_16_group(int16_t a, int16_t b, int16_t c,
                                          int16_t out[2])
{
    out[0] = a;
    out[1] = (int16_t)(((int32_t)b + (int32_t)c) / 2);
}

static inline size_t knot_pcm_24_to_16(const int16_t *in, size_t in_n,
                                      int16_t *out, size_t out_cap)
{
    size_t groups;
    size_t room;
    size_t j;

    if (!in || !out)
        return 0;

    groups = in_n / 3u;
    room = out_cap / 2u;
    if (groups > room)
        groups = room;

    for (j = 0; j < groups; j++) {
        const int16_t *s = in + j * 3u;
        int16_t pair[2];

        knot_pcm_24_to_16_group(s[0], s[1], s[2], pair);
        out[j * 2u] = pair[0];
        out[j * 2u + 1u] = pair[1];
    }

    return groups * 2u;
}

#endif
