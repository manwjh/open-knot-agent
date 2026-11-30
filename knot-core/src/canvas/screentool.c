#include "screentool.h"

#include "knot/op.h"

#include "knot/args.h"
#include "canvas/board.h"
#include "canvas/curve.h"
#include "knot/time.h"
#include "knot/view.h"
#include "voice/voice.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* A script is one argument, so this buffer holds any script that can arrive: the
 * core's per-call cap, which the refusal below names when it is passed. */
#define SCRIPT_LEN KNOT_ARGS_MAX

/* The words a model has to reach for, in one place: the absent-op and the
 * unknown-op refusals say the same names. */
/* One line of answer, and the flag that says whether it is a refusal. A refusal
 * is text before it is a failure: a failed call that says nothing reads as
 * success to a model, which then believes it drew something. */
/* The picture's state, as the same line `stat` returns. `id` names one shape when
 * the model is about to edit it and wants its vertices first. */
static knot_tool_rc_t state(char *out, size_t cap, size_t *used, const char *args,
                            size_t len)
{
    long id = 0;
    size_t n;

    /* A negative or absurd id is not a key: the scene answers "no shape" for
     * anything it cannot find, and a wrap to a huge unsigned would be a lie. */
    if (knot_arg_int(args, len, "id", &id) != KNOT_ARG_OK || id < 0 || id > 255) {
        id = 0;
    }
    knot_canvas_board_stat(knot_time_mono_ms(), (unsigned)id, out, cap);

    n = strlen(out);
    if (n + 1 < cap) {
        out[n++] = '\n';
        out[n] = '\0';
    }
    *used = n;
    return KNOT_TOOL_DONE;
}

/* Append to a line and stop at the end rather than run past it: four chained
 * `snprintf` calls with `cap - at` in them underflow the moment one is long. */
static size_t more(char *line, size_t cap, size_t at, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (at >= cap) {
        return cap - 1;
    }
    va_start(ap, fmt);
    n = vsnprintf(line + at, cap - at, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return at;
    }
    at += (size_t)n;
    return at < cap ? at : cap - 1;
}

/* Two decimals without a float conversion in the printf: every word the board
 * answers with goes through the same integer conversions. */
static void decimals(char *buf, size_t cap, float v)
{
    const bool negative = v < 0.0f;
    long whole, frac;

    if (!(fabsf(v) < 1e6f)) {
        snprintf(buf, cap, "%shuge", negative ? "-" : "");
        return;
    }
    whole = (long)fabsf(v);
    frac = (long)((fabsf(v) - (float)whole) * 100.0f + 0.5f);
    if (frac > 99) {
        frac -= 100;
        whole++;
    }
    snprintf(buf, cap, "%s%ld.%02ld", negative ? "-" : "", whole, frac);
}

/* Where the picture actually ended up, when the scene believes it is in front.
 * The scene answers what was asked of it; only the panel knows whether a picture
 * is on the glass. A model told "in front" while the glass shows its text face
 * keeps editing a picture nobody can see, and has no way to find out - so the
 * panel's own reading is the one that goes out. */
static size_t say_glass(char *out, size_t cap, size_t at)
{
    char why[128];

    if (!knot_canvas_board_shown() ||
        knot_view_canvas_on_glass(why, sizeof why) == 0)
        return at;

    return more(out, cap, at, "but nothing is on the glass: %s\n", why);
}

/* What the call did, in the few words that let the model trust its own picture:
 * how many entries landed, which ids it may now edit, and how many the replay has
 * already dropped. Without the ids an edit to the wrong shape is accepted in
 * silence; without the count a full table looks like a drawing. */
