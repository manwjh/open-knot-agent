#ifndef XKNOT_K10_WIFI_AP_H
#define XKNOT_K10_WIFI_AP_H

#include <stdbool.h>

/* The board's own Wi-Fi setup: when the station has no address, the radio is
 * turned around into a hotspot, a phone-sized page is served from it, and the
 * panel gets a face that says how to reach it.
 *
 * The page owns the input; the panel only points at it. The K10 has two keys and
 * no touch surface, so a text field on the glass would be a screen nobody could
 * operate - the phone's browser is the keyboard.
 *
 * `init` is called once, after the console exists and before the loop starts.
 * `poll` is called from that same loop: it is where the radio changes hands and
 * where a pair a person saved is written to the settings, because a flash write
 * belongs on the loop's internal stack and not on the HTTP task's. */

void k10_wifi_ap_init(void);
void k10_wifi_ap_poll(void);

/* The hotspot is up and waiting for a person. False while the station is
 * joining the pair the page saved: there is no hotspot to tell anyone about. */
bool k10_wifi_ap_active(void);

#endif
