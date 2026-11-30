#include "knot_internal.h"
#include "knot/seeds.h"

/* The fixed part of the system message: the board, the volume tree, how memory
 * behaves, and the shape of a turn.
 *
 * Source of truth is seeds/prompt/env.md in the repository; the build embeds it
 * and `knot_parts_settle()` copies it to prompt/env.md when bytes differ. The
 * request reads the file through `knot_ctx_file`, which escapes for JSON. */

uint16_t knot_env_len(void)
{
    return (uint16_t)knot_embed_env_len();
}

const char *knot_env_text(void)
{
    return knot_embed_env();
}
