#ifndef XKNOT_K10_BOOT_SWITCH_H
#define XKNOT_K10_BOOT_SWITCH_H

#include <stddef.h>

/* The dual-image switch: agent (factory) <-> provisioning (ota_0).
 *
 * Two firmwares share one board, and the bootloader picks the slot from the
 * otadata partition - the same ESP-IDF mechanism OTA uses. The provisioning
 * (maintenance) image does one of two jobs, chosen by a mailbox written at the
 * ask: take Wi-Fi credentials over BLE, or hand the TF card to a PC as a USB
 * disk.
 *
 * The switch is a flag, and the flag is one-shot:
 *
 *   agent boot        long A in the settings card -> k10_boot_to_provisioning()
 *                     writes otadata to name ota_0 (intent left as BLE), then
 *                     restarts.
 *   agent boot        long B in the settings card -> same otadata switch, plus
 *                     the USB intent written to the mailbox, then restarts.
 *   provisioning boot entry                     -> k10_boot_one_shot() erases
 *                     otadata and k10_boot_intent_read() spends the intent, so
 *                     the board can never be stranded here: any reset (a
 *                     crash, a power cycle) defaults back to the factory image.
 *   provisioning boot done (or give up)         -> k10_boot_to_agent() erases
 *                     otadata again (idempotent) and restarts into the factory.
 *
 * Neither half needs the Bluetooth stack, so this file compiles into BOTH
 * images: the agent asks for the provisioning boot without linking NimBLE, and
 * the provisioning image ends its boot back into the agent without carrying
 * any of the agent's own code. */

/* What the provisioning boot should do. BLE pairing is the default (the
 * mailbox key absent means "pair"), so the switch that existed before the
 * mailbox - otadata alone - still reads as BLE. */
typedef enum {
    K10_BOOT_INTENT_BLE = 0,    /* advertise the provisioning service */
    K10_BOOT_INTENT_USB = 1,    /* serve the TF card as a disk */
} k10_boot_intent_t;

/* Write otadata to name the provisioning slot (ota_0). 0 when written, with the
 * caller then restarting; -1 when it cannot, with the reason in `why`. */
int k10_boot_to_provisioning(char *why, size_t cap);

/* Erase otadata so the bootloader falls back to the factory (agent) image.
 * 0 when erased, with the caller then restarting; -1 with the reason in `why`. */
int k10_boot_to_agent(char *why, size_t cap);

/* Spend the switch flag without restarting: erase otadata so the next reset
 * (whatever its cause) defaults to the factory image. Called at the top of the
 * provisioning boot to make that boot one-shot. */
int k10_boot_one_shot(char *why, size_t cap);

/* Read and spend the boot intent: what the provisioning boot should do. The
 * read erases the mailbox, the same one-shot discipline as otadata, so a reset
 * after this point cannot repeat this boot's personality. BLE is the default
 * when the mailbox is absent or unreadable. */
k10_boot_intent_t k10_boot_intent_read(void);

/* Restart the chip to switch images. `esp_restart()` resets the Wi-Fi/BT BB
 * and MAC on its way out, so the next image's Bluetooth stack starts clean
 * instead of hanging on leftover radio state (see boot_switch.c). */
void k10_system_reset(void) __attribute__((noreturn));

#endif
