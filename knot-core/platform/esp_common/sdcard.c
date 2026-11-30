#include "knot/board_config.h"
#include "knot/card.h"
#include "knot/log.h"
#include "knot/rtos.h"

#include "driver/sdspi_host.h"
#include "driver/spi_master.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"

#include "sdcard.h"

#include <stdbool.h>
#include <stdio.h>

/* The removable card on an ESP32: one SPI slot, FAT on top of the sdmmc SPI
 * protocol, and the three facts a board supplies - the controller, the chip
 * select, and the clock it hopes for.
 *
 * One implementation for both chips, because there is one driver: what differs
 * between an ESP32 and an ESP32-S3 here is which SPI the board routed the slot
 * to and whether the panel already owns it, and those are facts in
 * `knot_board_config.h`, not code.
 *
 * The card is not a discoverable device. There is no card-detect line to
 * subscribe to - the sockets on the boards this runs on wire CD to ground - so
 * the only way to learn whether a card is there is to talk to it, and the only
 * way to learn whether it can be read is to try a mount.
 *
 * Three states, and they are the whole state machine:
 *
 *   unmounted --mount--> mounted --unmount--> unmounted
 *                          |
 *                       format (stays mounted, tree rebuilt)
 *
 * `mount` on a mounted card answers true without touching the bus, so a caller
 * may ask every time it wants to write; `unmount` on an unmounted card is a
 * no-op that still clears the note. Nothing here allocates, and nothing runs on
 * a task of its own: the caller's task is the only one that moves this. */

static struct {
    bool ready;
    bool held;                    /* lent out: card initialised, no filesystem */
    bool bus;                     /* this file brought the controller up */
    uint32_t khz;                 /* the speed this card answered at */
    char note[64];
    sdmmc_card_t *card;
} g = { false, false, false, 0, "not tried", NULL };

/* The card's own description, kept while it is lent out: a block caller needs
 * the medium, and `esp_vfs_fat_sdspi_mount` frees its handle when the volume
 * goes. One static struct, because a board has one socket. */
static sdmmc_card_t g_raw;
static sdspi_dev_handle_t g_raw_slot = -1;

/* The bus is the backend's job, and the driver is explicit about it: `sdspi`'s
 * own `init` is empty and `esp_vfs_fat_sdspi_mount` only attaches a device to a
 * controller that is already running ("please initialize the bus first"). A
 * backend that skipped this step attached to whatever the host id defaulted to,
 * which on this chip is not the socket's pins at all - the card is written to
 * and read from lines nothing is wired to, and every command comes back
 * unreadable.
 *
 * SPI3 has no IOMUX pins on the ESP32-S3 either, so the pins are not just a
 * preference here: without them the controller has nowhere to route. */
static bool bus_up(void)
{
    if (g.bus)
        return true;

    spi_bus_config_t bus = {
        .mosi_io_num = KNOT_BOARD_SD_PIN_MOSI,
        .miso_io_num = KNOT_BOARD_SD_PIN_MISO,
        .sclk_io_num = KNOT_BOARD_SD_PIN_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096,
    };

    esp_err_t rc = spi_bus_initialize((spi_host_device_t)KNOT_BOARD_SD_SPI_HOST,
                                      &bus, SPI_DMA_CH_AUTO);

    if (rc != ESP_OK) {
        snprintf(g.note, sizeof g.note, "bus: %s", esp_err_to_name(rc));
        knot_log(KNOT_LOG_ERROR, "sd: the SPI bus would not start (%s)",
                 esp_err_to_name(rc));
        return false;
    }

    g.bus = true;
    return true;
}

static void bus_down(void)
{
    if (!g.bus)
        return;

    (void)spi_bus_free((spi_host_device_t)KNOT_BOARD_SD_SPI_HOST);
    g.bus = false;
}

/* Bring the card up with no filesystem on it: the same controller and the same
 * four lines, but only the card's own initialisation. This is what a block
 * caller is handed - the sectors, not a volume - and it is the one path where
 * the card exists without a FAT.
 *
 * `bus_up` first, because sdspi's own `init` is empty and the driver attaches a
 * device to a controller somebody else started. */
