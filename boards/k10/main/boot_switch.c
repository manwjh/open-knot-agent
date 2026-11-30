/* The dual-image switch, board side. See boot_switch.h for the shape.
 *
 * The whole switch is the otadata partition: `esp_ota_set_boot_partition` names
 * the provisioning slot, and erasing otadata sends the bootloader back to the
 * factory image. Nothing here touches the Bluetooth stack - the agent image
 * asks for the provisioning boot without linking a byte of NimBLE. */

#include "boot_switch.h"

#include "knot/board.h"
#include "knot/card.h"
#include "knot/knot.h"

#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* The same restart discipline as the USB face: the console answers
 * synchronously, but a request made from a turn has not written its answer yet,
 * so the timer restarts on the first idle, after the sentence is out. */
#define RESTART_TICK_MS  200
#define RESTART_GRACE_MS 1000

static esp_timer_handle_t g_restart;
static int64_t g_asked_us;

/* Restart the chip for an image switch.
 *
 * The reset has to leave the radio clean: the agent boots with Wi-Fi active,
 * and the provisioning image brings the Bluetooth controller up from scratch.
 * `esp_restart()` is the right tool because its shutdown path resets the
 * Wi-Fi/BT BB and MAC (via `esp_system_reset_modules_on_exit`), resets the SPI
 * flash GPIO back to the ROM defaults, and only then resets the CPUs with the
 * RTC WDT as a backstop. A bare CPU reset (or a self-rolled RTC WDT spin)
 * skips that radio reset, and the next image's `nimble_port_init()` hangs on
 * the Wi-Fi-leftover BB/MAC state. */
void k10_system_reset(void)
{
    esp_restart();
}

static void restart_when_idle(void *arg)
{
    (void)arg;

    int64_t waited = (esp_timer_get_time() - g_asked_us) / 1000;

    if (knot_state() != KNOT_STATE_IDLE || waited < RESTART_GRACE_MS) {
        (void)esp_timer_start_once(g_restart, (uint64_t)RESTART_TICK_MS * 1000u);
        return;
    }

    k10_system_reset();
}

static void restart_soon(void)
{
    if (g_restart == NULL) {
        const esp_timer_create_args_t args = {
            .callback = restart_when_idle,
            .name = "prov-restart",
        };

        if (esp_timer_create(&args, &g_restart) != ESP_OK)
            return;
    }

    g_asked_us = esp_timer_get_time();
    (void)esp_timer_start_once(g_restart, (uint64_t)RESTART_TICK_MS * 1000u);
}

/* The two slots the switch names. Both are looked up, not hard-coded to an
 * address: the partition table is the one place their offsets live. */
static const esp_partition_t *prov_slot(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_APP,
                                    ESP_PARTITION_SUBTYPE_APP_OTA_0, NULL);
}

static const esp_partition_t *ota_data_slot(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                    ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
}

int k10_boot_to_provisioning(char *why, size_t cap)
{
    if (why && cap)
        why[0] = '\0';

    const esp_partition_t *prov = prov_slot();

    if (prov == NULL) {
        if (why && cap)
            snprintf(why, cap, "no provisioning partition in the table");
        return -1;
    }

    esp_err_t rc = esp_ota_set_boot_partition(prov);

    if (rc != ESP_OK) {
        if (why && cap)
            snprintf(why, cap, "otadata would not take the slot: %s",
                     esp_err_to_name(rc));
        return -1;
    }

    return 0;                   /* the caller restarts */
}

/* Erase otadata, the one way both switch-back callers spend the boot flag. An
 * all-0xFF otadata is the bootloader's signal to default to the factory image,
 * so this is the flag's off state. */
static int otadata_erase(char *why, size_t cap)
{
    if (why && cap)
        why[0] = '\0';

    const esp_partition_t *ota_data = ota_data_slot();

    if (ota_data == NULL) {
        if (why && cap)
            snprintf(why, cap, "no otadata partition in the table");
        return -1;
    }

    esp_err_t rc = esp_partition_erase_range(ota_data, 0, ota_data->size);

    if (rc != ESP_OK) {
        if (why && cap)
            snprintf(why, cap, "otadata would not erase: %s",
                     esp_err_to_name(rc));
        return -1;
    }

    return 0;
}

