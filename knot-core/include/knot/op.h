#ifndef KNOT_OP_H
#define KNOT_OP_H

#include <stdbool.h>
#include <stddef.h>

#include "knot/tool.h"

/* A tool's `op` verbs, as a table.
 *
 * A row is a name a model can write and the one function that answers it. The
 * table is what makes the three things that used to drift agree: the enum in a
 * tool's schema (what the model may say), the chain of `strcmp` that dispatches
 * (what the board accepts), and the sentence a refusal prints (what the model is
 * told after it guessed wrong). Before this file those were three lists in two
 * files, and `voice` shipped with eight verbs in its enum and thirteen in its
 * chain - so `say` and `asr` existed and the model could not see them.
 *
 * A table is terminated by a row whose `name` is NULL. Every function in one
 * table takes the same arguments object, because the ops of one tool are chosen
 * by that object and nothing else.
 *
 * A family whose ops share a parse phase is not a table. `fs` reads a path,
 * settles the card, decodes the text and decides `writing` before it knows which
 * op runs; that preamble would have to be repeated in every row or handed to
 * each one, and the chain it has now says it once. `op_test` holds the boundary:
 * a tool that takes this table must also list every row in its schema. */

typedef knot_tool_rc_t (*knot_op_fn)(char *out, size_t cap, size_t *used,
                                     const char *args, size_t len);

typedef struct {
    const char *name;
    knot_op_fn  run;
    /* Whether the tool's schema offers this verb to a model. A console-only row
     * is still dispatched - `meter`, `stream` and `wavinfo` are instruments a
     * person drives from the cable - but it is not named in the enum, so it
     * costs the prompt nothing and the model never has to choose around it. */
    bool model;
} knot_op_t;

/* The row `name` carries, or NULL. */
const knot_op_t *knot_op_find(const knot_op_t *ops, const char *name);

/* Run the row `op` names, with the refusals this project already speaks: no
 * `op` at all, an `op` too long to be a name, and a name no row carries. Each
 * refusal names every op the table offers, because a model that guessed wrong is
 * one sentence away from guessing right. */
knot_tool_rc_t knot_op_run(const knot_op_t *ops, const char *op,
                           char *out, size_t cap, size_t *used,
                           const char *args, size_t len);

/* Read `op` out of `args` and run that row: the whole dispatch of a tool whose
 * ops are independent. */
knot_tool_rc_t knot_op_dispatch(const knot_op_t *ops, const char *args, size_t len,
                                char *out, size_t cap, size_t *used);

/* The names as one sentence, `a, b or c`, truncated at a whole name rather than
 * inside one. Zero only for an empty table or a zero-length buffer. */
size_t knot_op_names(const knot_op_t *ops, char *out, size_t cap);

#endif
