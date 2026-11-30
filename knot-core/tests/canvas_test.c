/* L0: what a raster band puts on the glass.
 *
 * The panel is drawn strip by strip, so the picture and the strips have to agree:
 * every check below renders the same script whole and in pieces, and a mismatch is
 * the one defect a person sees as a seam across the screen.
 *
 * The font is the piece a headless build has to supply. A real face is the board's,
 * so this file registers a solid eight-by-eight cell and reads ink where a glyph
 * landed rather than guessing at letterforms. */

#include "canvas/canvas.h"
#include "canvas/curve.h"
#include "canvas/expr.h"
#include "canvas/scene.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define PAPER  0x0000u

static unsigned g_checks;
static unsigned g_failures;

static void probe(const char *name, bool ok)
{
    g_checks++;

    if (ok)
        return;

    g_failures++;
    fprintf(stderr, "  %s\n", name);
}

/* ---- the font a headless build supplies ---- */

#define CELL_H 8

static int block_glyph(uint32_t cp, const uint8_t **rows)
{
    static const uint8_t BLOCK[CELL_H] = { 0xFF, 0xFF, 0xFF, 0xFF,
                                           0xFF, 0xFF, 0xFF, 0xFF };

    (void)cp;
    *rows = BLOCK;
    return 1;
}

static int missing_question_glyph(uint32_t cp, const uint8_t **rows)
{
    return cp == '?' ? 0 : block_glyph(cp, rows);
}

/* The canvas keeps the table by pointer, the way a panel hands over the face it
 * ships, so this one has to outlive the call that registers it. */
static void font_use(void)
{
    static const knot_glyphs_t FONTS = { CELL_H, block_glyph };

    knot_canvas_glyphs(&FONTS);
}

/* ---- rendering ---- */

typedef struct {
    uint16_t px[KNOT_CANVAS_WIDTH * KNOT_CANVAS_HEIGHT];
} frame_t;

static frame_t g_whole;
static frame_t g_strips;
static knot_scene_t g_scene;

/* A fresh scene every time: a script is a whole picture, and a test that read one
 * back would be reading the previous one's leftovers. */
static void draw(frame_t *f, const char *script, int strip)
{
    knot_scene_answer_t answer;
    char why[256] = "";

    font_use();
    knot_scene_reset(&g_scene);

    if (knot_scene_script(&g_scene, script, 0, &answer, why, sizeof why) < 0) {
        fprintf(stderr, "  script refused: %s (%s)\n", script, why);
        g_failures++;
        return;
    }
    for (int y0 = 0; y0 < KNOT_CANVAS_HEIGHT; y0 += strip) {
        int rows = KNOT_CANVAS_HEIGHT - y0 < strip ? KNOT_CANVAS_HEIGHT - y0 : strip;

        knot_canvas_band(&g_scene.canvas, y0, rows,
                         f->px + (size_t)y0 * KNOT_CANVAS_WIDTH);
    }
}

static uint16_t at(const frame_t *f, int x, int y)
{
    return f->px[(size_t)y * KNOT_CANVAS_WIDTH + (size_t)x];
}

static bool paper_at(const frame_t *f, int x, int y)
{
    return at(f, x, y) == PAPER;
}

/* Every pixel of `colour`, with the frame it covers. A label's ink is the whole of
 * what it added, so the extent says where it landed without naming a coordinate. */
static unsigned ink_bounds(const frame_t *f, uint16_t colour, int *x0, int *y0,
                           int *x1, int *y1)
{
    unsigned count = 0;

    *x0 = *y0 = 1 << 14;
    *x1 = *y1 = -1;
    for (int y = 0; y < KNOT_CANVAS_HEIGHT; y++)
        for (int x = 0; x < KNOT_CANVAS_WIDTH; x++) {
            if (at(f, x, y) != colour)
                continue;
            count++;
            if (x < *x0)
                *x0 = x;
            if (x > *x1)
                *x1 = x;
            if (y < *y0)
                *y0 = y;
            if (y > *y1)
                *y1 = y;
        }
    return count;
}

static bool frames_agree(const frame_t *a, const frame_t *b)
{
    return memcmp(a->px, b->px, sizeof a->px) == 0;
}

/* One row is one span: the ink runs from the first pixel to the last without a
 * gap, which is what "filled" means on a scanline. */
static bool one_span(const frame_t *f, uint16_t colour, int y, int x0, int x1)
{
    for (int x = x0; x <= x1; x++) {
        if (at(f, x, y) != colour)
            return false;
    }
    return at(f, x0 - 1, y) != colour && (x1 + 1 >= KNOT_CANVAS_WIDTH || at(f, x1 + 1, y) != colour);
}

/* ---- cases ---- */

/* A colour means a filled box, and a filled box covers its own rectangle: the rows
 * it paints are whole and the ones above and below are untouched paper. */
/* An image is a rectangle of somebody else's pixels. The corners of a two-by-two
 * source have to land in the corners of the box, whichever way the source is
 * stretched, and the canvas has to keep the pointer rather than a copy. */
