#include "aht20.h"

#include "board_i2c.h"
#include "knot/board_config.h"
#include "knot/log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <string.h>

#define AHT20_CMD_INIT    0xBE
#define AHT20_CMD_TRIGGER 0xAC
#define AHT20_STATUS_BUSY 0x80

static i2c_master_dev_handle_t g_dev;
static bool g_init;

static bool send(const uint8_t *buf, size_t len)
{
    return i2c_master_transmit(g_dev, buf, len, 100) == ESP_OK;
}

int aht20_init(void)
{
    if (g_init)
        return 0;

    i2c_master_bus_handle_t bus = k10_i2c_bus();

    if (!bus)
        return -1;

    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = KNOT_BOARD_AHT20_ADDR,
        .scl_speed_hz = 100000,
    };

    if (i2c_master_bus_add_device(bus, &cfg, &g_dev) != ESP_OK) {
        knot_log(KNOT_LOG_ERROR, "aht20: no answer at 0x%02x",
                 KNOT_BOARD_AHT20_ADDR);
        g_dev = NULL;
        return -1;
    }

    /* The datasheet's normal measurement setup: calibration enable plus the
     * two reserved bits. A sensor that skips this answers but with a stale
     * calibration. */
    uint8_t init[3] = { AHT20_CMD_INIT, 0x08, 0x00 };

    if (!send(init, sizeof init)) {
        knot_log(KNOT_LOG_ERROR, "aht20: init refused");
        return -1;
    }

    vTaskDelay(pdMS_TO_TICKS(10));
    g_init = true;
    return 0;
}

int aht20_read(float *celsius, float *humidity)
{
    uint8_t trigger[3] = { AHT20_CMD_TRIGGER, 0x33, 0x00 };
    uint8_t b[6];

    if (!celsius || !humidity || aht20_init() != 0)
        return -1;

    if (!send(trigger, sizeof trigger))
        return -1;

    /* The conversion takes up to 80 ms; reading before the status clears gives
     * the previous measurement, which is worse than no measurement. */
    vTaskDelay(pdMS_TO_TICKS(80));

    if (i2c_master_receive(g_dev, b, sizeof b, 100) != ESP_OK)
        return -1;

    if (b[0] & AHT20_STATUS_BUSY) {
        knot_log(KNOT_LOG_WARN, "aht20: still busy after 80 ms");
        return -1;
    }

    uint32_t raw_h = ((uint32_t)b[1] << 12) | ((uint32_t)b[2] << 4) | (b[3] >> 4);
    uint32_t raw_t = (((uint32_t)b[3] & 0x0Fu) << 16) |
                     ((uint32_t)b[4] << 8) | b[5];

    *humidity = (float)raw_h * 100.0f / 1048576.0f;
    *celsius = (float)raw_t * 200.0f / 1048576.0f - 50.0f;
    return 0;
}
