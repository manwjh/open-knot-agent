#include "knot/reset.h"

#include "knot/card.h"
#include "knot/log.h"
#include "knot/rtos.h"
#include "knot/settings.h"
#include "knot/time.h"
#include "knot/view.h"

#include "knot_internal.h"
#include "card/store_route.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* A mount point, a separator, the longest path a skill or a take can have and a
 * terminator. The tree is a known nine names deep at most, so the width is a
 * constant like the one the initialiser uses. */
#define PATH_LEN 320u

/* How deep the clear will descend. `skills/` holds one directory per skill and
 * `voice/rec` one level of takes, so three is the whole of the real tree; the
 * bound exists so a symlink loop or a card that lies about itself cannot take the
 * stack the loop is running on. */
#define DEPTH_MAX 6u

/* One entry of the directory named by `path[0..prefix)`, chosen to be removed.
 * An entry is found, the directory is closed, and only then is anything removed:
 * a FAT directory handle caches the sector it is walking, and mutating the tree
 * under it is the one thing that turns a read into a jump through a freed cluster.
 *
 * The path is grown in the caller's buffer rather than in one of this function's
 * own, which is what keeps a six-deep walk to a single 320-byte path instead of
 * one per frame. `used` reports where the chosen name ends; the bytes from
 * `prefix` on are the function's to write and the caller's to reset.
 *
 * `want_dir` splits the work into two passes over the same directory, files first.
 * A directory has to be emptied before it can go, so descending on the first pass
 * would mean coming back for it anyway. */
static bool pick_entry(char *path, size_t cap, size_t prefix, bool want_dir,
                       size_t *used, bool *unreadable)
{
    DIR *d = opendir(path);

    if (!d) {
        /* An absent directory is the state a reset is trying to reach, not a
         * refusal: a nested name (`voice/rec` inside `voice/`) is cleared by its
         * parent before this walk reaches it, and a card that never had one is
         * already what was asked for. */
        if (errno != ENOENT)
            *unreadable = true;
        return false;
    }

    bool picked = false;

    for (struct dirent *e = readdir(d); e; e = readdir(d)) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;

        size_t len = strlen(e->d_name);
        size_t end = prefix + 1 + len;

        /* A name too long for the buffer is counted rather than skipped in
         * silence: leaving it behind without saying so would make the verdict the
         * wrong answer to "is the card clean". */
        if (end + 1 > cap) {
            *unreadable = true;
            continue;
        }

        struct stat st;

        path[prefix] = '/';
        memcpy(path + prefix + 1, e->d_name, len + 1);

        if (stat(path, &st) != 0 || S_ISDIR(st.st_mode) != want_dir) {
            path[prefix] = '\0';
            continue;
        }

        *used = end;
        picked = true;
        break;
    }

    closedir(d);

    if (!picked)
        path[prefix] = '\0';
    return picked;
}

/* How many entries one directory pass will remove. Every removal strictly
 * shrinks the directory, so the pass terminates on its own; this bound exists for
 * the case where the medium claims a removal that did not happen, which no rule
 * inside the loop can tell apart from progress. */
#define REMOVALS_MAX 512u

/* Everything under the directory named by `path[0..prefix)`, counted into the
 * verdict. The path lives in the caller's buffer and a nested walk only remembers
 * where its own name ends, so the walk costs one path no matter how deep the card
 * is - which matters because this runs on the same task the loop runs on.
 *
 * A reset that stopped at the first thing it could not remove would leave a tree
 * that is neither the old one nor a seeded one, so a refusal is counted and the
 * walk carries on: the verdict then says how much of the card is still there,
 * which is the number a person needs to decide whether to pull it and reformat. */
static void clear_tree(char *path, size_t cap, size_t prefix, unsigned depth,
                       knot_reset_verdict_t *v)
{
    path[prefix] = '\0';

    if (depth > DEPTH_MAX) {
        v->card_read_only = true;
        return;
    }

    /* Two passes, and each pass is a loop that finds one entry and removes it
     * before the next scan. The cost is a directory scan per entry, which at this
     * board's tree size is milliseconds, and what it buys is a walk that never
     * mutates the tree it is reading. */
    for (int pass = 0; pass < 2; pass++) {
        const bool want_dir = pass == 1;
        unsigned done = 0;

        while (done < REMOVALS_MAX) {
            size_t used = prefix;
            bool unreadable = false;

            bool picked = pick_entry(path, cap, prefix, want_dir, &used,
                                     &unreadable);

            if (unreadable)
                v->card_read_only = true;
            if (!picked)
                break;

            /* A name that is picked again is a name that refused to go: the scan
             * starts at the front every time, so retrying would find the same
             * entry and never reach the ones behind it. That is a card this
             * firmware cannot finish with, and it is said once rather than spun
             * on until the watchdog ends the boot. */
            bool gone;

            if (want_dir) {
                clear_tree(path, cap, used, depth + 1, v);
                gone = rmdir(path) == 0;
                if (gone)
                    v->dirs_removed++;
            } else {
                gone = unlink(path) == 0;
                if (gone)
                    v->files_removed++;
            }

            if (!gone) {
                if (errno != ENOENT)
                    v->card_read_only = true;
                break;
            }

            /* The bytes after `prefix` are this loop's scratch, and the next scan
             * opens the directory that `prefix` names: leaving a removed name
             * there would have `opendir` aim at something that no longer exists. */
            path[prefix] = '\0';
            done++;
        }
    }

    path[prefix] = '\0';
}

