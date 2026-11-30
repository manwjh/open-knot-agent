#ifndef KNOT_CONSOLE_H
#define KNOT_CONSOLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/frame.h"

/* The console: `get`, `set` and `reset` over the link, which is how a board is
 * provisioned and rescued. Before a network exists the same rows travel over the
 * serial cable, so configuration has to fit on it - and it does, in rows that a
 * person can type and a host can read.
 *
 * Reads are always served. Writes wait for the idle state: the answer in flight
 * was asked under the old settings, and a request body already streaming must
 * not change under itself. */

/* A value the platform computes rather than the table - `ram.status`. It is
 * asked only for names the settings table lists as board readings, so this hook
 * owns answers, never the list. Returns true when it has one. */
typedef bool (*knot_console_status_t)(const char *key, char *out, size_t cap);

/* Called after a write landed, so the board can act on it: rejoin the network,
 * move the log level. */
typedef void (*knot_console_applied_t)(const char *key);

/* A wipe, carried out by the board: only the platform knows where the card is
 * mounted. The console owns the vocabulary - which scope a word names - and this
 * hook owns the doing.
 * Returns one of the `knot_reset_*` codes. */
typedef int (*knot_console_wipe_t)(uint8_t scope, char *out, size_t cap);

/* The networks the board keeps, changed from the console. `v` is what follows the
 * verb: empty to read the list, `add <name> <pass>` or `forget <name>` to change
 * it. Storage is the platform's, and so is what the words mean - a credential is
 * written by the board and never read back, which is the difference between a
 * list and a secret that leaked.
 *
 * Returns 0 when the words were carried out, anything else when they were not,
 * with `out` holding the reason either way. */
typedef int (*knot_console_ap_t)(const char *v, char *out, size_t cap);

/* FAT-format the board's removable card, which answers to `sd` or `tf`. Returns
 * one of the `knot_reset_*` codes. */
typedef int (*knot_console_format_t)(char *out, size_t cap);

/* Put the policy files back to the bytes this firmware carries. The three are the
 * person's and are never overwritten at boot, so a board first seeded by an older
 * image keeps that image's policy for as long as the volume holds it; this is the
 * hand that replaces them, and it is the console's because it is not the model's to
 * make. Returns one of the `knot_reset_*` codes. */
typedef int (*knot_console_policy_t)(char *out, size_t cap);

/* The board's BLE provisioning face, the Wi-Fi setup's second transport. `v`
 * is what follows the verb: empty to read back what the next boot would do,
 * `store` to ask for the BLE boot. The request is one-shot - it lives exactly
 * one reset - and a board without BLE answers "cannot".
 *
 * Returns 0 when the words were carried out, anything else when they were not,
 * with `out` holding the reason either way. */
typedef int (*knot_console_ble_t)(const char *v, char *out, size_t cap);

void knot_console_start(knot_console_status_t status,
                        knot_console_applied_t applied,
                        knot_console_wipe_t wipe,
                        knot_console_ap_t ap,
                        knot_console_format_t format,
                        knot_console_policy_t policy,
                        knot_console_ble_t ble);

#endif
