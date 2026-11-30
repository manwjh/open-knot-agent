#ifndef KNOT_SEEDS_H
#define KNOT_SEEDS_H

#include <stddef.h>

/* Policy bytes embedded at build from seeds/prompt/ (`SOUL.md`, `AGENTS.md`,
 * `USER.md`). Copied to flash under `prompt/` when missing, empty, or past the
 * cap that keeps the file in a request. `USER.md` may be zero bytes. */
typedef struct {
    const char *path;
    const char *bytes;
    size_t len;
} knot_prompt_seed_t;

extern const knot_prompt_seed_t knot_prompt_seeds[];
extern const size_t knot_prompt_seed_count;

/* A skill embedded at build from seeds/skills/ (`contacts/SKILL.md` and
 * friends). Copied to flash under `skills/` when missing or past the cap, so a
 * board ships with the rules it was built with and a person who edits them
 * keeps the edit across reboots. The directory is named separately because the
 * file's parent must exist before the file is written. */
typedef struct {
    const char *path;    /* `skills/contacts/SKILL.md` */
    const char *dir;     /* `skills/contacts` */
    const char *bytes;
    size_t len;
} knot_skill_seed_t;

extern const knot_skill_seed_t knot_skill_seeds[];
extern const size_t knot_skill_seed_count;

/* Firmware text embedded from seeds/prompt/; settled onto flash when bytes differ. */
const char *knot_embed_env(void);
size_t knot_embed_env_len(void);

/* First lines of prompt/skills.md before roster entries are appended. */
const char *knot_embed_skills_header(void);
size_t knot_embed_skills_header_len(void);

/* Markdown before the JSON tool table in prompt/tools.md; not sent on the wire. */
const char *knot_embed_tools_header(void);
size_t knot_embed_tools_header_len(void);

#endif
