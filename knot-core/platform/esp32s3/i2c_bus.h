#pragma once
#include "driver/i2c_master.h"
/* The K10's one I2C master on 47/48. The board's sensors and the ES7243E
 * share it, so the backend owns it and the board reuses the handle. */
i2c_master_bus_handle_t knot_i2c_bus(void);
