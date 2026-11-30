/* Rasterizing a canvas band.
 *
 * Every shape ends up as horizontal spans on the rows of the band, which is the
 * one operation an RGB565 panel actually accepts. Curves are walked in integers:
 * a disc's half-width is the square root of the row's height above the centre,
 * and a triangle's row is the first and last place its outline crosses.
 *
 * The spans are written straight into the caller's band. There is no intermediate
 * 1-bit picture and no full frame, so a shape costs only the rows it covers and a
 * band that nothing touches costs nothing.
 */
#include "canvas.h"

#include <string.h>

/* Largest integer whose square does not exceed n. A curve needs one root per row,
 * and the walk below costs no divide and no float, so a band's time stays a
 * function of its rows rather than of the core's mood. */
static int32_t isqrt32(int32_t n)
{
    int32_t res = 0;
    int32_t bit = 1 << 12;

    if (n <= 0) {
        return 0;
    }
    while (bit > n) {
        bit >>= 2;
    }
    while (bit) {
        if (n >= res + bit) {
            n -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

typedef struct {
    uint16_t *out;
    int       y0;
    int       rows;
} band_t;

/* The only place a pixel is written. Clipping is here and nowhere else, so no
 * shape has to know where the band starts or where the picture ends. */
static void span(const band_t *b, int y, int x1, int x2, uint16_t colour)
{
    uint16_t *row;

    if (y < b->y0 || y >= b->y0 + b->rows) {
        return;
    }
    if (x1 < 0) {
        x1 = 0;
    }
    if (x2 > KNOT_CANVAS_WIDTH - 1) {
        x2 = KNOT_CANVAS_WIDTH - 1;
    }
    if (x1 > x2) {
        return;
    }
    row = b->out + (size_t)(y - b->y0) * KNOT_CANVAS_WIDTH;
    for (int x = x1; x <= x2; x++) {
        row[x] = colour;
    }
}

/* Pen width to radius: a one-pixel pen is one pixel, not three. */
static int radius(const knot_shape_t *s)
{
    return s->pen / 2;
}

/* A disc of radius r: each row's half-width is sqrt(r^2 - dy^2). */
static void disc(const band_t *b, int cx, int cy, int r, uint16_t colour)
{
    for (int dy = -r; dy <= r; dy++) {
        const int half = (int)isqrt32(r * r - dy * dy);

        span(b, cy + dy, cx - half, cx + half, colour);
    }
}

/* A stroke along a segment, stamped as discs: a pen that walks the line is what
 * makes a joint round instead of notched. */
static void stroke(const band_t *b, int x1, int y1, int x2, int y2, int r,
                   uint16_t colour)
{
    const int dx = x2 - x1;
    const int dy = y2 - y1;
    const int steps = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy)
                          ? (dx < 0 ? -dx : dx)
                          : (dy < 0 ? -dy : dy);

    if (steps == 0) {
        disc(b, x1, y1, r, colour);
        return;
    }
    /* One stamp per pixel of the longer axis: closer than that and the stamps
     * overlap into the same span, further and the line goes dotted. */
    for (int i = 0; i <= steps; i++) {
        const int x = x1 + (int)((int64_t)dx * i / steps);
        const int y = y1 + (int)((int64_t)dy * i / steps);

        disc(b, x, y, r, colour);
    }
}

/* One edge of a polygon where it crosses row y, folded into the row's extent. */
static void cross(int x1, int y1, int x2, int y2, int y, int *lo, int *hi)
{
    if ((y < y1 && y < y2) || (y > y1 && y > y2)) {
        return;
    }
    if (y1 == y2) {
        /* A horizontal edge is the row itself, so both ends count. */
        *lo = x1 < *lo ? x1 : *lo;
        *lo = x2 < *lo ? x2 : *lo;
        *hi = x1 > *hi ? x1 : *hi;
        *hi = x2 > *hi ? x2 : *hi;
        return;
    }
    const int x = x1 + (int)((int64_t)(y - y1) * (x2 - x1) / (y2 - y1));

    *lo = x < *lo ? x : *lo;
    *hi = x > *hi ? x : *hi;
}

/* Every row of a polygon is the smallest and largest crossing of its outline,
 * which is the whole picture for shapes without holes — the only kind a drawing
 * made of a few strokes produces. */
static void fill_poly(const band_t *b, const knot_canvas_t *c, const knot_shape_t *s,
                      uint16_t colour)
{
    const knot_point_t *p = &c->point[s->first];
    int top = s->y;
    int bottom = s->y + s->h - 1;

    if (top < b->y0) {
        top = b->y0;
    }
    if (bottom > b->y0 + b->rows - 1) {
        bottom = b->y0 + b->rows - 1;
    }
    for (int y = top; y <= bottom; y++) {
        int lo = KNOT_CANVAS_WIDTH;
        int hi = -1;

        for (int i = 0; i < s->count; i++) {
            const knot_point_t *a = &p[i];
            const knot_point_t *z = &p[(i + 1) % s->count];

            cross(a->x, a->y, z->x, z->y, y, &lo, &hi);
        }
        if (hi >= lo) {
            span(b, y, lo, hi, colour);
        }
    }
}

/* A polyline is open - `path` grows by `to` and keeps its ends bare - while a
 * polygon is closed, so its last edge is the one back to the first vertex. */
static void stroke_poly(const band_t *b, const knot_canvas_t *c,
                        const knot_shape_t *s, uint16_t colour, bool closed)
{
    const knot_point_t *p = &c->point[s->first];
    const int edges = closed ? s->count : s->count - 1;

    for (int i = 0; i < edges; i++) {
        const knot_point_t *z = &p[(i + 1) % s->count];

        stroke(b, p[i].x, p[i].y, z->x, z->y, radius(s), colour);
    }
}

static void fill_rect(const band_t *b, const knot_shape_t *s, uint16_t colour)
{
    for (int y = s->y; y < s->y + s->h; y++) {
        span(b, y, s->x, s->x + s->w - 1, colour);
    }
}

/* Two horizontal strokes and two vertical ones, each as wide as the pen, so a
 * corner is closed by the bars themselves rather than by a joint. */
static void outline_rect(const band_t *b, const knot_shape_t *s)
{
    const int t = s->pen;

    if (t * 2 >= s->w || t * 2 >= s->h) {
        fill_rect(b, s, s->stroke);
        return;
    }
    for (int i = 0; i < t; i++) {
        span(b, s->y + i, s->x, s->x + s->w - 1, s->stroke);
        span(b, s->y + s->h - 1 - i, s->x, s->x + s->w - 1, s->stroke);
    }
    for (int i = t; i < s->h - t; i++) {
        span(b, s->y + i, s->x, s->x + t - 1, s->stroke);
        span(b, s->y + i, s->x + s->w - t, s->x + s->w - 1, s->stroke);
    }
}

/* An ellipse's half-width at a row is rx * sqrt(ry^2 - dy^2) / ry. A stroke is
 * the band between that ellipse and the same one shrunk by the pen, which is
 * what keeps a fat outline from spilling past the shape's box. */
static void ellipse(const band_t *b, const knot_shape_t *s, bool filled, uint16_t colour)
{
    const int rx = s->w / 2;
    const int ry = s->h / 2;
    const int cx = s->x + rx;
    const int cy = s->y + ry;
    const int r = radius(s);
    const int irx = rx - r;
    const int iry = ry - r;

    if (rx <= 0 || ry <= 0) {
        return;
    }
    for (int dy = -ry; dy <= ry; dy++) {
        const int outer = (int)((int64_t)rx * isqrt32(ry * ry - dy * dy) / ry);
        int inner = -1;

        if (!filled && irx > 0 && iry > 0 && dy > -iry && dy < iry) {
            inner = (int)((int64_t)irx * isqrt32(iry * iry - dy * dy) / iry);
        }
        if (inner < 0) {
            span(b, cy + dy, cx - outer, cx + outer, colour);
        } else {
            span(b, cy + dy, cx - outer, cx - inner - 1, colour);
            span(b, cy + dy, cx + inner + 1, cx + outer, colour);
        }
    }
}

/* --- words ----------------------------------------------------------------- */

/* The only place a single pixel is written, for the glyphs: a glyph is a bitmap,
 * not a span, and clipping it row by row would cost a comparison per pixel. */
static void plot(const band_t *b, int x, int y, uint16_t colour)
{
    if (y < b->y0 || y >= b->y0 + b->rows || x < 0 || x >= KNOT_CANVAS_WIDTH) {
        return;
    }
    b->out[(size_t)(y - b->y0) * KNOT_CANVAS_WIDTH + (size_t)x] = colour;
}

/* A run of text from `x`, top at `y`. Missing glyphs become visible boxes rather
 * than disappearing between their neighbours. */
static void glyph_run(const band_t *b, int x, int y, const char *s, size_t len,
                      int scale, uint16_t colour)
{
    const int height = knot_canvas_glyph_height();

    while (len) {
        size_t took = 0;
        const uint8_t *rows = NULL;
        const uint32_t cp = knot_canvas_codepoint(s, len, &took);
        int cells;

        if (took == 0 || took > len) {
            return;
        }
        s += took;
        len -= took;
        cells = knot_canvas_glyph(cp, &rows);
        if (cells <= 0) {
            cells = 1;
            rows = NULL;
        }
        if (rows) {
            for (int gy = 0; gy < height; gy++) {
                for (int gx = 0; gx < cells * 8; gx++) {
                    if (!(rows[gy * cells + gx / 8] & (0x80u >> (gx % 8)))) {
                        continue;
                    }
                    for (int sy = 0; sy < scale; sy++) {
                        for (int sx = 0; sx < scale; sx++) {
                            plot(b, x + gx * scale + sx, y + gy * scale + sy, colour);
                        }
                    }
                }
            }
        } else {
            const int w = cells * 8 * scale;
            const int h = height * scale;

            for (int gx = 0; gx < w; gx++) {
                plot(b, x + gx, y, colour);
                plot(b, x + gx, y + h - 1, colour);
            }
            for (int gy = 0; gy < h; gy++) {
                plot(b, x, y + gy, colour);
                plot(b, x + w - 1, y + gy, colour);
            }
        }
        x += cells * 8 * scale;
    }
}

static void glyphs(const band_t *b, int x, int y, const char *s, uint16_t colour)
{
    if (s) {
        glyph_run(b, x, y, s, strlen(s), 1, colour);
    }
}

static void text_shape(const band_t *b, const knot_shape_t *s, const char *words,
                       uint16_t colour)
{
    const int scale = s->text_scale ? s->text_scale : 1;
    knot_text_layout_t layout;

    knot_canvas_text_layout(words, scale, s->text_wrap, &layout);
    for (int i = 0; i < layout.lines; i++) {
        const knot_text_line_t *line = &layout.line[i];

        glyph_run(b, s->x, s->y + i * knot_canvas_glyph_height() * scale,
                  words + line->at, line->len, scale, colour);
    }
}

/* The title belongs to the surface, so it is drawn after every shape: nothing a
 * picture draws can hide the words that say what the picture is. It is centred
 * and pays for a row of margin, and a band that does not reach that high costs
 * one comparison. */
static void title(const band_t *b, const knot_canvas_t *c)
{
    const char *words = knot_canvas_says(c, c->title);
    const int width = knot_canvas_text_width(words);
    const int top = 2;

    if (!width) {
        return;
    }
    if (b->y0 + b->rows <= top || b->y0 >= top + knot_canvas_glyph_height()) {
        return;
    }
    glyphs(b, (KNOT_CANVAS_WIDTH - width) / 2, top, words, c->title_ink);
}

/* A label names the shape it was hung on, and sits just outside the box: above it,
 * or below when the box already touches the top edge. Outside, because the words
 * are drawn in the shape's own colour - on the ink itself a filled shape would
 * hide its own name. */
int knot_canvas_label_top(const knot_shape_t *s)
{
    const int above = s->y - (int)knot_canvas_glyph_height() - 2;

    return above >= 0 ? above : s->y + s->h + 2;
}

/* Whether this shape carries words that are not the shape itself. A text shape's
 * `text` is the drawing; every other kind's is a name hanging beside it. */
static bool labelled(const knot_shape_t *s)
{
    return s->text != 0 && s->kind != KNOT_SHAPE_TEXT;
}

/* A label hangs outside its shape's box, so the culling that keeps a strip cheap
 * has to look at where the words are rather than only at the shape: a label can
 * be in this band while the shape it names is in the next one. */
static bool label_in_band(const knot_shape_t *s, int y0, int rows)
{
    const int top = knot_canvas_label_top(s);

    return top < y0 + rows && top + (int)knot_canvas_glyph_height() > y0;
}

static void label(const band_t *b, const knot_canvas_t *c, const knot_shape_t *s)
{
    const uint16_t ink = (s->flags & KNOT_SHAPE_FILLED) ? s->fill : s->stroke;

    glyphs(b, s->x, knot_canvas_label_top(s), knot_canvas_says(c, s->text), ink);
}

/* A rectangle of somebody else's pixels, sampled nearest-neighbour so a 320x240
 * frame can sit in a 240x180 box without a second buffer. The source is the
 * caller's and the registry is static, so this reads it under the same lock the
 * band already holds. */
static void image_rect(const band_t *b, const knot_shape_t *s)
{
    const knot_canvas_image_t *im = knot_canvas_image_at(s->first);

    if (!im || s->w <= 0 || s->h <= 0)
        return;

    for (int y = s->y; y < s->y + s->h; y++) {
        if (y < b->y0 || y >= b->y0 + b->rows)
            continue;

        int sy = (int)((int64_t)(y - s->y) * im->h / s->h);

        if (sy >= im->h)
            sy = im->h - 1;

        uint16_t *row = b->out + (size_t)(y - b->y0) * KNOT_CANVAS_WIDTH;

        for (int x = s->x; x < s->x + s->w; x++) {
            if (x < 0 || x >= KNOT_CANVAS_WIDTH)
                continue;

            int sx = (int)((int64_t)(x - s->x) * im->w / s->w);

            if (sx >= im->w)
                sx = im->w - 1;

            row[x] = im->rgb[(size_t)sy * im->w + sx];
        }
    }
}

void knot_canvas_raster_band(const knot_canvas_t *c, int y0, int rows, uint16_t *out)
{
    const band_t b = { .out = out, .y0 = y0, .rows = rows };

    for (int y = 0; y < rows; y++) {
        uint16_t *row = out + (size_t)y * KNOT_CANVAS_WIDTH;

        for (int x = 0; x < KNOT_CANVAS_WIDTH; x++) {
            row[x] = c->paper;
        }
    }
    for (int i = 0; i < c->count; i++) {
        const knot_shape_t *s = &c->shape[i];
        const bool filled = (s->flags & KNOT_SHAPE_FILLED) != 0;
        const bool stroked = (s->flags & KNOT_SHAPE_STROKED) != 0;
        const bool paper = (s->flags & KNOT_SHAPE_PAPER) != 0;
        /* An erasure reads the paper at render time, so a later `paper` re-colours
         * it instead of leaving a rectangle of the old background behind. */
        const uint16_t fill = paper ? c->paper : s->fill;

        /* A shape wholly outside the band costs one comparison, which is what
         * makes re-drawing a still picture strip by strip cheap. */
        if (s->y >= y0 + rows || s->y + s->h <= y0) {
            continue;
        }
        switch (s->kind) {
        case KNOT_SHAPE_RECT:
            if (filled)
                fill_rect(&b, s, fill);
            if (!filled || stroked)
                outline_rect(&b, s);
            break;
        case KNOT_SHAPE_ELLIPSE:
            if (filled)
                ellipse(&b, s, true, fill);
            if (!filled || stroked)
                ellipse(&b, s, false, s->stroke);
            break;
        case KNOT_SHAPE_POLY:
            if (filled)
                fill_poly(&b, c, s, fill);
            if (!filled || stroked)
                stroke_poly(&b, c, s, s->stroke, true);
            break;
        case KNOT_SHAPE_LINE:
            stroke_poly(&b, c, s, s->stroke, false);
            break;
        case KNOT_SHAPE_TEXT:
            text_shape(&b, s, knot_canvas_says(c, s->text),
                       filled ? s->fill : s->stroke);
            break;
        case KNOT_SHAPE_IMAGE:
            image_rect(&b, s);
            break;
        default:
            break;
        }
    }
    /* Names after the ink they name: a shape drawn later must not cover another
     * shape's label, and a label lies outside every box anyway. */
    for (int i = 0; i < c->count; i++) {
        const knot_shape_t *s = &c->shape[i];

        if (labelled(s) && label_in_band(s, y0, rows))
            label(&b, c, s);
    }
    title(&b, c);
}
