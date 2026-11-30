#include "knot/mic.h"
#include "audio_i2s.h"
#include "knot/audio.h"
#include "knot/board_config.h"

#include "freertos/FreeRTOS.h"
#include "knot/log.h"

#include <stdlib.h>

/* The I2S controller runs at 24 kHz; the core wants 16 kHz. Decimate exactly
 * 3:2 with two of every three frames. */
#define MAX_FRAMES 512u

/* One call reads `frames * 3 / 2` stereo frames, so it needs `frames * 3`
 * samples: three 24 kHz samples become two 16 kHz ones. The old 2x was never
 * addressed past the first half and spent 3 KB of the internal DRAM the Wi-Fi
 * driver is also competing for. */
static int16_t s_hw[MAX_FRAMES * 3u];
static bool s_announced;

int knot_mic_open(uint32_t rate)
{
    if (knot_audio_open(rate) != 0)
        return -1;
    if (knot_audio_mic_on() != 0)
        return -1;
    if (!s_announced) {
        s_announced = true;
        knot_log(KNOT_LOG_INFO, "mic: ES7243E I2S BCLK %d WS %d DIN %d, %u Hz",
                 KNOT_BOARD_I2S_BCLK, KNOT_BOARD_I2S_WS, KNOT_BOARD_I2S_DIN,
                 (unsigned)rate);
    }
    return 0;
}

bool knot_mic_probe(uint32_t rate)
{
    if (knot_audio_open(rate) != 0)
        return false;

    /* Probing proves the codec and the controller answer; it does not mean
     * the microphone is left on. Capture opens it when somebody asks. */
    knot_audio_mic_off();
    return true;
}

long knot_mic_read(int16_t *out, size_t frames)
{
    if (!knot_audio_rx() || !out || frames == 0)
        return -1;

    if (frames > MAX_FRAMES)
        frames = MAX_FRAMES;

    size_t want = frames * 3u / 2u;     /* 24 kHz frames for 16 kHz output */
    size_t bytes = want * 2u * sizeof(int16_t);
    size_t got = 0;
    unsigned empty = 0;

    /* One call may return only one DMA buffer. Read the whole 3:2 input group
     * before decimating, rather than dropping the part that was not delivered. */
    while (got < bytes) {
        size_t part = 0;
        esp_err_t rc = i2s_channel_read(knot_audio_rx(), (uint8_t *)s_hw + got,
                                        bytes - got, &part, pdMS_TO_TICKS(50));
        if (rc == ESP_ERR_TIMEOUT)
            break;
        if (rc != ESP_OK)
            return -1;
        if (part == 0) {
            if (++empty >= 50u)
                break;
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }
        empty = 0;
        got += part;
    }

    if (got == 0)
        return 0;

    size_t n = got / (2u * sizeof(int16_t));

    /* Per-channel peaks, for the one-microphone K10: one slot is silent and
     * the other carries the voice. */
    int32_t peak_l = 0, peak_r = 0;
    for (size_t i = 0; i < n; i++) {
        int32_t l = s_hw[2u * i], r = s_hw[2u * i + 1u];
        if (l < 0) l = -l;
        if (r < 0) r = -r;
        if (l > peak_l) peak_l = l;
        if (r > peak_r) peak_r = r;
    }
    knot_mic_channel_peaks((int)peak_l, (int)peak_r);

    size_t live = peak_r > peak_l ? 1u : 0u;
    size_t out_n = 0;

    /* Three stereo frames become two mono samples: keep the first, average
     * the other two. The output phase is the same on every call. */
    for (size_t i = 0; i + 2u < n && out_n + 1u < frames; i += 3u) {
        out[out_n++] = s_hw[2u * i + live];
        int32_t a = s_hw[2u * (i + 1u) + live];
        int32_t b = s_hw[2u * (i + 2u) + live];
        out[out_n++] = (int16_t)((a + b) / 2);
    }

    return (long)out_n;
}

void knot_mic_close(void)
{
    knot_audio_mic_off();
}
