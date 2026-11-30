/* The K10's camera, as the core's camera port.
 *
 * The sensor is a GC2145 (2 MP) behind the same I2C pins as the expander, the
 * AHT20 and the audio codec. It does not speak MJPEG: esp32-camera's GC2145
 * driver offers RGB565 and YUV422 only, and on this module the RGB565 request
 * comes back as a frame whose bytes are YUV422 while the driver labels them
 * RGB565 - the banded, colour-blocked preview this file used to produce. The
 * sensor is therefore asked for YUV422 explicitly; the board converts that to
 * RGB565 for the panel and lets `frame2jpg` encode the same buffer for the model.
 *
 * The QVGA frame also carries a few invalid tail rows (a magenta/green band at
 * the bottom of the full 240). The picture used for both the panel and the JPEG
 * stops at 204 rows; the band is not scene and should not be described.
 *
 * The SCCB bus is the board's one I2C master, not a second driver on the same
 * pins. esp32-camera's own SCCB file is written for the legacy I2C driver and
 * would install a driver that fights the new `i2c_master` bus every sensor and
 * the expander use. The wrappers at the bottom of this file redirect its SCCB
 * calls onto `k10_i2c_bus()`, so one driver owns the pins and the camera is just
 * another address on the bus. The wrap flags are added by `main/CMakeLists.txt`.
 *
 * Pins and the reset line are the board's: the reset is XL9535 P01, released
 * before the driver probes the sensor. The pin set and the 16 MHz XCLK are the
 * ones DFRobot's own K10 framework uses in
 * `tools/sdk/esp32s3/include/modules/camera/who_camera.h`, and the schematic's
 * data order is D2/D3 swapped relative to the first notes - a wrong order is a
 * picture of noise, not a build error. */

#include "board_i2c.h"
#include "xl9535.h"

#include "knot/camera.h"
#include "knot/board_config.h"
#include "knot/view.h"
#include "knot/log.h"

#include "driver/i2c_master.h"
#include "esp_camera.h"
#include "esp_cache.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "img_converters.h"
#include "sensor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 16 MHz is DFRobot's K10 setting and what the esp32-camera GC2145 driver is
 * tuned for. Espressif's esp-video profile uses 10 MHz with its own register
 * table; only changing XCLK here leaves the PLL short and the frame 84 KB
 * instead of 153 KB, which overflows the camera task. */
#define XCLK_HZ       KNOT_BOARD_CAMERA_XCLK_HZ
#define JPEG_QUALITY  80
/* A cold start settles the sensor's exposure and white balance over a few
 * frames, 200 ms apart; `g_warm` lets a later capture skip this. */
#define SETTLE_MS     200u
#define SETTLE_FRAMES 4

/* The linker redirects esp32-camera's SCCB calls here (`--wrap` in
 * main/CMakeLists.txt). Declared here because the real header is private to
 * that component. */
int __wrap_SCCB_Init(int pin_sda, int pin_scl);
int __wrap_SCCB_Use_Port(int sccb_i2c_port);
uint8_t __wrap_SCCB_Probe(void);
int __wrap_SCCB_Deinit(void);
uint8_t __wrap_SCCB_Read(uint8_t slv_addr, uint8_t reg);
int __wrap_SCCB_Write(uint8_t slv_addr, uint8_t reg, uint8_t data);
uint8_t __wrap_SCCB_Read16(uint8_t slv_addr, uint16_t reg);
int __wrap_SCCB_Write16(uint8_t slv_addr, uint16_t reg, uint8_t data);
uint16_t __wrap_SCCB_Read_Addr16_Val16(uint8_t slv_addr, uint16_t reg);
int __wrap_SCCB_Write_Addr16_Val16(uint8_t slv_addr, uint16_t reg, uint16_t data);
bool cam_dma_direct(void);

