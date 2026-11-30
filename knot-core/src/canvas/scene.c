/* Compiling a script, and replaying it as the clock passes each entry.
 *
 * Two halves that never share a decision. The compiler turns text into entries
 * and refuses anything it cannot express, while the model is still in the
 * conversation. The replayer walks entries when they come due and touches only
 * the shape table. Between them sits the log, which is the picture: the table can
 * be thrown away and rebuilt, and `loop` does exactly that.
 *
 * The log is also what the model is handed back before its next call. That is why
 * the entries are calls (`chart bar ... 12,15,9`) rather than the ink they
 * produced: a model reading vertices could not tell a sine from a polyline, and
 * could not add a second series to the first one's axes.
 */
#include "scene.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

/* The ten names are one byte on the wire and cannot be misspelled into a
 * plausible wrong colour. The values avoid pure primaries where a shade reads
 * better after the panel drops two or three bits. */
typedef struct {
    char     name;
    uint32_t rgb;
} palette_t;

static const palette_t PALETTE[] = {
    { 'k', 0x000000 }, { 'w', 0xFFFFFF }, { 'r', 0xFF0000 }, { 'g', 0x00B000 },
    { 'b', 0x0040FF }, { 'y', 0xFFD000 }, { 'o', 0xFF7000 }, { 'p', 0x9000D0 },
    { 'c', 0x00C8D0 }, { 'n', 0x8B4A1E },
};

/* The sampler the tool layer installs, so a `curve` can become vertices. */
static const knot_plot_t *g_plot;
static uint32_t g_version;

static void changed(knot_canvas_t *c)
{
    g_version++;
    if (!g_version) {
        g_version++;
    }
    c->version = g_version;
}

void knot_scene_plot(const knot_plot_t *plot)
{
    g_plot = plot;
}

static uint16_t rgb565(uint32_t rgb)
{
    return (uint16_t)((((rgb >> 16) & 0xFFu) >> 3) << 11 |
                      (((rgb >> 8) & 0xFFu) >> 2) << 5 | ((rgb & 0xFFu) >> 3));
}

/* An omitted colour means visible ink, not necessarily white. Look through the
 * log as well as the rendered paper so `paper w; circle ...` picks black before
 * the new paper has been replayed. */
static uint16_t default_ink(const knot_scene_t *s)
{
    uint16_t paper = s->canvas.paper;

    for (int i = s->count - 1; i >= 0; i--) {
        if (s->op[i].verb == KNOT_OP_PAPER) {
            paper = s->op[i].colour;
            break;
        }
    }
    const int r = ((paper >> 11) & 31) * 255 / 31;
    const int g = ((paper >> 5) & 63) * 255 / 63;
    const int b = (paper & 31) * 255 / 31;
    const int light = (r * 77 + g * 150 + b * 29) >> 8;

    return light > 128 ? rgb565(0x000000) : rgb565(0xFFFFFF);
}

/* Model units to canvas pixels. The axes scale separately because 0..1000 by
 * 0..1000 is not square on a 4:3 panel; a circle therefore takes one scale for
 * both axes and stays round. */
static int px_x(int v)
{
    return v * KNOT_CANVAS_WIDTH / KNOT_CANVAS_UNITS;
}

static int px_y(int v)
{
    return v * KNOT_CANVAS_HEIGHT / KNOT_CANVAS_UNITS;
}

/* The same two conversions backwards, for `stat`. A model reads a shape's box and
 * then edits it by the numbers it read; reporting pixels would make its `move`
 * land a third of the way it meant, and nothing in the answer would say so. */
static int un_x(int v)
{
    return v * KNOT_CANVAS_UNITS / KNOT_CANVAS_WIDTH;
}

static int un_y(int v)
{
    return v * KNOT_CANVAS_UNITS / KNOT_CANVAS_HEIGHT;
}

/* --- ids -------------------------------------------------------------------
 * An id is issued when a creating verb is compiled, not when it is replayed, for
 * two reasons: `rect ...; fill 1 r` in one call has to refer to a shape that does
 * not exist yet, and a reference to an id nothing ever issued has to be refused
 * while the model can still fix it. Replay uses the stored id, so replaying from
 * an empty table reproduces the table exactly. */
static bool id_live(const knot_scene_t *s, uint8_t id)
{
    return id && (s->issued[(id - 1) >> 3] & (1u << ((id - 1) & 7)));
}

static void id_mark(knot_scene_t *s, uint8_t id)
{
    s->issued[(id - 1) >> 3] |= (uint8_t)(1u << ((id - 1) & 7));
}

static void id_clear(knot_scene_t *s, uint8_t id)
{
    s->issued[(id - 1) >> 3] &= (uint8_t)~(1u << ((id - 1) & 7));
}

static uint8_t id_issue(knot_scene_t *s)
{
    for (int i = 1; i <= 255; i++) {
        const uint8_t id = (uint8_t)(s->ids + i);

        if (id && !id_live(s, id)) {
            s->ids = id;
            id_mark(s, id);
            return id;
        }
    }
    return 0;
}

/* --- the log ---------------------------------------------------------------- */

static bool fits(uint32_t due_ms)
{
    return due_ms / 10u <= 0xFFFFu;
}

/* --- the scan ---------------------------------------------------------------
 * Commands are separated by `;`, arguments by spaces, and a point is `x,y` with
 * no space around the comma. Words that must carry a space are quoted, which is
 * the only place the grammar looks inside a token. */
typedef struct {
    const char *p;
} scan_t;

static void skip(scan_t *s)
{
    while (*s->p == ' ' || *s->p == '\t') {
        s->p++;
    }
}

static bool digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool number(scan_t *s, int *out)
{
    int value = 0;
    bool negative = false;

    skip(s);
    if (*s->p == '-' || *s->p == '+') {
        negative = *s->p == '-';
        s->p++;
    }
    if (!digit(*s->p)) {
        return false;
    }
    while (digit(*s->p)) {
        value = value * 10 + (*s->p - '0');
        if (value > 100000) {
            return false;
        }
        s->p++;
    }
    *out = negative ? -value : value;
    return true;
}

/* A word of letters, digits and `#`: a verb, a colour name, or a hex colour. */
static bool word(scan_t *s, char *out, size_t cap)
{
    size_t n = 0;

    skip(s);
    while ((*s->p >= 'a' && *s->p <= 'z') || (*s->p >= 'A' && *s->p <= 'Z') ||
           digit(*s->p) || *s->p == '#') {
        if (n + 1 >= cap) {
            return false;
        }
        out[n++] = *s->p++;
    }
    out[n] = '\0';
    return n > 0;
}

static bool point(scan_t *s, int *x, int *y)
{
    if (!number(s, x)) {
        return false;
    }
    skip(s);
    if (*s->p == ',') {
        s->p++;
    }
    return number(s, y);
}

/* A quoted word: everything to the closing quote, spaces and `;` included. There
 * are no escapes, so a caption cannot contain a quote - and a script that opens
 * one and does not close it is refused rather than swallowing the rest of the
 * call. */
static bool quoted(scan_t *s, char *out, size_t cap)
{
    size_t n = 0;

    skip(s);
    if (*s->p != '"') {
        return false;
    }
    s->p++;
    while (*s->p && *s->p != '"') {
        if (n + 1 >= cap) {
            return false;
        }
        out[n++] = *s->p++;
    }
    if (*s->p != '"') {
        return false;
    }
    s->p++;
    out[n] = '\0';
    return n > 0;
}

/* --- colours ---------------------------------------------------------------- */