int k10_boot_to_agent(char *why, size_t cap)
{
    return otadata_erase(why, cap); /* the caller restarts */
}

/* The provisioning boot is one-shot: spend the switch flag the moment the
 * image starts running. The switch in (`k10_boot_to_provisioning`) left otadata
 * naming ota_0; erasing it here means any reset from this point - a crash, a
 * power cycle, or the `done`/timeout restart - falls back to the factory
 * (agent) image. No restart is implied: the caller keeps running the boot it
 * just made one-shot. */
int k10_boot_one_shot(char *why, size_t cap)
{
    return otadata_erase(why, cap);
}

/* ---- the boot intent: what the provisioning boot should do ----------------
 *
 * otadata says WHICH image boots; the intent says WHAT it does once there.
 * BLE pairing is the default (the key absent means "pair"), so the switch that
 * existed before this mailbox - otadata alone - still reads as BLE. A long B in
 * the settings card asks for the drive instead: the same otadata switch, plus
 * `boot`/`intent` set to USB.
 *
 * The intent is one-shot, spent the way otadata is: the provisioning boot reads
 * and erases it at the top, so a reset anywhere after that cannot repeat the
 * drive or the pairing on the next boot. */

#define BOOT_INTENT_NS   "boot"
#define BOOT_INTENT_KEY  "intent"

/* NVS up, without the erase-on-corrupt the provisioning boot uses: the ask
 * below runs in the agent image, where a corrupt volume holds credentials a
 * wipe would throw away. A request that cannot reach its mailbox is refused,
 * and the person stays on the cable. */
static int intent_nvs_up(void)
{
    esp_err_t rc = nvs_flash_init();

    if (rc != ESP_OK && rc != ESP_ERR_INVALID_STATE)
        return -1;
    return 0;
}

/* Write the intent: USB for a non-zero value, BLE (the key erased) for zero.
 * The two shapes are the same call with a different byte, so a clear cannot
 * drift from a set. */
static int intent_write(uint8_t v, char *why, size_t cap)
{
    if (why && cap)
        why[0] = '\0';

    if (intent_nvs_up() != 0) {
        if (why && cap)
            snprintf(why, cap, "nvs would not start");
        return -1;
    }

    nvs_handle_t h;

    if (nvs_open(BOOT_INTENT_NS, NVS_READWRITE, &h) != ESP_OK) {
        if (why && cap)
            snprintf(why, cap, "the intent would not open");
        return -1;
    }

    esp_err_t rc = v != 0 ? nvs_set_u8(h, BOOT_INTENT_KEY, v)
                          : nvs_erase_key(h, BOOT_INTENT_KEY);

    if (rc == ESP_OK || rc == ESP_ERR_NVS_NOT_FOUND)
        rc = nvs_commit(h);

    nvs_close(h);

    if (rc != ESP_OK) {
        if (why && cap)
            snprintf(why, cap, "the intent would not stick");
        return -1;
    }

    return 0;
}

/* Read the intent without spending it: what the next provisioning boot would
 * do. This is how the console's read-back answers without spending a boot to
 * find out. -1 when the volume will not read; the caller treats that as BLE,
 * the default. */
static int intent_peek(void)
{
    nvs_handle_t h;
    uint8_t v = 0;

    if (intent_nvs_up() != 0)
        return -1;

    if (nvs_open(BOOT_INTENT_NS, NVS_READONLY, &h) != ESP_OK)
        return -1;

    esp_err_t rc = nvs_get_u8(h, BOOT_INTENT_KEY, &v);
    nvs_close(h);

    if (rc != ESP_OK)
        return 0;                       /* absent is the default: BLE */

    return v != 0 ? 1 : 0;
}

