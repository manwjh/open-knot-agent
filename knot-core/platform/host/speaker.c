#include "host.h"

#include "knot/speaker.h"

#include <string.h>

/* The host's speaker: it accepts everything and remembers how much, so a suite
 * can say a file was played without hearing it. Off until a suite arms it, for
 * the same reason the microphone is: a board with no speaker is a build this
 * firmware must survive, and most banks are written against exactly that. */

static bool g_attached;
static size_t g_taken;
static int16_t g_pcm[16];
static size_t g_kept;

void knot_host_speaker_attach(bool on)
{
    g_attached = on;
    g_taken = 0;
    g_kept = 0;
}

size_t knot_host_speaker_taken(void)
{
    return g_taken;
}

size_t knot_host_speaker_pcm(int16_t *out, size_t cap)
{
    size_t n = g_kept < cap ? g_kept : cap;

    if (out && n)
        memcpy(out, g_pcm, n * sizeof out[0]);

    return n;
}

int knot_speaker_open(uint32_t rate)
{
    (void)rate;

    return g_attached ? 0 : -1;
}

long knot_speaker_write(const int16_t *pcm, size_t samples)
{
    (void)pcm;

    if (!g_attached)
        return -1;

    for (size_t i = 0; i < samples && g_kept < sizeof g_pcm / sizeof g_pcm[0]; i++)
        g_pcm[g_kept++] = pcm ? pcm[i] : 0;

    g_taken += samples;
    return (long)samples;
}

void knot_speaker_close(void)
{
}
