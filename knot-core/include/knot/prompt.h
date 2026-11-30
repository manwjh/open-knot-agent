#ifndef KNOT_PROMPT_H
#define KNOT_PROMPT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The three policy files under `prompt/`: caps, paths, and byte accounting.
 *
 * Assembly reads them by path (`knot_ctx_file`). These helpers enforce caps and
 * feed the boot line. The three files beside them (`env.md`, `skills.md`,
 * `tools.md`) are settled elsewhere.
 *
 * A file is read whole or skipped whole: half a rule reads as a rule, so one
 * byte past its cap names the file in a skip note rather than truncating it. The
 * three share one 8,192 B budget in assembly order, so a revision that does not
 * fit says so instead of vanishing. */

#define KNOT_PROMPT_TOOLS_PATH   "prompt/tools.md"

#define KNOT_PROMPT_SOUL_PATH    "prompt/SOUL.md"
#define KNOT_PROMPT_AGENTS_PATH  "prompt/AGENTS.md"
#define KNOT_PROMPT_USER_PATH    "prompt/USER.md"

#define KNOT_PROMPT_SOUL_MAX    2048u
/* The long page: the widest of the three, so the audit's read buffer is sized
 * to it. A full portrait still fits beside the shipped SOUL when this file is
 * at its cap: the audit, not the sum of the three caps, is the budget. */
#define KNOT_PROMPT_AGENTS_MAX  4096u
#define KNOT_PROMPT_USER_MAX    2048u
#define KNOT_PROMPT_TOTAL_MAX   8192u

/* The audit reads each file into one buffer sized to the widest cap, so the
 * widest cap has to be `AGENTS`: a SOUL or USER page that stays inside its own
 * cap must still fit that buffer. */
_Static_assert(KNOT_PROMPT_AGENTS_MAX >= KNOT_PROMPT_SOUL_MAX &&
                   KNOT_PROMPT_AGENTS_MAX >= KNOT_PROMPT_USER_MAX,
               "the widest policy cap must be AGENTS, the audit's read buffer");

#define KNOT_PROMPT_POLICY_COUNT 3u

/* The cap a policy path is held to, by name, or 0 when it is not one. */
uint16_t knot_prompt_cap_for_path(const char *path);

/* Bytes that count toward the prompt, or 0 when absent, empty, or past cap. */

/* Measure policy files and decide what the next request may load (whole or nothing). */
uint8_t knot_prompt_audit(void);

/* The prompt files' version. Bumped when the audit or the settle changes what a
 * system message would read, so a reader that cached those bytes can tell
 * whether they are still the files' own words. */
uint16_t knot_prompt_generation(void);

/* The settle's half of the same fact: called once the derived files have been
 * written (or found already right). */
void knot_prompt_changed(void);

bool knot_prompt_policy_loads(uint8_t index);

/* Bytes this file contributes after audit, or 0 when it will not load. */
uint16_t knot_prompt_loaded_bytes(const char *path);

int knot_prompt_status_format(char *out, size_t cap);

/* Refresh the derived files (`env.md`, `skills.md`, `tools.md`) from what the
 * volume now holds.
 *
 * The derived files are written when what they should say changes, so this is
 * what a reload owes a caller who just added a skill or a row: until it runs,
 * the next request still carries the roster from the last settle.
 *
 * The policy files are measured by `knot_prompt_audit()`, not here: two checks of
 * one file would count it twice and report it twice. */
void knot_parts_settle(void);

#endif