static bool raw_at(uint32_t khz)
{
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    sdspi_dev_handle_t handle = -1;

    if (!bus_up())
        return false;

    host.max_freq_khz = (int)khz;
    slot.host_id = KNOT_BOARD_SD_SPI_HOST;
    slot.gpio_cs = (gpio_num_t)KNOT_BOARD_SD_PIN_CS;

    esp_err_t rc = sdspi_host_init_device(&slot, &handle);

    if (rc == ESP_OK) {
        /* The slot sdspi registered is the handle the card talks through. */
        host.slot = handle;
        rc = sdmmc_card_init(&host, &g_raw);
    }

    if (rc != ESP_OK) {
        if (handle >= 0)
            (void)sdspi_host_remove_device(handle);

        snprintf(g.note, sizeof g.note, "%s at %u kHz", esp_err_to_name(rc),
                 (unsigned)khz);
        knot_log(KNOT_LOG_WARN, "sd: no block device (%s) at %u kHz",
                 esp_err_to_name(rc), (unsigned)khz);
        return false;
    }

    g_raw_slot = handle;
    g.khz = khz;
    return true;
}

static void raw_down(void)
{
    if (g_raw_slot >= 0) {
        (void)sdspi_host_remove_device(g_raw_slot);
        g_raw_slot = -1;
    }

    bus_down();
}

/* The same ladder the filesystem mount walks, for the same reason: a card that
 * will not answer at the top clock is slower, not absent. */
static bool raw_ladder(void)
{
    uint32_t khz = KNOT_BOARD_SD_SPI_KHZ_MAX;

    for (unsigned rung = 0; rung < 3u; rung++) {
        if (raw_at(khz))
            return true;

        if (khz <= KNOT_BOARD_SD_SPI_KHZ_MIN)
            break;

        khz /= 2u;

        if (khz < KNOT_BOARD_SD_SPI_KHZ_MIN)
            khz = KNOT_BOARD_SD_SPI_KHZ_MIN;
    }

    return false;
}

/* The mount configuration is per call, not per boot: `format_if_mount_failed`
 * is the whole difference between a mount that reads a volume and one that
 * replaces it, and the two must not be able to inherit each other's choice. */
static esp_vfs_fat_mount_config_t mount_cfg(bool format_if_needed)
{
    esp_vfs_fat_mount_config_t cfg = {
        .format_if_mount_failed = format_if_needed,
        /* Four handles: the WAV being written, the journal it lands beside, the
         * file a turn reads and one spare for the open it makes on the way. */
        .max_files = 4,
        .allocation_unit_size = 16 * 1024,
    };

    return cfg;
}

/* One attempt at one speed. Leaves the note saying what happened, and leaves
 * `g.card` set only on success - a failed mount must not leave a handle behind
 * that the next attempt would have to guess about. */
static bool mount_at(uint32_t khz, bool format_if_needed)
{
    esp_vfs_fat_mount_config_t cfg;

    if (!bus_up())
        return false;

    cfg = mount_cfg(format_if_needed);

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();

    host.slot = KNOT_BOARD_SD_SPI_HOST;
    host.max_freq_khz = (int)khz;
    slot.host_id = host.slot;
    slot.gpio_cs = (gpio_num_t)KNOT_BOARD_SD_PIN_CS;

    sdmmc_card_t *card = NULL;
    esp_err_t rc = esp_vfs_fat_sdspi_mount(KNOT_BOARD_SD_MOUNT, &host, &slot, &cfg,
                                           &card);

    if (rc != ESP_OK) {
        snprintf(g.note, sizeof g.note, "%s at %u kHz", esp_err_to_name(rc),
                 (unsigned)khz);
        knot_log(KNOT_LOG_WARN, "sd: mount failed (%s) at %u kHz",
                 esp_err_to_name(rc), (unsigned)khz);
        return false;
    }

    g.card = card;
    g.ready = true;
    g.khz = khz;

    snprintf(g.note, sizeof g.note, "mounted at %u kHz", (unsigned)khz);
    /* The volume's own size is the FAT's to report (`board op=storage` reads it
     * from the filesystem); `csd.capacity` is a raw card field whose unit is not
     * the one a person reads, so it is not printed here. */
    knot_log(KNOT_LOG_INFO, "sd: mounted at %s, %u kHz",
             KNOT_BOARD_SD_MOUNT, (unsigned)khz);
    return true;
}

