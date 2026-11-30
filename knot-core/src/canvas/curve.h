#ifndef KNOT_CURVE_H
#define KNOT_CURVE_H

#include <stddef.h>

#include "canvas/scene.h"

/* `curve` is a compiler feature, not an opcode. An expression is to a polyline
 * what `#RGB` is to RGB565: it is sampled where the model's text is compiled, and
 * the log goes on holding vertices only - so replay, its determinism and its zero
 * allocation are untouched.
 *
 * The sampler is handed to the scene as a hook because the scene has neither
 * expressions nor floating point: the tool layer owns both, and the scene owns
 * the order the entries land in.
 *
 * A pole, a `sqrt` of a negative and a `log` of zero are all "no ink here": the
 * sampling breaks the stroke and starts another, which costs one shape slot per
 * visible piece rather than a heuristic per verb. */
typedef struct {
    int   curves;                        /* `curve` commands sampled */
    int   points;                        /* vertices they asked the pool for */
    int   strokes;                       /* pieces they turned into */
    int   cut;                           /* pieces lost to a limit */
    float xmin, xmax, ymin, ymax;        /* the window, chosen or given */
} knot_curve_facts_t;

/* The vertex pool is 128 for every shape on the canvas, and the table is 48
 * slots: a curve that took all of either would leave the next shape nowhere. A
 * `tan` beside its pole is two or three pieces; six is every visible branch a
 * script is likely to ask for. */
#define KNOT_CURVE_POINTS  110
#define KNOT_CURVE_STROKES 6

/* Hand this to `knot_scene_plot` before compiling a script with a `curve` in it. */
extern const knot_plot_t knot_curve_plot;

/* What the sampler did since the last take, and then nothing: the caller reads it
 * once, after the script it compiled, whether that script succeeded or not. */
void knot_curve_take(knot_curve_facts_t *out);

#endif