static bool g_ready;
/* Set once the settle above has run and stays set while the driver stays open:
 * a warm sensor takes its frame at once, which is what keeps a second press
 * inside the 200 ms shutter budget. */
static bool g_warm;

/* One camera, including initialization and capture. Static storage avoids
 * spending internal RAM on the lock itself. */
static StaticSemaphore_t g_lock_buf;
static portMUX_TYPE g_lock_init = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t g_lock;

/* A point capture owns its bytes before the driver and its DMA are closed. The
 * raw frame and the converted preview both belong in PSRAM, not beside the
 * loop's stack and TLS session in internal RAM. */
#define PHOTO_W 320
#define PHOTO_H 240

/* The GC2145's QVGA frame carries a few invalid tail rows: the last rows of the
 * 640x480 subsample window read as a magenta/green band. They are not scene, and
 * a vision model should not be asked about them, so both the preview and the
 * JPEG stop at 204 of the 240 rows. The panel fit below uses this height. */
#define PHOTO_CROP_H 204

static uint8_t g_raw[PHOTO_W * PHOTO_H * 2u] KNOT_EXT_RAM_BSS;
static uint16_t g_photo[PHOTO_W * PHOTO_H] KNOT_EXT_RAM_BSS;
static int g_photo_w;
static int g_photo_h;

const uint16_t *k10_camera_photo(int *w, int *h)
{
    if (!g_photo_w || !g_photo_h)
        return NULL;

    if (w)
        *w = g_photo_w;
    if (h)
        *h = g_photo_h;
    return g_photo;
}

/* YUV422 to the panel's RGB565. The sensor's YUV order is the converter's
 * (y0, u, y1, v), the same one `frame2jpg` reads; a panel preview and the JPEG
 * then come from one frame rather than two. The coefficients are BT.601 in
 * integers, the table the camera component uses, without its private header. */
