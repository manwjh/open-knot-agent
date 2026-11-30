#include "canvas.h"

#include "knot/log.h"
#include "knot/time.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "thorvg_capi.h"

#define IMAGE_PIXELS_MAX (KNOT_BOARD_PANEL_WIDTH * KNOT_BOARD_PANEL_HEIGHT)
#define TEXT_WIDTH_MAX   (KNOT_CANVAS_WORD * 2 * KNOT_FONT_CELL_W)
#define TEXT_HEIGHT_MAX  (KNOT_FONT_CELL_H * KNOT_CANVAS_TEXT_LINES)
#define TEXT_PIXELS_MAX  (TEXT_WIDTH_MAX * TEXT_HEIGHT_MAX)

/* The backend's one big scratch buffer, shared by three uses that never overlap.
 * `frame` is the software canvas's render target, written whole by `draw`;
 * `image` and `text` are the temporary conversions `picture_new` loads into
 * ThorVG before that draw. They are one union because `render` registers the
 * target, then builds every picture (writing `image` then `text` as it goes)
 * and only then draws, which rewrites `frame` from scratch. `tvg_picture_load_raw`
 * copies its source, so a later write into the union cannot disturb a picture
 * that has already been loaded. Sharing the three saves ~570 KB of PSRAM. */
union {
    uint32_t frame[KNOT_CANVAS_WIDTH * KNOT_CANVAS_HEIGHT];
    uint32_t image[IMAGE_PIXELS_MAX];
    uint32_t text[TEXT_PIXELS_MAX];
} g_pixels KNOT_EXT_RAM_BSS;
static Tvg_Canvas g_canvas;
static uint32_t g_scene_version;
static uint32_t g_image_version;
static bool g_disabled;

static void colour_rgba(uint16_t colour, uint8_t *r, uint8_t *g, uint8_t *b)
{
    const uint8_t r5 = (uint8_t)((colour >> 11) & 0x1Fu);
    const uint8_t g6 = (uint8_t)((colour >> 5) & 0x3Fu);
    const uint8_t b5 = (uint8_t)(colour & 0x1Fu);

    *r = (uint8_t)((r5 << 3) | (r5 >> 2));
    *g = (uint8_t)((g6 << 2) | (g6 >> 4));
    *b = (uint8_t)((b5 << 3) | (b5 >> 2));
}

static uint32_t colour_argb(uint16_t colour)
{
    uint8_t r, g, b;

    colour_rgba(colour, &r, &g, &b);
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}

static int fail(const char *where)
{
    if (!g_disabled) {
        knot_log(KNOT_LOG_ERROR, "canvas: ThorVG %s failed; using the raster backend", where);
    }
    g_disabled = true;
    return -1;
}

static bool text_fits(const char *words, int scale, int wrap)
{
    knot_text_layout_t layout;

    knot_canvas_text_layout(words, scale, wrap, &layout);
    return layout.width <= TEXT_WIDTH_MAX && layout.height <= TEXT_HEIGHT_MAX &&
           layout.width * layout.height <= TEXT_PIXELS_MAX;
}

static bool supported(const knot_canvas_t *c)
{
    if (!text_fits(knot_canvas_says(c, c->title), 1, 0)) {
        return false;
    }
    for (int i = 0; i < c->count; i++) {
        const knot_shape_t *s = &c->shape[i];

        if (s->kind == KNOT_SHAPE_NONE) {
            continue;
        }
        if (!text_fits(knot_canvas_says(c, s->text),
                       s->kind == KNOT_SHAPE_TEXT ? s->text_scale : 1,
                       s->kind == KNOT_SHAPE_TEXT ? s->text_wrap : 0)) {
            return false;
        }
        if (s->kind == KNOT_SHAPE_IMAGE) {
            const knot_canvas_image_t *im = knot_canvas_image_at(s->first);

            if (im && (im->w > IMAGE_PIXELS_MAX / im->h)) {
                return false;
            }
        }
    }
    return true;
}

