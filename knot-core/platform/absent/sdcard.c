#include "knot/card.h"

#include <string.h>

/* A board with no card slot: built when `KNOT_SD` is off. Every call answers
 * the same thing in the same words, so a layer above asks once and reads the
 * answer as a capability the board does not have - voice, the inbox and the
 * session copy are off, and a turn still runs off the board's own flash.
 *
 * The note is a sentence rather than an empty string because it reaches people:
 * `board op=card` prints it, and "this build has no card backend" is a different
 * fault from "there is a slot and nothing in it". */

static char g_note[64] = "no card backend in this build";

bool knot_sd_mount(void)
{
    return false;
}

void knot_sd_unmount(void)
{
    memcpy(g_note, "no card backend in this build", 29);
}

bool knot_sd_ready(void)
{
    return false;
}

const char *knot_sd_root(void)
{
    return NULL;
}

const char *knot_sd_note(void)
{
    return g_note;
}

unsigned knot_sd_khz(void)
{
    return 0;
}

bool knot_sd_format(void)
{
    memcpy(g_note, "no card backend in this build", 29);
    return false;
}

bool knot_sd_hold(void)
{
    return false;
}

void knot_sd_release(void)
{
}

bool knot_sd_held(void)
{
    return false;
}

uint32_t knot_sd_sector_size(void)
{
    return 0;
}

uint32_t knot_sd_sectors(void)
{
    return 0;
}

int knot_sd_read(uint32_t lba, void *buf, uint32_t count)
{
    (void)lba;
    (void)buf;
    (void)count;
    return -1;
}

int knot_sd_write(uint32_t lba, const void *buf, uint32_t count)
{
    (void)lba;
    (void)buf;
    (void)count;
    return -1;
}
