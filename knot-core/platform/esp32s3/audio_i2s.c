#include "audio_i2s.h"
#include "i2c_bus.h"
#include "knot/board_config.h"
#include "knot/config.h"
#include "knot/log.h"
#include "driver/i2c_master.h"
#include "hal/i2s_ll.h"
#include "i2s_private.h"
#include <stddef.h>
#include <string.h>

#define K10_HW_RATE 24000u

/* The controller runs at the rate the speech service speaks: the speaker
 * writes a 24 kHz stream as it is and stretches a 16 kHz one to fit this
 * clock, so the two numbers are one fact in two files. */
_Static_assert(K10_HW_RATE == KNOT_SPEECH_RATE,
               "the codec clock and the speech rate have drifted apart");

#define ES7243E_FIRST KNOT_BOARD_MIC_CODEC_ADDR_FIRST
#define ES7243E_LAST  KNOT_BOARD_MIC_CODEC_ADDR_LAST

typedef struct { uint8_t reg, val; } rv_t;

static const rv_t k_power_up[] = {
    {0x01,0x3A},{0x00,0x80},{0xF9,0x00},{0x04,0x02},
    {0x04,0x01},{0xF9,0x01},{0x00,0x1E},{0x01,0x00},
};
static const rv_t k_configure[] = {
    {0x02,0x00},{0x03,0x20},{0x04,0x01},{0x0D,0x00},{0x05,0x00},
    {0x06,0x03},{0x07,0x00},{0x08,0xFF},{0x09,0xCA},{0x0A,0x85},
    {0x0B,0x00},{0x0E,0xBF},{0x0F,0x80},{0x14,0x0C},{0x15,0x0C},
    {0x17,0x02},{0x18,0x26},{0x19,0x77},{0x1A,0xF4},{0x1B,0x66},
    {0x1C,0x44},{0x1E,0x00},{0x1F,0x0C},{0x20,0x1A},{0x21,0x1A},
    {0x00,0x80},{0x01,0x3A},{0x16,0x3F},{0x16,0x00},
};
static const rv_t k_clock_enable[] = {
    {0xF9,0x00},{0x04,0x01},{0x17,0x01},{0x20,0x10},{0x21,0x10},
    {0x00,0x80},{0x01,0x3A},{0x16,0x3F},{0x16,0x00},
};

static i2s_chan_handle_t s_tx, s_rx;
static bool s_rx_on;
static i2c_master_dev_handle_t s_codec;

/* Four buffers on each direction. One frame is 16-bit and two slots, so a
 * buffer is 240 * 4 bytes. `i2s_get_buf_size` returns this same number for
 * the slot config below. `i2s_channel_init_std_mode` allocates a ring only
 * when the channel's `buf_size` differs, and that path frees whatever is
 * already installed, so these static addresses stay installed only while
 * the two numbers agree.
 *
 * The bytes come out of the same internal DRAM the heap is carved from, so
 * a static ring spends what a malloc of the same size would have spent.
 * Six buffers on each direction leave the Wi-Fi driver one 1600-byte
 * receive buffer short, and it then refuses to start the station. Four is
 * the depth that leaves all ten. The receive EOF count is written by the
 * allocation these rings skip, so it is written here; without it the
 * microphone interrupt does not fire. */
#define DMA_DESC_NUM  4u
#define DMA_FRAME_NUM 240u
#define DMA_BUF_BYTES (DMA_FRAME_NUM * 4u)

typedef struct {
    lldesc_t desc[DMA_DESC_NUM];
    uint8_t buf[DMA_DESC_NUM][DMA_BUF_BYTES];
    lldesc_t *desc_at[DMA_DESC_NUM];
    uint8_t *buf_at[DMA_DESC_NUM];
} dma_ring_t;

static dma_ring_t s_tx_ring;
static dma_ring_t s_rx_ring;

static void link_ring(dma_ring_t *ring)
{
    memset(ring, 0, sizeof *ring);

    for (uint32_t i = 0; i < DMA_DESC_NUM; i++) {
        lldesc_t *d = &ring->desc[i];

        d->size = DMA_BUF_BYTES;
        d->length = DMA_BUF_BYTES;
        d->eof = 1;
        d->owner = 1;
        d->buf = ring->buf[i];
        ring->desc_at[i] = d;
        ring->buf_at[i] = ring->buf[i];
    }

    for (uint32_t i = 0; i < DMA_DESC_NUM; i++)
        STAILQ_NEXT(&ring->desc[i], qe) =
            (i + 1u < DMA_DESC_NUM) ? &ring->desc[i + 1u] : &ring->desc[0];
}

static void attach_ring(i2s_chan_handle_t handle, dma_ring_t *ring)
{
    handle->dma.desc_num = DMA_DESC_NUM;
    handle->dma.frame_num = DMA_FRAME_NUM;
    handle->dma.buf_size = DMA_BUF_BYTES;
    handle->dma.desc = ring->desc_at;
    handle->dma.bufs = ring->buf_at;
    handle->dma.curr_ptr = NULL;
    handle->dma.curr_desc = NULL;
    handle->dma.rw_pos = 0;
}

/* `i2s_del_channel` frees `dma.desc`. These addresses are not from the
 * heap, so the pointers come off the channel first. */