static Tvg_Paint picture_new(const uint32_t *data, int w, int h,
                             int x, int y, int dw, int dh)
{
    Tvg_Paint p = tvg_picture_new();
    bool ok = p != NULL;

    ok = ok && tvg_picture_load_raw(p, data, (uint32_t)w, (uint32_t)h,
                                    TVG_COLORSPACE_ARGB8888, true) == TVG_RESULT_SUCCESS;
    if (ok && (dw != w || dh != h)) {
        ok = tvg_picture_set_size(p, dw, dh) == TVG_RESULT_SUCCESS;
    }
    ok = ok && tvg_paint_translate(p, x, y) == TVG_RESULT_SUCCESS;
    if (!ok) {
        tvg_paint_rel(p);
        return NULL;
    }
    return p;
}

static Tvg_Paint image_new(const knot_shape_t *s)
{
    const knot_canvas_image_t *im = knot_canvas_image_at(s->first);

    if (!im) {
        return NULL;
    }
    const size_t count = (size_t)im->w * (size_t)im->h;
    for (size_t i = 0; i < count; i++) {
        g_pixels.image[i] = colour_argb(im->rgb[i]);
    }
    return picture_new(g_pixels.image, im->w, im->h, s->x, s->y, s->w, s->h);
}

static Tvg_Paint text_new(const char *words, int x, int y, uint16_t colour,
                          int scale, int wrap)
{
    knot_text_layout_t layout;

    knot_canvas_text_layout(words, scale, wrap, &layout);
    if (layout.width <= 0 || layout.height <= 0 ||
        layout.width > TEXT_WIDTH_MAX || layout.height > TEXT_HEIGHT_MAX) {
        return NULL;
    }
    const int width = layout.width;
    const int height = layout.height;
    const int glyph_height = knot_canvas_glyph_height();
    const uint32_t ink = colour_argb(colour);

    memset(g_pixels.text, 0, (size_t)width * (size_t)height * sizeof *g_pixels.text);
    for (int line = 0; line < layout.lines; line++) {
        const knot_text_line_t *row = &layout.line[line];
        const char *run = words + row->at;
        size_t left = row->len;
        int pen_x = 0;
        const int top = line * glyph_height * scale;

        while (left) {
            const uint8_t *rows = NULL;
            size_t took = 0;
            const uint32_t cp = knot_canvas_codepoint(run, left, &took);
            int cells;

            if (!took || took > left) {
                break;
            }
            run += took;
            left -= took;
            cells = knot_canvas_glyph(cp, &rows);
            if (cells <= 0) {
                cells = 1;
                rows = NULL;
            }
            if (rows) {
                for (int gy = 0; gy < glyph_height; gy++) {
                    for (int gx = 0; gx < cells * 8; gx++) {
                        if (!(rows[gy * cells + gx / 8] & (0x80u >> (gx % 8)))) {
                            continue;
                        }
                        for (int sy = 0; sy < scale; sy++) {
                            for (int sx = 0; sx < scale; sx++) {
                                const int px = pen_x + gx * scale + sx;
                                const int py = top + gy * scale + sy;
                                g_pixels.text[(size_t)py * width + (size_t)px] = ink;
                            }
                        }
                    }
                }
            } else {
                const int w = cells * 8 * scale;
                const int h = glyph_height * scale;

                for (int gx = 0; gx < w; gx++) {
                    g_pixels.text[(size_t)top * width + (size_t)pen_x + gx] = ink;
                    g_pixels.text[(size_t)(top + h - 1) * width + (size_t)pen_x + gx] = ink;
                }
                for (int gy = 0; gy < h; gy++) {
                    g_pixels.text[(size_t)(top + gy) * width + (size_t)pen_x] = ink;
                    g_pixels.text[(size_t)(top + gy) * width + (size_t)pen_x + w - 1] = ink;
                }
            }
            pen_x += cells * 8 * scale;
        }
    }
    return picture_new(g_pixels.text, width, height, x, y, width, height);
}

