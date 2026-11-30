#include "knot/mic.h"

#include "knot/board_config.h"
#include "knot/log.h"

#include "driver/i2s_pdm.h"
#include "freertos/FreeRTOS.h"

/* The microphone as one I2S0 channel in PDM receive mode. I2S0 is the only
 * peripheral on this chip that receives PDM, and nothing else here uses I2S:
 * the speaker is the DAC on its own pin. */
static i2s_chan_handle_t g_rx;

/* The pins and the rate are the same on every open, so the boot's one line about
 * how the microphone is wired is written by the first open that keeps it. */
static bool g_announced;

/* The channel itself, with nothing said about it: the two callers below decide
 * what a board that can hear is worth a line, and a probe that is closed again
 * before anyone listens has nothing to report. */
static int attach(uint32_t rate)
{
    if (g_rx)
        return 0;

    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);

    /* Four descriptors of 10 ms: the task may be held for one card sector
     * (about 6 ms) without the DMA running dry, and the whole queue is small
     * enough for a board with no PSRAM to hold it. */
    chan.dma_desc_num = 4;
    chan.dma_frame_num = (int)(rate / 100u);

    if (i2s_new_channel(&chan, NULL, &g_rx) != ESP_OK)
        return -1;

    i2s_pdm_rx_config_t cfg = {
        .clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(rate),
        .slot_cfg = I2S_PDM_RX_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                   I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .clk = (gpio_num_t)KNOT_BOARD_MIC_CLK_PIN,
            .din = (gpio_num_t)KNOT_BOARD_MIC_DATA_PIN,
            .invert_flags = { .clk_inv = false },
        },
    };

    if (i2s_channel_init_pdm_rx_mode(g_rx, &cfg) != ESP_OK ||
        i2s_channel_enable(g_rx) != ESP_OK) {
        i2s_del_channel(g_rx);
        g_rx = NULL;
        return -1;
    }

    return 0;
}

int knot_mic_open(uint32_t rate)
{
    if (attach(rate) != 0)
        return -1;

    if (g_announced)
        return 0;

    g_announced = true;
    knot_log(KNOT_LOG_INFO, "mic: PDM on %d/%d, %u Hz mono",
             KNOT_BOARD_MIC_CLK_PIN, KNOT_BOARD_MIC_DATA_PIN, (unsigned)rate);
    return 0;
}

bool knot_mic_probe(uint32_t rate)
{
    if (g_rx)
        return true;

    if (attach(rate) != 0)
        return false;

    knot_mic_close();
    return true;
}

long knot_mic_read(int16_t *out, size_t frames)
{
    size_t got = 0;

    if (!g_rx || !out)
        return -1;

    /* A whole frame is asked for; a timeout hands back nothing rather than a
     * partial frame, and the recorder carries any remainder itself. */
    esp_err_t rc = i2s_channel_read(g_rx, out, frames * sizeof *out, &got,
                                    pdMS_TO_TICKS(50));

    if (rc == ESP_ERR_TIMEOUT)
        return 0;
    if (rc != ESP_OK)
        return -1;

    return (long)(got / sizeof *out);
}

void knot_mic_close(void)
{
    if (!g_rx)
        return;

    i2s_channel_disable(g_rx);
    i2s_del_channel(g_rx);
    g_rx = NULL;
}
