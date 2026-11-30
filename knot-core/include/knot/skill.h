#ifndef KNOT_SKILL_H
#define KNOT_SKILL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/config.h"

/* A skill is a directory on internal flash holding `SKILL.md`. The roster keeps
 * one entry per skill — what the frontmatter said, and how big the two things the
 * limits care about are. The body stays on flash and is read with the file
 * tool when a turn needs it, because a tool exchange lives for one turn. */

typedef enum {
    KNOT_SKILL_OK = 0,
    KNOT_SKILL_NO_FILE,        /* no SKILL.md: the directory is not a skill */
    KNOT_SKILL_NO_DESC,        /* nothing to route on, so the model never sees it */
    KNOT_SKILL_BAD_NAME,       /* not a path segment the rules allow */
    KNOT_SKILL_TOO_LARGE,      /* SKILL.md past the cap */
    KNOT_SKILL_DIR_TOO_LARGE,  /* the directory past the cap */
    KNOT_SKILL_FULL,           /* the roster is full */
    KNOT_SKILL_IO,             /* the volume refused a read or a write */
    KNOT_SKILL_NOT_FOUND       /* a mutation named a skill that is not there */
} knot_skill_rc_t;

typedef enum {
    KNOT_ORIGIN_UNKNOWN = 0,
    KNOT_ORIGIN_MODEL,
    KNOT_ORIGIN_PERSON
} knot_skill_origin_t;

typedef struct {
    char     name[KNOT_SKILL_NAME_MAX + 1];
    /* Three bytes for an ellipsis and one for the terminator. */
    char     desc[KNOT_SKILL_DESC_MAX + 4];
    uint8_t  origin;
    uint16_t body;      /* SKILL.md bytes */
} knot_skill_t;

/* The reason in words, for a log line and for the answer a refusal carries. */
const char *knot_skill_rc_text(knot_skill_rc_t rc);

/* Replace the roster with what `<root>/skills` holds, and remember `root` for
 * the next scan and for a mutation. NULL, or a volume with no directory, leaves
 * the roster empty and is not an error: an empty roster is an ordinary state. */
uint8_t knot_skills_scan(const char *root);

/* The same walk, with the root the last scan was given. */
uint8_t knot_skills_rescan(void);

size_t knot_skills_count(void);
const knot_skill_t *knot_skills_get(size_t i);

/* The roster as the prompt carries it: the header the build ships, one line per
 * skill, then one line per skip. An empty roster still renders, with one line
 * saying none are live - a prompt that points at this file and finds it blank is
 * an invitation to invent entries. Zero only for a zero-length buffer. */
size_t knot_skills_render(char *out, size_t cap);

/* The skip notes alone, for `list`: what the walk refused and why. */
size_t knot_skills_skip_notes(char *out, size_t cap);

#endif
