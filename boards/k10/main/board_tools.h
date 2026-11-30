#ifndef BOARD_TOOLS_H
#define BOARD_TOOLS_H

#include "knot/tool.h"

#include <stddef.h>

/* The tools this board offers. Small on purpose: every one of them costs its
 * schema on every request, and a tool the board cannot run must not be there. */
const knot_tool_t *knot_board_tools(size_t *count);

#endif
