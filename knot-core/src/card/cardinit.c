#include "knot/card.h"
#include "knot/log.h"
#include "knot/prompt.h"
#include "knot/seeds.h"
#include "knot/skill.h"
#include "knot/store.h"
#include "knot/time.h"

#include "card/store_route.h"

#include <stdio.h>
#include <string.h>

/* Internal flash (knotfs) and the TF card each carry part of the tree. Paths are
 * card-relative; routing picks the mount. */

static const char *const ALL_DIRS[] = {
    "prompt",
    "skills",
    "notes",
    "memory",
    "beat",
    "voice",
    "voice/rec",
    "voice/play",
    "inbox",
    "session",
    "tmp",
    "photos",
    "contacts",
};

#define DIRS_COUNT  (sizeof ALL_DIRS / sizeof ALL_DIRS[0])

static bool dir_ensure(const char *path, bool *created, bool *read_only)
{
    *created = !knot_file_exists(path);

    if (knot_file_mkdir(path))
        return true;

    *read_only = true;
    return false;
}

static bool seed_made(const knot_prompt_seed_t *seed, bool *found)
{
    knot_file_t *f = knot_file_open(seed->path);
    uint16_t cap = knot_prompt_cap_for_path(seed->path);

    if (f) {
        long size = knot_file_size(f);

        knot_file_close(f);

        /* A file past its cap is left out of every request, so the copy on the
         * volume is not the policy in force. Putting the firmware copy back is
         * what makes a boot land on a page the agent can read. */
        if (size > 0 && (cap == 0 || size <= (long)cap)) {
            *found = true;
            return true;
        }

        if (cap > 0 && size > (long)cap)
            knot_log(KNOT_LOG_WARN, "prompt: %s is %ld B, past %u B; the "
                     "firmware copy is put back", seed->path, size,
                     (unsigned)cap);
    }

    *found = false;
    return knot_file_write(seed->path, seed->bytes, seed->len) == (long)seed->len;
}

/* A skill seed is one SKILL.md, whole (frontmatter included), written into a
 * directory that must exist first. The roster's scan runs after this completes,
 * so a board that ships with the seed sees it on the first boot; a person who
 * rewrote it keeps their copy across reboots. */
static bool skill_seed_made(const knot_skill_seed_t *seed, bool *found)
{
    knot_file_t *f = knot_file_open(seed->path);

    if (f) {
        long size = knot_file_size(f);

        knot_file_close(f);

        if (size > 0 && size <= (long)KNOT_SKILL_BODY_MAX) {
            *found = true;
            return true;
        }

        if (size > (long)KNOT_SKILL_BODY_MAX)
            knot_log(KNOT_LOG_WARN, "skill: %s is %ld B, past %u B; the "
                     "firmware copy is put back", seed->path, size,
                     (unsigned)KNOT_SKILL_BODY_MAX);
    }

    *found = false;

    if (!knot_file_mkdir(seed->dir))
        return false;

    return knot_file_write(seed->path, seed->bytes, seed->len) == (long)seed->len;
}

void knot_card_init(const char *root, knot_card_verdict_t *out)
{
    knot_card_verdict_t v;

    memset(&v, 0, sizeof v);

    (void)root;

    /* A board with no card still completes the tree it can reach: the journal, the
     * prompt and the skills are on internal flash and a turn is built from those.
     * The card's own directories - voice, inbox, session, tmp - are not walked at
     * all, because a path to a mount that is not there fails for a reason that has
     * nothing to do with whether the volume that is there refused a write. */
    const bool card = knot_sd_ready();

    v.card = card;

    const uint32_t started = knot_time_mono_ms();

    for (size_t i = 0; i < DIRS_COUNT; i++) {
        bool created = false;

        if (!card && knot_path_media(ALL_DIRS[i]) == KNOT_MEDIA_SD)
            continue;

        if (!dir_ensure(ALL_DIRS[i], &created, &v.read_only))
            continue;

        if (created)
            v.dirs_made++;
        else
            v.dirs_found++;
    }

    for (size_t i = 0; i < knot_prompt_seed_count; i++) {
        bool found = false;

        if (!seed_made(&knot_prompt_seeds[i], &found)) {
            v.read_only = true;
            continue;
        }

        if (!found)
            v.files_made++;
    }

    for (size_t i = 0; i < knot_skill_seed_count; i++) {
        bool found = false;

        if (!skill_seed_made(&knot_skill_seeds[i], &found)) {
            v.read_only = true;
            continue;
        }

        if (!found)
            v.files_made++;
    }

    v.ms = knot_time_mono_ms() - started;

    if (out)
        *out = v;
}

int knot_card_sd_init(knot_card_verdict_t *out)
{
    knot_card_verdict_t v;

    memset(&v, 0, sizeof v);

    if (!knot_sd_ready()) {
        v.read_only = true;
        if (out)
            *out = v;
        return -1;
    }

    v.card = true;

    const uint32_t started = knot_time_mono_ms();

    /* The card's share of the tree is the media rule's answer, not a second list
     * of names: a folder added to `ALL_DIRS` lands on the volume the rule sends it
     * to, and a folder that moves between the two moves in one place. */
    for (size_t i = 0; i < DIRS_COUNT; i++) {
        bool created = false;

        if (knot_path_media(ALL_DIRS[i]) != KNOT_MEDIA_SD)
            continue;

        if (!dir_ensure(ALL_DIRS[i], &created, &v.read_only))
            continue;

        if (created)
            v.dirs_made++;
        else
            v.dirs_found++;
    }

    v.ms = knot_time_mono_ms() - started;

    if (out)
        *out = v;
    return 0;
}

int knot_card_verdict_text(const knot_card_verdict_t *v, char *out, size_t cap)
{
    if (!v || !out || cap == 0)
        return -1;

    const unsigned made = (unsigned)(v->dirs_made + v->files_made);

    if (!v->card)
        return snprintf(out, cap, "no card; %u dirs, %u files on flash",
                        (unsigned)v->dirs_made + (unsigned)v->dirs_found,
                        (unsigned)knot_prompt_seed_count);

    if (v->read_only)
        return snprintf(out, cap, "read-only, %u of %u made",
                        made, (unsigned)(DIRS_COUNT + knot_prompt_seed_count));

    if (made == 0)
        return snprintf(out, cap, "ready, %u dirs, %u files",
                        (unsigned)DIRS_COUNT, (unsigned)knot_prompt_seed_count);

    return snprintf(out, cap, "initialised, %u dirs, %u files, %u ms",
                    (unsigned)v->dirs_made, (unsigned)v->files_made,
                    (unsigned)v->ms);
}