static uint16_t yuv565(int y, int u, int v)
{
    const int c = y - 16;
    const int d = u - 128;
    const int e = v - 128;
    int r = (298 * c + 409 * e + 128) >> 8;
    int g = (298 * c - 100 * d - 208 * e + 128) >> 8;
    int b = (298 * c + 516 * d + 128) >> 8;

    r = r < 0 ? 0 : (r > 255 ? 255 : r);
    g = g < 0 ? 0 : (g > 255 ? 255 : g);
    b = b < 0 ? 0 : (b > 255 ? 255 : b);

    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static void yuv422_to_565(const uint8_t *src, uint16_t *dst, int w, int h)
{
    size_t o = 0;

    for (int row = 0; row < h; row++) {
        const uint8_t *line = src + (size_t)row * (size_t)w * 2u;

        for (int x = 0; x < w; x += 2) {
            dst[o++] = yuv565(line[0], line[1], line[3]);
            dst[o++] = yuv565(line[2], line[1], line[3]);
            line += 4;
        }
    }
}

bool knot_camera_present(void)
{
    return true;
}

const char *knot_camera_name(void)
{
    return "GC2145";
}

int knot_camera_open(void)
{
    if (!g_lock) {
        taskENTER_CRITICAL(&g_lock_init);
        if (!g_lock)
            g_lock = xSemaphoreCreateMutexStatic(&g_lock_buf);
        taskEXIT_CRITICAL(&g_lock_init);
    }
    if (!g_lock || xSemaphoreTake(g_lock, portMAX_DELAY) != pdTRUE)
        return -1;
    if (g_ready) {
        xSemaphoreGive(g_lock);
        return 0;
    }

    /* The reset, DVP allocation and the driver's global sensor state are one
     * transaction. A second caller must not initialize or deinit beneath one
     * already in progress. A failed attempt may be retried by a later call. */
    k10_expander_camera_reset(false);
    vTaskDelay(pdMS_TO_TICKS(20));
    k10_expander_camera_reset(true);
    vTaskDelay(pdMS_TO_TICKS(20));

    camera_config_t cfg = {
        .pin_pwdn = -1,
        .pin_reset = -1,
        .pin_xclk = KNOT_BOARD_CAMERA_XCLK,
        .pin_sccb_sda = -1,          /* use the board's bus, not a second one */
        .pin_sccb_scl = -1,
        .sccb_i2c_port = 0,          /* only read by the wrapped path */
        .pin_d7 = KNOT_BOARD_CAMERA_D7,
        .pin_d6 = KNOT_BOARD_CAMERA_D6,
        .pin_d5 = KNOT_BOARD_CAMERA_D5,
        .pin_d4 = KNOT_BOARD_CAMERA_D4,
        .pin_d3 = KNOT_BOARD_CAMERA_D3,
        .pin_d2 = KNOT_BOARD_CAMERA_D2,
        .pin_d1 = KNOT_BOARD_CAMERA_D1,
        .pin_d0 = KNOT_BOARD_CAMERA_D0,
        .pin_vsync = KNOT_BOARD_CAMERA_VSYNC,
        .pin_href = KNOT_BOARD_CAMERA_HREF,
        .pin_pclk = KNOT_BOARD_CAMERA_PCLK,
        .xclk_freq_hz = XCLK_HZ,
        .ledc_timer = LEDC_TIMER_0,
        .ledc_channel = LEDC_CHANNEL_0,
        .pixel_format = PIXFORMAT_YUV422,
        .frame_size = FRAMESIZE_QVGA,
        .jpeg_quality = 12,          /* unused for RGB565 */
        .fb_count = 1,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_WHEN_EMPTY,
    };

    esp_err_t rc = esp_camera_init(&cfg);

    if (rc != ESP_OK) {
        knot_log(KNOT_LOG_ERROR, "camera: init failed (0x%x)", (unsigned)rc);
        xSemaphoreGive(g_lock);
        return -1;
    }

    sensor_t *s = esp_camera_sensor_get();

    if (!s) {
        knot_log(KNOT_LOG_ERROR, "camera: no sensor answered");
        esp_camera_deinit();
        xSemaphoreGive(g_lock);
        return -1;
    }

    g_ready = true;
    s->pixformat = PIXFORMAT_YUV422;

    __wrap_SCCB_Write(s->slv_addr, 0xfe, 0x00);
    uint8_t fmt = __wrap_SCCB_Read(s->slv_addr, 0x84);
    knot_log(KNOT_LOG_INFO,
             "camera: %s YUV422 QVGA, pid 0x%02x, %u MHz xclk, fmt 0x%02x, vflip %d, hmirror %d",
             knot_camera_name(), (unsigned)s->id.PID,
             (unsigned)(XCLK_HZ / 1000000u), (unsigned)fmt,
             (int)s->status.vflip, (int)s->status.hmirror);
    xSemaphoreGive(g_lock);
    return 0;
}

static void close_driver(void)
{
    if (!g_ready)
        return;
    esp_camera_deinit();
    g_ready = false;
    g_warm = false;
    knot_log(KNOT_LOG_DEBUG, "camera: closed");
}

/* Settle the sensor's exposure and white balance over a few frames, 200 ms
 * apart. `g_warm` lets a later capture skip this and land inside the 200 ms
 * shutter budget. Returns false when the sensor cannot hand one back. */
static bool settle(void)
{
    for (int i = 0; i < SETTLE_FRAMES; i++) {
        camera_fb_t *old = esp_camera_fb_get();

        if (!old) {
            /* The driver's fb_get already waited its four seconds. Waiting
             * four more frames turns a dead sensor into a twenty-second
             * tool that looks like a hung board; fail here, where the
             * reason is known. */
            knot_log(KNOT_LOG_WARN, "camera: no frame while settling");
            return false;
        }
        esp_camera_fb_return(old);
        vTaskDelay(pdMS_TO_TICKS(SETTLE_MS));
    }
    g_warm = true;
    return true;
}

static long capture(const char *full_path)
{
    if (!full_path || !full_path[0] || knot_camera_open() != 0)
        return -1;
    if (xSemaphoreTake(g_lock, portMAX_DELAY) != pdTRUE) {
        close_driver();
        return -1;
    }

    /* Cold start only: settle the sensor, then take the frame at once after. */
    if (!g_warm && !settle()) {
        close_driver();
        xSemaphoreGive(g_lock);
        return -1;
    }

    /* The one buffer holds the frame the sensor grabbed after the last return -
     * after the boot settle, or after the last shutter - not the scene at this
     * press. Drop it so the grab below exposes the frame now, not the frame
     * from minutes ago. The next vsync grabs one fresh frame in its place. */
    if (g_warm) {
        camera_fb_t *stale = esp_camera_fb_get();

        if (stale)
            esp_camera_fb_return(stale);
    }

    camera_fb_t *fb = esp_camera_fb_get();

    if (!fb) {
        knot_log(KNOT_LOG_WARN, "camera: no frame");
        close_driver();
        xSemaphoreGive(g_lock);
        return -1;
    }

    /* A frame DMA wrote straight into PSRAM is stale in the cache until this.
     * The bounce path copied it with the CPU, and invalidating that would drop
     * the copy. */
    if (cam_dma_direct())
        (void)esp_cache_msync(fb->buf, fb->len, ESP_CACHE_MSYNC_FLAG_DIR_M2C);

    knot_log(KNOT_LOG_INFO,
             "camera: frame %dx%d fmt %d, %u B, grabbed at %u.%03u s",
             (int)fb->width, (int)fb->height, (int)fb->format,
             (unsigned)fb->len,
             (unsigned)fb->timestamp.tv_sec,
             (unsigned)(fb->timestamp.tv_usec / 1000u));

    size_t raw_len = (size_t)fb->width * fb->height * 2u;

    if (fb->width > PHOTO_W || fb->height > PHOTO_H || fb->len != raw_len) {
        knot_log(KNOT_LOG_WARN, "camera: incomplete frame");
        esp_camera_fb_return(fb);
        close_driver();
        xSemaphoreGive(g_lock);
        return -1;
    }

    memcpy(g_raw, fb->buf, raw_len);
    camera_fb_t shown = *fb;
    shown.buf = g_raw;
    esp_camera_fb_return(fb);
    /* The driver stays open: the sensor keeps its exposure, so the next press
     * needs no settle and lands inside the 200 ms budget. It is closed only on
     * a fault below. */

    if (shown.height > PHOTO_CROP_H)
        shown.height = PHOTO_CROP_H;

    shown.format = PIXFORMAT_YUV422;

    g_photo_w = 0;
    g_photo_h = 0;

    if ((shown.format == PIXFORMAT_RGB565 || shown.format == PIXFORMAT_YUV422) &&
        shown.width <= PHOTO_W && shown.height <= PHOTO_H &&
        shown.len >= (size_t)shown.width * shown.height * 2u) {
        if (shown.format == PIXFORMAT_RGB565)
            memcpy(g_photo, shown.buf, (size_t)shown.width * shown.height * 2u);
        else
            yuv422_to_565(shown.buf, g_photo, shown.width, shown.height);

        g_photo_w = (int)shown.width;
        g_photo_h = (int)shown.height;

        /* The frame is published for a later face to draw, but never shown as a
         * full-panel preview: the terminal pins it as a conversation row. */
        (void)knot_view_image("camera", g_photo, shown.width, shown.height);
    }

    uint8_t *jpg = NULL;
    size_t jpg_len = 0;
    bool encoded = frame2jpg(&shown, JPEG_QUALITY, &jpg, &jpg_len);

    if (!encoded || !jpg || jpg_len == 0) {
        knot_log(KNOT_LOG_WARN, "camera: JPEG encode failed");
        free(jpg);
        close_driver();
        xSemaphoreGive(g_lock);
        return -1;
    }

    long wrote = -1;
    FILE *f = fopen(full_path, "wb");

    if (!f) {
        knot_log(KNOT_LOG_WARN, "camera: cannot open %s", full_path);
    } else {
        size_t n = fwrite(jpg, 1, jpg_len, f);

        if (fclose(f) == 0 && n == jpg_len)
            wrote = (long)jpg_len;
        else
            knot_log(KNOT_LOG_WARN, "camera: short write to %s", full_path);
    }

    free(jpg);

    if (wrote > 0)
        knot_log(KNOT_LOG_INFO, "camera: wrote %s (%ld B)", full_path, wrote);
    else {
        (void)remove(full_path);
        close_driver();
    }

    xSemaphoreGive(g_lock);
    return wrote;
}

long knot_camera_capture(const char *full_path)
{
    return capture(full_path);
}

/* The boot's background warm: open the sensor and settle it now, so the first
 * double-press lands in the hot path (~200 ms) instead of paying the open and
 * the settle on the press itself. No frame is kept and nothing is written: the
 * sensor just stops being cold. A board that cannot warm here simply pays the
 * settle on its first capture, as it always did. */
void knot_camera_warm(void)
{
    if (knot_camera_open() != 0)
        return;

    if (xSemaphoreTake(g_lock, portMAX_DELAY) != pdTRUE)
        return;

    if (!g_warm)
        (void)settle();

    xSemaphoreGive(g_lock);
}

const uint16_t *knot_camera_frame(int *w, int *h)
{
    if (g_photo_w <= 0 || g_photo_h <= 0)
        return NULL;

    if (w)
        *w = g_photo_w;
    if (h)
        *h = g_photo_h;
    return g_photo;
}

/* ---- SCCB, on the board's bus ----
 *
 * The four entry points esp32-camera calls are redirected here by the linker's
 * `--wrap`. The real file still compiles and still exports `SCCB_*`; nothing
 * references it, so the legacy driver it would install is never linked into the
 * running firmware.
 *
 * The device handle is one at a time: the probe walks the sensor addresses in
 * order, and the address that answered is the one every read and write after it
 * uses. Removing the previous handle before adding the next keeps the bus's
 * device table from collecting every address that did not answer. */

static i2c_master_dev_handle_t g_dev;
static uint8_t g_addr;
static bool g_have_addr;

static bool use_address(uint8_t addr)
{
    if (g_have_addr && g_addr == addr && g_dev)
        return true;

    if (g_dev) {
        (void)i2c_master_bus_rm_device(g_dev);
        g_dev = NULL;
        g_have_addr = false;
    }

    i2c_master_bus_handle_t bus = k10_i2c_bus();

    if (!bus)
        return false;

    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = 100000,
    };

    if (i2c_master_bus_add_device(bus, &cfg, &g_dev) != ESP_OK) {
        g_dev = NULL;
        return false;
    }

    g_addr = addr;
    g_have_addr = true;
    return true;
}