/* The speeds one mount walks, best first. A card that answers at the top speed
 * and one that has to be negotiated down are the same part to everything above;
 * the difference is kept in `khz`, because it is the only warning a board gets
 * before writes begin failing in the field.
 *
 * The ladder is short on purpose. Stepping down costs a full card initialisation
 * (tens of milliseconds) at a boot where a card is usually absent, so the walk
 * is bounded at three rungs and the outer retry is what covers a card that needs
 * a moment after power-up. */
static bool mount_ladder(void)
{
    uint32_t khz = KNOT_BOARD_SD_SPI_KHZ_MAX;

    for (unsigned rung = 0; rung < 3u; rung++) {
        if (mount_at(khz, false))
            return true;

        if (khz <= KNOT_BOARD_SD_SPI_KHZ_MIN)
            break;

        khz /= 2u;

        if (khz < KNOT_BOARD_SD_SPI_KHZ_MIN)
            khz = KNOT_BOARD_SD_SPI_KHZ_MIN;
    }

    return false;
}

bool knot_sd_mount(void)
{
    if (g.ready)
        return true;

    /* One owner at a time. While the card is lent out its sectors belong to
     * somebody else, and a FAT here would be a second writer to the same
     * volume. */
    if (g.held) {
        snprintf(g.note, sizeof g.note, "held by a block caller");
        return false;
    }

    for (unsigned n = 0; n < KNOT_BOARD_SD_ATTEMPTS; n++) {
        if (n > 0) {
            knot_log(KNOT_LOG_INFO, "sd: attempt %u of %u",
                     n + 1u, (unsigned)KNOT_BOARD_SD_ATTEMPTS);
            knot_delay_ms(KNOT_BOARD_SD_RETRY_MS);
        }

        if (mount_ladder())
            return true;
    }

    return false;
}

void knot_sd_unmount(void)
{
    if (g.held) {
        /* Nothing is mounted, and the card is not this call's to take back. */
        snprintf(g.note, sizeof g.note, "held by a block caller");
        return;
    }

    if (!g.ready || !g.card) {
        g.ready = false;
        g.khz = 0;
        g.card = NULL;
        snprintf(g.note, sizeof g.note, "no card");
        return;
    }

    /* Nothing above this file holds a path open on purpose, but a write may be
     * buffered: the settle is what turns it into bytes on the medium before the
     * volume goes away. */
    (void)knot_card_settle();

    knot_lock();
    esp_err_t rc = esp_vfs_fat_sdcard_unmount(KNOT_BOARD_SD_MOUNT, g.card);
    knot_unlock();

    if (rc != ESP_OK) {
        /* A handle is open. The card stays mounted: an unmount that half
         * happened is worse than one that did not. */
        snprintf(g.note, sizeof g.note, "busy: %s", esp_err_to_name(rc));
        knot_log(KNOT_LOG_WARN, "sd: unmount refused (%s)", esp_err_to_name(rc));
        return;
    }

    g.ready = false;
    g.khz = 0;
    g.card = NULL;
    bus_down();
    snprintf(g.note, sizeof g.note, "unmounted");
    knot_log(KNOT_LOG_INFO, "sd: unmounted");
}

