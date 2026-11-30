#ifndef KNOT_METATOOL_H
#define KNOT_METATOOL_H

#include "knot/tool.h"

/* The one row a request always carries beside the shared vocabulary: without it
 * a table wider than one request has no way back, because a model cannot call a
 * tool whose schema it has never seen. With it, the long tail costs one round
 * trip when it is first reached for, and nothing on the turns that do not. */
#define KNOT_META_TOOL_NAME "tool"
#define KNOT_META_TOOL_SUMMARY \
    "List this board's tools, or read one tool's schema by name."
#define KNOT_META_TOOL_SCHEMA \
    "{\"type\":\"object\",\"properties\":{\"name\":{\"type\":\"string\"," \
    "\"description\":\"a tool name; leave it out to list them\"}}}"

knot_tool_rc_t knot_meta_start(const knot_args_t *args, void *ctx);

#endif
