#ifndef XKNOT_K10_BLE_PROV_H
#define XKNOT_K10_BLE_PROV_H

#include <stddef.h>

/* BLE provisioning: the provisioning image's one boot, spent serving Espressif's
 * official `wifi_provisioning` service over BLE (protocomm + GATT).
 *
 * This is the standard Wi-Fi provisioning path every Espressif device speaks,
 * so the official app - ESP BLE Prov on Android/iOS - provisions the board out
 * of the box: scan, pick the network, type the password, done. Security 1
 * (X25519 + AES-CTR + proof of possession) protects the air.
 *
 * The provisioning image is a separate firmware from the agent's (see
 * doc/provisioning.md and boot_switch.h). Its boot always serves BLE, and the
 * end of provisioning - the credentials join successfully, or the boot times
 * out - erases otadata and restarts into the agent. Nothing of the agent runs
 * on this boot, and the BLE stack's RAM is spent only here.
 *
 * The switch into this image is the agent's `knot_board_ble_prov_request`
 * (boot_switch.c), which names this slot in otadata; the switch back is
 * `k10_boot_to_agent`, called from the serve loop. */

/* Raise the minimal bring-up the manager needs (NVS, netif, Wi-Fi) and start
 * the BLE provisioning service. 0 when the board is advertising; -1 when it is
 * not, with the reason in `why`. */
int k10_ble_prov_open(char *why, size_t cap);

/* Wait until the credentials join, the boot times out, or a key is pressed
 * (A or B: the person leaves pairing), then erase otadata and restart into
 * the agent. On success it does not return; returning is an error. */
void k10_ble_prov_serve(void);

#endif