static void an_image_samples_its_source(void)
{
    static const uint16_t px[4] = { 0xF800u, 0x07E0u, 0x001Fu, 0xFFFFu };

    probe("image: a published surface is found",
          knot_canvas_image("t", px, 2, 2) == 0);
    probe("image: a name that was not published is not found",
          knot_canvas_image_find("nope") < 0);

    draw(&g_whole, "image t 0,0 1000,1000", KNOT_CANVAS_HEIGHT);

    probe("image: top-left is the source's first pixel",
          at(&g_whole, 0, 0) == 0xF800u);
    probe("image: top-right is the source's second pixel",
          at(&g_whole, KNOT_CANVAS_WIDTH - 1, 0) == 0x07E0u);
    probe("image: bottom-left is the source's third pixel",
          at(&g_whole, 0, KNOT_CANVAS_HEIGHT - 1) == 0x001Fu);
    probe("image: bottom-right is the source's fourth pixel",
          at(&g_whole, KNOT_CANVAS_WIDTH - 1, KNOT_CANVAS_HEIGHT - 1) == 0xFFFFu);

    /* A second publish of the same name updates the pointer in place: the
     * registry is a surface, not a gallery. */
    static const uint16_t other[4] = { 0x0000u, 0x0000u, 0x0000u, 0x0000u };
    const uint32_t version = knot_canvas_images_version();

    probe("image: the same name is replaced",
          knot_canvas_image("t", other, 2, 2) == 0);
    probe("image: replacing a source invalidates a cached picture",
          knot_canvas_images_version() != version);
    draw(&g_whole, "image t 0,0 1000,1000", KNOT_CANVAS_HEIGHT);
    probe("image: the new pixels are what is drawn",
          at(&g_whole, 0, 0) == 0x0000u);
}

static void a_coloured_box_is_solid(void)
{
    int x0, y0, x1, y1;
    unsigned ink;
    const uint16_t red = 0xF800u;

    draw(&g_whole, "rect 100,100 400,400 r", KNOT_CANVAS_HEIGHT);
    ink = ink_bounds(&g_whole, red, &x0, &y0, &x1, &y1);

    probe("box: something was painted", ink > 0);
    probe("box: the ink is one rectangle",
          ink == (unsigned)(x1 - x0 + 1) * (unsigned)(y1 - y0 + 1));
    probe("box: the rows above it are paper", paper_at(&g_whole, x0, y0 - 1));
    probe("box: the rows below it are paper", paper_at(&g_whole, x0, y1 + 1));
    probe("box: each row is one span of its width",
          one_span(&g_whole, red, y0, x0, x1) && one_span(&g_whole, red, (y0 + y1) / 2, x0, x1));
}

/* No colour is an outline, so the middle of the box is the paper it was drawn on.
 * This is the check that tells a fill from a frame after any change to `paint`. */
static void a_box_without_a_colour_is_an_outline(void)
{
    int x0, y0, x1, y1;

    draw(&g_whole, "rect 100,100 400,400", KNOT_CANVAS_HEIGHT);
    ink_bounds(&g_whole, 0xFFFFu, &x0, &y0, &x1, &y1);

    probe("outline: it covers a box", x1 > x0 && y1 > y0);
    probe("outline: the middle is paper",
          paper_at(&g_whole, (x0 + x1) / 2, (y0 + y1) / 2));
    probe("outline: the top edge is ink", at(&g_whole, (x0 + x1) / 2, y0) == 0xFFFFu);
}

static void omitted_colour_contrasts_with_the_paper(void)
{
    knot_shape_t *s;

    draw(&g_whole, "paper w; rect 100,100 400,400", KNOT_CANVAS_HEIGHT);
    s = &g_scene.canvas.shape[0];
    probe("default ink: white paper gets a black outline", s->stroke == 0x0000u);
    probe("default ink: the black outline is actually rendered",
          at(&g_whole, s->x + s->w / 2, s->y) == 0x0000u);

    draw(&g_whole, "paper k; rect 100,100 400,400", KNOT_CANVAS_HEIGHT);
    s = &g_scene.canvas.shape[0];
    probe("default ink: black paper keeps a white outline", s->stroke == 0xFFFFu);
    probe("default ink: the white outline is actually rendered",
          at(&g_whole, s->x + s->w / 2, s->y) == 0xFFFFu);
}

/* A triangle follows the same rule as a box: a colour fills it, no colour leaves
 * the middle as paper. The outline is closed, so the edge back to the first
 * vertex is drawn too - an open run of three edges would read as a broken figure
 * whenever the eye reaches the missing side. */
