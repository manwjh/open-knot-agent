#ifndef KNOT_BOARD_H
#define KNOT_BOARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/settings.h"

/* What the boot expects of a board: the substrate up, the radio joinable, the
 * console's own readings, and the key-value medium the configuration is kept
 * in. The values behind that - partitions, pins, rates - are the board's
 * answers and live in `knot/board_config.h`; this header stays free of both
 * numbers and filesystem types. */

/* NVS, mounts and the event loop. Returns 0 when the board can run a turn; a
 * missing card is not a failure. */
int knot_board_init(void);

/* The cable carries frames and logs, so one writer owns it: every log line is
 * then written under the same lock as a frame and cannot split one. Called from
 * `app_main` before the panel, so the display driver's own lines are included. */
void knot_io_own_console(void);

/* The cable can be told to go deaf for one boot. A boot that hands the USB
 * peripheral to another face - a drive - has to stop writing here first, or its
 * own log lines land in the hardware it just gave away.
 *
 * This is not dismantling the console: the hook and the lock stay, `knot_log`
 * still receives every line and the panel still draws it. Only the wire goes
 * silent, which is why a boot that cannot raise the drive can unmute and explain
 * itself on the cable it never used. */
void knot_io_mute_cable(void);
void knot_io_unmute_cable(void);

/* NVS as the settings module's key-value medium. */
const knot_kv_t *knot_board_kv(void);

/* The knob the console's `log.level` row turns, taken as a KNOT_LOG_* level. */
void knot_board_set_log_level(int level);

/* Joins a network and keeps joining it: a board on a desk outlives a router
 * reboot, and nobody is there to press anything. The retry itself is
 * `knot_board_poll`, not this call: an association that fails once should wait
 * before the next attempt, and a radio that is always mid-connect cannot be
 * scanned - which is how anyone finds out why it is failing. */
int knot_board_join(const char *ssid, const char *pass);

/* Called once per step from the loop: retries an association when it is due,
 * with a backoff that grows while the AP stays away. Cheap when there is
 * nothing to do - one comparison. */
void knot_board_poll(void);

/* The station's retry, without the rest of `knot_board_poll`: a boot that runs
 * no loop (the BLE provisioning boot) calls this to advance a join. Cheap when
 * there is nothing to do - one comparison. */
void knot_board_station_poll(void);

/* The credentials were reset: leave the association rather than keep an address
 * the configuration no longer explains. */
void knot_board_leave(void);

/* ---- the setup access point ----------------------------------------------
 *
 * A board that cannot join a network becomes one: the station is taken down and
 * an access point is raised on the same radio, so a person can join the board
 * and tell it which network to use. The page that does the telling is the
 * board's own; this is the radio half, and the facts the page and the panel
 * need.
 *
 * `open` takes the station down rather than leaving it sweeping: a station that
 * keeps trying a network that is not there moves the AP's channel and drops the
 * person configuring it. 0 when the AP is up; -1 with a sentence in `why`.
 *
 * `close` stops the AP and puts the radio back in station mode. It joins
 * nothing: the caller decides whether the saved list is swept again.
 */
int knot_board_ap_open(const char *ssid, const char *pass, char *why, size_t cap);
void knot_board_ap_close(void);
bool knot_board_ap_active(void);

/* The AP's own facts, for the panel and the page. False when no AP is up; the
 * buffers may be NULL when a caller wants only the ones it names. */
bool knot_board_ap_info(char *ssid, size_t ssid_cap,
                        char *pass, size_t pass_cap,
                        char *ip, size_t ip_cap);

/* The station has an address. */
bool knot_board_net_up(void);

/* The station still has a claim on the radio: an association that has no
 * address yet, an attempt in flight, or a sweep that has not failed every
 * saved name. The setup hotspot lets a claim keep the radio for one DHCP wait
 * past its grace, so a link that is mid-exchange at the grace's edge is not
 * cut; the beacon follows, so a driver that never reports cannot keep it
 * dark. */
bool knot_board_station_holding(void);

/* Start the station driver without associating, so a scan can finish before
 * the access point beacons. 0 when the driver is up. A scan that runs after
 * the beacon has started is a scan that takes the beacon off its channel. */
int knot_board_sta_prepare(void);

/* The station's current association, in RAM only: the SSID it is on and its
 * address. This is what a panel task may ask - no NVS, no flash, no lock - so a
 * face can draw the Wi-Fi card without reaching the volume. False when there is
 * no address; the buffers may be NULL when a caller wants only one. */
bool knot_board_station_info(char *ssid, size_t ssid_cap,
                             char *ip, size_t ip_cap);

/* The values only the board can read, for the serial console: `wifi.status` and
 * `clock.status`. */
bool knot_board_status(const char *key, char *out, size_t cap);

