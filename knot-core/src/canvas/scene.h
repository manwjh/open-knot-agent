#ifndef KNOT_CANVAS_SCENE_H
#define KNOT_CANVAS_SCENE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "canvas.h"

/* A scene is a script, and the picture is the script replayed.
 *
 * The log is the only thing a call writes. The shape table is what replaying the
 * log up to `elapsed` produces, so rewinding is "empty the table, replay", which
 * is why `loop` needs no shadow copy. Every entry carries the time it comes due,
 * so a delay is a number and never a sleep: the model's turn ends while the
 * board is still drawing.
 *
 * The log is also what the model reads back, through `knot_scene_stat`: one
 * shape in full, or the table of them. A person looking at the panel and a model
 * reading the answer are therefore looking at one thing, which is the whole
 * reason the entries are calls rather than vertices.
 */
/* The picture's whole log, in entries. A cubic `bend` bakes into sixteen `to`
 * entries, so a few curved strokes spent the old 64 quickly: a cat's outline is
 * four bends, which is sixty-five entries, and the model then retried against
 * the full log for a turn that never finished. 256 leaves room for a page of
 * curves without touching the shape table. */
#define KNOT_CANVAS_OPS 256

/* One command's own arguments, kept on the stack: a `poly` this wide, or one
 * batch of a `curve`'s samples. The whole picture holds KNOT_CANVAS_POINTS, but
 * no single command needs that many on the loop's stack at once. */
#define KNOT_CANVAS_ARG_POINTS 256

/* Model units, both axes, origin top-left. A coordinate is scaled into the
 * canvas, not stored in it, so a script means the same thing on any panel. */
#define KNOT_CANVAS_UNITS 1000

/* One entry carries up to three points, optional timing and the words that a
 * generator cannot repeat from them. */
typedef enum {
    KNOT_OP_NONE = 0,
    KNOT_OP_RECT,
    KNOT_OP_CIRCLE,
    KNOT_OP_ELLIPSE,
    KNOT_OP_POLY,
    KNOT_OP_LINE,
    /* A path is a line that opens with one point and grows by `to`, so a curve
     * costs one shape and one id however many samples it has. */
    KNOT_OP_PATH,
    KNOT_OP_TO,
    KNOT_OP_DOT,
    KNOT_OP_FILL,
    KNOT_OP_MOVE,
    KNOT_OP_SCALE,
    KNOT_OP_DEL,
    KNOT_OP_ERASE,
    KNOT_OP_PAPER,
    /* A curve's samples, taken once by the tool layer because floating point
     * lives there, and kept in the bake pool so a replay needs no float at all. */
    KNOT_OP_CURVE,
    /* A chart keeps its numbers, not its bars: the ink is rebuilt from them at
     * replay with integer arithmetic, and the prompt gets the numbers back. */
    KNOT_OP_CHART,
    KNOT_OP_TEXT,
    /* A named image surface, by registry index, in a rectangle. The pixels are
     * not in the log: the name resolves to a pointer, and a replay re-samples
     * whatever the caller last published under it. */
    KNOT_OP_IMAGE,
    KNOT_OP_LABEL,
    KNOT_OP_TITLE,
    KNOT_OP_CLOSE,
    KNOT_OP_STROKE,
    KNOT_OP_POSITION,
    KNOT_OP_ORBIT
} knot_verb_t;

#define KNOT_OP_PIXELS 0x80u

typedef struct {
    uint16_t due;      /* 10 ms units from the start; 655 s of storyboard */
    uint16_t period;   /* an orbit's period in 10 ms units */
    uint8_t  verb;     /* knot_verb_t */
    uint8_t  target;   /* the id to edit, or the id a creating verb issues */
    uint8_t  pen;      /* stroke width in pixels */
    uint8_t  flags;    /* shape flags; KNOT_OP_PIXELS on generated move deltas */
    uint16_t colour;
    int16_t  p[6];     /* model units, or pixels when KNOT_OP_PIXELS is set */
    uint16_t text;     /* words in the pool: a caption, a name, a chart's data */
    uint16_t first;    /* first baked point this entry owns, when it owns any */
    uint16_t count;    /* baked points owned */
} knot_canvop_t;

typedef struct {
    knot_canvop_t op[KNOT_CANVAS_OPS];
    /* A generator's output, kept beside the log so that replaying a curve costs
     * a copy and no expression evaluation. It is the canvas's own vertex pool in
     * size, because a picture can hold no more ink either way. */
    knot_point_t  bake[KNOT_CANVAS_POINTS];
    uint16_t count;
    uint16_t cursor;    /* how many entries have been applied */
    uint16_t baked;     /* bake pool entries in use */
    uint32_t t0;        /* when this run of the clock started */
    uint32_t base;      /* time banked by earlier runs, so a pause can resume */
    uint8_t  running;
    uint8_t  loop;
    uint8_t  lost;      /* entries that found no room at replay time */
    uint8_t  ids;       /* the last id issued; ids are allocated, never reused */
    uint8_t  path;      /* the id a bare `to` extends; 0 when no path is open */
    uint8_t  shown;     /* in front of the panel rather than behind it */
    uint8_t  issued[32];/* one bit per id, for the answers `fill` and `move` need */
    knot_canvas_t canvas;
} knot_scene_t;

/* What one call did, for the answer the model reads. A script can half-succeed —
 * a full shape table drops entries rather than refusing them — so the count
 * alone is not the whole truth, and an id the model guessed wrong is accepted
 * silently by every edit verb. Both are answered here. */