static void a_triangle_without_a_colour_is_a_closed_outline(void)
{
    int x0, y0, x1, y1;

    draw(&g_whole, "tri 100,800 500,200 900,800 r", KNOT_CANVAS_HEIGHT);
    ink_bounds(&g_whole, 0xF800u, &x0, &y0, &x1, &y1);
    probe("triangle: a colour fills it",
          !paper_at(&g_whole, (x0 + x1) / 2, y1 - 4));

    draw(&g_whole, "tri 100,800 500,200 900,800", KNOT_CANVAS_HEIGHT);
    ink_bounds(&g_whole, 0xFFFFu, &x0, &y0, &x1, &y1);

    probe("triangle: no colour leaves the middle as paper",
          paper_at(&g_whole, (x0 + x1) / 2, y1 - 4));
    probe("triangle: the apex is ink", at(&g_whole, (x0 + x1) / 2, y0) == 0xFFFFu);
    probe("triangle: the base is ink", at(&g_whole, (x0 + x1) / 2, y1) == 0xFFFFu);
    probe("triangle: both lower corners are ink",
          at(&g_whole, x0, y1) == 0xFFFFu && at(&g_whole, x1, y1) == 0xFFFFu);
}

/* What the label added, found by drawing the same script with and without it: the
 * box is the reference, so "outside" is a fact about the picture and not a
 * coordinate the test would have to keep in step with the raster. */
static unsigned added_ink(const frame_t *with, const frame_t *without, uint16_t colour,
                          int *x0, int *y0, int *x1, int *y1)
{
    unsigned count = 0;

    *x0 = *y0 = 1 << 14;
    *x1 = *y1 = -1;
    for (int y = 0; y < KNOT_CANVAS_HEIGHT; y++)
        for (int x = 0; x < KNOT_CANVAS_WIDTH; x++) {
            if (at(with, x, y) == at(without, x, y) || at(with, x, y) != colour)
                continue;
            count++;
            if (x < *x0)
                *x0 = x;
            if (x > *x1)
                *x1 = x;
            if (y < *y0)
                *y0 = y;
            if (y > *y1)
                *y1 = y;
        }
    return count;
}

/* A label hangs outside the box it names, in that shape's ink, and its height is
 * one glyph row: the words are visible beside the shape rather than on it. */
static void a_label_hangs_outside_its_shape(void)
{
    static frame_t plain;
    int ax0, ay0, ax1, ay1;
    int bx0, by0, bx1, by1;
    unsigned ink;

    draw(&plain, "rect 100,300 400,400 r", KNOT_CANVAS_HEIGHT);
    draw(&g_whole, "rect 100,300 400,400 r; label 1 \"KNOT\"", KNOT_CANVAS_HEIGHT);
    ink_bounds(&plain, 0xF800u, &bx0, &by0, &bx1, &by1);
    ink = added_ink(&g_whole, &plain, 0xF800u, &ax0, &ay0, &ax1, &ay1);

    probe("label: the words add ink", ink > 0);
    probe("label: the words sit above the box", ay1 < by0);
    probe("label: the words are one glyph row tall", ay1 - ay0 + 1 == CELL_H);
    probe("label: the words start at the box's left edge", ax0 == bx0);
}

/* The bands are what the panel actually asks for. A label three rows tall must
 * not fall between two strips, and no strip may paint a pixel the whole frame
 * painted as paper. */
static void strips_paint_what_the_whole_frame_paints(void)
{
    static const char *const SCRIPTS[] = {
        "rect 100,100 400,400 r",
        "rect 100,100 400,400 r; circle 700,600 200 y",
        "rect 100,300 400,400 r; label 1 \"KNOT\"",
        "text 100,100 \"HI\" y; label 1 \"NAMES\"",
        "line 100,100 900,900 r; path 200,800 y; to 800,200",
        "tri 100,800 500,200 900,800 r",
        "poly 100,100 500,100 900,500 500,900 100,900 r; stroke 1 b 3",
        "path 100,500 r 2; bend 300,100 700,100 900,500",
        "arrow 100,500 900,200 r 4",
        "title \"A PICTURE\"; rect 100,100 400,400 r",
    };

    for (size_t i = 0; i < sizeof SCRIPTS / sizeof SCRIPTS[0]; i++) {
        char name[128];

        draw(&g_whole, SCRIPTS[i], KNOT_CANVAS_HEIGHT);
        draw(&g_strips, SCRIPTS[i], 16);

        snprintf(name, sizeof name, "strips: %zu matches the whole frame", i);
        probe(name, frames_agree(&g_whole, &g_strips));
    }
}

/* A text shape draws its own words once. A label on it would be the same words
 * twice, so the raster keeps a text shape out of the label pass. */
static void a_text_shape_is_not_labelled_again(void)
{
    frame_t plain;

    draw(&plain, "text 100,100 \"HI\" y", KNOT_CANVAS_HEIGHT);
    draw(&g_whole, "text 100,100 \"HI\" y; label 1 \"HI\"", KNOT_CANVAS_HEIGHT);

    probe("text: naming it adds no second copy", frames_agree(&plain, &g_whole));
}

/* A label at the very top has no room above, so it hangs below its box instead of
 * being clipped away. */
