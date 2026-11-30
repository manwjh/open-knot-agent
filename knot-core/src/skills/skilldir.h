#ifndef KNOT_SKILLDIR_H
#define KNOT_SKILLDIR_H

#include "knot/skill.h"

#include <stdbool.h>
#include <stddef.h>

/* The filesystem half of a skill: everything here touches a directory, so it lives
 * beside `fstool.c` rather than in the core, which the host suite links without
 * a filesystem. The root is the volume the last `knot_skills_scan` was given, so
 * one value decides where a skill is read from and where one is written. */

/* Lowercase letters, digits and single hyphens, at most 24 bytes. The name is a
 * path segment, so this is also the whole of the guard on where a write lands. */
bool knot_skill_name_ok(const char *name);

/* Read one skill and judge it against every limit. NO_FILE for a directory with
 * no `SKILL.md`, which is not an error. */
knot_skill_rc_t knot_skill_read(const char *name, knot_skill_t *out);

knot_skill_rc_t knot_skill_write(const char *name, const char *desc,
                                 const char *body, size_t len,
                                 knot_skill_origin_t origin);
knot_skill_rc_t knot_skill_append(const char *name, const char *body, size_t len);
knot_skill_rc_t knot_skill_remove(const char *name);

#endif
