#include "host.h"

#include "knot/mic.h"

#include <string.h>

/* The host's microphone: a feed a suite fills, off until it says otherwise.
 *
 * It is off by default for the reason the camera is - the firmware's whole
 * answer to "no microphone" is a row that is never offered, and the banks that
 * predate this backend are written against a board that cannot hear. A suite
 * that arms it gets exactly the port contract: 16-bit mono at the rate it was
 * opened at, a frame at a time.
 *
 * `knot_mic_read` answers 0 rather than -1 when the feed has run dry. A feed
 * that is empty is a quiet room, not a port that has failed, and three -1s
 * in a row is what makes the recorder shut the microphone down for good. */

/* Five seconds at the board's rate: enough for a take to reach its ceiling and
 * split, which is the behaviour a meeting rests on. */
#define MIC_MAX_SAMPLES (KNOT_AUDIO_RATE * 5u)

static bool g_attached;
static int16_t g_buf[MIC_MAX_SAMPLES];
static size_t g_len;
static size_t g_at;
static uint32_t g_rate;

void knot_host_mic_attach(bool on)
{
    g_attached = on;
    g_len = 0;
    g_at = 0;
}

bool knot_host_mic_feed(const int16_t *pcm, size_t samples)
{
    if (!g_attached || !pcm)
        return false;

    /* A feed is drained as it is read, so the whole buffer is free again the
     * moment it is empty: a suite that offers five seconds at a time can offer
     * a minute through the same five seconds of room. */
    if (g_at == g_len)
        g_at = g_len = 0;

    if (samples > MIC_MAX_SAMPLES - g_len)
        return false;

    memcpy(g_buf + g_len, pcm, samples * sizeof *pcm);
    g_len += samples;
    return true;
}

size_t knot_host_mic_left(void)
{
    return g_len - g_at;
}

int knot_mic_open(uint32_t rate)
{
    if (!g_attached)
        return -1;

    g_rate = rate;
    g_at = 0;
    return 0;
}

bool knot_mic_probe(uint32_t rate)
{
    (void)rate;
    return g_attached;
}

long knot_mic_read(int16_t *out, size_t frames)
{
    size_t left = g_len - g_at;
    size_t n = frames < left ? frames : left;

    (void)g_rate;

    if (!g_attached || !out)
        return -1;

    if (n == 0)
        return 0;

    memcpy(out, g_buf + g_at, n * sizeof *out);
    g_at += n;
    return (long)n;
}

void knot_mic_close(void)
{
}