static void a_label_at_the_top_edge_hangs_below(void)
{
    static frame_t plain;
    int ax0, ay0, ax1, ay1;
    int bx0, by0, bx1, by1;

    draw(&plain, "rect 100,0 400,400 r", KNOT_CANVAS_HEIGHT);
    draw(&g_whole, "rect 100,0 400,400 r; label 1 \"KNOT\"", KNOT_CANVAS_HEIGHT);
    ink_bounds(&plain, 0xF800u, &bx0, &by0, &bx1, &by1);
    added_ink(&g_whole, &plain, 0xF800u, &ax0, &ay0, &ax1, &ay1);

    probe("label: a shape at the edge still shows its words", ax1 >= ax0);
    probe("label: at the edge the words go below the box", ay0 > by1);
}

/* A plot expression is a model's text, up to `KNOT_CANVAS_TEXT` bytes, and the
 * parser walks its parentheses with the C stack. Before the bound it could be
 * given a hundred of them: measured on a host, that is about 100 bytes a level
 * and a 16 KiB stack dies between 150 and 170 levels, while the loop's own stack
 * is 12 KiB with a tool call already on it. Sixteen levels is more than any chart
 * nests - `22*(cos(t)+t*sin(t))` is three - and the refusal is a sentence, not a
 * crash. */
static void a_nested_expression_is_refused_not_crashed(void)
{
    char deep[512];
    char signs[512];
    size_t n = 0;
    float v;

    for (int i = 0; i < 100; i++)
        deep[n++] = '(';
    deep[n++] = 't';
    for (int i = 0; i < 100; i++)
        deep[n++] = ')';
    deep[n] = '\0';

    memset(signs, '-', 100);
    signs[100] = 't';
    signs[101] = '\0';

    probe("expr: a chart's own expression is read",
          knot_expr_check("22*(cos(t)+t*sin(t))") == KNOT_EXPR_OK);
    probe("expr: parentheses nest to a point",
          knot_expr_check("sin(cos(max(t,1)))") == KNOT_EXPR_OK);
    probe("expr: a hundred parentheses are refused",
          knot_expr_check(deep) == KNOT_EXPR_SYNTAX);
    probe("expr: a refused expression has no value",
          !knot_expr_eval(deep, 0.5f, &v));
    probe("expr: a hundred signs are refused",
          knot_expr_check(signs) == KNOT_EXPR_SYNTAX);
}

static void paths_cover_polygons_and_beziers(void)
{
    char stat[512];
    knot_scene_answer_t answer;
    char why[128];

    draw(&g_whole, "poly 100,100 500,100 900,500 500,900 100,900 r",
         KNOT_CANVAS_HEIGHT);
    probe("poly: all five vertices belong to one closed shape",
          g_scene.canvas.count == 1 && g_scene.canvas.points == 5 &&
          g_scene.canvas.shape[0].kind == KNOT_SHAPE_POLY);
    probe("poly: the centre is filled",
          !paper_at(&g_whole, KNOT_CANVAS_WIDTH / 2, KNOT_CANVAS_HEIGHT / 2));
    knot_scene_stat(&g_scene, 0, 1, stat, sizeof stat);
    probe("poly: stat names the general polygon", strstr(stat, " poly ") != NULL);

    knot_scene_reset(&g_scene);
    probe("bezier: a cubic becomes one editable path",
          knot_scene_script(&g_scene,
                            "path 100,500 r 2; bend 300,100 700,100 900,500",
                            0, &answer, why, sizeof why) == 17 &&
          answer.total == 1 && g_scene.canvas.count == 1 &&
          g_scene.canvas.shape[0].count == 17);
    probe("bezier: the baked path ends at the requested point",
          g_scene.canvas.point[16].x == 900 * KNOT_CANVAS_WIDTH / 1000 &&
          g_scene.canvas.point[16].y == 500 * KNOT_CANVAS_HEIGHT / 1000);
    probe("path: the legacy fill edit still changes an open stroke",
          knot_scene_script(&g_scene, "fill 1 b", 0,
                            &answer, why, sizeof why) == 1 &&
          g_scene.canvas.shape[0].stroke == 0x021Fu);
    probe("close: a path with fewer than three points is refused",
          knot_scene_script(&g_scene, "clear; path 100,100; to 200,200; close",
                            0, &answer, why, sizeof why) < 0);
}

static void fill_and_stroke_are_independent(void)
{
    draw(&g_whole, "rect 100,100 500,500 r; stroke 1 b 3", KNOT_CANVAS_HEIGHT);
    const knot_shape_t *s = &g_scene.canvas.shape[0];

    probe("stroke: fill and border keep their own colours",
          s->fill == 0xF800u && s->stroke == 0x021Fu && s->pen == 3 &&
          (s->flags & (KNOT_SHAPE_FILLED | KNOT_SHAPE_STROKED)) ==
              (KNOT_SHAPE_FILLED | KNOT_SHAPE_STROKED));
    probe("stroke: the border is on the edge",
          at(&g_whole, s->x + s->w / 2, s->y) == 0x021Fu);
    probe("stroke: the fill remains inside",
          at(&g_whole, s->x + s->w / 2, s->y + s->h / 2) == 0xF800u);
}

