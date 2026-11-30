#ifndef KNOT_SCREENTOOL_H
#define KNOT_SCREENTOOL_H

/* `KNOT_SCREEN_TOOL_SCHEMA` names a byte bound, so the header that states it
 * states where the number comes from: a reader outside this module expands the
 * same string without the module's own includes. */
#include "knot/config.h"
#include "knot/op.h"
#include "knot/tool.h"

#include <stddef.h>

/* The whiteboard, as one tool: `draw` composes and edits the picture, `stat`
 * reads it back, and `clear` empties it.
 *
 * The three are one workflow because drawing is what puts the picture in front,
 * so no model has to learn a verb before it can see what it drew, and a model
 * that edits reads `stat` first. `clear` empties the picture in place; leaving
 * the whiteboard is a page switch, not a verb of the drawing tool.
 *
 * The tool belongs to the canvas app: the core does not offer it to the agent,
 * and a build with no panel is never asked to draw on one. */
#define KNOT_SCREEN_TOOL_NAME    "screen"
#define KNOT_SCREEN_TOOL_SUMMARY \
    "Draw, read and clear the whiteboard picture; run shapes, charts, images " \
    "and timed edits."
/* The drawing contract travels with the tool because env.md only says that a
 * picture exists. Both axes are 0..1000; circles use the vertical scale. */
#define KNOT_SCREEN_TOOL_SCHEMA \
    "{\"type\":\"object\",\"properties\":{" \
    "\"op\":{\"type\":\"string\",\"enum\":[\"draw\",\"stat\",\"clear\"]," \
    "\"description\":\"clear empties the picture\"}," \
    "\"script\":{\"type\":\"string\",\"description\":\"';'-separated verbs; " \
    "x,y 0..1000, top-left. Square h=w*glass width/height; circle r is y-scaled. " \
    "Colours k w r g b y o p c n, #RGB or #RRGGBB. " \
    "rect x1,y1 x2,y2; circle cx,cy r; ellipse cx,cy rx,ry; line x1,y1 x2,y2; " \
    "arrow x1,y1 x2,y2 (shaft and head share one id); " \
    "dot x,y; tri p,p,p; poly p,p,p...; path x,y; to x,y; bend c1,c2,end (cubic); " \
    "close. path/to/bend/close outline any shape (a cat, a house, a face) as " \
    "points and curves, not only circles and boxes. " \
    "erase x1,y1 x2,y2; image name x1,y1 x2,y2 (camera=last look). " \
    "text x,y \\\"words\\\" [colour] [size 1..4] [wrap 0..1000] " \
    "(only words the user asked to write); " \
    "title \\\"words\\\"; label id \\\"words\\\". " \
    "chart bar|line x1,y1 x2,y2 3,5,9 (one id/colour; use rect for different " \
    "bar colours); curve t numeric_a,b x(t) y(t) [view x0,x1,y0,y1]. " \
    "fill id colour; stroke id colour [pen]; move id dx,dy; scale id pct; " \
    "animate id dx,dy ms; orbit id cx,cy rx,ry ms (closed circle/ellipse; " \
    "equal radii are round); del id; paper colour (paper is black unless " \
    "changed). " \
    "center id [x|y]; align id target left|right|top|bottom|center|middle; " \
    "place id target above|below|left|right [gap]. " \
    "stroke adds the border. fill with a colour other than the paper. " \
    "Use ids returned by draw. stat before edits. " \
    "Controls: clear, play, loop, stop, wait ms, show, hide. Start an unrelated " \
    "picture with clear; calls append otherwise. Draw shows; hide freezes. " \
    "After a successful draw, answer with words, not text on the board. " \
    "Example: clear; circle 500,500 100 w; stroke 1 k 2. " \
    "Curve example: curve t 0,6.283 10*cos(t) 10*sin(t) b 2.\"}," \
    "\"id\":{\"type\":\"integer\",\"description\":\"stat: box and vertices\"}}," \
    "\"required\":[\"op\"]}"

/* Room for one answer, terminator included; the core's per-call cap is larger. */
#define KNOT_SCREENTOOL_TEXT_MAX 512u

/* Answer one request into `out`. Split from the tool entry point so a suite can
 * read the answer without a cable to read it from. */
knot_tool_rc_t knot_screen_run(const char *args, size_t len, char *out, size_t cap,
                               size_t *used);

/* The verbs this tool answers, for `op_test`. */
const knot_op_t *knot_screentool_ops(size_t *count);

knot_tool_rc_t knot_screen_start(const knot_args_t *args, void *ctx);

/* The canvas app's own tool table: `screen` and nothing else. The core registers
 * this on the app table, so the agent never offers it and the canvas page does. */
const knot_tool_t *knot_canvas_tools(size_t *count);

#endif