static void detach_ring(i2s_chan_handle_t handle)
{
    if (!handle)
        return;

    handle->dma.desc = NULL;
    handle->dma.bufs = NULL;
    handle->dma.curr_ptr = NULL;
    handle->dma.curr_desc = NULL;
    handle->dma.buf_size = 0;
}

static bool write_reg(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_master_transmit(s_codec, b, 2, 100) == ESP_OK;
}

static bool write_table(const rv_t *t, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (!write_reg(t[i].reg, t[i].val))
            return false;
    return true;
}

static bool codec_init(void)
{
    if (s_codec)
        return true;
    i2c_master_bus_handle_t bus = knot_i2c_bus();
    if (!bus)
        return false;

    uint8_t addr = 0;
    for (uint8_t a = ES7243E_FIRST; a <= ES7243E_LAST; a++) {
        if (i2c_master_probe(bus, a, 50) == ESP_OK) { addr = a; break; }
    }
    if (!addr) {
        knot_log(KNOT_LOG_ERROR, "es7243e: no codec between 0x%02x and 0x%02x",
                 ES7243E_FIRST, ES7243E_LAST);
        return false;
    }

    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = 400000,
    };
    if (i2c_master_bus_add_device(bus, &cfg, &s_codec) != ESP_OK)
        return false;

    if (!write_table(k_power_up, sizeof k_power_up / sizeof *k_power_up) ||
        !write_table(k_configure, sizeof k_configure / sizeof *k_configure) ||
        !write_table(k_clock_enable, sizeof k_clock_enable / sizeof *k_clock_enable))
        return false;

    /* 24 dB: 12 dB still left speech around -50 dBFS on this board's
     * MEMS pair, so the VAD never saw a take. 24 dB is below the +30 dB
     * silicon default that clips, and well above the -46 dBFS gate. */
    write_reg(0x20, 0x18);
    write_reg(0x21, 0x18);
    knot_log(KNOT_LOG_INFO, "es7243e: codec at 0x%02x, PGA 24 dB", addr);
    return true;
}

int knot_audio_open(uint32_t rate)
{
    if (s_tx && s_rx)
        return 0;

    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan.dma_desc_num = DMA_DESC_NUM;
    chan.dma_frame_num = DMA_FRAME_NUM;
    chan.auto_clear = true;

    if (i2s_new_channel(&chan, &s_tx, &s_rx) != ESP_OK)
        return -1;

    link_ring(&s_tx_ring);
    link_ring(&s_rx_ring);
    attach_ring(s_tx, &s_tx_ring);
    attach_ring(s_rx, &s_rx_ring);

    /* The K10's ES7243E is wired for 24 kHz; running the controller at 16 kHz
     * leaves the ADC's clock/filter ratio wrong, and the capture is near-zero
     * even at 24 dB. The backend runs at 24 kHz. The mic path decimates 3:2
     * down to the core's 16 kHz. A 16 kHz speaker source expands 2:3; a
     * 24 kHz source is written as it is. */
    i2s_std_config_t std = {
        /* The crystal, not the PLL: this is the one clock the whole path is
         * measured against, and the speaker writes 24 kHz as it is. A source
         * that cannot divide the rate out exactly comes up a little slow,
         * which is heard as a flat voice and shows as a ring that fills
         * against a service pacing 1:1. */
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(K10_HW_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = KNOT_BOARD_I2S_MCLK,
            .bclk = KNOT_BOARD_I2S_BCLK,
            .ws = KNOT_BOARD_I2S_WS,
            .dout = KNOT_BOARD_I2S_DOUT,
            .din = KNOT_BOARD_I2S_DIN,
        },
    };

    std.clk_cfg.clk_src = I2S_CLK_SRC_XTAL;

    if (i2s_channel_init_std_mode(s_tx, &std) != ESP_OK ||
        i2s_channel_init_std_mode(s_rx, &std) != ESP_OK ||
        i2s_channel_enable(s_tx) != ESP_OK ||
        i2s_channel_enable(s_rx) != ESP_OK) {
        detach_ring(s_tx);
        detach_ring(s_rx);
        i2s_del_channel(s_tx);
        i2s_del_channel(s_rx);
        s_tx = s_rx = NULL;
        s_rx_on = false;
        return -1;
    }

    s_rx_on = true;
    i2s_ll_rx_set_eof_num(s_rx->controller->hal.dev, DMA_BUF_BYTES);

    if (!codec_init())
        knot_log(KNOT_LOG_WARN, "es7243e: capture will read zeros");
    return 0;
}

int knot_audio_mic_on(void)
{
    if (!s_rx)
        return -1;
    if (s_rx_on)
        return 0;
    if (i2s_channel_enable(s_rx) != ESP_OK)
        return -1;

    s_rx_on = true;
    return 0;
}

/* Stop the receive DMA while the microphone is closed. The transmit channel
 * and the codec's clock are untouched, so the speaker and the shared I2S
 * controller stay up; the ADC simply has no reader. */
void knot_audio_mic_off(void)
{
    if (!s_rx || !s_rx_on)
        return;

    i2s_channel_disable(s_rx);
    s_rx_on = false;
}

i2s_chan_handle_t knot_audio_tx(void) { return s_tx; }
i2s_chan_handle_t knot_audio_rx(void) { return s_rx; }