static void an_arrow_is_one_editable_group(void)
{
    knot_scene_answer_t answer;
    char why[128];

    draw(&g_whole, "arrow 100,500 900,500 r 4", KNOT_CANVAS_HEIGHT);
    probe("arrow: a shaft and a filled head share one id",
          g_scene.canvas.count == 2 && g_scene.canvas.points == 5 &&
          g_scene.canvas.shape[0].kind == KNOT_SHAPE_LINE &&
          g_scene.canvas.shape[1].kind == KNOT_SHAPE_POLY &&
          g_scene.canvas.shape[0].id == g_scene.canvas.shape[1].id &&
          (g_scene.canvas.shape[1].flags & KNOT_SHAPE_FILLED));
    probe("arrow: the head ends at the requested point",
          g_scene.canvas.point[2].x == 900 * KNOT_CANVAS_WIDTH / 1000 &&
          g_scene.canvas.point[2].y == 500 * KNOT_CANVAS_HEIGHT / 1000);
    probe("arrow: the tip is visible",
          at(&g_whole, 900 * KNOT_CANVAS_WIDTH / 1000,
             500 * KNOT_CANVAS_HEIGHT / 1000) == 0xF800u);

    const int shaft_x = g_scene.canvas.shape[0].x;
    const int head_x = g_scene.canvas.shape[1].x;
    probe("arrow: a group animation moves both halves together",
          knot_scene_script(&g_scene, "animate 1 100,0 1000", 1000,
                            &answer, why, sizeof why) == 10);
    knot_scene_step(&g_scene, 2000);
    probe("arrow: the group lands without internal drift",
          g_scene.canvas.shape[0].x - shaft_x == 100 * KNOT_CANVAS_WIDTH / 1000 &&
          g_scene.canvas.shape[1].x - head_x == 100 * KNOT_CANVAS_WIDTH / 1000);
    probe("arrow: a zero-length arrow is refused",
          knot_scene_script(&g_scene, "clear; arrow 100,100 100,100", 0,
                            &answer, why, sizeof why) < 0);
}

static void an_animation_interpolates_and_lands_exactly(void)
{
    knot_scene_answer_t answer;
    char why[128];
    int x, y;

    knot_scene_reset(&g_scene);
    probe("animate: one move becomes ten timed edits",
          knot_scene_script(&g_scene,
                            "rect 100,100 200,200 r; animate 1 100,50 1000",
                            0, &answer, why, sizeof why) == 11);
    x = g_scene.canvas.shape[0].x;
    y = g_scene.canvas.shape[0].y;
    probe("animate: the first frame is the original shape",
          x == 100 * KNOT_CANVAS_WIDTH / 1000 &&
          y == 100 * KNOT_CANVAS_HEIGHT / 1000);
    knot_scene_step(&g_scene, 500);
    probe("animate: halfway is halfway",
          g_scene.canvas.shape[0].x == x + 50 * KNOT_CANVAS_WIDTH / 1000 &&
          g_scene.canvas.shape[0].y == y + 25 * KNOT_CANVAS_HEIGHT / 1000);
    knot_scene_step(&g_scene, 1000);
    probe("animate: the final frame loses no integer remainder",
          g_scene.canvas.shape[0].x == x + 100 * KNOT_CANVAS_WIDTH / 1000 &&
          g_scene.canvas.shape[0].y == y + 50 * KNOT_CANVAS_HEIGHT / 1000);
}