bool knot_sd_format(void)
{
    if (g.held) {
        snprintf(g.note, sizeof g.note, "held by a block caller");
        return false;
    }

    if (!g.ready || !g.card) {
        /* Formatting a slot with no card would be a write that needs a medium,
         * pretending to have done something. */
        snprintf(g.note, sizeof g.note, "no card to format");
        return false;
    }

    (void)knot_card_settle();

    knot_lock();

    esp_err_t rc = esp_vfs_fat_sdcard_format(KNOT_BOARD_SD_MOUNT, g.card);

    if (rc == ESP_OK) {
        /* The tree is rebuilt on the volume that was just written, not on the
         * one that was read: a format leaves the card with no directories at
         * all, and the next open of `voice/rec` would be the first thing to
         * find that out. */
        knot_card_verdict_t tree;

        if (knot_card_sd_init(&tree) != 0) {
            knot_unlock();
            snprintf(g.note, sizeof g.note, "formatted, tree failed");
            knot_log(KNOT_LOG_ERROR, "sd: tree after format failed");
            return false;
        }

        knot_unlock();

        snprintf(g.note, sizeof g.note, "formatted, %u dirs",
                 (unsigned)(tree.dirs_made + tree.dirs_found));
        knot_log(KNOT_LOG_INFO, "sd: formatted; %u TF dirs ready",
                 (unsigned)(tree.dirs_made + tree.dirs_found));
        return true;
    }

    knot_unlock();

    snprintf(g.note, sizeof g.note, "format failed: %s", esp_err_to_name(rc));
    knot_log(KNOT_LOG_ERROR, "sd: format failed (%s)", esp_err_to_name(rc));
    return false;
}

bool knot_sd_ready(void)
{
    return g.ready;
}

const char *knot_sd_root(void)
{
    return g.ready ? KNOT_BOARD_SD_MOUNT : NULL;
}

const char *knot_sd_note(void)
{
    return g.note;
}

unsigned knot_sd_khz(void)
{
    return (unsigned)g.khz;
}

/* ---- the card as a block device ---- */

bool knot_sd_hold(void)
{
    if (g.held)
        return true;

    if (g.ready) {
        /* A mounted volume has to go first, and the unmount is what refuses
         * while a file is still open on it - which is the caller's problem to
         * solve, not one to force through. */
        knot_sd_unmount();

        if (g.ready)
            return false;
    }

    if (!raw_ladder())
        return false;

    g.held = true;

    snprintf(g.note, sizeof g.note, "held at %u kHz, %d sectors",
             (unsigned)g.khz, g_raw.csd.capacity);
    knot_log(KNOT_LOG_INFO, "sd: held for block access, %u kHz, %d sectors",
             (unsigned)g.khz, g_raw.csd.capacity);
    return true;
}

void knot_sd_release(void)
{
    if (!g.held)
        return;

    raw_down();

    g.held = false;
    g.khz = 0;

    snprintf(g.note, sizeof g.note, "released");
    knot_log(KNOT_LOG_INFO, "sd: released");
}

bool knot_sd_held(void)
{
    return g.held;
}

uint32_t knot_sd_sector_size(void)
{
    return g.held ? 512u : 0u;
}

uint32_t knot_sd_sectors(void)
{
    return g.held ? (uint32_t)g_raw.csd.capacity : 0u;
}

/* The bounds check is the whole contract: a block caller is a filesystem this
 * board cannot see, and a sector past the end is a read it would have written
 * down as zeroes. */
static bool in_range(uint32_t lba, uint32_t count, uint32_t *sectors)
{
    if (!g.held)
        return false;

    *sectors = (uint32_t)g_raw.csd.capacity;

    return lba < *sectors && count <= *sectors - lba;
}

int knot_sd_read(uint32_t lba, void *buf, uint32_t count)
{
    uint32_t sectors = 0;

    if (!buf || count == 0 || !in_range(lba, count, &sectors))
        return -1;

    if (sdmmc_read_sectors(&g_raw, buf, lba, count) != ESP_OK)
        return -1;

    return (int)count;
}

int knot_sd_write(uint32_t lba, const void *buf, uint32_t count)
{
    uint32_t sectors = 0;

    if (!buf || count == 0 || !in_range(lba, count, &sectors))
        return -1;

    if (sdmmc_write_sectors(&g_raw, buf, lba, count) != ESP_OK)
        return -1;

    return (int)count;
}

/* The handle itself, for the one caller that cannot work in sectors: the USB
 * mass-storage driver takes a card, not a block interface. */
sdmmc_card_t *knot_sd_card(void)
{
    return g.held ? &g_raw : NULL;
}
