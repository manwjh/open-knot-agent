#include "font.h"

#include "icon.h"

uint32_t knot_font_utf8(const char *s, size_t avail, size_t *took)
{
    const uint8_t *p = (const uint8_t *)s;

    if (avail == 0) {
        *took = 0;
        return 0;
    }

    if (p[0] < 0x80) {
        *took = 1;
        return p[0];
    }

    /* The length is one bit per leading 1, minus the marker bit itself; the
     * payload is the low bits the marker leaves. */
    size_t need = p[0] >= 0xF0 ? 4 : p[0] >= 0xE0 ? 3 : p[0] >= 0xC0 ? 2 : 0;

    if (need == 0) {
        *took = 1;                  /* a stray continuation byte: skip it */
        return p[0];
    }
    if (need > avail) {
        *took = 0;
        return 0;
    }

    uint32_t cp = need == 4 ? (p[0] & 0x07u)
                : need == 3 ? (p[0] & 0x0Fu)
                            : (p[0] & 0x1Fu);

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

int knot_font_glyph(uint32_t cp, const uint8_t **rows)
{
    if (cp >= 0x20 && cp <= 0x7e) {
        *rows = knot_font_ascii[cp - 0x20];
        return 1;
    }

    /* The pictograms are glyphs like the rest: a private use codepoint, two
     * cells wide, one bit a pixel. Nothing above this line knows one from a
     * Chinese character, which is why an icon costs the grid nothing. */
    const int icon = knot_icon_of(cp);

    if (icon >= 0) {
        *rows = knot_icon_rows[icon];
        return 2;
    }

    size_t lo = 0;
    size_t hi = knot_font_wide_count;

    while (lo < hi) {
        size_t mid = (lo + hi) / 2;

        if (knot_font_wide_cp[mid] == cp) {
            *rows = knot_font_wide[mid];
            return 2;
        }
        if (knot_font_wide_cp[mid] < cp)
            lo = mid + 1;
        else
            hi = mid;
    }

    return 0;
}