static void relative_layout_uses_real_boxes(void)
{
    knot_scene_answer_t answer;
    char why[160];
    knot_shape_t *s;

    knot_scene_reset(&g_scene);
    probe("center: a box is centred from its actual width and height",
          knot_scene_script(&g_scene, "rect 100,100 300,300 r; center 1", 0,
                            &answer, why, sizeof why) == 2);
    s = &g_scene.canvas.shape[0];
    probe("center: both axes land on the canvas centre",
          s->x == (KNOT_CANVAS_WIDTH - s->w) / 2 &&
          s->y == (KNOT_CANVAS_HEIGHT - s->h) / 2);

    knot_scene_reset(&g_scene);
    probe("align: text and its target are created",
          knot_scene_script(&g_scene,
                            "rect 100,200 700,800 r; text 0,0 \"LABEL\" b; "
                            "align 2 1 center; align 2 1 middle",
                            0, &answer, why, sizeof why) == 4);
    knot_shape_t *box = &g_scene.canvas.shape[0];
    knot_shape_t *text = &g_scene.canvas.shape[1];
    probe("align: text uses its measured box, horizontally",
          2 * text->x + text->w >= 2 * box->x + box->w - 1 &&
          2 * text->x + text->w <= 2 * box->x + box->w + 1);
    probe("align: text uses its measured box, vertically",
          2 * text->y + text->h >= 2 * box->y + box->h - 1 &&
          2 * text->y + text->h <= 2 * box->y + box->h + 1);

    knot_scene_reset(&g_scene);
    probe("place: a shape can be placed beside another",
          knot_scene_script(&g_scene,
                            "rect 100,100 300,300 r; circle 600,600 50 b; "
                            "place 2 1 right 50",
                            0, &answer, why, sizeof why) == 3);
    box = &g_scene.canvas.shape[0];
    s = &g_scene.canvas.shape[1];
    probe("place: the gap uses the same coordinate scale",
          s->x == box->x + box->w + 50 * KNOT_CANVAS_WIDTH / 1000);

    knot_scene_reset(&g_scene);
    probe("layout: a chart is one group",
          knot_scene_script(&g_scene, "chart bar 100,200 900,800 1,2,3,4 r",
                            0, &answer, why, sizeof why) == 1);
    int left = g_scene.canvas.shape[0].x;
    int right = left + g_scene.canvas.shape[0].w;
    int spacing = g_scene.canvas.shape[1].x - left;
    probe("layout: a group can be centred after it is drawn",
          knot_scene_script(&g_scene, "center 1 x", 0,
                            &answer, why, sizeof why) == 1);
    for (int i = 1; i < 4; i++) {
        s = &g_scene.canvas.shape[i];
        if (s->x < left) left = s->x;
        if (s->x + s->w > right) right = s->x + s->w;
    }
    probe("layout: the group is centred",
          left == (KNOT_CANVAS_WIDTH - (right - left)) / 2);
    probe("layout: relative spacing inside the group is preserved",
          g_scene.canvas.shape[1].x - g_scene.canvas.shape[0].x == spacing);
    probe("layout: an unknown relation is refused",
          knot_scene_script(&g_scene, "align 1 1 diagonal", 0,
                            &answer, why, sizeof why) < 0);
}

static void an_orbit_is_closed_and_clock_driven(void)
{
    knot_scene_answer_t answer;
    char why[128];
    knot_shape_t *moon;
    char stat[256];

    knot_scene_reset(&g_scene);
    probe("orbit: one circle and one orbit use two log entries",
          knot_scene_script(&g_scene,
                            "circle 500,500 20 w; orbit 1 500,500 200,200 3200",
                            0, &answer, why, sizeof why) == 2);
    moon = &g_scene.canvas.shape[0];
    const int centre_x = 500 * KNOT_CANVAS_WIDTH / 1000;
    const int centre_y = 500 * KNOT_CANVAS_HEIGHT / 1000;
    const int radius = 200 * KNOT_CANVAS_HEIGHT / 1000;
    probe("orbit: the first point is on the right",
          moon->x + moon->w / 2 == centre_x + radius &&
          moon->y + moon->h / 2 == centre_y);
    knot_scene_step(&g_scene, 800);
    probe("orbit: a quarter turn is straight down",
          moon->x + moon->w / 2 == centre_x &&
          moon->y + moon->h / 2 == centre_y + radius);
    knot_scene_step(&g_scene, 1600);
    probe("orbit: half a turn is on the left",
          moon->x + moon->w / 2 == centre_x - radius &&
          moon->y + moon->h / 2 == centre_y);
    knot_scene_step(&g_scene, 3200);
    probe("orbit: a whole turn returns exactly to the start",
          moon->x + moon->w / 2 == centre_x + radius &&
          moon->y + moon->h / 2 == centre_y);
    knot_scene_stat(&g_scene, 3200, 1, stat, sizeof stat);
    probe("orbit: stat exposes the active orbit", strstr(stat, "orbit 3.2s") != NULL);

    knot_scene_script(&g_scene, "stop", 3200, &answer, why, sizeof why);
    const int stopped_x = moon->x, stopped_y = moon->y;
    knot_scene_step(&g_scene, 4000);
    probe("orbit: stop freezes the position",
          moon->x == stopped_x && moon->y == stopped_y);
    knot_scene_script(&g_scene, "play", 4000, &answer, why, sizeof why);
    knot_scene_step(&g_scene, 4000);
    probe("orbit: play resumes without a time jump",
          moon->x == stopped_x && moon->y == stopped_y);

    knot_scene_reset(&g_scene);
    probe("orbit: an ellipse accepts independent radii",
          knot_scene_script(&g_scene,
                            "circle 500,500 20 w; orbit 1 500,500 300,100 4000",
                            0, &answer, why, sizeof why) == 2);
    moon = &g_scene.canvas.shape[0];
    knot_scene_step(&g_scene, 1000);
    probe("orbit: the ellipse's quarter turn uses its y radius",
          moon->x + moon->w / 2 == 500 * KNOT_CANVAS_WIDTH / 1000 &&
          moon->y + moon->h / 2 == 600 * KNOT_CANVAS_HEIGHT / 1000);
}

