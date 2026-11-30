#include "i2c_bus.h"
#include "knot/board_config.h"
#include "knot/log.h"

static i2c_master_bus_handle_t g_bus;

i2c_master_bus_handle_t knot_i2c_bus(void)
{
    if (g_bus)
        return g_bus;

    i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = KNOT_BOARD_I2C_SDA,
        .scl_io_num = KNOT_BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    if (i2c_new_master_bus(&cfg, &g_bus) != ESP_OK) {
        knot_log(KNOT_LOG_ERROR, "i2c: no bus on %d/%d",
                 KNOT_BOARD_I2C_SDA, KNOT_BOARD_I2C_SCL);
        g_bus = NULL;
    }
    return g_bus;
}