typedef struct {
    int     queued;     /* entries the call appended */
    uint16_t lost;      /* entries dropped for want of room, as of this call */
    uint8_t standing;   /* shapes on the board now, holes left by `del` aside */
    uint8_t total;      /* ids the call issued, counted even past `id` */
    uint8_t ids;        /* how many of them fit in `id` */
    uint8_t id[8];      /* the low ids, in order, for the answer to name */
    /* Where the picture ended up. Drawing brings it in front of the panel, so
     * the answer has to say so: a model that was told only "1 on the board" had
     * no way to know whether anything was on the glass. */
    uint8_t shown;
    uint8_t orbits;     /* shapes with an active native closed orbit */
    uint8_t running;    /* the scene clock is running after this call */
} knot_scene_answer_t;

/* Where a `curve`'s ink comes from. The scene has no floating point and no
 * expression grammar, and it must not grow either: the tool layer samples, and
 * the scene bakes what comes back into its own pool, in command order, so a
 * delay before a curve still lands before it.
 *
 * `begin` is handed the text after the verb up to the next `;`, once per curve,
 * plus the scene's contrasting ink for a curve with no explicit colour.
 * `next` then answers each stroke in turn, in model units, with its colour and
 * pen; 0 means the curve is finished, -1 a refusal already written to `why`. */
typedef struct {
    bool (*begin)(const char *args, uint16_t default_colour, char *why, size_t cap);
    int  (*next)(knot_point_t *pts, int cap, uint16_t *colour, uint8_t *pen);
} knot_plot_t;

/* Unset means "this build cannot draw a curve", and `curve` is refused with that
 * sentence rather than half-drawn. */
void knot_scene_plot(const knot_plot_t *plot);

/* A colour token: a palette letter, `#RGB` or `#RRGGBB`. Shared with the tool
 * layer so a sampler reading a script's tail and the compiler reading a script's
 * arguments cannot disagree about what `r` means. */
bool knot_scene_colour(const char *token, uint16_t *out);

/* The letter a pixel value came from, or NULL when it is not one of the ten. */

/* Empty scene: black paper, no log, no shapes, no words. */
void knot_scene_reset(knot_scene_t *s);

/* Compile `text` and append it. Drawing verbs and `fill`/`move`/`scale`/`to` go
 * into the log; `play`, `stop`, `loop`, `wait`, `show`, `hide` and `clear` act
 * now.
 *
 * Returns the number of entries appended, or -1 with `why` holding one sentence
 * the model can act on. Validation happens here, while the model is still in the
 * conversation: a refusal at replay time is invisible to everyone. A refusal
 * restores the complete pre-call scene — entries, shapes, ids, clock, visibility
 * and active orbits — so a rejected script cannot erase or damage a good picture.
 *
 * `answer`, when given, also reports the ids the call issued and anything the
 * replay has already dropped, which is what makes a half-successful script
 * visible in the tool's own answer rather than only in `stat`.
 *
 * Ids are issued here rather than at replay, so `rect ...; fill 1 r` in one call
 * is legal and a reference to an id that never existed is still refused. */
int knot_scene_script(knot_scene_t *s, const char *text, uint32_t now_ms,
                      knot_scene_answer_t *answer, char *why, size_t cap);

/* Put an image surface on the current canvas, in pixels, at once. If a shape
 * with the same registry index is already standing, it is moved and re-sized
 * instead of a new one being created, so a camera that looks fifty times does
 * not fill the shape table. Answers the id, or -1 when the scene has no room. */
int knot_scene_image(knot_scene_t *s, int index, int x, int y, int w, int h,
                     uint32_t now_ms);

/* Apply every entry whose due time has passed. Called from the paint loop, once
 * per frame, on the task that owns the panel. */
void knot_scene_step(knot_scene_t *s, uint32_t now_ms);

/* The head of `stat`, without the per-shape list: the shape count, both tables'
 * fill, the clock, the layer, the paper and any drops. Emitted alone by the
 * canvas's handback so the agent learns what was drawn without the fragile `;`
 * separator that only the full listing needs. Returns the bytes written. */
size_t knot_scene_summary(const knot_scene_t *s, uint32_t now_ms, char *out,
                          size_t cap);

/* One line: the log's fill, the clock, the paper and every shape by id. With
 * `id` non-zero it names that one shape instead, with its vertices — the answer
 * to "what is actually there" for a picture the model means to edit. Truncates
 * rather than overrunning, because it is emitted as tool output. */
void knot_scene_stat(const knot_scene_t *s, uint32_t now_ms, unsigned id, char *out,
                     size_t cap);

/* Milliseconds since the clock started, frozen while stopped. */
uint32_t knot_scene_elapsed(const knot_scene_t *s, uint32_t now_ms);

/* Whether the picture is in front of the panel or behind it. A hidden canvas
 * keeps its log and its clock: `step` is simply not called, so nothing animates
 * and nothing costs bus.
 *
 * Drawing puts it in front, because a picture queued behind the panel is a
 * picture nobody sees and the model had to know a verb to avoid that. A script
 * that ends in `hide`, or the person's own key, puts it back. */
bool knot_scene_shown(const knot_scene_t *s);
void knot_scene_show(knot_scene_t *s, bool on);

/* Whether anything is drawn, whether or not the panel is showing it. A picture
 * taken behind the panel is still a picture: this is the fact a person and a
 * model both need before asking for the glass. */
bool knot_scene_drawn(const knot_scene_t *s);

/* Whether the replay is due but has not landed: a timed entry whose moment passed
 * and is still waiting behind the one before it. The one failure a person cannot
 * see, because the panel looks like a picture. */
bool knot_scene_late(const knot_scene_t *s, uint32_t now_ms);

#endif
