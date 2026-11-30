/* The canvas model's own small parts: the pool of words, the decoder that reads
 * them, and the font a build may or may not have. Nothing here draws; the raster
 * does that. */
#include "canvas.h"

#include <string.h>

/* Unset in a build with no panel: the canvas then knows every word it holds and
 * can describe the picture perfectly, and simply has no glyphs to put on glass. */
static const knot_glyphs_t *g_fonts;

void knot_canvas_glyphs(const knot_glyphs_t *fonts)
{
    g_fonts = fonts;
}

uint32_t knot_canvas_codepoint(const char *s, size_t avail, size_t *took)
{
    const uint8_t *p = (const uint8_t *)s;
    size_t need;
    uint32_t cp;

    *took = 0;
    if (avail == 0) {
        return 0;
    }
    if (p[0] < 0x80) {
        *took = 1;
        return p[0];
    }
    need = p[0] >= 0xF0 ? 4 : p[0] >= 0xE0 ? 3 : p[0] >= 0xC0 ? 2 : 0;
    if (need == 0) {
        *took = 1;                  /* a stray continuation byte: skip it */
        return p[0];
    }
    if (need > avail) {
        return 0;                   /* cut by the end of the buffer */
    }

    cp = need == 4 ? (p[0] & 0x07u) : need == 3 ? (p[0] & 0x0Fu) : (p[0] & 0x1Fu);
    for (size_t i = 1; i < need; i++) {
        if ((p[i] & 0xC0u) != 0x80u) {
            *took = 1;              /* not a sequence after all: skip its leader */
            return p[0];
        }
        cp = (cp << 6) | (p[i] & 0x3Fu);
    }
    *took = need;
    return cp;
}

uint16_t knot_canvas_words(knot_canvas_t *c, const char *s, size_t len)
{
    /* Offset zero is "no words", so the first string starts at one and the byte
     * before it is never read. */
    const uint16_t at = c->texts ? c->texts : 1;

    if (len == 0 || len > KNOT_CANVAS_WORD) {
        return 0;
    }
    if ((size_t)at + len + 1 > KNOT_CANVAS_TEXT) {
        return 0;
    }
    memcpy(c->text + at, s, len);
    c->text[at + len] = '\0';
    c->texts = (uint16_t)(at + len + 1);
    return at;
}

const char *knot_canvas_says(const knot_canvas_t *c, uint16_t at)
{
    if (at == 0 || at >= KNOT_CANVAS_TEXT) {
        return NULL;
    }
    return c->text + at;
}

/* The cells one codepoint takes, or 0 when the font has no glyph for it. */
int knot_canvas_glyph(uint32_t cp, const uint8_t **rows)
{
    return g_fonts ? g_fonts->glyph(cp, rows) : 0;
}

int knot_canvas_glyph_height(void)
{
    return g_fonts ? g_fonts->height : 0;
}

bool knot_canvas_fits(int width)
{
    return width == KNOT_CANVAS_WIDTH;
}

int knot_canvas_text_width(const char *s)
{
    int pixels = 0;
    size_t left;

    if (!s || !g_fonts) {
        return 0;
    }
    left = strlen(s);
    while (*s && left) {
        const uint8_t *rows = NULL;
        size_t took = 0;
        int cells = knot_canvas_glyph(knot_canvas_codepoint(s, left, &took), &rows);

        if (took == 0) {
            break;
        }
        if (cells == 0) {
            cells = 1;              /* the box a missing glyph leaves behind */
        }
        pixels += cells * 8;
        s += took;
        left -= took;
    }
    return pixels;
}

static void text_line_close(knot_text_layout_t *out, size_t at, size_t end,
                            int width)
{
    if (out->lines >= KNOT_CANVAS_TEXT_LINES) {
        out->cut = true;
        return;
    }
    knot_text_line_t *line = &out->line[out->lines++];

    line->at = (uint16_t)at;
    line->len = (uint16_t)(end - at);
    line->width = (uint16_t)width;
    if (width > out->width) {
        out->width = width;
    }
}

void knot_canvas_text_layout(const char *words, int scale, int wrap,
                             knot_text_layout_t *out)
{
    memset(out, 0, sizeof *out);
    if (!words || !*words) {
        return;
    }
    if (scale < 1) {
        scale = 1;
    }
    if (wrap < 0) {
        wrap = 0;
    }

    const size_t total = strlen(words);
    size_t start = 0, pos = 0;
    int width = 0;
    size_t space_at = 0;
    int space_before = -1, space_after = 0;

    while (pos < total) {
        size_t took = 0;
        const uint32_t cp = knot_canvas_codepoint(words + pos, total - pos, &took);

        if (!took) {
            break;
        }
        if (cp == '\n') {
            text_line_close(out, start, pos, width);
            start = pos + took;
            width = 0;
            space_before = -1;
            pos += took;
            continue;
        }

        const uint8_t *rows = NULL;
        int cells = knot_canvas_glyph(cp, &rows);
        const bool space = cp == ' ' || cp == '\t';
        const int glyph_width = (cells > 0 ? cells : 1) * 8;

        if (!cells) {
            out->missing = true;
        }
        if (!width && space) {
            start = pos + took;
            pos += took;
            continue;
        }
        if (wrap && width > 0 && width + glyph_width > wrap) {
            if (space_before >= 0) {
                text_line_close(out, start, space_at, space_before);
                start = space_at + 1;
                width -= space_after;
                space_before = -1;
            } else {
                text_line_close(out, start, pos, width);
                start = pos;
                width = 0;
            }
        }
        if (space) {
            space_at = pos;
            space_before = width;
            space_after = width + glyph_width;
        }
        width += glyph_width;
        pos += took;
    }
    if (start < total || !out->lines) {
        text_line_close(out, start, total, width);
    }
    out->width *= scale;
    out->height = out->lines * knot_canvas_glyph_height() * scale;
}
