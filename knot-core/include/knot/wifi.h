#ifndef KNOT_WIFI_H
#define KNOT_WIFI_H

#include <stdbool.h>
#include <stddef.h>

/* One place for the networks a board keeps and the pair it tries.
 *
 * The saved ring (`knot_cred_*`) and the provisioned pair (`wifi.ssid` /
 * `wifi.pass`) are two storage forms of one policy. This module is that policy:
 * save, remember, forget, list, and ask the station to try. The console, the
 * setup page and the boot all call it; none of them writes a credential or asks
 * the radio on its own. */

/* A sweep of the saved list, with no provisioned pair singled out. 0 when a
 * candidate was handed to the station; -1 when there was nothing to try or the
 * radio refused, in which case the station has been left. */
int knot_wifi_start(void);

/* The provisioned pair first, then the saved list. This is the call a write to
 * `wifi.ssid`/`wifi.pass` makes: the pair a person just typed is the network
 * wanted now. */
int knot_wifi_apply(void);

/* Persist the provisioned pair and remember it in the list. The caller decides
 * when to join: the setup page moves the radio before it does, so it saves here
 * and calls `knot_wifi_apply` after the hotspot is down. */
int knot_wifi_save(const char *ssid, const char *pass);

/* Remember a network without making it the provisioned pair. This is the
 * console's `add`: a name a person knows but the board has not joined yet. */
int knot_wifi_add(const char *ssid, const char *pass);

/* Drop one saved name. False when it was not there. */
int knot_wifi_forget(const char *ssid);

/* Clear the list and leave the station: a wiped board does not keep an address
 * whose credentials were just erased. */
void knot_wifi_forget_all(void);

/* The list as names, one per line; 0 when empty. */
size_t knot_wifi_list(char *out, size_t cap);

/* Whether any candidate exists: the provisioned pair or a saved name. */
bool knot_wifi_configured(void);

/* The console's `ap` word: `add <name> [pass]`, `forget <name>`, or empty to
 * list. Lives here so the cable and the page share one list and one parser. */
int knot_wifi_command(const char *args, char *out, size_t cap);

/* The station's association, in RAM only. A face or a page may ask from any
 * task: there is no NVS read and no radio call behind this. */
typedef struct {
    bool up;
    char station[33];
    char address[16];
} knot_wifi_status_t;

void knot_wifi_status(knot_wifi_status_t *out);

#endif
