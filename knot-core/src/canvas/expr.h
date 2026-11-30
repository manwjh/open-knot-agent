#ifndef KNOT_EXPR_H
#define KNOT_EXPR_H

#include <stdbool.h>

/* Arithmetic over one variable, for a plot that needs a value at every sample:
 * `sin(3*t)+t^2`, `22*(cos(t)+t*sin(t))`.
 *
 * There is no tree and no allocation. The text is parsed again for every value,
 * which spends CPU the board has and saves the RAM it does not: the parse stack
 * is as deep as the parentheses, and that is the whole footprint.
 *
 * `float`, not fixed point. A plot has to survive a pole, and 1e30 is a number a
 * float holds and a Q15 word cannot; the overflow becomes `false` - no ink here -
 * which is exactly what an asymptote means to a plotter. */
typedef enum {
    KNOT_EXPR_OK = 0,      /* an expression: it parses, whatever it evaluates to */
    KNOT_EXPR_SYNTAX = 1,  /* not an expression at all: refuse, draw nothing */
    KNOT_EXPR_NAME = 2     /* it names something the engine does not have */
} knot_expr_verdict_t;

/* Does `text` read as an expression? Answered without regard to its value, so
 * `sqrt(t-5)` is accepted and only `sqrt(t` is refused. */
knot_expr_verdict_t knot_expr_check(const char *text);

/* The value at `var`. False when the expression has no value there: a negative
 * under `sqrt`, a zero under `log`, a pole. To a plot all three mean no ink. */
bool knot_expr_eval(const char *text, float var, float *out);

#endif