/* The card back to the shape the initialiser makes from nothing: the tree gone,
 * then the same pass that a blank card gets. Seeding afterwards rather than
 * writing the names here is what keeps one answer to what a fresh card holds. */
static void reset_card(knot_reset_verdict_t *v)
{
    /* The card shares one SPI bus with the panel, and the recorder writes takes
     * from its own task, so a console wipe has to stand in the same queue every
     * other card access stands in. Bytes the file tool has buffered against this
     * volume are owed to it before anything is deleted: a settle afterwards would
     * write them back into a file that no longer exists. */
    knot_card_settle();
    knot_lock();

    /* The whole volume, not a list of the names the initialiser knows: `notes/`
     * and `prompt/` are routed to the flash mount, which is not what a person
     * wiping the card asked to lose, and a name this volume carries that the
     * initialiser does not know would outlive every wipe. Everything under the
     * card root goes, and the initialiser lays its tree out again below. */
    char path[PATH_LEN];
    const char *sd = knot_sd_root();

    if (sd && sd[0] && strlen(sd) < sizeof path) {
        memcpy(path, sd, strlen(sd) + 1);
        clear_tree(path, sizeof path, strlen(path), 0, v);
    }

    knot_card_verdict_t card;
    memset(&card, 0, sizeof card);

    knot_card_init(NULL, &card);
    v->files_seeded = card.files_made;
    v->card_read_only = v->card_read_only || card.read_only;

    knot_unlock();

    v->scope_done |= KNOT_RESET_CARD;
}

int knot_reset(uint8_t scope, knot_reset_verdict_t *out)
{
    knot_reset_verdict_t v;

    memset(&v, 0, sizeof v);
    if (out)
        *out = v;

    if ((scope & (KNOT_RESET_SETTINGS | KNOT_RESET_MEMORY | KNOT_RESET_CARD)) == 0)
        return KNOT_RESET_EMPTY;

    /* A turn in flight owns bytes in the journal and possibly a call on the wire.
     * Cutting the journal under it would leave the index pointing at records the
     * turn believes it is still appending to, so the reset is refused rather than
     * raced: the caller tries again between turns. */
    if (knot_state() != KNOT_STATE_IDLE)
        return KNOT_RESET_BUSY;

    const uint32_t started = knot_time_mono_ms();

    if (scope & KNOT_RESET_SETTINGS) {
        if (knot_settings_reset(NULL) != KNOT_SET_OK)
            return KNOT_RESET_FAILED;
        /* The panel's cell is not in the table, because no turn runs on it, so
         * the full wipe is the only thing that would ever forget it. A person
         * asking for every setting to go means the glass too. */
        knot_view_scale_reset();
        v.scope_done |= KNOT_RESET_SETTINGS;
    }

    if (scope & KNOT_RESET_MEMORY) {
        if (knot_memory_reset() != 0)
            return KNOT_RESET_FAILED;
        v.scope_done |= KNOT_RESET_MEMORY;
    }

    if (scope & KNOT_RESET_CARD)
        reset_card(&v);

    v.ms = knot_time_mono_ms() - started;

    if (out)
        *out = v;
    return KNOT_RESET_OK;
}

int knot_reset_verdict_text(const knot_reset_verdict_t *v, char *out, size_t cap)
{
    if (!v || !out || cap == 0)
        return -1;

    /* The card's count is the one a person needs, so it is always named when the
     * card was part of the pass - including when it was zero, because "it removed
     * nothing" is a fact and not an omission. */
    if (v->scope_done & KNOT_RESET_CARD)
        return snprintf(out, cap, "%u files removed, %u dirs, %u seeded%s, %u ms",
                        (unsigned)v->files_removed, (unsigned)v->dirs_removed,
                        (unsigned)v->files_seeded,
                        v->card_read_only ? " (card read-only)" : "",
                        (unsigned)v->ms);

    /* A verdict that named a scope it did not carry out would be a worse answer
     * than no answer: this is the text a person reads to decide what is still
     * there, so it is built from what was done and from nothing else. */
    const char *what = "nothing";

    if ((v->scope_done & (KNOT_RESET_SETTINGS | KNOT_RESET_MEMORY))
        == (KNOT_RESET_SETTINGS | KNOT_RESET_MEMORY))
        what = "settings and memory cleared";
    else if (v->scope_done & KNOT_RESET_SETTINGS)
        what = "settings cleared";
    else if (v->scope_done & KNOT_RESET_MEMORY)
        what = "memory cleared";

    return snprintf(out, cap, "%s, %u ms", what, (unsigned)v->ms);
}
