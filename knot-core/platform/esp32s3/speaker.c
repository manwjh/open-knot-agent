#include "knot/speaker.h"
#include "audio_i2s.h"
#include "knot/board_config.h"
#include "knot/config.h"

#include "freertos/FreeRTOS.h"
#include "knot/log.h"

/* The I2S clock is the speech service's rate, named once in the core's config.
 * A stream opened at that rate is written as it is, one sample to each
 * channel. A 16 kHz source is still two samples stretched to three, or it
 * would play fast and high on this clock. */
#define OUT_FRAMES 240u
#define RATE_24K   KNOT_SPEECH_RATE
static int16_t s_stereo[OUT_FRAMES * 2u];
static int16_t s_hold;
static bool s_have;
static bool s_announced;
static bool s_noted;
static uint32_t s_rate;

/* One line per open. The first buffer is enough to tell a silent page from
 * a page that reached the DMA. */
static void note_first(const int16_t *mono, size_t n)
{
    int32_t peak = 0;

    if (s_noted || n == 0)
        return;

    s_noted = true;

    for (size_t i = 0; i < n; i++) {
        int32_t v = mono[i];

        if (v < 0)
            v = -v;
        if (v > peak)
            peak = v;
    }

    knot_log(KNOT_LOG_INFO, "speaker: first write %u samples, peak %d",
             (unsigned)n, (int)peak);
}

static long write_pairs(const int16_t *mono, size_t n)
{
    size_t frames = (n / 2u) * 3u;
    size_t si = 0;

    for (size_t i = 0; i + 1u < n; i += 2u) {
        int16_t a = mono[i];
        int16_t b = mono[i + 1u];
        int16_t mid = (int16_t)(((int32_t)a + (int32_t)b) / 2);
        int16_t y[3] = { a, mid, b };

        for (int k = 0; k < 3; k++) {
            s_stereo[si++] = y[k];
            s_stereo[si++] = y[k];
        }
    }

    size_t wrote = 0;
    esp_err_t rc = i2s_channel_write(knot_audio_tx(), s_stereo,
                                     frames * 2u * sizeof(int16_t), &wrote,
                                     pdMS_TO_TICKS(200));

    if (rc != ESP_OK)
        return -1;

    note_first(mono, n);
    return (long)(wrote / (2u * sizeof(int16_t)) * 2u / 3u);
}

static long write_native(const int16_t *mono, size_t n)
{
    size_t done = 0;

    while (done < n) {
        size_t count = n - done;

        if (count > OUT_FRAMES)
            count = OUT_FRAMES;

        for (size_t i = 0; i < count; i++) {
            s_stereo[2u * i] = mono[done + i];
            s_stereo[2u * i + 1u] = mono[done + i];
        }

        size_t wrote = 0;
        esp_err_t rc = i2s_channel_write(knot_audio_tx(), s_stereo,
                                         count * 2u * sizeof(int16_t), &wrote,
                                         pdMS_TO_TICKS(200));

        if (rc != ESP_OK)
            return -1;

        size_t got = wrote / (2u * sizeof(int16_t));

        if (got == 0)
            return -1;

        note_first(mono + done, got);
        done += got;
    }

    return (long)done;
}

int knot_speaker_open(uint32_t rate)
{
    if (knot_audio_open(rate) != 0)
        return -1;
    s_rate = rate;
    s_have = false;
    s_noted = false;
    if (!s_announced) {
        s_announced = true;
        knot_log(KNOT_LOG_INFO, "speaker: I2S DOUT %d, %u Hz",
                 KNOT_BOARD_I2S_DOUT, (unsigned)rate);
    }
    return 0;
}

long knot_speaker_write(const int16_t *pcm, size_t samples)
{
    int16_t chunk[160];
    size_t filled = 0;
    size_t taken = 0;

    if (!knot_audio_tx() || !pcm)
        return -1;

    if (s_rate == RATE_24K)
        return write_native(pcm, samples);

    if (s_have && samples > 0) {
        chunk[filled++] = s_hold;
        s_have = false;
    }

    while (taken < samples) {
        while (filled < sizeof chunk / sizeof chunk[0] && taken < samples)
            chunk[filled++] = pcm[taken++];

        size_t pairs = filled & ~1u;

        if (pairs == 0)
            break;

        if (write_pairs(chunk, pairs) < 0)
            return -1;

        if (filled > pairs)
            chunk[0] = chunk[pairs];
        filled = filled - pairs;
    }

    if (filled == 1u) {
        s_hold = chunk[0];
        s_have = true;
    }

    return (long)samples;
}

void knot_speaker_close(void) { }