static void a_refused_script_preserves_the_whole_scene(void)
{
    static knot_scene_t expected;
    knot_scene_answer_t answer;
    char why[160];

    knot_scene_reset(&g_scene);
    probe("transaction: the valid scene has an active orbit",
          knot_scene_script(&g_scene,
                            "circle 500,500 20 w; orbit 1 500,500 200,100 4000",
                            0, &answer, why, sizeof why) == 2 &&
          answer.orbits == 1 && answer.running);
    memcpy(&expected, &g_scene, sizeof expected);
    probe("transaction: a bad id after clear says there are no live ids",
          knot_scene_script(&g_scene, "clear; orbit 9 500,500 200,100 4000",
                            100, &answer, why, sizeof why) < 0 &&
          strstr(why, "current ids: none") != NULL &&
          strstr(why, "create it before editing") != NULL);
    probe("transaction: a failed clear preserves every scene byte",
          memcmp(&expected, &g_scene, sizeof expected) == 0);
    probe("transaction: a bad id on a live scene lists the valid id",
          knot_scene_script(&g_scene, "orbit 9 500,500 200,100 4000",
                            100, &answer, why, sizeof why) < 0 &&
          strstr(why, "current ids: 1") != NULL &&
          memcmp(&expected, &g_scene, sizeof expected) == 0);

    probe("transaction: an edit followed by an unknown verb is refused",
          knot_scene_script(&g_scene, "move 1 100,0; eraser 0,0 10,10",
                            100, &answer, why, sizeof why) < 0);
    probe("transaction: the already-applied edit is also rolled back",
          memcmp(&expected, &g_scene, sizeof expected) == 0);
}

static void a_full_log_is_used_then_refused_atomically(void)
{
    knot_scene_answer_t answer;
    char why[128];
    bool filled = true;

    knot_scene_reset(&g_scene);
    filled &= knot_scene_script(&g_scene, "path 0,0", 0,
                                &answer, why, sizeof why) == 1;
    for (int i = 1; i < KNOT_CANVAS_OPS; i++) {
        char command[40];
        snprintf(command, sizeof command, "to %d,%d", i % 2 ? 1000 : 0, i);
        filled &= knot_scene_script(&g_scene, command, 0,
                                    &answer, why, sizeof why) == 1;
    }
    probe("capacity: every log slot can be used", filled &&
          g_scene.count == KNOT_CANVAS_OPS &&
          g_scene.canvas.points == KNOT_CANVAS_OPS && g_scene.lost == 0);
    probe("capacity: the next shape is refused",
          knot_scene_script(&g_scene, "dot 500,500", 0,
                            &answer, why, sizeof why) < 0);
    probe("capacity: a refusal keeps the existing picture intact",
          g_scene.count == KNOT_CANVAS_OPS &&
          g_scene.canvas.points == KNOT_CANVAS_OPS && g_scene.lost == 0);
    probe("capacity: an animation also cannot partly enter a full log",
          knot_scene_script(&g_scene, "animate 1 100,0 1000", 0,
                            &answer, why, sizeof why) < 0 &&
          g_scene.count == KNOT_CANVAS_OPS);
    probe("capacity: clear releases the log",
          knot_scene_script(&g_scene, "clear", 0,
                            &answer, why, sizeof why) == 0 && g_scene.count == 0);
}

static void mathematical_curves_are_sampled_and_clipped(void)
{
    knot_curve_facts_t facts;
    knot_shape_t *s;

    knot_scene_plot(&knot_curve_plot);
    draw(&g_whole, "paper w; curve t 0,6.283 10*cos(t) 10*sin(t)",
         KNOT_CANVAS_HEIGHT);
    s = &g_scene.canvas.shape[0];
    knot_curve_take(&facts);
    probe("curve: a parametric circle is one sampled stroke",
          g_scene.canvas.count == 1 && s->kind == KNOT_SHAPE_LINE &&
          s->count > 20 && facts.curves == 1 && facts.strokes == 1);
    probe("curve: the default circle is round, not stretched",
          s->w >= s->h - 2 && s->w <= s->h + 2);
    probe("curve: omitted colour contrasts with white paper", s->stroke == 0x0000u);
    probe("curve: the circle fits without losing a branch", facts.cut == 0);

    draw(&g_whole, "curve t -3.14,3.14 t sin(t) b 2", KNOT_CANVAS_HEIGHT);
    s = &g_scene.canvas.shape[0];
    knot_curve_take(&facts);
    probe("curve: a sine wave is sampled across the window",
          s->kind == KNOT_SHAPE_LINE && s->count > 20 &&
          s->w > KNOT_CANVAS_WIDTH * 3 / 4 && facts.strokes == 1);

    draw(&g_whole, "curve t 0,12.566 t*cos(t) t*sin(t) r 2",
         KNOT_CANVAS_HEIGHT);
    s = &g_scene.canvas.shape[0];
    knot_curve_take(&facts);
    probe("curve: a two-turn spiral is one continuous stroke",
          g_scene.canvas.count == 1 && s->count > 30 && facts.strokes == 1);

    draw(&g_whole,
         "curve t -2,2 t tan(t) view -2,2,-2,2 b 2",
         KNOT_CANVAS_HEIGHT);
    knot_curve_take(&facts);
    probe("curve: a tangent's poles become separate visible branches",
          g_scene.canvas.count >= 2 && facts.strokes >= 2 && facts.cut == 0);
    bool no_jump = true;

    for (int i = 0; i < g_scene.canvas.count; i++) {
        s = &g_scene.canvas.shape[i];
        if (s->count == 2 && s->h > KNOT_CANVAS_HEIGHT / 2) {
            no_jump = false;
        }
    }
    probe("curve: a pole is not drawn as a line through the window", no_jump);
}

