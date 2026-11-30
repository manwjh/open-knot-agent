#include "knot/display.h"

#include "knot/board_config.h"
#include "knot/knot.h"
#include "knot/log.h"
#include "knot/rtos.h"

#include "xl9535.h"

#include "sdkconfig.h"

#if CONFIG_KNOT_DISPLAY

#include "driver/spi_master.h"
#include "esp_cache.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_memory_utils.h"

/* One full frame is the largest band the core may hand us; the panel's SPI bus
 * is shared with nothing else on this board, so this is also the DMA ceiling. */
#define BUS_TRANSFER_BYTES (KNOT_BOARD_LCD_H_RES * KNOT_BOARD_LCD_V_RES * \
                            (int)sizeof(uint16_t))

static esp_lcd_panel_handle_t g_panel;
static esp_lcd_panel_io_handle_t g_io;

/* The panel takes RGB565 high byte first, and a `uint16_t` in memory is
 * little-endian, so every band is turned around before it is handed over. The
 * caller's buffer is scratch and is spent when this returns, so the swap is in
 * place. */
static void to_bus_order(uint16_t *px, size_t count)
{
    for (size_t i = 0; i < count; i++)
        px[i] = (uint16_t)((px[i] >> 8) | (px[i] << 8));
}

/* The view's band can sit in PSRAM. SPI DMA reads memory, not the CPU cache,
 * so a band the CPU just wrote has to be flushed before the controller takes
 * it. An internal buffer, such as the clear line, is already visible. */
static void flush_for_dma(void *p, size_t n)
{
    if (!p || n == 0 || !esp_ptr_external_ram(p))
        return;

    if (esp_cache_msync(p, n, ESP_CACHE_MSYNC_FLAG_DIR_C2M |
                              ESP_CACHE_MSYNC_FLAG_UNALIGNED) != ESP_OK)
        knot_log(KNOT_LOG_WARN, "panel: the band stayed in the cache");
}

/* A band and a drain. The panel's transfer is queued; the card is not on this
 * board, but a second writer on the bus is still a thing the caller must not
 * have to reason about, so the call returns after the queue is empty. */
static void send_band(int x, int y, int w, int h, uint16_t *rgb)
{
    flush_for_dma(rgb, (size_t)w * (size_t)h * sizeof(uint16_t));

    knot_lock();

    if (esp_lcd_panel_draw_bitmap(g_panel, x, y, x + w, y + h, rgb) != ESP_OK) {
        knot_unlock();
        return;
    }

    if (esp_lcd_panel_io_tx_param(g_io, -1, NULL, 0) != ESP_OK)
        knot_log(KNOT_LOG_WARN, "panel: a band did not land");

    knot_unlock();
}

static void clear_panel(void)
{
    static uint16_t line[KNOT_BOARD_LCD_H_RES];

    for (int x = 0; x < KNOT_BOARD_LCD_H_RES; x++)
        line[x] = 0;                /* black is its own bus order */

    for (int y = 0; y < KNOT_BOARD_LCD_V_RES; y++)
        send_band(0, y, KNOT_BOARD_LCD_H_RES, 1, line);
}

int knot_display_open(knot_display_t *out)
{
    if (g_panel) {
        out->width = KNOT_BOARD_LCD_H_RES;
        out->height = KNOT_BOARD_LCD_V_RES;
        return 0;
    }

    if (k10_expander_init() != 0)
        return -1;

    spi_bus_config_t bus = {
        .mosi_io_num = KNOT_BOARD_LCD_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = KNOT_BOARD_LCD_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = BUS_TRANSFER_BYTES,
    };

    if (spi_bus_initialize((spi_host_device_t)KNOT_BOARD_LCD_SPI_HOST, &bus,
                           SPI_DMA_CH_AUTO) != ESP_OK) {
        knot_log(KNOT_LOG_ERROR, "panel: the SPI bus refused");
        return -1;
    }

    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = KNOT_BOARD_LCD_CS,
        .dc_gpio_num = KNOT_BOARD_LCD_DC,
        .spi_mode = 0,
        .pclk_hz = 40 * 1000 * 1000,
        .trans_queue_depth = 10,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };

    if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)KNOT_BOARD_LCD_SPI_HOST,
                                 &io_cfg, &g_io) != ESP_OK) {
        knot_log(KNOT_LOG_ERROR, "panel: no SPI panel IO");
        return -1;
    }

    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = KNOT_BOARD_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
        .bits_per_pixel = 16,
    };

    if (esp_lcd_new_panel_ili9341(g_io, &panel_cfg, &g_panel) != ESP_OK) {
        knot_log(KNOT_LOG_ERROR, "panel: the ILI9341 refused");
        g_panel = NULL;
        return -1;
    }

    if (esp_lcd_panel_reset(g_panel) != ESP_OK ||
        esp_lcd_panel_init(g_panel) != ESP_OK ||
        esp_lcd_panel_invert_color(g_panel, false) != ESP_OK ||
        esp_lcd_panel_mirror(g_panel, false, true) != ESP_OK ||
        esp_lcd_panel_disp_on_off(g_panel, true) != ESP_OK) {
        knot_log(KNOT_LOG_ERROR, "panel: bring-up failed");
        g_panel = NULL;
        return -1;
    }

    /* Fill while the backlight is still off, so the previous firmware's frame is
     * never shown, then light it. */
    clear_panel();
    k10_expander_backlight(true);

    out->width = KNOT_BOARD_LCD_H_RES;
    out->height = KNOT_BOARD_LCD_V_RES;
    knot_log(KNOT_LOG_INFO, "panel: ILI9341 %dx%d ready",
             KNOT_BOARD_LCD_H_RES, KNOT_BOARD_LCD_V_RES);
    return 0;
}

void knot_display_blit(int x, int y, int w, int h, uint16_t *rgb)
{
    if (!g_panel || w <= 0 || h <= 0 || !rgb)
        return;

    to_bus_order(rgb, (size_t)w * (size_t)h);
    send_band(x, y, w, h, rgb);
}

unsigned knot_display_buttons(void)
{
    if (!g_panel)
        return 0;

    return k10_expander_buttons();
}

unsigned knot_display_held(void)
{
    if (!g_panel)
        return 0;

    return k10_expander_held();
}

#else

int knot_display_open(knot_display_t *out)
{
    (void)out;
    return -1;
}

void knot_display_blit(int x, int y, int w, int h, uint16_t *rgb)
{
    (void)x; (void)y; (void)w; (void)h; (void)rgb;
}

unsigned knot_display_buttons(void)
{
    return 0;
}

unsigned knot_display_held(void)
{
    return 0;
}

#endif
