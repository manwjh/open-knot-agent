#include "board_i2c.h"

/* The platform owns the bus; its header is private, so the one function is
 * declared here rather than exported as board API. */
extern i2c_master_bus_handle_t knot_i2c_bus(void);

/* The I2C master belongs to the chip backend: the ES7243E on the audio path
 * needs the same bus as the expander and the sensors. */
i2c_master_bus_handle_t k10_i2c_bus(void)
{
    return knot_i2c_bus();
}
