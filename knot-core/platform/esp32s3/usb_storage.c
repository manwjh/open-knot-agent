/* The USB face: one boot spent as a card reader instead of a console.
 *
 * One disk: the TF card, writable, handed to the PC as raw sectors. The board's
 * own volume stays where it is - this mode is a reader, not an export.
 *
 * This file is the drive's execution, and it runs only in the provisioning
 * image (`KNOT_USB_STORAGE=y`). The ask itself lives beside the image switch in
 * the board's `boot_switch.c`: a long B in the settings card writes the USB
 * intent and names the provisioning slot in otadata, and this image's boot
 * reads that intent and lands here. The USB peripheral is shared with the
 * Serial/JTAG console and only one of them can exist at a time, so the choice
 * is made once per boot.
 *
 * What this file refuses to do:
 *
 *   - it does not mount the card. The storage instance is created with the USB as
 *     its owner, so the PC's filesystem is the only one on the medium; the board
 *     mounting it too would be two writers on one volume.
 *   - it does not format anything it did not make. `do_not_format` is set, so a
 *     card with no FAT is a card the host will offer to format, not one this
 *     board silently rewrites. */

#include "knot/board.h"
#include "knot/card.h"
#include "knot/display.h"
#include "knot/log.h"
#include "knot/rtos.h"

#include "sdcard.h"             /* the card's handle, for the USB driver */

#include "esp_system.h"
#include "esp_timer.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"
#include "class/msc/msc_device.h"   /* the one callback the component leaves weak */

#include <stdbool.h>
#include <stdio.h>

static tinyusb_msc_storage_handle_t g_storage;

/* ---- the eject ---- */

/* The moment the last host write finished, in milliseconds on the boot clock.
 * `tud_msc_write10_complete_cb` stamps it, because by then the deferred write
 * has reached the card. A 32-bit field is read and written in one go on this
 * chip, so a face or the serve loop may read it from another task without a
 * lock. */
static volatile uint32_t g_last_write_ms;

/* A or B has been pressed: the board is waiting for the writes to settle, not
 * serving new ones. The USB face reads this to say "safe to remove". */
static volatile bool g_ejecting;

/* How long the writes must be quiet before the card can be taken back. Longer
 * than any one transfer: a quiet this long means the host has finished the
 * burst it was in, and a write still in flight stamps `g_last_write_ms` again
 * before the window can pass. */
#define EJECT_SETTLE_MS 1000u

/* The one callback the component leaves weak. It runs after the CSW that ends a
 * WRITE(10), and the deferred write has already reached the card by then - so a
 * settle window measured from this stamp cannot end under a write in flight. */
void tud_msc_write10_complete_cb(uint8_t lun)
{
    (void)lun;
    g_last_write_ms = (uint32_t)(esp_timer_get_time() / 1000);
}

bool knot_board_usb_ejecting(void)
{
    return g_ejecting;
}

static void usb_begin_eject(void)
{
    /* A write may be mid-flight at the press: stamp now, so the settle below
     * cannot pass until that write has completed and stamped again - or the
     * whole window has passed with nothing at all. */
    g_last_write_ms = (uint32_t)(esp_timer_get_time() / 1000);
    g_ejecting = true;
}

static bool usb_writes_settled(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000) - g_last_write_ms
           >= EJECT_SETTLE_MS;
}

/* ---- the personality ---- */

int knot_board_usb_open(char *why, size_t cap)
{
    if (why && cap)
        why[0] = '\0';

    if (!knot_sd_hold()) {
        if (why && cap)
            snprintf(why, cap, "%s", knot_sd_note());

        return -1;
    }

    /* The storage instance's owner is the host: no filesystem is mounted here,
     * which is what keeps the PC the only writer on the card. */
    const tinyusb_msc_storage_config_t storage = {
        .medium = { .card = knot_sd_card() },
        .fat_fs = {
            .base_path = NULL,
            .config = {
                .format_if_mount_failed = false,
                .max_files = 0,
                .allocation_unit_size = 0,
            },
            .do_not_format = true,      /* a card is the owner's, not ours */
            .format_flags = 0,
        },
        .mount_point = TINYUSB_MSC_STORAGE_MOUNT_USB,
    };

    const tinyusb_msc_driver_config_t driver = { 0 };

    esp_err_t rc = tinyusb_msc_install_driver(&driver);

    if (rc == ESP_OK)
        rc = tinyusb_msc_new_storage_sdmmc(&storage, &g_storage);

    if (rc == ESP_OK) {
        tinyusb_config_t cfg = TINYUSB_CONFIG_FULL_SPEED(NULL, NULL);

        /* The cable is muted here and not a moment sooner: everything above can
         * still be reported on it, and only the install itself must not have a
         * log line land in the peripheral it is taking. */
        knot_io_mute_cable();

        rc = tinyusb_driver_install(&cfg);

        if (rc != ESP_OK)
            knot_io_unmute_cable();
    }

    if (rc != ESP_OK) {
        if (why && cap)
            snprintf(why, cap, "usb: %s", esp_err_to_name(rc));

        return -1;
    }

    knot_log(KNOT_LOG_INFO, "usb: the card is a disk, %u sectors, %u kHz",
             (unsigned)knot_sd_sectors(), knot_sd_khz());
    return 0;
}

void knot_board_usb_serve(void)
{
    /* The USB stack runs on its own task. This one keeps the board answering
     * nothing at all until the reset: there is no loop, no radio and no turn in
     * this personality, and anything that ran here would be a second writer on a
     * medium the PC owns. */

    /* A or B hands the card back: the drive disappears and the board restarts
     * into the agent. `knot_display_new_press` is the shared rhythm: the keys
     * come up first, so the long press that asked for this boot is not read as
     * a fresh ask, and the next press after that is the person's. */
    bool armed = false;

    for (;;) {
        knot_delay_ms(100);

        if (knot_display_new_press(&armed)) {
            knot_log(KNOT_LOG_INFO, "usb: a key was pressed; waiting for the drive to settle");
            break;
        }
    }

    /* Not an immediate reset: the host may be mid-write, and cutting the cable
     * then is what corrupts its filesystem. The press only asks to leave - the
     * board waits for the writes to go quiet, the face says so, and only then
     * does the reset land. */
    usb_begin_eject();

    for (;;) {
        knot_delay_ms(100);

        if (usb_writes_settled()) {
            knot_log(KNOT_LOG_INFO, "usb: the drive is quiet; restarting into the agent");
            break;
        }
    }

    /* A reset is the only sure way out of a boot whose state is no longer
     * wanted. The provisioning boot already spent its otadata and intent
     * one-shots, so the next boot is the agent - there is no otadata to name
     * here. */
    esp_restart();
}

bool knot_board_usb_mounted(void)
{
    /* The one fact that changes while the drive is up: the host has enumerated
     * the device. The face reads this once a frame and animates around it. */
    return tud_mounted();
}