int __wrap_SCCB_Init(int pin_sda, int pin_scl)
{
    (void)pin_sda;
    (void)pin_scl;
    return 0;
}

int __wrap_SCCB_Use_Port(int sccb_i2c_port)
{
    (void)sccb_i2c_port;
    return 0;
}

uint8_t __wrap_SCCB_Probe(void)
{
    /* The 2.0 line's probe scans the sensor table itself and returns the address
     * that answered; it takes no argument. The board knows the addresses it may
     * carry, so the scan is that short list and the first ACK wins. */
    static const uint8_t ADDRESSES[] = { 0x3C, 0x30, 0x21, 0x0C, 0x18, 0x1A };
    i2c_master_bus_handle_t bus = k10_i2c_bus();

    if (!bus) {
        knot_log(KNOT_LOG_WARN, "camera: no I2C bus for SCCB probe");
        return 0;
    }

    for (size_t i = 0; i < sizeof ADDRESSES / sizeof ADDRESSES[0]; i++) {
        esp_err_t rc = i2c_master_probe(bus, ADDRESSES[i], 100);

        if (rc == ESP_OK) {
            knot_log(KNOT_LOG_INFO, "camera: SCCB address 0x%02x acknowledged",
                     ADDRESSES[i]);
            return ADDRESSES[i];
        }
    }

    knot_log(KNOT_LOG_WARN, "camera: no SCCB address answered on 47/48");
    return 0;
}

