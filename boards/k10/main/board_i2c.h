#pragma once

#include "driver/i2c_master.h"

/* The K10's one I2C master: XL9535, ES7243E, AHT20, camera SCCB and the
 * external socket share SDA 47 / SCL 48. Created once, on first use. */
i2c_master_bus_handle_t k10_i2c_bus(void);