static Tvg_Paint shape_new(const knot_canvas_t *c, const knot_shape_t *s)
{
    Tvg_Paint p = tvg_shape_new();
    uint8_t r, g, b;
    bool ok = p != NULL;

    if (!ok) {
        return NULL;
    }
    switch (s->kind) {
    case KNOT_SHAPE_RECT:
        ok = tvg_shape_append_rect(p, s->x, s->y, s->w, s->h, 0, 0, true) == TVG_RESULT_SUCCESS;
        break;
    case KNOT_SHAPE_ELLIPSE:
        ok = tvg_shape_append_circle(p, s->x + s->w / 2.0f, s->y + s->h / 2.0f,
                                     s->w / 2.0f, s->h / 2.0f, true) == TVG_RESULT_SUCCESS;
        break;
    case KNOT_SHAPE_POLY:
    case KNOT_SHAPE_LINE: {
        const knot_point_t *points = &c->point[s->first];

        if (s->count == 0) {
            ok = false;
            break;
        }
        ok = tvg_shape_move_to(p, points[0].x, points[0].y) == TVG_RESULT_SUCCESS;
        for (int i = 1; ok && i < s->count; i++) {
            ok = tvg_shape_line_to(p, points[i].x, points[i].y) == TVG_RESULT_SUCCESS;
        }
        if (ok && s->kind == KNOT_SHAPE_POLY) {
            ok = tvg_shape_close(p) == TVG_RESULT_SUCCESS;
        }
        break;
    }
    default:
        ok = false;
        break;
    }
    if (!ok) {
        tvg_paint_rel(p);
        return NULL;
    }

    const bool filled = (s->flags & KNOT_SHAPE_FILLED) && s->kind != KNOT_SHAPE_LINE;
    const bool stroked = s->kind == KNOT_SHAPE_LINE || !filled ||
                         (s->flags & KNOT_SHAPE_STROKED);

    if (filled) {
        colour_rgba((s->flags & KNOT_SHAPE_PAPER) ? c->paper : s->fill, &r, &g, &b);
        ok = tvg_shape_set_fill_color(p, r, g, b, 255) == TVG_RESULT_SUCCESS;
    } else {
        ok = tvg_shape_set_fill_color(p, 0, 0, 0, 0) == TVG_RESULT_SUCCESS;
    }
    if (stroked) {
        colour_rgba(s->stroke, &r, &g, &b);
        ok = ok && tvg_shape_set_stroke_color(p, r, g, b, 255) == TVG_RESULT_SUCCESS;
        ok = ok && tvg_shape_set_stroke_width(p, s->pen) == TVG_RESULT_SUCCESS;
        ok = ok && tvg_shape_set_stroke_cap(p, TVG_STROKE_CAP_ROUND) == TVG_RESULT_SUCCESS;
        ok = ok && tvg_shape_set_stroke_join(p, TVG_STROKE_JOIN_ROUND) == TVG_RESULT_SUCCESS;
    }
    if (!ok) {
        tvg_paint_rel(p);
        return NULL;
    }
    return p;
}

static Tvg_Paint paint_new(const knot_canvas_t *c, const knot_shape_t *s)
{
    if (s->kind == KNOT_SHAPE_TEXT) {
        return text_new(knot_canvas_says(c, s->text), s->x, s->y,
                        (s->flags & KNOT_SHAPE_FILLED) ? s->fill : s->stroke,
                        s->text_scale, s->text_wrap);
    }
    if (s->kind == KNOT_SHAPE_IMAGE) {
        return image_new(s);
    }
    return shape_new(c, s);
}

static int add(Tvg_Paint p)
{
    if (!p) {
        return -1;
    }
    if (tvg_canvas_add(g_canvas, p) != TVG_RESULT_SUCCESS) {
        tvg_paint_rel(p);
        return -1;
    }
    return 0;
}