static bool hex_value(char c)
{
    return digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static int hex_digit(char c)
{
    return digit(c) ? c - '0' : (c | 0x20) - 'a' + 10;
}

/* A colour is a name, `#RGB` or `#RRGGBB`. Anything else is refused with the token
 * quoted back, because a silently wrong colour is worse than no picture. */
bool knot_scene_colour(const char *token, uint16_t *out)
{
    if (token[0] == '#') {
        const size_t n = strlen(token + 1);
        uint32_t rgb = 0;

        if (n != 3 && n != 6) {
            return false;
        }
        for (size_t i = 0; i < n; i++) {
            if (!hex_value(token[1 + i])) {
                return false;
            }
        }
        if (n == 3) {
            for (size_t i = 0; i < 3; i++) {
                const uint32_t v = (uint32_t)hex_digit(token[1 + i]);

                rgb = (rgb << 8) | (v << 4) | v;
            }
        } else {
            for (size_t i = 0; i < 6; i++) {
                rgb = (rgb << 4) | (uint32_t)hex_digit(token[1 + i]);
            }
        }
        *out = rgb565(rgb);
        return true;
    }
    if (token[0] && !token[1]) {
        for (size_t i = 0; i < sizeof PALETTE / sizeof PALETTE[0]; i++) {
            if (PALETTE[i].name == token[0]) {
                *out = rgb565(PALETTE[i].rgb);
                return true;
            }
        }
    }
    return false;
}

/* The name a pixel value came from, so `stat` speaks the language the model wrote
 * in. A colour that is not a name prints as hex. */
static const char *knot_scene_colour_name(uint16_t c)
{
    static char one[2];

    for (size_t i = 0; i < sizeof PALETTE / sizeof PALETTE[0]; i++) {
        if (rgb565(PALETTE[i].rgb) == c) {
            one[0] = PALETTE[i].name;
            one[1] = '\0';
            return one;
        }
    }
    return NULL;
}

/* --- shaping ---------------------------------------------------------------- */

static knot_shape_t *room(knot_canvas_t *c)
{
    knot_shape_t *s;

    if (c->count >= KNOT_CANVAS_SHAPES) {
        return NULL;
    }
    s = &c->shape[c->count++];
    memset(s, 0, sizeof *s);
    return s;
}

static int span(int a, int b)
{
    return a > b ? a - b : b - a;
}

static void box_between(knot_shape_t *s, int x1, int y1, int x2, int y2)
{
    const int left = px_x(x1 < x2 ? x1 : x2);
    const int right = px_x(x1 > x2 ? x1 : x2);
    const int top = px_y(y1 < y2 ? y1 : y2);
    const int bottom = px_y(y1 > y2 ? y1 : y2);

    s->x = (int16_t)left;
    s->y = (int16_t)top;
    s->w = (int16_t)(right > left ? right - left : 1);
    s->h = (int16_t)(bottom > top ? bottom - top : 1);
}

static void oval_at(knot_shape_t *s, int cx, int cy, int rx, int ry)
{
    s->x = (int16_t)(px_x(cx) - rx);
    s->y = (int16_t)(px_y(cy) - ry);
    s->w = (int16_t)(2 * rx + 1);
    s->h = (int16_t)(2 * ry + 1);
}

/* The box of a stroke or a polygon is its vertices, widened by half a pen so a
 * band that holds the ink always holds the box. */
static void points_box(knot_canvas_t *c, knot_shape_t *s, int pen)
{
    const knot_point_t *p = &c->point[s->first];
    int left = p[0].x;
    int right = p[0].x;
    int top = p[0].y;
    int bottom = p[0].y;

    for (int i = 1; i < s->count; i++) {
        left = p[i].x < left ? p[i].x : left;
        right = p[i].x > right ? p[i].x : right;
        top = p[i].y < top ? p[i].y : top;
        bottom = p[i].y > bottom ? p[i].y : bottom;
    }
    s->x = (int16_t)(left - pen / 2);
    s->y = (int16_t)(top - pen / 2);
    s->w = (int16_t)(span(left, right) + pen);
    s->h = (int16_t)(span(top, bottom) + pen);
}

/* --- replay ----------------------------------------------------------------- */

static void shift_ink(knot_canvas_t *c, knot_shape_t *s, int dx, int dy)
{
    s->x = (int16_t)(s->x + dx);
    s->y = (int16_t)(s->y + dy);
    for (int i = 0; i < s->count; i++) {
        c->point[s->first + i].x = (int16_t)(c->point[s->first + i].x + dx);
        c->point[s->first + i].y = (int16_t)(c->point[s->first + i].y + dy);
    }
}

static void shift_shape(knot_canvas_t *c, knot_shape_t *s, int dx, int dy)
{
    shift_ink(c, s, dx, dy);
    if (s->orbit_period) {
        s->orbit_x = (int16_t)(s->orbit_x + dx);
        s->orbit_y = (int16_t)(s->orbit_y + dy);
    }
}

static int about(int v, int centre, int pct)
{
    return centre + (v - centre) * pct / 100;
}

static void size_shape(knot_canvas_t *c, knot_shape_t *s, int pct)
{
    const int cx = s->x + s->w / 2;
    const int cy = s->y + s->h / 2;
    const int left = about(s->x, cx, pct);
    const int top = about(s->y, cy, pct);
    const int right = about(s->x + s->w, cx, pct);
    const int bottom = about(s->y + s->h, cy, pct);

    s->x = (int16_t)left;
    s->y = (int16_t)top;
    s->w = (int16_t)(right > left ? right - left : 1);
    s->h = (int16_t)(bottom > top ? bottom - top : 1);
    if (s->orbit_period) {
        s->orbit_rx = (int16_t)(s->orbit_rx * pct / 100);
        s->orbit_ry = (int16_t)(s->orbit_ry * pct / 100);
    }
    if (s->kind == KNOT_SHAPE_TEXT) {
        int scale = ((s->text_scale ? s->text_scale : 1) * pct + 50) / 100;
        knot_text_layout_t layout;

        scale = scale < 1 ? 1 : (scale > 4 ? 4 : scale);
        s->text_scale = (uint8_t)scale;
        s->text_wrap = (uint16_t)(s->text_wrap * pct / 100);
        knot_canvas_text_layout(knot_canvas_says(c, s->text), scale,
                                s->text_wrap, &layout);
        s->x = (int16_t)(cx - layout.width / 2);
        s->y = (int16_t)(cy - layout.height / 2);
        s->w = (int16_t)layout.width;
        s->h = (int16_t)layout.height;
        return;
    }
    if (!s->count) {
        return;
    }
    for (int i = 0; i < s->count; i++) {
        c->point[s->first + i].x = (int16_t)about(c->point[s->first + i].x, cx, pct);
        c->point[s->first + i].y = (int16_t)about(c->point[s->first + i].y, cy, pct);
    }
    points_box(c, s, s->pen);
}

/* A deleted shape gives its vertices back, and every later shape moves down to
 * close the gap, so a session that draws and deletes does not leak the pool. */
static void release(knot_canvas_t *c, knot_shape_t *s)
{
    const uint16_t first = s->first;
    const uint16_t count = s->count;

    s->kind = KNOT_SHAPE_NONE;
    s->count = 0;
    s->orbit_period = 0;
    if (!count) {
        return;
    }
    memmove(&c->point[first], &c->point[first + count],
            (size_t)(c->points - first - count) * sizeof(knot_point_t));
    c->points = (uint16_t)(c->points - count);
    for (int i = 0; i < c->count; i++) {
        if (c->shape[i].count && c->shape[i].first > first) {
            c->shape[i].first = (uint16_t)(c->shape[i].first - count);
        }
    }
}

static const int16_t ORBIT_COS[9] = {
    32767, 32138, 30273, 27245, 23170, 18204, 12539, 6393, 0
};

static int orbit_cos(uint32_t phase)
{
    const int quadrant = (phase >> 3) & 3;
    const int at = phase & 7;
    const int v = quadrant & 1 ? ORBIT_COS[8 - at] : ORBIT_COS[at];

    return quadrant == 1 || quadrant == 2 ? -v : v;
}

static void orbit_update(knot_canvas_t *c, uint32_t elapsed)
{
    for (int i = 0; i < c->count; i++) {
        knot_shape_t *s = &c->shape[i];

        if (s->kind == KNOT_SHAPE_NONE || !s->orbit_period) {
            continue;
        }
        const uint32_t due = (uint32_t)s->orbit_due * 10u;
        const uint32_t period = (uint32_t)s->orbit_period * 10u;

        if (elapsed < due) {
            continue;
        }
        const uint32_t phase = ((elapsed - due) % period) * 32u / period;
        const int x = s->orbit_x + s->orbit_rx * orbit_cos(phase) / 32767;
        const int y = s->orbit_y + s->orbit_ry * orbit_cos((phase + 24u) & 31u) / 32767;
        const int dx = x - s->w / 2 - s->x;
        const int dy = y - s->h / 2 - s->y;

        if (dx || dy) {
            shift_ink(c, s, dx, dy);
            changed(c);
        }
    }
}

/* One id can name several shapes: a chart is one thing the model drew, so `del`
 * takes every bar of it and edits recolour or move the lot. A shape drawn by
 * its own verb owning its id alone is still the common one. */
static bool owns(const knot_canvas_t *c, int i, uint8_t id)
{
    return c->shape[i].kind != KNOT_SHAPE_NONE && c->shape[i].id == id;
}

static knot_shape_t *by_id(knot_canvas_t *c, uint8_t id)
{
    for (int i = 0; i < c->count; i++) {
        if (owns(c, i, id)) {
            return &c->shape[i];
        }
    }
    return NULL;
}

/* Shapes on the board, not slots: `del` and an entry that found no room both
 * leave a hole, and a model asked "how many are there" means the ink. */
static unsigned standing(const knot_canvas_t *c)
{
    unsigned n = 0;

    for (int i = 0; i < c->count; i++) {
        if (c->shape[i].kind != KNOT_SHAPE_NONE) {
            n++;
        }
    }
    return n;
}

static void create_rect(knot_canvas_t *c, const knot_canvop_t *op)
{
    knot_shape_t *s = room(c);

    if (!s) {
        return;
    }
    box_between(s, op->p[0], op->p[1], op->p[2], op->p[3]);
    s->kind = KNOT_SHAPE_RECT;
    s->id = op->target;
    s->flags = op->flags;
    s->fill = op->colour;
    s->stroke = op->colour;
    s->pen = op->pen;
}

static void create_oval(knot_canvas_t *c, const knot_canvop_t *op, int rx, int ry)
{
    knot_shape_t *s = room(c);

    if (!s) {
        return;
    }
    oval_at(s, op->p[0], op->p[1], rx, ry);
    s->kind = KNOT_SHAPE_ELLIPSE;
    s->id = op->target;
    s->flags = op->flags;
    s->fill = op->colour;
    s->stroke = op->colour;
    s->pen = op->pen;
}

/* Vertices from the log into the picture. Baked entries keep model-space samples
 * in the scene's pool, so replay converts units instead of evaluating expressions. */
static knot_point_t *take_points(knot_canvas_t *c, int n)
{
    knot_point_t *first;

    if (c->points + n > KNOT_CANVAS_POINTS) {
        return NULL;
    }
    first = &c->point[c->points];
    c->points = (uint16_t)(c->points + n);
    return first;
}

static void create_baked(knot_canvas_t *c, const knot_scene_t *s,
                         const knot_canvop_t *op)
{
    knot_point_t *p;

    if (op->count < 2) {
        return;
    }
    p = take_points(c, op->count);
    if (!p) {
        return;
    }
    for (int i = 0; i < op->count; i++) {
        const knot_point_t *baked = &s->bake[op->first + i];

        p[i] = (knot_point_t){ (int16_t)px_x(baked->x), (int16_t)px_y(baked->y) };
    }
    {
        knot_shape_t *sh = room(c);

        if (!sh) {
            c->points = (uint16_t)(c->points - op->count);
            return;
        }
        sh->kind = KNOT_SHAPE_LINE;
        sh->id = op->target;
        sh->stroke = op->colour;
        sh->pen = op->pen;
        sh->first = (uint16_t)(c->points - op->count);
        sh->count = op->count;
        points_box(c, sh, sh->pen);
    }
}

static void create_poly(knot_canvas_t *c, const knot_canvop_t *op)
{
    knot_shape_t *s;
    knot_point_t *p = take_points(c, 3);

    if (!p) {
        return;
    }
    s = room(c);
    if (!s) {
        c->points = (uint16_t)(c->points - 3);
        return;
    }
    s->kind = KNOT_SHAPE_POLY;
    s->id = op->target;
    s->flags = op->flags;
    s->fill = op->colour;
    s->stroke = op->colour;
    s->pen = 1;
    s->first = (uint16_t)(c->points - 3);
    s->count = 3;
    for (int i = 0; i < 3; i++) {
        p[i] = (knot_point_t){ (int16_t)px_x(op->p[2 * i]), (int16_t)px_y(op->p[2 * i + 1]) };
    }
    points_box(c, s, 1);
}

static void create_line(knot_canvas_t *c, const knot_canvop_t *op)
{
    knot_shape_t *s;
    knot_point_t *p = take_points(c, 2);

    if (!p) {
        return;
    }
    s = room(c);
    if (!s) {
        c->points = (uint16_t)(c->points - 2);
        return;
    }
    s->kind = KNOT_SHAPE_LINE;
    s->id = op->target;
    s->stroke = op->colour;
    s->pen = op->pen;
    s->first = (uint16_t)(c->points - 2);
    s->count = 2;
    for (int i = 0; i < 2; i++) {
        p[i] = (knot_point_t){ (int16_t)px_x(op->p[2 * i]), (int16_t)px_y(op->p[2 * i + 1]) };
    }
    points_box(c, s, op->pen);
}

/* A path opens on one point and draws nothing yet: the first `to` makes the
 * first segment. That is what lets a curve be one shape rather than one shape
 * per segment, which is the whole reason `to` exists. */
static void create_path(knot_canvas_t *c, const knot_canvop_t *op)
{
    knot_shape_t *s;
    knot_point_t *p = take_points(c, 1);

    if (!p) {
        return;
    }
    s = room(c);
    if (!s) {
        c->points = (uint16_t)(c->points - 1);
        return;
    }
    s->kind = KNOT_SHAPE_LINE;
    s->id = op->target;
    s->flags = op->flags;
    s->fill = op->colour;
    s->stroke = op->colour;
    s->pen = op->pen;
    s->first = (uint16_t)(c->points - 1);
    s->count = 1;
    p[0] = (knot_point_t){ (int16_t)px_x(op->p[0]), (int16_t)px_y(op->p[1]) };
    points_box(c, s, s->pen);
}

/* One more vertex on an existing stroke. The point belongs to a shape that may
 * not be last in the pool — `path ...; tri ...; to` is legal — so the later
 * vertices move up one and every shape that owns them follows. At 128 points the
 * copy is 512 bytes, and it happens once per `to`. */
static bool append_point(knot_canvas_t *c, const knot_canvop_t *op)
{
    knot_shape_t *s = by_id(c, op->target);
    uint16_t at;

    if (!s || s->kind != KNOT_SHAPE_LINE || c->points + 1 > KNOT_CANVAS_POINTS) {
        return false;
    }
    at = (uint16_t)(s->first + s->count);
    if (at < c->points) {
        memmove(&c->point[at + 1], &c->point[at],
                (size_t)(c->points - at) * sizeof(knot_point_t));
        for (int i = 0; i < c->count; i++) {
            if (c->shape[i].count && c->shape[i].first >= at) {
                c->shape[i].first++;
            }
        }
    }
    c->point[at] = (knot_point_t){ (int16_t)px_x(op->p[0]), (int16_t)px_y(op->p[1]) };
    c->points++;
    s->count++;
    points_box(c, s, s->pen);
    return true;
}

static bool close_path(knot_canvas_t *c, uint8_t id)
{
    knot_shape_t *s = by_id(c, id);

    if (!s || s->kind != KNOT_SHAPE_LINE || s->count < 3) {
        return false;
    }
    s->kind = KNOT_SHAPE_POLY;
    return true;
}

static void create_dot(knot_canvas_t *c, const knot_canvop_t *op)
{
    knot_shape_t *s = room(c);
    const int r = op->pen / 2;

    if (!s) {
        return;
    }
    s->x = (int16_t)(px_x(op->p[0]) - r);
    s->y = (int16_t)(px_y(op->p[1]) - r);
    s->w = (int16_t)(2 * r + 1);
    s->h = (int16_t)(2 * r + 1);
    s->kind = KNOT_SHAPE_ELLIPSE;
    s->id = op->target;
    s->flags = KNOT_SHAPE_FILLED;
    s->fill = op->colour;
    s->stroke = op->colour;
    s->pen = 1;
}

static void create_text(knot_canvas_t *c, const knot_canvop_t *op)
{
    const char *words = knot_canvas_says(c, op->text);
    const int scale = op->pen ? op->pen : 1;
    const int wrap = px_x(op->p[2]);
    knot_text_layout_t layout;

    knot_canvas_text_layout(words, scale, wrap, &layout);
    if (layout.width <= 0 || layout.height <= 0) {
        return;
    }
    knot_shape_t *s = room(c);

    if (!s) {
        return;
    }
    s->x = (int16_t)px_x(op->p[0]);
    s->y = (int16_t)px_y(op->p[1]);
    s->w = (int16_t)layout.width;
    s->h = (int16_t)layout.height;
    s->kind = KNOT_SHAPE_TEXT;
    s->id = op->target;
    s->stroke = op->colour;
    s->pen = 1;
    s->text = op->text;
    s->text_scale = (uint8_t)scale;
    s->text_wrap = (uint16_t)wrap;
    s->text_missing = layout.missing ? 1 : 0;
}

/* --- charts -----------------------------------------------------------------
 * The numbers are the picture: the bars are derived from them every time the log
 * is replayed, so a chart's ink and the chart's description can never disagree.
 * Everything here is integer arithmetic, which is what lets replay live in the
 * scene rather than in the tool layer. */
static int chart_values(const char *words, int *v, int max)
{
    int n = 0;

    while (words && *words && n < max) {
        int value = 0;
        bool negative = false;
        bool any = false;

        if (*words == '-') {
            negative = true;
            words++;
        }
        while (digit(*words)) {
            value = value * 10 + (*words - '0');
            any = true;
            words++;
        }
        if (!any) {
            return -1;
        }
        v[n++] = negative ? -value : value;
        if (*words == ',') {
            words++;
        } else if (*words) {
            return -1;
        }
    }
    return n;
}

/* Where a value sits between the box's edges: the box is the data's own range, so
 * a series of 20..25 fills the picture instead of hugging its top. A model that
 * wanted the whole scale says so with numbers that have it. */
static int chart_row(int v, int lo, int hi, int top, int bottom)
{
    return bottom - (v - lo) * (bottom - top) / (hi - lo);
}

static void create_chart(knot_canvas_t *c, const knot_canvop_t *op)
{
    int v[KNOT_CANVAS_SHAPES];
    const int n = chart_values(knot_canvas_says(c, op->text), v, KNOT_CANVAS_SHAPES);
    const bool bars = (op->flags & KNOT_SHAPE_FILLED) != 0;
    const int left = px_x(op->p[0] < op->p[2] ? op->p[0] : op->p[2]);
    const int right = px_x(op->p[0] > op->p[2] ? op->p[0] : op->p[2]);
    const int top = px_y(op->p[1] < op->p[3] ? op->p[1] : op->p[3]);
    const int bottom = px_y(op->p[1] > op->p[3] ? op->p[1] : op->p[3]);
    int lo = 0;
    int hi = 0;

    if (n < 2 || right - left < 2 || bottom - top < 2) {
        return;
    }
    lo = v[0];
    hi = v[0];
    for (int i = 1; i < n; i++) {
        lo = v[i] < lo ? v[i] : lo;
        hi = v[i] > hi ? v[i] : hi;
    }
    if (lo == hi) {
        lo -= 1;                /* a flat series still reads as a line */
        hi += 1;
    }
    if (!bars) {
        knot_shape_t *line;
        knot_point_t *p;

        if (c->count >= KNOT_CANVAS_SHAPES || c->points + n > KNOT_CANVAS_POINTS) {
            return;
        }
        line = room(c);
        p = &c->point[c->points];
        line->kind = KNOT_SHAPE_LINE;
        line->id = op->target;
        line->stroke = op->colour;
        line->pen = op->pen;
        line->first = (uint16_t)c->points;
        line->count = (uint16_t)n;
        for (int i = 0; i < n; i++) {
            p[i] = (knot_point_t){ (int16_t)(left + i * (right - left) / (n - 1)),
                                   (int16_t)chart_row(v[i], lo, hi, top, bottom) };
        }
        c->points = (uint16_t)(c->points + n);
        points_box(c, line, line->pen);
        return;
    }
    /* One slot per value, the bar a pixel short of it so neighbours stay apart. */
    for (int i = 0; i < n; i++) {
        const int slot = (right - left + 1) / n;
        const int row = chart_row(v[i], lo, hi, top, bottom);
        knot_shape_t *bar = room(c);

        if (!bar) {
            return;
        }
        bar->kind = KNOT_SHAPE_RECT;
        bar->id = op->target;
        bar->flags = KNOT_SHAPE_FILLED;
        bar->fill = bar->stroke = op->colour;
        bar->pen = 1;
        bar->x = (int16_t)(left + i * slot);
        bar->y = (int16_t)row;
        bar->w = (int16_t)(slot > 2 ? slot - 1 : 1);
        bar->h = (int16_t)(bottom - row + 1);
    }
}

typedef struct {
    int left, top, right, bottom;
    bool any;
} shape_bounds_t;

static shape_bounds_t shape_bounds(const knot_canvas_t *c, uint8_t id)
{
    shape_bounds_t b = { .any = false };

    for (int i = 0; i < c->count; i++) {
        const knot_shape_t *s = &c->shape[i];

        if (!owns(c, i, id)) {
            continue;
        }
        if (!b.any) {
            b.left = s->x;
            b.top = s->y;
            b.right = s->x + s->w;
            b.bottom = s->y + s->h;
            b.any = true;
        } else {
            b.left = s->x < b.left ? s->x : b.left;
            b.top = s->y < b.top ? s->y : b.top;
            b.right = s->x + s->w > b.right ? s->x + s->w : b.right;
            b.bottom = s->y + s->h > b.bottom ? s->y + s->h : b.bottom;
        }
    }
    return b;
}

typedef enum {
    POS_X,
    POS_Y,
    POS_XY,
    POS_LEFT,
    POS_RIGHT,
    POS_TOP,
    POS_BOTTOM,
    POS_CENTER,
    POS_MIDDLE,
    POS_ABOVE,
    POS_BELOW,
    POS_BEFORE,
    POS_AFTER
} position_mode_t;

static void position_shapes(knot_canvas_t *c, const knot_canvop_t *op)
{
    shape_bounds_t a = shape_bounds(c, op->target);

    if (!a.any) {
        return;
    }
    shape_bounds_t b = { .any = false };
    const int mode = op->p[1];

    if (mode > POS_XY) {
        b = shape_bounds(c, (uint8_t)op->p[0]);
        if (!b.any) {
            return;
        }
    }

    int dx = 0, dy = 0;

    switch (mode) {
    case POS_X:
        dx = (KNOT_CANVAS_WIDTH - (a.right - a.left)) / 2 - a.left;
        break;
    case POS_Y:
        dy = (KNOT_CANVAS_HEIGHT - (a.bottom - a.top)) / 2 - a.top;
        break;
    case POS_XY:
        dx = (KNOT_CANVAS_WIDTH - (a.right - a.left)) / 2 - a.left;
        dy = (KNOT_CANVAS_HEIGHT - (a.bottom - a.top)) / 2 - a.top;
        break;
    case POS_LEFT:
        dx = b.left - a.left;
        break;
    case POS_RIGHT:
        dx = b.right - a.right;
        break;
    case POS_TOP:
        dy = b.top - a.top;
        break;
    case POS_BOTTOM:
        dy = b.bottom - a.bottom;
        break;
    case POS_CENTER:
        dx = (b.left + b.right - a.left - a.right) / 2;
        break;
    case POS_MIDDLE:
        dy = (b.top + b.bottom - a.top - a.bottom) / 2;
        break;
    case POS_ABOVE:
        dy = b.top - px_y(op->p[2]) - a.bottom;
        break;
    case POS_BELOW:
        dy = b.bottom + px_y(op->p[2]) - a.top;
        break;
    case POS_BEFORE:
        dx = b.left - px_x(op->p[2]) - a.right;
        break;
    case POS_AFTER:
        dx = b.right + px_x(op->p[2]) - a.left;
        break;
    default:
        return;
    }
    for (int i = 0; i < c->count; i++) {
        if (owns(c, i, op->target)) {
            shift_shape(c, &c->shape[i], dx, dy);
        }
    }
}

static bool creates(uint8_t verb)
{
    return verb == KNOT_OP_RECT || verb == KNOT_OP_CIRCLE || verb == KNOT_OP_ELLIPSE ||
           verb == KNOT_OP_POLY || verb == KNOT_OP_LINE || verb == KNOT_OP_PATH ||
           verb == KNOT_OP_DOT || verb == KNOT_OP_ERASE || verb == KNOT_OP_CURVE ||
           verb == KNOT_OP_CHART || verb == KNOT_OP_TEXT ||
           verb == KNOT_OP_IMAGE;
}

static void apply(knot_scene_t *s, const knot_canvop_t *op)
{
    knot_canvas_t *c = &s->canvas;
    const uint16_t before = c->count;

    switch (op->verb) {
    case KNOT_OP_RECT:
        create_rect(c, op);
        break;
    case KNOT_OP_CIRCLE:
        create_oval(c, op, px_y(op->p[2]), px_y(op->p[2]));
        break;
    case KNOT_OP_ELLIPSE:
        create_oval(c, op, px_x(op->p[2]), px_y(op->p[3]));
        break;
    case KNOT_OP_POLY:
        create_poly(c, op);
        break;
    case KNOT_OP_LINE:
        create_line(c, op);
        break;
    case KNOT_OP_PATH:
        create_path(c, op);
        break;
    case KNOT_OP_TO:
        if (!append_point(c, op)) {
            s->lost++;
        }
        break;
    case KNOT_OP_CLOSE:
        if (!close_path(c, op->target)) {
            s->lost++;
        }
        break;
    case KNOT_OP_DOT:
        create_dot(c, op);
        break;
    case KNOT_OP_CURVE:
        create_baked(c, s, op);
        break;
    case KNOT_OP_CHART:
        create_chart(c, op);
        break;
    case KNOT_OP_TEXT:
        create_text(c, op);
        break;
    case KNOT_OP_IMAGE: {
        knot_shape_t *im = room(c);

        if (im) {
            box_between(im, op->p[0], op->p[1], op->p[2], op->p[3]);
            im->kind = KNOT_SHAPE_IMAGE;
            im->id = op->target;
            im->first = op->first;
            im->pen = 1;
        }
        break;
    }
    case KNOT_OP_LABEL:
        for (int i = 0; i < c->count; i++) {
            if (owns(c, i, op->target)) {
                c->shape[i].text = op->text;
            }
        }
        break;
    case KNOT_OP_TITLE:
        c->title = op->text;
        c->title_ink = op->colour;
        break;
    case KNOT_OP_ERASE: {
        knot_shape_t *e = room(c);

        if (e) {
            box_between(e, op->p[0], op->p[1], op->p[2], op->p[3]);
            e->kind = KNOT_SHAPE_RECT;
            e->id = op->target;
            e->flags = KNOT_SHAPE_FILLED | KNOT_SHAPE_PAPER;
            e->pen = 1;
        }
        break;
    }
    case KNOT_OP_PAPER:
        c->paper = op->colour;
        break;
    case KNOT_OP_FILL:
        for (int i = 0; i < c->count; i++) {
            knot_shape_t *sh = &c->shape[i];

            if (!owns(c, i, op->target)) {
                continue;
            }
            sh->fill = op->colour;
            if (sh->kind == KNOT_SHAPE_LINE) {
                sh->stroke = op->colour;
            }
            sh->flags = (uint8_t)((sh->flags & ~KNOT_SHAPE_PAPER) | KNOT_SHAPE_FILLED);
        }
        break;
    case KNOT_OP_STROKE:
        for (int i = 0; i < c->count; i++) {
            knot_shape_t *sh = &c->shape[i];

            if (!owns(c, i, op->target)) {
                continue;
            }
            sh->stroke = op->colour;
            if (op->pen) {
                sh->pen = op->pen;
            }
            sh->flags |= KNOT_SHAPE_STROKED;
        }
        break;
    case KNOT_OP_ORBIT:
        for (int i = 0; i < c->count; i++) {
            knot_shape_t *sh = &c->shape[i];

            if (!owns(c, i, op->target)) {
                continue;
            }
            sh->orbit_x = (int16_t)px_x(op->p[0]);
            sh->orbit_y = (int16_t)px_y(op->p[1]);
            sh->orbit_rx = (int16_t)(op->p[2] == op->p[3]
                                         ? px_y(op->p[2]) : px_x(op->p[2]));
            sh->orbit_ry = (int16_t)px_y(op->p[3]);
            sh->orbit_due = op->due;
            sh->orbit_period = op->period;
        }
        break;
    case KNOT_OP_POSITION:
        position_shapes(c, op);
        break;
    case KNOT_OP_MOVE: {
        const bool pixels = (op->flags & KNOT_OP_PIXELS) != 0;
        const int dx = pixels ? op->p[0] : px_x(op->p[0]);
        const int dy = pixels ? op->p[1] : px_y(op->p[1]);

        for (int i = 0; i < c->count; i++) {
            if (owns(c, i, op->target)) {
                shift_shape(c, &c->shape[i], dx, dy);
            }
        }
        break;
    }
    case KNOT_OP_SCALE:
        for (int i = 0; i < c->count; i++) {
            if (owns(c, i, op->target)) {
                size_shape(c, &c->shape[i], op->p[0]);
            }
        }
        break;
    case KNOT_OP_DEL:
        for (int i = 0; i < c->count; i++) {
            if (owns(c, i, op->target)) {
                release(c, &c->shape[i]);
            }
        }
        break;
    default:
        break;
    }
    /* An entry that found no room is counted, not retried: the tables are sized
     * so a legal script cannot do it, and a silent drop is exactly what `stat`
     * and the answer to `draw` exist to make visible. */
    if (creates(op->verb) && c->count == before) {
        s->lost++;
    }
    changed(c);
}

/* --- compiling -------------------------------------------------------------- */

typedef struct {
    knot_scene_t *s;
    uint32_t      now;     /* this call's clock, for a due time taken later */
    uint32_t      at;      /* this call's clock, in milliseconds */
    char         *why;
    size_t        cap;

    /* Where this call's answer starts. `clear` moves the mark because the answer
     * describes the new picture. The full-scene snapshot above the entry point,
     * not these marks, is what rolls a refused script back. */
    uint16_t      mark;
    uint16_t      baked;
    uint16_t      texts;
    uint16_t      lost;
    uint8_t       ids;
    uint8_t       path;
    uint8_t       issued[32];
    uint16_t      cursor;
    uint32_t      t0;
    uint32_t      base;
    uint8_t       running;
    uint8_t       loop;
    uint8_t       shown;
} compile_t;

static int refuse(compile_t *k, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(k->why, k->cap, fmt, ap);
    va_end(ap);
    return -1;
}

static int within(compile_t *k, int v, int lo, int hi)
{
    if (v >= lo && v <= hi) {
        return 0;
    }
    return refuse(k, "%d is outside %d..%d", v, lo, hi);
}

/* Every entry's due time is this call's clock plus the delays written in it, so a
 * delay on a scene already running counts from now rather than from a start the
 * model cannot see.
 *
 * Read at the moment the entry is planned rather than once at the top of the
 * call: `clear` rebases the clock to zero midway through a script, and a due time
 * taken from before it defers every shape by however long the old picture had
 * been running. `clear; rect ...` is the ordinary way to start a drawing, and it
 * used to land seconds late - or, on a board up for a minute, not until the turn
 * had already given up. */
static knot_canvop_t *plan(compile_t *k, uint8_t verb)
{
    const uint32_t due = knot_scene_elapsed(k->s, k->now) + k->at;
    knot_canvop_t *op;

    if (!fits(due)) {
        refuse(k, "%us is past the 655 s a storyboard can hold; clear first",
               due / 1000u);
        return NULL;
    }
    if (k->s->count >= KNOT_CANVAS_OPS) {
        refuse(k, "%d commands is the limit; clear first", KNOT_CANVAS_OPS);
        return NULL;
    }
    op = &k->s->op[k->s->count++];
    memset(op, 0, sizeof *op);
    op->verb = verb;
    op->due = (uint16_t)(due / 10u);
    return op;
}

static int name_it(compile_t *k, knot_canvop_t *op)
{
    op->target = id_issue(k->s);
    if (!op->target) {
        return refuse(k, "all 255 ids are in use; clear first");
    }
    return 0;
}

/* Keep the words an entry cannot re-derive: a caption, a name, a chart's numbers
 * or a curve's expression. The pool is the only thing that grows with what a
 * picture says, so it is refused here rather than half-written. */
static uint16_t keep_words(compile_t *k, const char *words, size_t len)
{
    uint16_t at;

    /* One string is capped before the pool is consulted, because "no room left"
     * would send the model to `clear` when the pool is nearly empty and the
     * words are simply too long for one entry. */
    if (len > KNOT_CANVAS_WORD) {
        refuse(k, "%u characters is longer than a word's %d; split it",
               (unsigned)len, KNOT_CANVAS_WORD);
        return 0;
    }
    at = knot_canvas_words(&k->s->canvas, words, len);
    if (!at) {
        refuse(k, "no room left for %u more characters of text; clear first",
               (unsigned)len);
    }
    return at;
}

/* A colour, if one is there. A token that starts with a digit or a sign is the
 * pen that follows, not a colour, so `line 1,2 3,4 5` reads `5` as a pen. */
static int take_colour(compile_t *k, scan_t *s, uint16_t *colour)
{
    char tok[16] = "";

    skip(s);
    if (!*s->p || digit(*s->p) || *s->p == '-' || *s->p == '+') {
        return 0;
    }
    if (!word(s, tok, sizeof tok)) {
        return 0;
    }
    if (!knot_scene_colour(tok, colour)) {
        return refuse(k, "no colour '%s'; use a name or #RGB", tok);
    }
    return 1;
}

static int take_pen(compile_t *k, scan_t *s, uint8_t *pen)
{
    int v = 0;

    if (!number(s, &v)) {
        return 0;
    }
    if (within(k, v, KNOT_CANVAS_PEN_MIN, KNOT_CANVAS_PEN_MAX)) {
        return -1;
    }
    *pen = (uint8_t)v;
    return 1;
}

/* A shape with a colour is filled; without one it gets an outline that contrasts
 * with the current paper. */
static void paint(compile_t *k, knot_canvop_t *op, int has_colour, uint16_t colour)
{
    op->colour = has_colour ? colour : default_ink(k->s);
    op->flags = has_colour ? KNOT_SHAPE_FILLED : 0;
}

static int compile_rect(compile_t *k, scan_t *s)
{
    int x1, y1, x2, y2;
    uint16_t colour = 0;
    knot_canvop_t *op;
    int has_colour;

    if (!point(s, &x1, &y1) || !point(s, &x2, &y2)) {
        return refuse(k, "rect needs two points: rect x1,y1 x2,y2 [colour]");
    }
    if (within(k, x1, 0, KNOT_CANVAS_UNITS) || within(k, y1, 0, KNOT_CANVAS_UNITS) ||
        within(k, x2, 0, KNOT_CANVAS_UNITS) || within(k, y2, 0, KNOT_CANVAS_UNITS)) {
        return -1;
    }
    has_colour = take_colour(k, s, &colour);
    if (has_colour < 0) {
        return -1;
    }
    op = plan(k, KNOT_OP_RECT);
    if (!op || name_it(k, op)) {
        return -1;
    }
    op->pen = 1;
    op->p[0] = (int16_t)x1;
    op->p[1] = (int16_t)y1;
    op->p[2] = (int16_t)x2;
    op->p[3] = (int16_t)y2;
    paint(k, op, has_colour, colour);
    return 0;
}

static int compile_circle(compile_t *k, scan_t *s)
{
    int cx, cy, r;
    uint16_t colour = 0;
    knot_canvop_t *op;
    int has_colour;

    if (!point(s, &cx, &cy) || !number(s, &r)) {
        return refuse(k, "circle needs a centre and a radius: circle cx,cy r [colour]");
    }
    if (within(k, cx, 0, KNOT_CANVAS_UNITS) || within(k, cy, 0, KNOT_CANVAS_UNITS) ||
        within(k, r, 0, KNOT_CANVAS_UNITS)) {
        return -1;
    }
    has_colour = take_colour(k, s, &colour);
    if (has_colour < 0) {
        return -1;
    }
    op = plan(k, KNOT_OP_CIRCLE);
    if (!op || name_it(k, op)) {
        return -1;
    }
    op->pen = 1;
    op->p[0] = (int16_t)cx;
    op->p[1] = (int16_t)cy;
    op->p[2] = (int16_t)r;
    paint(k, op, has_colour, colour);
    return 0;
}

static int compile_ellipse(compile_t *k, scan_t *s)
{
    int cx, cy, rx, ry;
    uint16_t colour = 0;
    knot_canvop_t *op;
    int has_colour;

    if (!point(s, &cx, &cy) || !point(s, &rx, &ry)) {
        return refuse(k, "ellipse needs a centre and two radii: ellipse cx,cy rx,ry");
    }
    if (within(k, cx, 0, KNOT_CANVAS_UNITS) || within(k, cy, 0, KNOT_CANVAS_UNITS) ||
        within(k, rx, 0, KNOT_CANVAS_UNITS) || within(k, ry, 0, KNOT_CANVAS_UNITS)) {
        return -1;
    }
    has_colour = take_colour(k, s, &colour);
    if (has_colour < 0) {
        return -1;
    }
    op = plan(k, KNOT_OP_ELLIPSE);
    if (!op || name_it(k, op)) {
        return -1;
    }
    op->pen = 1;
    op->p[0] = (int16_t)cx;
    op->p[1] = (int16_t)cy;
    op->p[2] = (int16_t)rx;
    op->p[3] = (int16_t)ry;
    paint(k, op, has_colour, colour);
    return 0;
}

static int compile_tri(compile_t *k, scan_t *s)
{
    int x[3], y[3];
    uint16_t colour = 0;
    knot_canvop_t *op;
    int has_colour;

    for (int i = 0; i < 3; i++) {
        if (!point(s, &x[i], &y[i])) {
            return refuse(k, "tri needs three points: tri x1,y1 x2,y2 x3,y3 [colour]");
        }
    }
    for (int i = 0; i < 3; i++) {
        if (within(k, x[i], 0, KNOT_CANVAS_UNITS) ||
            within(k, y[i], 0, KNOT_CANVAS_UNITS)) {
            return -1;
        }
    }
    has_colour = take_colour(k, s, &colour);
    if (has_colour < 0) {
        return -1;
    }
    op = plan(k, KNOT_OP_POLY);
    if (!op || name_it(k, op)) {
        return -1;
    }
    for (int i = 0; i < 3; i++) {
        op->p[2 * i] = (int16_t)x[i];
        op->p[2 * i + 1] = (int16_t)y[i];
    }
    paint(k, op, has_colour, colour);
    return 0;
}

static int arrow_root(int n)
{
    int root = 0;

    while ((root + 1) * (root + 1) <= n) {
        root++;
    }
    return root;
}

static int compile_arrow(compile_t *k, scan_t *s)
{
    int x1, y1, x2, y2;
    uint16_t colour = 0;
    uint8_t pen = 3;

    if (!point(s, &x1, &y1) || !point(s, &x2, &y2)) {
        return refuse(k, "arrow needs two points: arrow x1,y1 x2,y2 [colour] [pen]");
    }
    if (within(k, x1, 0, KNOT_CANVAS_UNITS) || within(k, y1, 0, KNOT_CANVAS_UNITS) ||
        within(k, x2, 0, KNOT_CANVAS_UNITS) || within(k, y2, 0, KNOT_CANVAS_UNITS)) {
        return -1;
    }
    int has_colour = take_colour(k, s, &colour);

    if (has_colour < 0 || take_pen(k, s, &pen) < 0) {
        return -1;
    }
    if (!has_colour) {
        colour = default_ink(k->s);
    }

    const int ex = px_x(x2), ey = px_y(y2);
    const int dx = ex - px_x(x1), dy = ey - px_y(y1);
    const int length = arrow_root(dx * dx + dy * dy);

    if (!length) {
        return refuse(k, "arrow needs two different points");
    }
    const int head = pen * 4 > 8 ? pen * 4 : 8;
    const int half = pen * 2 > 4 ? pen * 2 : 4;
    const int bx = ex - dx * head / length;
    const int by = ey - dy * head / length;
    const int px = -dy * half / length;
    const int py = dx * half / length;

    knot_canvop_t *line = plan(k, KNOT_OP_LINE);

    if (!line || name_it(k, line)) {
        return -1;
    }
    line->colour = colour;
    line->pen = pen;
    line->p[0] = (int16_t)x1;
    line->p[1] = (int16_t)y1;
    line->p[2] = (int16_t)x2;
    line->p[3] = (int16_t)y2;

    knot_canvop_t *tip = plan(k, KNOT_OP_POLY);

    if (!tip) {
        return -1;
    }
    tip->target = line->target;
    tip->flags = KNOT_SHAPE_FILLED;
    tip->colour = colour;
    tip->pen = 1;
    const int points[6] = {
        x2, y2,
        un_x(bx + px), un_y(by + py),
        un_x(bx - px), un_y(by - py)
    };
    for (int i = 0; i < 6; i++) {
        tip->p[i] = (int16_t)points[i];
    }
    return 0;
}

/* `dot` is one point with no stroke, `line` two, `path` one that then grows by
 * `to`; the colour and pen tail is the same for all three, so they compile
 * through one body. A `dot` and a `path` differ only in being filled. */
static int compile_stroke(compile_t *k, scan_t *s, uint8_t verb, const char *name)
{
    const bool two = verb == KNOT_OP_LINE;
    const bool filled = verb == KNOT_OP_DOT;
    int x1, y1, x2 = 0, y2 = 0;
    uint16_t colour = 0;
    knot_canvop_t *op;
    uint8_t pen = 3;
    int has_colour;

    if (!point(s, &x1, &y1) || (two && !point(s, &x2, &y2))) {
        return refuse(k, "%s needs %s: %s %s [colour] [pen]", name,
                      two ? "two points" : "a point", name,
                      two ? "x1,y1 x2,y2" : "x,y");
    }
    if (within(k, x1, 0, KNOT_CANVAS_UNITS) || within(k, y1, 0, KNOT_CANVAS_UNITS) ||
        (two && (within(k, x2, 0, KNOT_CANVAS_UNITS) ||
                 within(k, y2, 0, KNOT_CANVAS_UNITS)))) {
        return -1;
    }
    has_colour = take_colour(k, s, &colour);
    if (has_colour < 0) {
        return -1;
    }
    if (take_pen(k, s, &pen) < 0) {
        return -1;
    }
    op = plan(k, verb);
    if (!op || name_it(k, op)) {
        return -1;
    }
    op->pen = pen;
    op->colour = has_colour ? colour : default_ink(k->s);
    op->flags = (uint8_t)(filled ? KNOT_SHAPE_FILLED : 0);
    op->p[0] = (int16_t)x1;
    op->p[1] = (int16_t)y1;
    op->p[2] = (int16_t)x2;
    op->p[3] = (int16_t)y2;
    /* A line is a path of two points, so `line ...; to ...` reads as the same
     * figure a `path` would have produced. */
    if (!filled) {
        k->s->path = op->target;
    }
    return 0;
}

/* `to x,y` extends the path `path`/`line` opened. The open path is remembered
 * across calls, because a curve that fits in one call is a short one:
 * sixty `to` commands is 600 bytes and two rounds. */
static int compile_to(compile_t *k, scan_t *s)
{
    int x, y;
    knot_canvop_t *op;

    if (!k->s->path) {
        return refuse(k, "to needs an open path: path x,y first");
    }
    if (!point(s, &x, &y)) {
        return refuse(k, "to needs a point: to x,y");
    }
    if (within(k, x, 0, KNOT_CANVAS_UNITS) || within(k, y, 0, KNOT_CANVAS_UNITS)) {
        return -1;
    }
    op = plan(k, KNOT_OP_TO);
    if (!op) {
        return -1;
    }
    op->target = k->s->path;
    op->p[0] = (int16_t)x;
    op->p[1] = (int16_t)y;
    return 0;
}

static int plan_to(compile_t *k, int x, int y)
{
    knot_canvop_t *op = plan(k, KNOT_OP_TO);

    if (!op) {
        return -1;
    }
    op->target = k->s->path;
    op->p[0] = (int16_t)x;
    op->p[1] = (int16_t)y;
    return 0;
}

static int path_points(const knot_scene_t *s, int *x, int *y)
{
    int count = 0;

    for (int i = 0; i < s->count; i++) {
        const knot_canvop_t *op = &s->op[i];

        if (op->target != s->path) {
            continue;
        }
        if (op->verb == KNOT_OP_PATH) {
            count = 1;
            *x = op->p[0];
            *y = op->p[1];
        } else if (op->verb == KNOT_OP_LINE) {
            count = 2;
            *x = op->p[2];
            *y = op->p[3];
        } else if (op->verb == KNOT_OP_TO) {
            count++;
            *x = op->p[0];
            *y = op->p[1];
        } else if (op->verb == KNOT_OP_CLOSE || op->verb == KNOT_OP_DEL) {
            count = 0;
        }
    }
    return count;
}

static int compile_close(compile_t *k)
{
    int x = 0, y = 0;

    if (!k->s->path || path_points(k->s, &x, &y) < 3) {
        return refuse(k, "close needs an open path with at least three points");
    }
    knot_canvop_t *op = plan(k, KNOT_OP_CLOSE);

    if (!op) {
        return -1;
    }
    op->target = k->s->path;
    k->s->path = 0;
    return 0;
}

static int compile_poly(compile_t *k, scan_t *s)
{
    int xy[2 * KNOT_CANVAS_ARG_POINTS];
    int n = 0;
    uint16_t colour = 0;
    uint8_t pen = 2;

    while (n < KNOT_CANVAS_ARG_POINTS) {
        scan_t before = *s;
        int x, y;

        if (!point(s, &x, &y)) {
            *s = before;
            break;
        }
        if (within(k, x, 0, KNOT_CANVAS_UNITS) || within(k, y, 0, KNOT_CANVAS_UNITS)) {
            return -1;
        }
        xy[2 * n] = x;
        xy[2 * n + 1] = y;
        n++;
    }
    if (n < 3) {
        return refuse(k, "poly needs at least three points: poly x1,y1 x2,y2 x3,y3 ...");
    }
    int has_colour = take_colour(k, s, &colour);

    if (has_colour < 0 || take_pen(k, s, &pen) < 0) {
        return -1;
    }
    knot_canvop_t *op = plan(k, KNOT_OP_PATH);

    if (!op || name_it(k, op)) {
        return -1;
    }
    op->pen = pen;
    paint(k, op, has_colour, colour);
    op->p[0] = (int16_t)xy[0];
    op->p[1] = (int16_t)xy[1];
    k->s->path = op->target;
    for (int i = 1; i < n; i++) {
        if (plan_to(k, xy[2 * i], xy[2 * i + 1])) {
            return -1;
        }
    }
    return compile_close(k);
}

/* A cubic is baked into sixteen short segments in model units. Replay therefore
 * needs no floating point, and both renderers see the same ordinary path. */
static int compile_bend(compile_t *k, scan_t *s)
{
    int p[8];
    int x = 0, y = 0;

    if (!k->s->path || path_points(k->s, &x, &y) < 1) {
        return refuse(k, "bend needs an open path: path x,y first");
    }
    for (int i = 0; i < 3; i++) {
        if (!point(s, &p[2 * i + 2], &p[2 * i + 3])) {
            return refuse(k, "bend needs two controls and an end: bend c1x,c1y c2x,c2y x,y");
        }
    }
    p[0] = x;
    p[1] = y;
    for (int i = 0; i < 8; i++) {
        if (within(k, p[i], 0, KNOT_CANVAS_UNITS)) {
            return -1;
        }
    }
    for (int step = 1; step <= 16; step++) {
        const int t = step;
        const int u = 16 - step;
        int q[2] = { 0, 0 };

        for (int axis = 0; axis < 2; axis++) {
            const int64_t value =
                (int64_t)u * u * u * p[axis] +
                3 * (int64_t)u * u * t * p[2 + axis] +
                3 * (int64_t)u * t * t * p[4 + axis] +
                (int64_t)t * t * t * p[6 + axis];
            q[axis] = (int)((value + 2048) / 4096);
        }
        if (plan_to(k, q[0], q[1])) {
            return -1;
        }
    }
    return 0;
}

/* `curve` is the one verb the scene cannot compile: it needs expressions and
 * floating point, and both belong to the tool layer. The arguments are handed
 * over whole, and the sampler answers one stroke at a time so that the entry each
 * stroke becomes is planned in the order the script wrote it - a delay before a
 * curve, or an `fill` after it, still lands where it was written. */
static int compile_curve(compile_t *k, scan_t *s)
{
    char args[160];
    const char *end = strchr(s->p, ';');
    size_t len = end ? (size_t)(end - s->p) : strlen(s->p);
    knot_point_t pts[KNOT_CANVAS_ARG_POINTS];
    int strokes = 0;

    if (!g_plot) {
        return refuse(k, "curve is not available in this build");
    }
    if (len == 0 || len >= sizeof args) {
        return refuse(k, "curve needs a variable, a range and two expressions: "
                         "curve t 0,6.28 t sin(t)");
    }
    memcpy(args, s->p, len);
    args[len] = '\0';
    s->p += len;
    if (!g_plot->begin(args, default_ink(k->s), k->why, k->cap)) {
        return -1;
    }
    for (;;) {
        uint16_t colour = default_ink(k->s);
        uint8_t pen = 3;
        const int n = g_plot->next(pts, KNOT_CANVAS_ARG_POINTS, &colour, &pen);
        knot_canvop_t *op;

        if (n < 0) {
            return -1;
        }
        if (n == 0) {
            break;
        }
        if (n < 2) {
            continue;
        }
        if (k->s->baked + n > KNOT_CANVAS_POINTS) {
            return refuse(k, "%d points of curves is the pool's whole; clear first",
                          KNOT_CANVAS_POINTS);
        }
        op = plan(k, KNOT_OP_CURVE);
        if (!op || name_it(k, op)) {
            return -1;
        }
        op->colour = colour;
        op->pen = pen;
        op->first = (uint16_t)k->s->baked;
        op->count = (uint16_t)n;
        memcpy(&k->s->bake[k->s->baked], pts, (size_t)n * sizeof *pts);
        k->s->baked = (uint16_t)(k->s->baked + n);
        strokes++;
    }
    if (!strokes) {
        return refuse(k, "curve draws nothing on the panel; widen view x0,x1,y0,y1");
    }
    return 0;
}

static int compile_erase(compile_t *k, scan_t *s)
{
    int x1, y1, x2, y2;
    knot_canvop_t *op;

    if (!point(s, &x1, &y1) || !point(s, &x2, &y2)) {
        return refuse(k, "erase needs two points: erase x1,y1 x2,y2");
    }
    if (within(k, x1, 0, KNOT_CANVAS_UNITS) || within(k, y1, 0, KNOT_CANVAS_UNITS) ||
        within(k, x2, 0, KNOT_CANVAS_UNITS) || within(k, y2, 0, KNOT_CANVAS_UNITS)) {
        return -1;
    }
    op = plan(k, KNOT_OP_ERASE);
    if (!op || name_it(k, op)) {
        return -1;
    }
    op->pen = 1;
    op->p[0] = (int16_t)x1;
    op->p[1] = (int16_t)y1;
    op->p[2] = (int16_t)x2;
    op->p[3] = (int16_t)y2;
    return 0;
}

static int compile_paper(compile_t *k, scan_t *s)
{
    char tok[16] = "";
    uint16_t colour;
    knot_canvop_t *op;

    if (!word(s, tok, sizeof tok)) {
        return refuse(k, "paper needs a colour: paper colour");
    }
    if (!knot_scene_colour(tok, &colour)) {
        return refuse(k, "no colour '%s'; use a name or #RGB", tok);
    }
    op = plan(k, KNOT_OP_PAPER);
    if (!op) {
        return -1;
    }
    op->colour = colour;
    return 0;
}

static void live_ids_text(const knot_scene_t *s, char *out, size_t cap)
{
    size_t at = 0;
    int listed = 0;

    out[0] = '\0';
    for (int id = 1; id <= 255; id++) {
        if (!id_live(s, (uint8_t)id)) {
            continue;
        }
        if (listed == 8) {
            snprintf(out + at, cap - at, ", ...");
            break;
        }
        int n = snprintf(out + at, cap - at, "%s%d", listed ? ", " : "", id);

        if (n < 0 || (size_t)n >= cap - at) {
            break;
        }
        at += (size_t)n;
        listed++;
    }
    if (!listed) {
        snprintf(out, cap, "none");
    }
}

/* The id a command names, or -1 with the refusal already written. Returning the
 * id rather than filling one in leaves no window between "parsed" and "used". */
static int target_of(compile_t *k, scan_t *s, const char *what)
{
    int v = 0;
    char ids[72];

    live_ids_text(k->s, ids, sizeof ids);
    if (!number(s, &v)) {
        return refuse(k, "%s needs an id; current ids: %s", what, ids);
    }
    if (within(k, v, 1, 255)) {
        return -1;
    }
    if (!id_live(k->s, (uint8_t)v)) {
        return refuse(k, "no shape %d; current ids: %s; create it before editing",
                      v, ids);
    }
    return v;
}

static int compile_fill(compile_t *k, scan_t *s)
{
    char tok[16] = "";
    uint16_t colour;
    knot_canvop_t *op;

    const int id = target_of(k, s, "fill");

    if (id < 0) {
        return -1;
    }
    if (!word(s, tok, sizeof tok)) {
        return refuse(k, "fill needs a colour: fill id colour");
    }
    if (!knot_scene_colour(tok, &colour)) {
        return refuse(k, "no colour '%s'; use a name or #RGB", tok);
    }
    op = plan(k, KNOT_OP_FILL);
    if (!op) {
        return -1;
    }
    op->target = (uint8_t)id;
    op->colour = colour;
    return 0;
}

static int compile_stroke_edit(compile_t *k, scan_t *s)
{
    char tok[16] = "";
    uint16_t colour;
    uint8_t pen = 0;
    const int id = target_of(k, s, "stroke");

    if (id < 0) {
        return -1;
    }
    if (!word(s, tok, sizeof tok)) {
        return refuse(k, "stroke needs a colour: stroke id colour [pen]");
    }
    if (!knot_scene_colour(tok, &colour)) {
        return refuse(k, "no colour '%s'; use a name or #RGB", tok);
    }
    if (take_pen(k, s, &pen) < 0) {
        return -1;
    }
    knot_canvop_t *op = plan(k, KNOT_OP_STROKE);

    if (!op) {
        return -1;
    }
    op->target = (uint8_t)id;
    op->colour = colour;
    op->pen = pen;
    return 0;
}

static int compile_move(compile_t *k, scan_t *s)
{
    int dx, dy;
    knot_canvop_t *op;
    const int id = target_of(k, s, "move");

    if (id < 0) {
        return -1;
    }
    if (!point(s, &dx, &dy)) {
        return refuse(k, "move needs a delta: move id dx,dy");
    }
    if (within(k, dx, -KNOT_CANVAS_UNITS, KNOT_CANVAS_UNITS) ||
        within(k, dy, -KNOT_CANVAS_UNITS, KNOT_CANVAS_UNITS)) {
        return -1;
    }
    op = plan(k, KNOT_OP_MOVE);
    if (!op) {
        return -1;
    }
    op->target = (uint8_t)id;
    op->p[0] = (int16_t)dx;
    op->p[1] = (int16_t)dy;
    return 0;
}

static int compile_position(compile_t *k, scan_t *s, const char *verb)
{
    char relation[12] = "";
    int other = 0;
    int mode = POS_XY;
    int gap = 0;
    const int id = target_of(k, s, verb);

    if (id < 0) {
        return -1;
    }
    if (strcmp(verb, "center")) {
        other = target_of(k, s, verb);
        if (other < 0) {
            return -1;
        }
        if (!word(s, relation, sizeof relation)) {
            return refuse(k, "%s needs a relation", verb);
        }
    } else {
        (void)word(s, relation, sizeof relation);
    }

    if (!strcmp(verb, "center")) {
        if (!relation[0] || !strcmp(relation, "both")) {
            mode = POS_XY;
        } else if (!strcmp(relation, "x")) {
            mode = POS_X;
        } else if (!strcmp(relation, "y")) {
            mode = POS_Y;
        } else {
            return refuse(k, "center takes x, y or both");
        }
    } else if (!strcmp(verb, "align")) {
        if (!strcmp(relation, "left")) mode = POS_LEFT;
        else if (!strcmp(relation, "right")) mode = POS_RIGHT;
        else if (!strcmp(relation, "top")) mode = POS_TOP;
        else if (!strcmp(relation, "bottom")) mode = POS_BOTTOM;
        else if (!strcmp(relation, "center")) mode = POS_CENTER;
        else if (!strcmp(relation, "middle")) mode = POS_MIDDLE;
        else return refuse(k, "unknown alignment '%s'", relation);
    } else {
        if (!strcmp(relation, "above")) mode = POS_ABOVE;
        else if (!strcmp(relation, "below")) mode = POS_BELOW;
        else if (!strcmp(relation, "left")) mode = POS_BEFORE;
        else if (!strcmp(relation, "right")) mode = POS_AFTER;
        else return refuse(k, "unknown placement '%s'", relation);
        if (!number(s, &gap)) {
            gap = 0;
        } else if (within(k, gap, 0, KNOT_CANVAS_UNITS)) {
            return -1;
        }
    }

    knot_canvop_t *op = plan(k, KNOT_OP_POSITION);

    if (!op) {
        return -1;
    }
    op->target = (uint8_t)id;
    op->p[0] = (int16_t)other;
    op->p[1] = (int16_t)mode;
    op->p[2] = (int16_t)gap;
    return 0;
}

#define ANIMATE_STEPS 10

static int compile_animate(compile_t *k, scan_t *s)
{
    int dx, dy, ms;
    const int id = target_of(k, s, "animate");

    if (id < 0) {
        return -1;
    }
    if (!point(s, &dx, &dy) || !number(s, &ms)) {
        return refuse(k, "animate needs a delta and duration: animate id dx,dy ms");
    }
    if (within(k, dx, -KNOT_CANVAS_UNITS, KNOT_CANVAS_UNITS) ||
        within(k, dy, -KNOT_CANVAS_UNITS, KNOT_CANVAS_UNITS) ||
        within(k, ms, 100, 655350)) {
        return -1;
    }
    const uint32_t started = k->at;

    for (int step = 1; step <= ANIMATE_STEPS; step++) {
        k->at = started + (uint32_t)ms * (uint32_t)step / ANIMATE_STEPS;
        knot_canvop_t *op = plan(k, KNOT_OP_MOVE);

        if (!op) {
            return -1;
        }
        op->target = (uint8_t)id;
        op->flags = KNOT_OP_PIXELS;
        op->p[0] = (int16_t)(px_x(dx * step / ANIMATE_STEPS) -
                             px_x(dx * (step - 1) / ANIMATE_STEPS));
        op->p[1] = (int16_t)(px_y(dy * step / ANIMATE_STEPS) -
                             px_y(dy * (step - 1) / ANIMATE_STEPS));
    }
    k->at = started + (uint32_t)ms;
    return 0;
}

static int compile_orbit(compile_t *k, scan_t *s)
{
    int cx, cy, rx, ry, ms;
    const int id = target_of(k, s, "orbit");

    if (id < 0) {
        return -1;
    }
    if (!point(s, &cx, &cy) || !point(s, &rx, &ry) || !number(s, &ms)) {
        return refuse(k, "orbit needs centre, radii and period: orbit id cx,cy rx,ry ms");
    }
    if (within(k, cx, 0, KNOT_CANVAS_UNITS) || within(k, cy, 0, KNOT_CANVAS_UNITS) ||
        within(k, rx, 1, KNOT_CANVAS_UNITS) || within(k, ry, 1, KNOT_CANVAS_UNITS) ||
        within(k, ms, 100, 655350)) {
        return -1;
    }
    knot_canvop_t *op = plan(k, KNOT_OP_ORBIT);

    if (!op) {
        return -1;
    }
    op->target = (uint8_t)id;
    op->period = (uint16_t)((ms + 5) / 10);
    op->p[0] = (int16_t)cx;
    op->p[1] = (int16_t)cy;
    op->p[2] = (int16_t)rx;
    op->p[3] = (int16_t)ry;
    return 0;
}

static int compile_scale(compile_t *k, scan_t *s)
{
    int pct = 0;
    knot_canvop_t *op;
    const int id = target_of(k, s, "scale");

    if (id < 0) {
        return -1;
    }
    if (!number(s, &pct)) {
        return refuse(k, "scale needs a percentage: scale id pct");
    }
    if (within(k, pct, 1, 1000)) {
        return -1;
    }
    op = plan(k, KNOT_OP_SCALE);
    if (!op) {
        return -1;
    }
    op->target = (uint8_t)id;
    op->p[0] = (int16_t)pct;
    return 0;
}

static int compile_del(compile_t *k, scan_t *s)
{
    knot_canvop_t *op;
    const int id = target_of(k, s, "del");

    if (id < 0) {
        return -1;
    }
    op = plan(k, KNOT_OP_DEL);
    if (!op) {
        return -1;
    }
    op->target = (uint8_t)id;
    id_clear(k->s, (uint8_t)id);
    if (k->s->path == id) {
        k->s->path = 0;
    }
    return 0;
}

/* `text x,y "words"` puts a caption on the picture itself, so it is drawn, moved,
 * hidden and cleared with everything else rather than living on the face. */
static int compile_text(compile_t *k, scan_t *s)
{
    char words[KNOT_CANVAS_WORD + 1];
    int x, y;
    uint16_t colour = default_ink(k->s);
    knot_canvop_t *op;
    int has_colour;

    if (!point(s, &x, &y)) {
        return refuse(k, "text needs a position: text x,y \"words\" [colour]");
    }
    if (within(k, x, 0, KNOT_CANVAS_UNITS) || within(k, y, 0, KNOT_CANVAS_UNITS)) {
        return -1;
    }
    if (!quoted(s, words, sizeof words)) {
        return refuse(k, "text needs its words in quotes, at most %d characters: "
                         "text %d,%d \"hello\"", KNOT_CANVAS_WORD, x, y);
    }
    has_colour = take_colour(k, s, &colour);
    if (has_colour < 0) {
        return -1;
    }
    int scale = 1, wrap = 0;

    if (number(s, &scale) && within(k, scale, 1, 4)) {
        return -1;
    }
    if (number(s, &wrap) && within(k, wrap, 0, KNOT_CANVAS_UNITS)) {
        return -1;
    }
    op = plan(k, KNOT_OP_TEXT);
    if (!op) {
        return -1;
    }
    op->text = keep_words(k, words, strlen(words));
    if (!op->text) {
        return -1;
    }
    if (name_it(k, op)) {
        return -1;
    }
    op->colour = colour;
    op->pen = (uint8_t)scale;
    op->p[0] = (int16_t)x;
    op->p[1] = (int16_t)y;
    op->p[2] = (int16_t)wrap;
    return 0;
}

/* An image surface by name, in a rectangle. The name is resolved while the
 * model is still in the conversation: a name no caller published is refused
 * here, not discovered at band time as a hole in the picture. */
static int compile_image(compile_t *k, scan_t *s)
{
    char name[KNOT_CANVAS_IMAGE_NAME];
    int x1, y1, x2, y2;
    knot_canvop_t *op;

    if (!word(s, name, sizeof name)) {
        return refuse(k, "image needs a name: image name x1,y1 x2,y2");
    }

    const int index = knot_canvas_image_find(name);

    if (index < 0) {
        return refuse(k, "image: no picture named \"%s\"; publish one first",
                      name);
    }
    if (!point(s, &x1, &y1) || !point(s, &x2, &y2)) {
        return refuse(k, "image needs two points: image %s x1,y1 x2,y2", name);
    }
    if (within(k, x1, 0, KNOT_CANVAS_UNITS) || within(k, y1, 0, KNOT_CANVAS_UNITS) ||
        within(k, x2, 0, KNOT_CANVAS_UNITS) || within(k, y2, 0, KNOT_CANVAS_UNITS)) {
        return -1;
    }

    op = plan(k, KNOT_OP_IMAGE);
    if (!op || name_it(k, op)) {
        return -1;
    }

    op->first = (uint8_t)index;
    op->pen = 1;
    op->p[0] = (int16_t)x1;
    op->p[1] = (int16_t)y1;
    op->p[2] = (int16_t)x2;
    op->p[3] = (int16_t)y2;
    return 0;
}

/* A name for a shape, so the picture says which curve is the temperature. It is
 * an entry like any other: a name is part of what was drawn, and a replay that
 * skipped it would hand the model a picture it could not read. */
static int compile_label(compile_t *k, scan_t *s)
{
    char words[KNOT_CANVAS_WORD + 1];
    knot_canvop_t *op;
    const int id = target_of(k, s, "label");

    if (id < 0) {
        return -1;
    }
    if (!quoted(s, words, sizeof words)) {
        return refuse(k, "label needs its name in quotes: label %d \"words\"", id);
    }
    op = plan(k, KNOT_OP_LABEL);
    if (!op) {
        return -1;
    }
    op->target = (uint8_t)id;
    op->text = keep_words(k, words, strlen(words));
    return op->text ? 0 : -1;
}

/* The title is a property of the surface, not a shape: no shape can cover it and
 * a picture that only half arrived still says what it is. `title` on its own
 * clears the one there is. */
static int compile_title(compile_t *k, scan_t *s)
{
    char words[KNOT_CANVAS_WORD + 1] = "";
    uint16_t colour = default_ink(k->s);
    knot_canvop_t *op;
    int has_colour;

    if (!quoted(s, words, sizeof words)) {
        words[0] = '\0';
    }
    has_colour = take_colour(k, s, &colour);
    if (has_colour < 0) {
        return -1;
    }
    op = plan(k, KNOT_OP_TITLE);
    if (!op) {
        return -1;
    }
    if (words[0]) {
        op->text = keep_words(k, words, strlen(words));
        if (!op->text) {
            return -1;
        }
    }
    op->colour = colour;
    return 0;
}

/* One token of digits and commas: a chart's numbers. Kept as written so the
 * prompt reads back exactly what was asked for, and so replay needs no float. */
static bool numbers(scan_t *s, char *out, size_t cap, int *count)
{
    size_t n = 0;
    int values = 0;
    bool in_number = false;

    skip(s);
    while (digit(*s->p) || *s->p == '-' || *s->p == ',') {
        if (n + 1 >= cap) {
            return false;
        }
        if (*s->p == ',') {
            if (!in_number) {
                return false;
            }
            in_number = false;
        } else if (!in_number) {
            in_number = true;
            values++;
        }
        out[n++] = *s->p++;
    }
    out[n] = '\0';
    if (!values) {
        return false;
    }
    *count = values;
    return true;
}

/* `chart line x1,y1 x2,y2 v1,v2,...` draws its box and its data, and keeps the
 * numbers rather than the ink: a second series can then be added to the same
 * axes, and the prompt can say what the first one held. Bars hang from the lower
 * edge of the box, a line joins the values across it. */
static int compile_chart(compile_t *k, scan_t *s)
{
    char kind[8] = "";
    char data[64] = "";
    int x1, y1, x2, y2;
    int n = 0;
    uint16_t colour = default_ink(k->s);
    uint8_t pen = 2;
    knot_canvop_t *op;
    int has_colour;

    if (!word(s, kind, sizeof kind) || (strcmp(kind, "line") && strcmp(kind, "bar"))) {
        return refuse(k, "chart takes line or bar: chart bar x1,y1 x2,y2 v1,v2,...");
    }
    if (!point(s, &x1, &y1) || !point(s, &x2, &y2)) {
        return refuse(k, "chart needs a box: chart %s x1,y1 x2,y2 v1,v2,...", kind);
    }
    if (within(k, x1, 0, KNOT_CANVAS_UNITS) || within(k, y1, 0, KNOT_CANVAS_UNITS) ||
        within(k, x2, 0, KNOT_CANVAS_UNITS) || within(k, y2, 0, KNOT_CANVAS_UNITS)) {
        return -1;
    }
    if (!numbers(s, data, sizeof data, &n)) {
        return refuse(k, "chart needs its numbers as one list: 12,15,9,22");
    }
    if (n < 2) {
        return refuse(k, "chart needs at least two numbers: 12,15,9");
    }
    has_colour = take_colour(k, s, &colour);
    if (has_colour < 0) {
        return -1;
    }
    if (take_pen(k, s, &pen) < 0) {
        return -1;
    }
    op = plan(k, KNOT_OP_CHART);
    if (!op || name_it(k, op)) {
        return -1;
    }
    op->text = keep_words(k, data, strlen(data));
    if (!op->text) {
        return -1;
    }
    op->colour = colour;
    op->pen = pen;
    op->flags = (uint8_t)(strcmp(kind, "bar") ? 0 : KNOT_SHAPE_FILLED);
    op->p[0] = (int16_t)x1;
    op->p[1] = (int16_t)y1;
    op->p[2] = (int16_t)x2;
    op->p[3] = (int16_t)y2;
    return 0;
}

/* --- control ----------------------------------------------------------------
 * These act now instead of going into the log: they are directions for the
 * player, not part of the picture. `clear` is a reset rather than an entry,
 * because the log is the picture and half of one cannot be replayed from its own
 * start. */
static void restart(knot_scene_t *s, uint32_t now_ms)
{
    /* Only what replay rebuilds is emptied. The words in the pool are what the
     * entries point at, so they outlive the table exactly as the log does - and a
     * loop that copied them back on every wrap would be paying 512 bytes a frame
     * for nothing. */
    s->canvas.count = 0;
    s->canvas.points = 0;
    s->cursor = 0;
    s->base = 0;
    s->t0 = now_ms;
    s->lost = 0;
    s->running = 1;
    changed(&s->canvas);
}

static void clear_all(knot_scene_t *s, uint32_t now_ms)
{
    /* What the surface keeps across an emptying: the paper it was told to wear,
     * and whether it is in front of the panel. `clear` starts a new picture; it
     * is not a way to put the canvas away. */
    const uint16_t paper = s->canvas.paper;
    const uint8_t shown = s->shown;

    memset(s, 0, sizeof *s);
    s->canvas.paper = paper;
    s->shown = shown;
    s->t0 = now_ms;
    s->running = 0;
    changed(&s->canvas);
}

static int control(compile_t *k, const char *verb, scan_t *s, uint32_t now_ms)
{
    knot_scene_t *sc = k->s;

    if (!strcmp(verb, "play")) {
        if (sc->running) {
            return 0;
        }
        if (sc->cursor == sc->count && !sc->loop) {
            restart(sc, now_ms);
            return 0;
        }
        sc->t0 = now_ms;
        sc->running = 1;
        return 0;
    }
    if (!strcmp(verb, "loop")) {
        sc->loop = 1;
        restart(sc, now_ms);
        return 0;
    }
    if (!strcmp(verb, "stop")) {
        if (sc->running) {
            sc->base = knot_scene_elapsed(sc, now_ms);
            sc->running = 0;
        }
        return 0;
    }
    if (!strcmp(verb, "clear")) {
        clear_all(sc, now_ms);
        k->mark = sc->count;
        k->baked = sc->baked;
        k->texts = sc->canvas.texts;
        k->lost = sc->lost;
        k->ids = sc->ids;
        k->path = sc->path;
        k->cursor = sc->cursor;
        k->t0 = sc->t0;
        k->base = sc->base;
        k->running = sc->running;
        k->loop = sc->loop;
        k->shown = sc->shown;
        memcpy(k->issued, sc->issued, sizeof k->issued);
        return 0;
    }
    /* The canvas is a layer, not a face: it is put in front of the panel and
     * taken behind it, and while it is behind nothing animates and no band is
     * computed. */
    if (!strcmp(verb, "show")) {
        sc->shown = 1;
        return 0;
    }
    if (!strcmp(verb, "hide")) {
        sc->shown = 0;
        return 0;
    }
    if (!strcmp(verb, "wait")) {
        int ms = 0;

        if (!number(s, &ms)) {
            return refuse(k, "wait needs a duration: wait ms");
        }
        if (within(k, ms, 0, 655350)) {
            return -1;
        }
        k->at += (uint32_t)ms;
        return 0;
    }
    return refuse(k, "unknown verb: %s", verb);
}

/* --- the entry point -------------------------------------------------------- */

/* Which ids this call added, and how much of it the replay has already dropped.
 * Both answer one question — "did what I wrote land as what I meant?" — because
 * every edit verb accepts a wrong id without complaint and a full table drops an
 * entry without refusing the script. */
static void knot_scene_answer(const knot_scene_t *s, const compile_t *k,
                              knot_scene_answer_t *out)
{
    out->queued = (int)(s->count - k->mark);
    out->lost = (uint16_t)(s->lost - k->lost);

    /* What the board holds after this call, which is not `queued`: a script that
     * clears and draws again queues two entries and leaves two shapes, and `del`
     * leaves a hole in the table that is not a shape. The model is asked "how
     * many are there" right after it draws, so the answer says it here instead
     * of leaving a second `stat` call to be spent on it. */
    out->standing = (uint8_t)standing(&s->canvas);
    out->shown = s->shown;
    out->running = s->running;
    for (int i = 0; i < s->canvas.count; i++) {
        if (s->canvas.shape[i].kind != KNOT_SHAPE_NONE &&
            s->canvas.shape[i].orbit_period) {
            out->orbits++;
        }
    }

    for (int id = 1; id <= 255; id++) {
        const uint8_t bit = (uint8_t)(1u << ((id - 1) & 7));

        if (!(s->issued[(id - 1) >> 3] & bit) || (k->issued[(id - 1) >> 3] & bit)) {
            continue;
        }
        if (out->ids < (uint8_t)(sizeof out->id)) {
            out->id[out->ids++] = (uint8_t)id;
        }
        out->total++;
    }
}

int knot_scene_script(knot_scene_t *s, const char *text, uint32_t now_ms,
                      knot_scene_answer_t *answer, char *why, size_t cap)
{
    /* The board serialises calls with its scene lock. A static full snapshot in
     * external RAM keeps internal RAM and the caller's stack free while making
     * clear/edit/replay failures equally reversible, including active orbits. */
    static knot_scene_t before KNOT_EXT_RAM_BSS;

    memcpy(&before, s, sizeof before);
    /* A storyboard that has played out has nothing left to time, yet its clock
     * keeps running. Eleven minutes after the last drawing the elapsed time no
     * longer fits the 16-bit due a shape carries, and a plain `rect` is refused
     * with "1305s is past the 655 s a storyboard can hold" on a board that merely
     * went uncleared. Nothing is pending, so the new script times itself from
     * now - and keeps running, because the entries it adds still have to play. */
    if (!s->loop && s->cursor >= s->count) {
        s->base = 0;
        s->t0 = now_ms;
    }

    compile_t k = { .s = s, .now = now_ms, .at = 0,
                    .why = why, .cap = cap, .mark = s->count, .baked = s->baked,
                    .texts = s->canvas.texts, .lost = s->lost, .ids = s->ids,
                    .path = s->path, .cursor = s->cursor, .t0 = s->t0,
                    .base = s->base, .running = s->running, .loop = s->loop,
                    .shown = s->shown };
    scan_t in = { .p = text };
    int rc = 0;

    memcpy(k.issued, s->issued, sizeof k.issued);
    if (answer) {
        memset(answer, 0, sizeof *answer);
    }
    if (!text) {
        return 0;
    }
    if (why && cap) {
        why[0] = '\0';
    }
    /* The high-water mark of what is drawn, and it follows `clear` down: a script
     * that empties the board and draws again is still a script that drew. */
    uint16_t drawn = s->count;

    for (;;) {
        char verb[16];

        skip(&in);
        while (*in.p == ';') {
            in.p++;
            skip(&in);
        }
        if (!*in.p) {
            break;
        }
        if (*in.p == '+') {
            int ms = 0;

            in.p++;
            if (!number(&in, &ms)) {
                rc = refuse(&k, "a delay needs milliseconds: +200");
            } else if (within(&k, ms, 0, 655350)) {
                rc = -1;
            } else {
                k.at += (uint32_t)ms;
            }
            if (rc) {
                break;
            }
        }
        if (!word(&in, verb, sizeof verb)) {
            rc = refuse(&k, "expected a verb after ';'");
        } else if (!strcmp(verb, "rect")) {
            rc = compile_rect(&k, &in);
        } else if (!strcmp(verb, "circle")) {
            rc = compile_circle(&k, &in);
        } else if (!strcmp(verb, "ellipse")) {
            rc = compile_ellipse(&k, &in);
        } else if (!strcmp(verb, "tri")) {
            rc = compile_tri(&k, &in);
        } else if (!strcmp(verb, "poly")) {
            rc = compile_poly(&k, &in);
        } else if (!strcmp(verb, "arrow")) {
            rc = compile_arrow(&k, &in);
        } else if (!strcmp(verb, "line")) {
            rc = compile_stroke(&k, &in, KNOT_OP_LINE, verb);
        } else if (!strcmp(verb, "path")) {
            rc = compile_stroke(&k, &in, KNOT_OP_PATH, verb);
        } else if (!strcmp(verb, "to")) {
            rc = compile_to(&k, &in);
        } else if (!strcmp(verb, "bend")) {
            rc = compile_bend(&k, &in);
        } else if (!strcmp(verb, "close")) {
            rc = compile_close(&k);
        } else if (!strcmp(verb, "dot")) {
            rc = compile_stroke(&k, &in, KNOT_OP_DOT, verb);
        } else if (!strcmp(verb, "curve")) {
            rc = compile_curve(&k, &in);
        } else if (!strcmp(verb, "chart")) {
            rc = compile_chart(&k, &in);
        } else if (!strcmp(verb, "image")) {
            rc = compile_image(&k, &in);
        } else if (!strcmp(verb, "text")) {
            rc = compile_text(&k, &in);
        } else if (!strcmp(verb, "label")) {
            rc = compile_label(&k, &in);
        } else if (!strcmp(verb, "title")) {
            rc = compile_title(&k, &in);
        } else if (!strcmp(verb, "erase")) {
            rc = compile_erase(&k, &in);
        } else if (!strcmp(verb, "paper")) {
            rc = compile_paper(&k, &in);
        } else if (!strcmp(verb, "fill")) {
            rc = compile_fill(&k, &in);
        } else if (!strcmp(verb, "stroke")) {
            rc = compile_stroke_edit(&k, &in);
        } else if (!strcmp(verb, "move")) {
            rc = compile_move(&k, &in);
        } else if (!strcmp(verb, "animate")) {
            rc = compile_animate(&k, &in);
        } else if (!strcmp(verb, "orbit")) {
            rc = compile_orbit(&k, &in);
        } else if (!strcmp(verb, "center") || !strcmp(verb, "align") ||
                   !strcmp(verb, "place")) {
            rc = compile_position(&k, &in, verb);
        } else if (!strcmp(verb, "scale")) {
            rc = compile_scale(&k, &in);
        } else if (!strcmp(verb, "del")) {
            rc = compile_del(&k, &in);
        } else {
            rc = control(&k, verb, &in, now_ms);
        }
        if (rc) {
            break;
        }
        /* Drawing is showing. A picture queued behind the panel is a picture
         * nobody sees, and it used to be the model's job to know the verb that
         * brought it out. Whatever queued an entry puts the canvas in front, and
         * because the loop is in the order the script was said, a `hide` after it
         * still takes it away and a drawing after that brings it back. */
        if (s->count > drawn) {
            s->shown = 1;
        }
        drawn = s->count;
    }
    if (rc) {
        memcpy(s, &before, sizeof before);
        return -1;
    }
    /* The clock starts on the first entry of an idle scene: a drawing without a
     * delay should reach the panel without anyone saying `play`. */
    if (s->count > k.mark && !s->running && s->cursor == 0 && s->base == 0) {
        s->t0 = now_ms;
        s->running = 1;
    }
    /* Apply what is already due, on the tool's own thread and under the same lock
     * the paint task takes. Replay is where a full shape table or an exhausted
     * vertex pool shows up, and a drop the answer does not mention is a drop
     * nobody hears about. The paint task applies the rest as its clock arrives. */
    knot_scene_step(s, now_ms);
    if (answer) {
        knot_scene_answer(s, &k, answer);
    }
    return (int)(s->count - k.mark);
}

uint32_t knot_scene_elapsed(const knot_scene_t *s, uint32_t now_ms)
{
    return s->running ? s->base + (now_ms - s->t0) : s->base;
}

bool knot_scene_shown(const knot_scene_t *s)
{
    return s->shown != 0;
}

void knot_scene_show(knot_scene_t *s, bool on)
{
    s->shown = on ? 1 : 0;
}

bool knot_scene_drawn(const knot_scene_t *s)
{
    return s->canvas.count != 0;
}

bool knot_scene_late(const knot_scene_t *s, uint32_t now_ms)
{
    /* Tenths, because an entry's due time is in tenths of a second and a millisecond
     * comparison would call every entry late. */
    return s->running && s->cursor < s->count &&
           (uint32_t)s->op[s->cursor].due * 10u < knot_scene_elapsed(s, now_ms);
}

void knot_scene_step(knot_scene_t *s, uint32_t now_ms)
{
    uint32_t elapsed;

    if (!s->running) {
        return;
    }
    /* The wrap waits for the step after the last entry, so the final frame of a
     * storyboard is a picture a person gets to see rather than one that exists
     * only inside the call that drew it. */
    if (s->cursor == s->count && s->count) {
        if (!s->loop) {
            orbit_update(&s->canvas, knot_scene_elapsed(s, now_ms));
            return;
        }
        restart(s, now_ms);
    }
    elapsed = knot_scene_elapsed(s, now_ms);
    while (s->cursor < s->count && (uint32_t)s->op[s->cursor].due * 10u <= elapsed) {
        apply(s, &s->op[s->cursor]);
        s->cursor++;
    }
    orbit_update(&s->canvas, elapsed);
}

int knot_scene_image(knot_scene_t *s, int index, int x, int y, int w, int h,
                     uint32_t now_ms)
{
    if (!s || index < 0 || index >= KNOT_CANVAS_IMAGES || w <= 0 || h <= 0)
        return -1;

    /* The camera publishes a new frame every look; the shape that carries it is
     * the same rectangle, so moving it is cheaper than a second shape and does
     * not spend the table. A `clear` removes it, and the next look adds it back. */
    for (int i = 0; i < s->canvas.count; i++) {
        knot_shape_t *sh = &s->canvas.shape[i];

        if (sh->kind == KNOT_SHAPE_IMAGE && sh->first == index) {
            sh->x = (int16_t)x;
            sh->y = (int16_t)y;
            sh->w = (int16_t)w;
            sh->h = (int16_t)h;
            changed(&s->canvas);
            return sh->id;
        }
    }

    if (s->count >= KNOT_CANVAS_OPS)
        return -1;

    knot_canvop_t *op = &s->op[s->count];

    memset(op, 0, sizeof *op);
    op->verb = KNOT_OP_IMAGE;
    op->due = (uint16_t)(knot_scene_elapsed(s, now_ms) / 10u);
    op->target = id_issue(s);

    if (!op->target)
        return -1;

    op->first = (uint8_t)index;
    op->pen = 1;
    op->p[0] = (int16_t)un_x(x);
    op->p[1] = (int16_t)un_y(y);
    op->p[2] = (int16_t)un_x(x + w);
    op->p[3] = (int16_t)un_y(y + h);
    s->count++;

    /* A picture shown on a stopped scene is a picture that never lands: the
     * replay only walks while the clock runs, and a still photo has no storyboard
     * to start it. Start it here, the same way `knot_scene_script` does for a
     * drawing. */
    if (!s->running) {
        s->t0 = now_ms;
        s->running = 1;
    }

    knot_scene_step(s, now_ms);
    return op->target;
}

void knot_scene_reset(knot_scene_t *s)
{
    memset(s, 0, sizeof *s);
    changed(&s->canvas);
}

/* --- stat ------------------------------------------------------------------- */

static void put(char *out, size_t cap, size_t *at, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (*at + 1 >= cap) {
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(out + *at, cap - *at, fmt, ap);
    va_end(ap);
    if (n > 0) {
        *at += (size_t)n;
        if (*at >= cap) {
            *at = cap - 1;
        }
    }
}

static const char *kind_of(const knot_shape_t *s)
{
    switch (s->kind) {
    case KNOT_SHAPE_RECT:
        return (s->flags & KNOT_SHAPE_PAPER) ? "erase" : "rect";
    case KNOT_SHAPE_ELLIPSE:
        return s->w == s->h ? "circle" : "ellipse";
    case KNOT_SHAPE_POLY:
        return s->count == 3 ? "tri" : "poly";
    case KNOT_SHAPE_LINE:
        return s->count > 2 ? "path" : "line";
    case KNOT_SHAPE_TEXT:
        return "text";
    case KNOT_SHAPE_IMAGE:
        return "image";
    default:
        return "?";
    }
}

static void stat_shape(const knot_canvas_t *c, const knot_shape_t *sh, size_t *at,
                       char *out, size_t cap)
{
    const uint16_t colour = (sh->flags & KNOT_SHAPE_PAPER)
                                ? c->paper
                                : ((sh->flags & KNOT_SHAPE_FILLED) ? sh->fill
                                                                  : sh->stroke);
    const char *name = knot_scene_colour_name(colour);

    put(out, cap, at, "; %u %s %d,%d %dx%d", (unsigned)sh->id, kind_of(sh),
        un_x(sh->x), un_y(sh->y), un_x(sh->w), un_y(sh->h));
    if (sh->kind == KNOT_SHAPE_IMAGE) {
        const knot_canvas_image_t *im = knot_canvas_image_at(sh->first);

        if (im)
            put(out, cap, at, " %s", im->name);
    } else if (name) {
        put(out, cap, at, " %s", name);
    } else {
        put(out, cap, at, " #%04x", colour);
    }
    if (sh->count) {
        put(out, cap, at, " %u pts", (unsigned)sh->count);
    }
    if (sh->orbit_period) {
        put(out, cap, at, " orbit %u.%us", sh->orbit_period / 100u,
            (sh->orbit_period % 100u) / 10u);
    }
    if (sh->kind == KNOT_SHAPE_TEXT) {
        if (sh->text_scale > 1) {
            put(out, cap, at, " size %u", sh->text_scale);
        }
        if (sh->text_wrap) {
            put(out, cap, at, " wrap %u", un_x(sh->text_wrap));
        }
        if (sh->text_missing) {
            put(out, cap, at, " missing-glyph");
        }
    }
    if (sh->text) {
        put(out, cap, at, " \"%s\"", knot_canvas_says(c, sh->text));
    }
}

/* The picture's one-line summary: the shape count, the two tables' fill, the
 * clock, the layer, the paper and any drops. This is the head of what `stat`
 * returns, split out so the handback can carry it without depending on the
 * `;` separator the per-shape list uses below. A reader of this line - a model
 * asking "what is actually there" - gets the same words whether it reads them
 * here or at the head of a full `stat`. */
size_t knot_scene_summary(const knot_scene_t *s, uint32_t now_ms, char *out,
                          size_t cap)
{
    size_t at = 0;
    const uint32_t ms = knot_scene_elapsed(s, now_ms);
    const char *paper = knot_scene_colour_name(s->canvas.paper);

    if (!cap) {
        return 0;
    }
    out[0] = '\0';
    /* Both tables are in the header because both are walls a script can reach:
     * the log stops at 64 entries, the vertex pool at 128 points. A model that
     * sees `84/128 pts` knows a curve is affordable and two long ones are not.
     *
     * The shape count is stated rather than left to be counted from the entries
     * below, and it is not the op count: `clear`, `paper` and `del` are ops that
     * leave no shape behind, so a model reading only the first number answered
     * "how many shapes" with the size of the script it had written. */
    put(out, cap, &at, "%u shapes, %u/%d ops, %u/%d pts, t %u.%us %s%s",
        standing(&s->canvas), (unsigned)s->count, KNOT_CANVAS_OPS,
        (unsigned)s->canvas.points, KNOT_CANVAS_POINTS, (unsigned)(ms / 1000u),
        (unsigned)((ms % 1000u) / 100u), s->running ? "running" : "stopped",
        s->loop ? " loop" : "");
    /* The layer is a fact about a picture, so it is stated only when one exists:
     * "0 shapes, behind" reads as a picture hidden from the glass, and a model
     * that believes one is hidden asks for it to be brought out. */
    if (standing(&s->canvas) > 0)
        put(out, cap, &at, "%s", s->shown ? ", in front" : ", behind");
    if (paper) {
        put(out, cap, &at, ", paper %s", paper);
    } else {
        put(out, cap, &at, ", paper #%04x", s->canvas.paper);
    }
    if (s->canvas.title) {
        put(out, cap, &at, ", titled");
    }
    if (s->lost) {
        put(out, cap, &at, ", %u dropped", (unsigned)s->lost);
    }
    return at;
}

void knot_scene_stat(const knot_scene_t *s, uint32_t now_ms, unsigned id, char *out,
                     size_t cap)
{
    size_t at;

    if (!cap) {
        return;
    }
    at = knot_scene_summary(s, now_ms, out, cap);

    /* One shape, in full: the box it holds and the vertices under it, because a
     * model editing a picture needs the ink, not only where it is. */
    if (id) {
        bool found = false;

        for (int i = 0; i < s->canvas.count; i++) {
            const knot_shape_t *sh = &s->canvas.shape[i];

            if (sh->kind == KNOT_SHAPE_NONE || sh->id != id) {
                continue;
            }
            found = true;
            stat_shape(&s->canvas, sh, &at, out, cap);
            for (int p = 0; p < sh->count && at + 12 < cap; p++) {
                put(out, cap, &at, " %d,%d",
                    un_x(s->canvas.point[sh->first + p].x),
                    un_y(s->canvas.point[sh->first + p].y));
            }
        }
        if (!found) {
            put(out, cap, &at, "; no shape %u", id);
        }
        return;
    }
    for (int i = 0; i < s->canvas.count; i++) {
        if (s->canvas.shape[i].kind != KNOT_SHAPE_NONE) {
            stat_shape(&s->canvas, &s->canvas.shape[i], &at, out, cap);
        }
    }
}
