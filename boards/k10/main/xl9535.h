#pragma once

#include <stdbool.h>

/* The K10's XL9535 (TCA9555-compatible) at 0x20. It owns the LCD backlight
 * (P00), the camera reset (P01), a plain user LED (P17), and the two buttons
 * (P14 / P02, active low). The NS4168 amplifier is not on it: its CTRL pin is
 * fixed at the schematic level. */
int k10_expander_init(void);
void k10_expander_backlight(bool on);
void k10_expander_user_led(bool on);
void k10_expander_camera_reset(bool release);

/* The KNOT_KEY_* bits that went from up to down since the previous call. */
unsigned k10_expander_buttons(void);

/* The KNOT_KEY_* bits down at that same sample. */
unsigned k10_expander_held(void);