static int render(const knot_canvas_t *c)
{
    const uint32_t started = knot_time_mono_ms();

    if (!g_canvas) {
        if (tvg_engine_init(0) != TVG_RESULT_SUCCESS) {
            return fail("initialization");
        }
        g_canvas = tvg_swcanvas_create(TVG_ENGINE_OPTION_DEFAULT);
        if (!g_canvas) {
            return fail("canvas creation");
        }
        if (tvg_swcanvas_set_target(g_canvas, g_pixels.frame, KNOT_CANVAS_WIDTH,
                                    KNOT_CANVAS_WIDTH, KNOT_CANVAS_HEIGHT,
                                    TVG_COLORSPACE_ARGB8888) != TVG_RESULT_SUCCESS) {
            return fail("target setup");
        }
    }
    if (tvg_canvas_remove(g_canvas, NULL) != TVG_RESULT_SUCCESS) {
        return fail("scene reset");
    }

    const knot_shape_t background = {
        .w = KNOT_CANVAS_WIDTH, .h = KNOT_CANVAS_HEIGHT,
        .fill = c->paper, .kind = KNOT_SHAPE_RECT, .flags = KNOT_SHAPE_FILLED
    };
    if (add(shape_new(c, &background)) != 0) {
        return fail("paper composition");
    }

    for (int i = 0; i < c->count; i++) {
        const knot_shape_t *s = &c->shape[i];

        if (s->kind == KNOT_SHAPE_NONE ||
            (s->kind == KNOT_SHAPE_IMAGE && !knot_canvas_image_at(s->first)) ||
            (s->kind == KNOT_SHAPE_TEXT && !knot_canvas_text_width(knot_canvas_says(c, s->text)))) {
            continue;
        }
        if (add(paint_new(c, s)) != 0) {
            return fail("scene composition");
        }
    }
    for (int i = 0; i < c->count; i++) {
        const knot_shape_t *s = &c->shape[i];
        const char *words = knot_canvas_says(c, s->text);

        if (s->kind == KNOT_SHAPE_NONE || s->kind == KNOT_SHAPE_TEXT ||
            !knot_canvas_text_width(words)) {
            continue;
        }
        if (add(text_new(words, s->x, knot_canvas_label_top(s),
                         (s->flags & KNOT_SHAPE_FILLED) ? s->fill : s->stroke,
                         1, 0)) != 0) {
            return fail("label composition");
        }
    }

    const char *title = knot_canvas_says(c, c->title);
    const int title_width = knot_canvas_text_width(title);
    if (title_width > 0 &&
        add(text_new(title, (KNOT_CANVAS_WIDTH - title_width) / 2, 2,
                     c->title_ink, 1, 0)) != 0) {
        return fail("title composition");
    }

    if (tvg_canvas_update(g_canvas) != TVG_RESULT_SUCCESS ||
        tvg_canvas_draw(g_canvas, false) != TVG_RESULT_SUCCESS ||
        tvg_canvas_sync(g_canvas) != TVG_RESULT_SUCCESS) {
        return fail("drawing");
    }
    g_scene_version = c->version;
    g_image_version = knot_canvas_images_version();
    knot_log(KNOT_LOG_DEBUG, "canvas: ThorVG frame %u ms",
             (unsigned)(knot_time_mono_ms() - started));
    return 0;
}

int knot_canvas_thorvg_band(const knot_canvas_t *c, int y0, int rows, uint16_t *out)
{
    if (g_disabled || !c || !out || y0 < 0 || rows <= 0 ||
        y0 + rows > KNOT_CANVAS_HEIGHT || !supported(c)) {
        return -1;
    }
    if ((g_scene_version != c->version || g_image_version != knot_canvas_images_version()) &&
        render(c) != 0) {
        return -1;
    }

    const uint32_t *src = g_pixels.frame + (size_t)y0 * KNOT_CANVAS_WIDTH;
    for (int i = 0; i < rows * KNOT_CANVAS_WIDTH; i++) {
        const uint32_t argb = src[i];
        const uint32_t r = (argb >> 16) & 0xFFu;
        const uint32_t g = (argb >> 8) & 0xFFu;
        const uint32_t b = argb & 0xFFu;

        out[i] = (uint16_t)(((r & 0xF8u) << 8) | ((g & 0xFCu) << 3) | (b >> 3));
    }
    return 0;
}
