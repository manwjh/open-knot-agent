#include "host.h"

#include "knot/card.h"
#include "knot/store.h"

#include <stdio.h>
#include <string.h>

/* The host's card: the file table, and a switch that says whether it is there.
 *
 * The volume is the mount point itself - the host addresses every file by the
 * name a board would use under `/`, and the folder tree the board builds exists
 * as much as it does here, because `knot_file_mkdir` answers true.
 *
 * The switch exists because the interesting half of this backend is the half a
 * board has and the host did not: a card that is not there. A suite that turns
 * it off gets the same four answers a board with an empty slot gives, which is
 * what lets the tree builder and the prompt be tested for a board without one.
 * It is on by default, because a suite that says nothing is testing something
 * other than a medium. */

/* The simulated medium's size: small enough to be a constant, large enough that
 * a bounds check has something to fall off. The bytes are not stored - a suite
 * that needs the data to come back is testing the board's card, not this. */
#define HOST_SECTORS 2048u
#define HOST_SECTOR  512u

static struct {
    bool attached;
    bool ready;
    bool held;
    unsigned khz;
    char note[64];
} g = { true, true, false, 20000u, "mounted at 20000 kHz" };

void knot_host_card_attach(bool on)
{
    g.attached = on;
    g.ready = on;
    g.khz = on ? 20000u : 0;

    snprintf(g.note, sizeof g.note, "%s",
             on ? "mounted at 20000 kHz" : "no card");
}

bool knot_sd_mount(void)
{
    if (g.held) {
        snprintf(g.note, sizeof g.note, "held by a block caller");
        return false;
    }

    g.ready = g.attached;
    g.khz = g.attached ? 20000u : 0;

    snprintf(g.note, sizeof g.note, "%s",
             g.attached ? "mounted at 20000 kHz" : "no card");
    return g.attached;
}

void knot_sd_unmount(void)
{
    if (g.held) {
        snprintf(g.note, sizeof g.note, "held by a block caller");
        return;
    }

    g.ready = false;
    g.khz = 0;
    snprintf(g.note, sizeof g.note, "unmounted");
}

bool knot_sd_ready(void)
{
    return g.ready;
}

const char *knot_sd_root(void)
{
    return g.ready ? knot_store_root() : NULL;
}

const char *knot_sd_note(void)
{
    return g.note;
}

unsigned knot_sd_khz(void)
{
    return g.khz;
}

bool knot_sd_format(void)
{
    if (!g.ready) {
        snprintf(g.note, sizeof g.note, "no card to format");
        return false;
    }

    snprintf(g.note, sizeof g.note, "formatted, 0 dirs");
    return true;
}

/* ---- the block half, simulated ---- */

bool knot_sd_hold(void)
{
    if (g.held)
        return true;

    if (!g.attached) {
        snprintf(g.note, sizeof g.note, "no card");
        return false;
    }

    g.ready = false;
    g.held = true;
    g.khz = 20000u;

    snprintf(g.note, sizeof g.note, "held at %u kHz, %u sectors",
             g.khz, HOST_SECTORS);
    return true;
}

void knot_sd_release(void)
{
    if (!g.held)
        return;

    g.held = false;
    g.khz = 0;
    snprintf(g.note, sizeof g.note, "released");
}

bool knot_sd_held(void)
{
    return g.held;
}

uint32_t knot_sd_sector_size(void)
{
    return g.held ? HOST_SECTOR : 0u;
}

uint32_t knot_sd_sectors(void)
{
    return g.held ? HOST_SECTORS : 0u;
}

static bool host_in_range(uint32_t lba, uint32_t count)
{
    return g.held && count > 0 && lba < HOST_SECTORS && count <= HOST_SECTORS - lba;
}

int knot_sd_read(uint32_t lba, void *buf, uint32_t count)
{
    if (!buf || !host_in_range(lba, count))
        return -1;

    /* A pattern that says which sector it is, so a caller can see that the
     * right one came back without this file pretending to be a medium. */
    memset(buf, 0, (size_t)count * HOST_SECTOR);
    ((uint8_t *)buf)[0] = (uint8_t)(lba & 0xFFu);
    return (int)count;
}

int knot_sd_write(uint32_t lba, const void *buf, uint32_t count)
{
    if (!buf || !host_in_range(lba, count))
        return -1;

    return (int)count;
}