static size_t say_answer(char *out, size_t cap, const knot_scene_answer_t *a)
{
    /* Every clause is a small number, so this holds the longest answer there is:
     * the counts, the id range, the drops, the standing shapes and the layer,
     * with room to spare so the last clause is never the one dropped. */
    char line[128];
    const size_t line_cap = sizeof line;
    size_t at = 0;
    int n;

    at = more(line, line_cap, at, "queued %d", a->queued);
    if (a->total == 1) {
        at = more(line, line_cap, at, ", id %u", (unsigned)a->id[0]);
    } else if (a->total > 1 && a->total <= a->ids &&
               a->id[a->ids - 1] - a->id[0] + 1 == a->total) {
        /* Every id is in the list and they run without a gap, which is the shape
         * an ordinary script produces. */
        at = more(line, line_cap, at, ", ids %u-%u", (unsigned)a->id[0],
                  (unsigned)a->id[a->ids - 1]);
    } else if (a->total > 1) {
        /* Too many to name, or a set dug out of holes left by `del`: the count and
         * the first id are what the model can act on. */
        at = more(line, line_cap, at, ", %u ids from %u", (unsigned)a->total,
                  (unsigned)a->id[0]);
    }
    if (a->lost) {
        at = more(line, line_cap, at, ", %u dropped", (unsigned)a->lost);
    }
    at = more(line, line_cap, at, ", %u on the board%s", (unsigned)a->standing,
              a->shown ? ", in front" : ", behind");
    if (a->orbits) {
        at = more(line, line_cap, at, ", %u orbiting, %s", (unsigned)a->orbits,
                  a->running ? "running" : "stopped");
    }
    n = snprintf(out, cap, "%s\n", line);
    return n > 0 && (size_t)n < cap ? (size_t)n : cap - 1;
}

/* What a `curve` became: the vertices it took, the strokes it turned into, and -
 * the part a model cannot guess - the window it chose when none was given, so a
 * plot ruined by a pole can be corrected on the next call. */
static size_t say_curve(char *out, size_t cap, size_t at, const knot_curve_facts_t *c)
{
    char x0[16], x1[16], y0[16], y1[16];

    if (c->curves == 0 || at >= cap) {
        return at;
    }
    at = more(out, cap, at, "curve %d pts, %d stroke%s", c->points, c->strokes,
              c->strokes == 1 ? "" : "s");
    if (c->curves > 1) {
        at = more(out, cap, at, ", %d curves", c->curves);
    }
    if (c->cut) {
        return more(out, cap, at, ", cut at its limit: narrow the range\n");
    }
    decimals(x0, sizeof x0, c->xmin);
    decimals(x1, sizeof x1, c->xmax);
    decimals(y0, sizeof y0, c->ymin);
    decimals(y1, sizeof y1, c->ymax);
    return more(out, cap, at, ", x %s..%s y %s..%s\n", x0, x1, y0, y1);
}

/* One script's path: install the sampler, take the answer and the curve facts,
 * say what landed, and read back whether the panel actually shows it. `draw` is
 * the caller; the helper keeps the answer and the glass reading in one place. */
static knot_tool_rc_t run_script(const char *script, char *out, size_t cap,
                                 size_t *used)
{
    knot_scene_answer_t answer;
    knot_curve_facts_t facts;
    char why[128];
    int queued;

    /* The scene has no expressions and no floating point, so the sampler is
     * installed here, where the tool layer that owns both lives. It is one
     * pointer, set before every call: a build that never draws never needs it,
     * and a script without a `curve` in it never reaches it. */
    knot_scene_plot(&knot_curve_plot);

    queued = knot_canvas_board_script(script, knot_time_mono_ms(), &answer, why,
                                      sizeof why);
    /* Read and cleared whether the script landed or not, so a refused curve does
     * not report itself again beside the next one. */
    knot_curve_take(&facts);
    if (queued < 0)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED, "%s\n", why);

    size_t at;

    if (queued > 0) {
        at = say_answer(out, cap, &answer);
        at = say_curve(out, cap, at, &facts);
        if (!answer.lost) {
            at = more(out, cap, at, "Drawing accepted; answer the user now.\n");
        }
    } else {
        /* `play`, `stop`, `loop`, `show`, `hide` and `wait` are directions for the
         * player, not part of the picture, so the log did not grow. */
        knot_reply(out, cap, used, KNOT_TOOL_DONE, "ran the control verbs\n");
        at = *used;
    }

    /* A script that drew is the caller taking the glass: if a camera preview was
     * up, a later answer token must not take this picture down. The picture is
     * the answer, so a sentence already on its way to the speaker stops. */
    knot_view_canvas_keep();
    if (knot_view_picture_front())
        knot_voice_interrupt();

    *used = say_glass(out, cap, at);
    return KNOT_TOOL_DONE;
}