/* The 16-bit forms are not used by the GC2145, but a sensor driver that calls
 * one would pull esp32-camera's legacy SCCB file into the link, and with it the
 * legacy I2C driver whose constructor refuses to run beside the new one. They
 * are wrapped so no such reference exists; the implementations are the same bus
 * with a big-endian register. */
static int tx16(uint8_t slv_addr, uint16_t reg, const uint8_t *data, size_t n)
{
    uint8_t buf[4] = { (uint8_t)(reg >> 8), (uint8_t)reg, 0, 0 };

    if (n > 2u)
        return -1;
    memcpy(buf + 2, data, n);

    if (!use_address(slv_addr))
        return -1;

    return i2c_master_transmit(g_dev, buf, 2u + n, 100) == ESP_OK ? 0 : -1;
}

static int rx16(uint8_t slv_addr, uint16_t reg, uint8_t *out, size_t n)
{
    uint8_t r[2] = { (uint8_t)(reg >> 8), (uint8_t)reg };

    if (!use_address(slv_addr))
        return -1;
    if (i2c_master_transmit(g_dev, r, sizeof r, 100) != ESP_OK)
        return -1;

    return i2c_master_receive(g_dev, out, n, 100) == ESP_OK ? 0 : -1;
}

uint8_t __wrap_SCCB_Read16(uint8_t slv_addr, uint16_t reg)
{
    uint8_t data = 0xFF;

    if (rx16(slv_addr, reg, &data, 1) != 0)
        return 0xFF;
    return data;
}