k10_boot_intent_t k10_boot_intent_read(void)
{
    /* The provisioning boot has nothing stored it cannot re-take from the
     * phone, so a corrupt volume is erased here - the same bring-up the BLE
     * half does - rather than refusing the boot. */
    esp_err_t rc = nvs_flash_init();

    if (rc == ESP_ERR_NVS_NO_FREE_PAGES || rc == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        rc = nvs_flash_init();
    }

    k10_boot_intent_t intent = K10_BOOT_INTENT_BLE;

    if (rc == ESP_OK || rc == ESP_ERR_INVALID_STATE) {
        nvs_handle_t h;
        uint8_t v = 0;

        if (nvs_open(BOOT_INTENT_NS, NVS_READONLY, &h) == ESP_OK) {
            if (nvs_get_u8(h, BOOT_INTENT_KEY, &v) == ESP_OK && v != 0)
                intent = K10_BOOT_INTENT_USB;
            nvs_close(h);
        }

        /* Spend it: the same one-shot discipline as otadata. */
        nvs_handle_t w;

        if (nvs_open(BOOT_INTENT_NS, NVS_READWRITE, &w) == ESP_OK) {
            (void)nvs_erase_key(w, BOOT_INTENT_KEY);
            (void)nvs_commit(w);
            nvs_close(w);
        }
    }

    return intent;
}

/* The settings card's long B. In the dual image this is not "spend the next
 * boot as a drive" but "boot the provisioning image and hand it the drive":
 * otadata names ota_0, the intent mailbox names USB (rather than the default
 * BLE pairing), and the provisioning boot reads the mailbox and serves the card
 * as a disk. */
int knot_board_usb_request(const char *v, char *out, size_t cap)
{
    if (out == NULL || cap == 0)
        return -1;

    out[0] = '\0';

    if (v != NULL && v[0] != '\0' && strcmp(v, "store") != 0) {
        snprintf(out, cap, "say store");
        return -1;
    }

    const esp_partition_t *prov = prov_slot();

    if (prov == NULL) {
        snprintf(out, cap, "this board has no provisioning slot");
        return -1;
    }

    if (v == NULL || v[0] == '\0') {
        const esp_partition_t *boot = esp_ota_get_boot_partition();
        const bool next_drive = boot != NULL && boot->address == prov->address &&
                                intent_peek() == 1;

        snprintf(out, cap, "%s",
                 next_drive ? "store is set for the next boot" : "none");
        return 0;
    }

    /* A drive with no medium is a reboot that ends in the same place. Said now,
     * before the cable goes away, rather than discovered after it. */
    if (!knot_sd_ready() && !knot_sd_mount()) {
        snprintf(out, cap, "%s", knot_sd_note());
        return -1;
    }

    char why[80];

    if (intent_write(1u, why, sizeof why) != 0) {
        snprintf(out, cap, "%s", why[0] ? why : "the intent would not stick");
        return -1;
    }

    if (k10_boot_to_provisioning(why, sizeof why) != 0) {
        snprintf(out, cap, "%s", why[0] ? why : "the slot would not take");
        return -1;
    }

    snprintf(out, cap, "store: the card as a disk after this answer");

    restart_soon();
    return 0;
}

/* The board contract's `ble` word and the settings card's long A. In the dual
 * image this is not "spend the next boot on BLE" but "boot the provisioning
 * image next": otadata names ota_0, the provisioning boot clears it again as
 * it starts (one-shot), so the factory stays the default. */
int knot_board_ble_prov_request(const char *v, char *out, size_t cap)
{
    if (out == NULL || cap == 0)
        return -1;

    out[0] = '\0';

    if (v != NULL && v[0] != '\0' && strcmp(v, "store") != 0) {
        snprintf(out, cap, "say store");
        return -1;
    }

    const esp_partition_t *prov = prov_slot();

    if (prov == NULL) {
        snprintf(out, cap, "this board has no provisioning slot");
        return -1;
    }

    if (v == NULL || v[0] == '\0') {
        const esp_partition_t *boot = esp_ota_get_boot_partition();
        const bool next_prov = boot != NULL && boot->address == prov->address &&
                               intent_peek() != 1;

        snprintf(out, cap, "%s",
                 next_prov ? "store is set for the next boot" : "none");
        return 0;
    }

    char why[80];

    /* BLE pairing is the default intent: erase a `usb` ask that an earlier long
     * B left, so the next provisioning boot pairs instead of serving a disk. */
    if (intent_write(0u, why, sizeof why) != 0) {
        snprintf(out, cap, "%s", why[0] ? why : "the intent would not clear");
        return -1;
    }

    if (k10_boot_to_provisioning(why, sizeof why) != 0) {
        snprintf(out, cap, "%s", why[0] ? why : "the slot would not take");
        return -1;
    }

    snprintf(out, cap, "store: BLE provisioning after this answer");

    restart_soon();
    return 0;
}
