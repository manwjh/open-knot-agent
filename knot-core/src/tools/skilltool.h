#ifndef KNOT_SKILLTOOL_H
#define KNOT_SKILLTOOL_H

#include "knot/tool.h"

#include <stdbool.h>
#include <stddef.h>

/* Skill management, as one tool. The tool owns the frontmatter — a model asked
 * to assemble YAML gets the fence or the key wrong often enough that the failure
 * looks like the skill's fault — and every write is read back before it is
 * answered, so "wrote it" means "the roster now carries it". */
#define KNOT_SKILL_TOOL_NAME    "skill"
#define KNOT_SKILL_TOOL_SUMMARY \
    "Skills on internal flash: list names them; write, append and rm keep a " \
    "procedure the person asked for up to date."

#define KNOT_SKILL_TOOL_SCHEMA \
    "{\"type\":\"object\",\"properties\":{" \
    "\"op\":{\"type\":\"string\"," \
    "\"enum\":[\"list\",\"write\",\"append\",\"rm\"]}," \
    "\"name\":{\"type\":\"string\",\"description\":\"a-z0-9-, at most 24 bytes\"}," \
    "\"description\":{\"type\":\"string\",\"description\":\"write: the one line " \
    "the roster shows\"}," \
    "\"text\":{\"type\":\"string\",\"description\":\"write/append: body bytes\"}}," \
    "\"required\":[\"op\"]}"

knot_tool_rc_t knot_skill_start(const knot_args_t *args, void *ctx);

#endif