static knot_tool_rc_t draw(char *out, size_t cap, size_t *used, const char *args,
                           size_t len)
{
    static char script[SCRIPT_LEN];

    switch (knot_arg_text(args, len, "script", script, sizeof script)) {
    case KNOT_ARG_ABSENT:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "draw needs a script: commands separated by ';'\n");
    case KNOT_ARG_LONG:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "that script is over %u bytes; split it across calls\n",
                           (unsigned)SCRIPT_LEN - 1);
    case KNOT_ARG_OK:
        break;
    }

    return run_script(script, out, cap, used);
}

/* Empty the picture without moving the layer: `clear` starts a new picture. The
 * answer states the layer after the reset, because a blank whiteboard in front
 * and one behind look the same in a shape count. */
static knot_tool_rc_t clear_picture(char *out, size_t cap, size_t *used,
                                    const char *args, size_t len)
{
    knot_scene_answer_t answer;
    char why[128];
    char state[64];
    int queued;

    (void)args;
    (void)len;

    queued = knot_canvas_board_script("clear", knot_time_mono_ms(), &answer, why,
                                      sizeof why);
    if (queued < 0)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED, "%s\n", why);

    knot_view_canvas_keep();
    knot_view_describe(state, sizeof state);
    return knot_reply(out, cap, used, KNOT_TOOL_DONE, "cleared; %s\n", state);
}

/* The verbs, in the order a refusal reads them. Every one is offered to a
 * model: the panel has no instrument a person drives and a model must not. */
static const knot_op_t OPS[] = {
    { "draw",  draw,          true },
    { "stat",  state,         true },
    { "clear", clear_picture, true },
    { NULL,    NULL,          false }
};

knot_tool_rc_t knot_screen_run(const char *args, size_t len, char *out, size_t cap,
                               size_t *used)
{
    *used = 0;
    out[0] = '\0';

    return knot_op_dispatch(OPS, args, len, out, cap, used);
}

const knot_op_t *knot_screentool_ops(size_t *count)
{
    if (count)
        *count = sizeof OPS / sizeof OPS[0] - 1u;

    return OPS;
}

knot_tool_rc_t knot_screen_start(const knot_args_t *args, void *ctx)
{
    char out[KNOT_SCREENTOOL_TEXT_MAX];
    size_t used = 0;

    (void)ctx;

    knot_tool_rc_t rc = knot_screen_run(args ? args->json : NULL,
                                        args ? args->len : 0, out, sizeof out,
                                        &used);

    if (used > 0)
        knot_tool_emit(out, used);
    return rc;
}

/* The canvas app's table. One row, stated here rather than beside the core's
 * shared rows: `screen` belongs to the canvas page, so it is the canvas that
 * declares it and the core that registers it on the app table, where the agent
 * never offers it. The row is gated on KNOT_CAP_PANEL, so a build with no
 * screen registers a table whose one row the registry drops. */
static const knot_tool_t CANVAS_TOOLS[] = {
    {
        .name = KNOT_SCREEN_TOOL_NAME,
        .summary = KNOT_SCREEN_TOOL_SUMMARY,
        .schema = KNOT_SCREEN_TOOL_SCHEMA,
        .caps = KNOT_CAP_PANEL,
        .start = knot_screen_start,
    },
};

const knot_tool_t *knot_canvas_tools(size_t *count)
{
    if (count)
        *count = sizeof CANVAS_TOOLS / sizeof CANVAS_TOOLS[0];
    return CANVAS_TOOLS;
}
