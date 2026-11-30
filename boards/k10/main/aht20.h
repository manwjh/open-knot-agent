#pragma once

/* AHT20 temperature / humidity on the K10's shared I2C bus at 0x38. */
int aht20_init(void);

/* One measurement: degrees C and percent relative humidity. 0 when the sensor
 * answered, -1 when it did not or the status byte said it was still busy. */
int aht20_read(float *celsius, float *humidity);