int __wrap_SCCB_Write16(uint8_t slv_addr, uint16_t reg, uint8_t data)
{
    return tx16(slv_addr, reg, &data, 1);
}

uint16_t __wrap_SCCB_Read_Addr16_Val16(uint8_t slv_addr, uint16_t reg)
{
    uint8_t data[2] = { 0, 0 };

    if (rx16(slv_addr, reg, data, sizeof data) != 0)
        return 0xFFFF;
    return (uint16_t)((data[0] << 8) | data[1]);
}

int __wrap_SCCB_Write_Addr16_Val16(uint8_t slv_addr, uint16_t reg, uint16_t data)
{
    uint8_t b[2] = { (uint8_t)(data >> 8), (uint8_t)data };

    return tx16(slv_addr, reg, b, sizeof b);
}

int __wrap_SCCB_Write(uint8_t slv_addr, uint8_t reg, uint8_t data)
{
    uint8_t buf[2] = { reg, data };

    if (!use_address(slv_addr))
        return -1;

    return i2c_master_transmit(g_dev, buf, sizeof buf, 100) == ESP_OK ? 0 : -1;
}

uint8_t __wrap_SCCB_Read(uint8_t slv_addr, uint8_t reg)
{
    uint8_t data = 0;

    if (!use_address(slv_addr))
        return 0xFF;
    if (i2c_master_transmit(g_dev, &reg, 1, 100) != ESP_OK)
        return 0xFF;
    if (i2c_master_receive(g_dev, &data, 1, 100) != ESP_OK)
        return 0xFF;

    return data;
}

int __wrap_SCCB_Deinit(void)
{
    if (g_dev) {
        (void)i2c_master_bus_rm_device(g_dev);
        g_dev = NULL;
    }
    g_have_addr = false;
    return 0;
}