static void text_wraps_scales_and_marks_missing_glyphs(void)
{
    knot_scene_answer_t answer;
    knot_text_layout_t layout;
    knot_shape_t *s;
    char why[128];

    draw(&g_whole, "paper w; text 100,100 \"HELLO WORLD\" k 2 200",
         KNOT_CANVAS_HEIGHT);
    s = &g_scene.canvas.shape[0];
    probe("text: the optional width wraps at a space",
          s->text_scale == 2 && s->text_wrap == 200 * KNOT_CANVAS_WIDTH / 1000 &&
          s->w == 5 * 8 * 2 && s->h == 2 * CELL_H * 2);
    knot_canvas_text_layout("HELLO WORLD", 2, s->text_wrap, &layout);
    probe("text: both renderers see two measured lines",
          layout.lines == 2 && layout.width == 80 && layout.height == 32);

    draw(&g_whole, "text 100,100 \"ABC\" k; scale 1 200", KNOT_CANVAS_HEIGHT);
    s = &g_scene.canvas.shape[0];
    probe("text: scale changes the actual font box",
          s->text_scale == 2 && s->w == 48 && s->h == 16);

    knot_canvas_text_layout("ABCDEF", 1, 24, &layout);
    probe("text: a long unbroken word wraps at a character boundary",
          layout.lines == 2 && layout.width == 24 && !layout.cut);

    knot_scene_reset(&g_scene);
    static const knot_glyphs_t MISSING = { CELL_H, missing_question_glyph };
    knot_canvas_glyphs(&MISSING);
    probe("text: a missing codepoint is reported",
          knot_scene_script(&g_scene, "text 100,100 \"A?B\" k", 0,
                            &answer, why, sizeof why) == 1);
    s = &g_scene.canvas.shape[0];
    probe("text: the shape records the missing glyph", s->text_missing != 0);
    knot_canvas_band(&g_scene.canvas, 0, KNOT_CANVAS_HEIGHT, g_whole.px);
    probe("text: a missing glyph draws a visible box",
          at(&g_whole, s->x + 8, s->y) == 0x0000u);
    font_use();
}

static void edits_change_the_render_version(void)
{
    knot_scene_answer_t answer;
    char why[64];
    uint32_t version;

    knot_scene_reset(&g_scene);
    version = g_scene.canvas.version;
    probe("version: a reset scene has a valid token", version != 0);
    probe("version: a new shape changes the token",
          knot_scene_script(&g_scene, "rect 100,100 400,400 r", 0,
                            &answer, why, sizeof why) == 1 &&
          g_scene.canvas.version != version);

    version = g_scene.canvas.version;
    probe("version: an edit changes the token",
          knot_scene_script(&g_scene, "fill 1 b", 0,
                            &answer, why, sizeof why) == 1 &&
          g_scene.canvas.version != version);

    version = g_scene.canvas.version;
    probe("version: clear changes the token",
          knot_scene_script(&g_scene, "clear", 0,
                            &answer, why, sizeof why) == 0 &&
          g_scene.canvas.version != version);

    version = g_scene.canvas.version;
    knot_scene_reset(&g_scene);
    probe("version: reset cannot reuse an earlier scene's token",
          g_scene.canvas.version != version);
}

int main(void)
{
    an_image_samples_its_source();
    a_coloured_box_is_solid();
    a_box_without_a_colour_is_an_outline();
    omitted_colour_contrasts_with_the_paper();
    a_triangle_without_a_colour_is_a_closed_outline();
    a_label_hangs_outside_its_shape();
    strips_paint_what_the_whole_frame_paints();
    a_text_shape_is_not_labelled_again();
    a_label_at_the_top_edge_hangs_below();
    paths_cover_polygons_and_beziers();
    fill_and_stroke_are_independent();
    an_arrow_is_one_editable_group();
    an_animation_interpolates_and_lands_exactly();
    relative_layout_uses_real_boxes();
    an_orbit_is_closed_and_clock_driven();
    a_refused_script_preserves_the_whole_scene();
    a_full_log_is_used_then_refused_atomically();
    mathematical_curves_are_sampled_and_clipped();
    text_wraps_scales_and_marks_missing_glyphs();
    edits_change_the_render_version();
    a_nested_expression_is_refused_not_crashed();

    if (g_failures) {
        fprintf(stderr, "canvas: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("canvas: %u checks passed\n", g_checks);
    return 0;
}