/* Why the chip last started, in one word: `brownout`, `panic`, `power-on`. The
 * cable is the only place a board that restarted on its own can explain itself,
 * and this is the answer, shared by the status line and the resources tool. */
const char *knot_board_reset_text(void);

/* Log this boot's heap against the previous line of the same account, and start
 * the account when it is the first. Two numbers per line — free bytes and the
 * largest run there is — because the second is what a TLS handshake fails on and
 * it can fall while the first stands still. The stage names are the boot's own
 * steps, so the answer to "what took the bytes" is the log rather than a reading
 * of commit history. `app_main` and this file both call it, in one sequence. */
void knot_board_heap_stage(const char *stage);

/* Name the phase the boot's low-water was reached in.
 *
 * The floor alone says a request took the heap close to nothing, but not which
 * of the phases sharing those bytes did it, and the board has no debugger to ask
 * afterwards. Called after a phase rather than before it, so the name recorded is
 * the phase that just ran: the figure only ever falls, so a change seen here was
 * made since the last call. A background task can land inside the window and take
 * the blame, which is why the name is evidence and not proof.
 *
 * Free. */
void knot_board_heap_low(const char *phase);

/* ---- The USB drive: one boot as a card reader -----------------------------
 *
 * A board whose provisioning image carries a USB device peripheral can spend
 * one boot handing the TF card to a PC as a disk, instead of the debug cable.
 * The two want the same PHY, so the choice is made once, at boot; there is no
 * switching back except a reset.
 *
 * The ask and the drive split across the two images:
 *
 *   - `knot_board_usb_request` is the image switch's, not the drive's. It
 *     writes the USB intent and names the provisioning slot in otadata, so the
 *     board restarts into the provisioning image - no TinyUSB is linked in the
 *     agent image. A board with no provisioning slot answers "cannot".
 *
 *   - `knot_board_usb_open` / `_serve` / `_mounted` / `_ejecting` are the drive
 *     itself, and they live in the provisioning image (`KNOT_USB_STORAGE=y`).
 *     A build without the drive links `platform/absent/usb_storage.c`, whose
 *     calls answer "cannot" - so a board's `app_main` never carries an `#ifdef`
 *     and the console never needs to know which image is running. */

/* The settings card's long B. `v` is empty to read back what the next boot
 * would do, or `store` to ask for the drive. 0 when carried out, with `out`
 * holding the answer; -1 when this board cannot, with the reason in `out`
 * too. */
int knot_board_usb_request(const char *v, char *out, size_t cap);

/* Mount the volume, build the image, install the peripheral. 0 when the drive is
 * ready; -1 when it is not, with the reason in `why`.
 *
 * It prints nothing: it runs after the cable is muted, where one log line could
 * fall into the PHY that has just changed hands. A failure is a sentence the
 * caller speaks once the cable is back. */
int knot_board_usb_open(char *why, size_t cap);

/* Serve the drive until the board is reset. On success it does not return;
 * returning is an error. */
void knot_board_usb_serve(void);

/* Whether a host has enumerated the drive - the PC has recognised the board as
 * a disk. The USB face reads this to say "connected" rather than "waiting".
 * Before the drive is up, and on a build with no USB drive, it is false. */
bool knot_board_usb_mounted(void);

/* Whether the board has been asked to leave the drive and is waiting for the
 * host's writes to settle before it resets. The USB face shows its "safe to
 * remove" card while this is true; before the ask, and on a build with no USB
 * drive, it is false. */
bool knot_board_usb_ejecting(void);

/* ---- The BLE provisioning face: one boot, one personality ------------------
 *
 * A board that carries a provisioning image can spend one boot advertising a
 * BLE GATT service that takes the Wi-Fi credentials, instead of the cable. The
 * switch is the dual image's, not a flag in NVS: the board writes otadata to
 * name the provisioning slot and restarts, the bootloader boots that image,
 * and the provisioning image erases otadata on `done` to fall back to the
 * agent. Nothing of the agent runs on the provisioning boot.
 *
 * The request itself does not need the Bluetooth stack, so every board
 * implements it against its own partition table - the agent image asks for the
 * provisioning boot without linking a byte of NimBLE. A board with no
 * provisioning slot answers "cannot", the same answer the USB drive gives on a
 * board without the peripheral; the console's `ble` word and the settings card
 * ask unconditionally and must not be told at compile time which board they
 * are on. */

/* The console's `ble` word and the settings card's long A. `v` is empty to
 * read back what the next boot would do, or `store` to ask for the BLE boot.
 * 0 when carried out, with `out` holding the answer; -1 when this board
 * cannot, with the reason in `out` too. */
int knot_board_ble_prov_request(const char *v, char *out, size_t cap);

#endif
