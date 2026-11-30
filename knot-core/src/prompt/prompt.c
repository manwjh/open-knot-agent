#include "knot/prompt.h"

#include "knot/board_config.h"
#include "knot/log.h"
#include "knot_internal.h"

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif
#include "text/text.h"

#include <stdio.h>
#include <stdbool.h>
#include <string.h>

typedef struct {
    const char *path;
    const char *name;
    uint16_t cap;
} policy_file_t;

static const policy_file_t POLICY[KNOT_PROMPT_POLICY_COUNT] = {
    { KNOT_PROMPT_SOUL_PATH,   "SOUL.md",   KNOT_PROMPT_SOUL_MAX },
    { KNOT_PROMPT_AGENTS_PATH, "AGENTS.md", KNOT_PROMPT_AGENTS_MAX },
    { KNOT_PROMPT_USER_PATH,   "USER.md",   KNOT_PROMPT_USER_MAX },
};

static bool g_policy_load[KNOT_PROMPT_POLICY_COUNT];
static uint8_t g_last_skipped;

/* Which row of `POLICY` names this path. `KNOT_PROMPT_POLICY_COUNT` answers "no
 * row", which is the same out-of-range value every index check already refuses. */
static uint8_t policy_index(const char *path)
{
    for (uint8_t i = 0; path && i < KNOT_PROMPT_POLICY_COUNT; i++) {
        if (strcmp(path, POLICY[i].path) == 0)
            return i;
    }

    return KNOT_PROMPT_POLICY_COUNT;
}

static const policy_file_t *policy_entry(const char *path)
{
    uint8_t i = policy_index(path);

    return i < KNOT_PROMPT_POLICY_COUNT ? &POLICY[i] : NULL;
}

uint16_t knot_prompt_cap_for_path(const char *path)
{
    const policy_file_t *p = policy_entry(path);

    return p ? p->cap : 0;
}

static uint16_t knot_prompt_file_bytes(const char *path)
{
    const policy_file_t *p = policy_entry(path);

    if (!p)
        return 0;

    knot_file_t *f = knot_file_open(path);

    if (!f)
        return 0;

    long size = knot_file_size(f);

    knot_file_close(f);

    return size > 0 && size <= (long)p->cap ? (uint16_t)size : 0;
}

/* The version a cached system message is checked against. It starts at 1 so a
 * zeroed cache (a fresh boot) never matches, and wraps only after sixty-five
 * thousand settles - a number a board does not reach. */
static uint16_t g_generation = 1u;

uint16_t knot_prompt_generation(void)
{
    return g_generation;
}

void knot_prompt_changed(void)
{
    g_generation++;
}

uint8_t knot_prompt_audit(void)
{
    uint8_t skipped = 0;
    uint16_t budget = KNOT_PROMPT_TOTAL_MAX;
    static char buf[KNOT_PROMPT_AGENTS_MAX] KNOT_EXT_RAM_BSS;

    for (uint8_t i = 0; i < KNOT_PROMPT_POLICY_COUNT; i++)
        g_policy_load[i] = false;

    for (uint8_t i = 0; i < KNOT_PROMPT_POLICY_COUNT; i++) {
        const policy_file_t *p = &POLICY[i];
        knot_file_t *f = knot_file_open(p->path);
        long size;

        if (!f)
            continue;

        size = knot_file_size(f);
        if (size <= 0) {
            knot_file_close(f);
            continue;
        }

        if (size > (long)p->cap) {
            knot_log(KNOT_LOG_WARN,
                     "prompt: %s is %ld B, past %u B cap; omitted",
                     p->name, size, (unsigned)p->cap);
            knot_file_close(f);
            skipped++;
            continue;
        }

        if (size > (long)sizeof buf) {
            knot_file_close(f);
            skipped++;
            continue;
        }

        if (knot_file_read(f, 0, buf, (size_t)size) != size) {
            knot_file_close(f);
            skipped++;
            continue;
        }

        knot_file_close(f);

        if (!knot_text_valid_utf8(buf, (size_t)size)) {
            knot_log(KNOT_LOG_WARN,
                     "prompt: %s is not valid UTF-8; omitted from requests",
                     p->name);
            skipped++;
            continue;
        }

        if ((uint16_t)size > budget) {
            knot_log(KNOT_LOG_WARN,
                     "prompt: %s is %ld B; %u B shared budget left; omitted",
                     p->name, size, (unsigned)budget);
            skipped++;
            continue;
        }

        g_policy_load[i] = true;
        budget = (uint16_t)(budget - (uint16_t)size);
    }

    g_last_skipped = skipped;
    knot_prompt_changed();
    return skipped;
}

int knot_prompt_status_format(char *out, size_t cap)
{
    return snprintf(out, cap, "soul %u B, agents %u B, user %u B; %u skipped",
                    (unsigned)knot_prompt_loaded_bytes(KNOT_PROMPT_SOUL_PATH),
                    (unsigned)knot_prompt_loaded_bytes(KNOT_PROMPT_AGENTS_PATH),
                    (unsigned)knot_prompt_loaded_bytes(KNOT_PROMPT_USER_PATH),
                    (unsigned)g_last_skipped);
}

bool knot_prompt_policy_loads(uint8_t index)
{
    return index < KNOT_PROMPT_POLICY_COUNT && g_policy_load[index];
}

uint16_t knot_prompt_loaded_bytes(const char *path)
{
    uint8_t i = policy_index(path);

    if (i >= KNOT_PROMPT_POLICY_COUNT || !g_policy_load[i])
        return 0;

    return knot_prompt_file_bytes(path);
}
