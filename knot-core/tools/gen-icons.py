#!/usr/bin/env python3
"""Build `src/view/icon.h` and `src/view/icon_data.c`: the pictograms the
character grid can draw beside its letters.

An icon is a glyph, not a picture: the panel is a grid of character cells, and
the only place a shape can come from is the font table. A cell is 8x16, and a
glyph may be two cells wide, so an icon is 16x16 - the same box a Chinese
character takes - one bit a pixel, one ink a glyph. There is no second drawing
path, no blitter and no alpha: `screen_text` draws an icon by the codepoint that
names it, exactly as it draws a letter.

    python3 tools/gen-icons.py

The shapes are stated here as geometry, not as copied bitmaps, for two reasons.
A 16x16 icon drawn by hand is a list of rows nobody can edit without counting
dots; and the same statement is what the browser's SVG is traced from, so the
panel and the page agree about the icon rather than about a picture of it. The
rasteriser is deliberately dumb - supersample, threshold at half - because a
smaller icon is decided by where its edges land, and every edge here is on the
grid by construction.

The output is what is committed; the build never runs this. Icons are private
use codepoints because the grid holds text: an icon in a row is a codepoint, so
a row read back over the cable says `h+` where the glass says a medallion, and a
suite can assert on what the panel says without knowing a single pixel.
"""

import math
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = ROOT / 'src/view/icon.h'
DATA = ROOT / 'src/view/icon_data.c'

# One glyph: 16x16, one bit a pixel. Two cells wide because a cell is 8 px.
N = 16
SS = 8          # supersamples per side; 64 samples decide one pixel

# The private use block the icons live in. Reserved whole, so a future icon is
# one more codepoint and no caller changes.
CP_FIRST = 0xE000


# ---- shapes ---------------------------------------------------------------
#
# A shape is `f(x, y) -> bool` over continuous coordinates, so a circle is a
# circle before it is pixels. Everything is built from five primitives; an icon
# that needs a sixth is telling us the set is wrong.

def capsule(x0, y0, x1, y1, r):
    """A rectangle with rounded corners; r = half the width is a stadium."""
    def f(x, y):
        cx = min(max(x, x0 + r), x1 - r)
        cy = min(max(y, y0 + r), y1 - r)
        return (x - cx) ** 2 + (y - cy) ** 2 <= r * r
    return f


def disc(cx, cy, r):
    return lambda x, y: (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def ring(cx, cy, r0, r1):
    return lambda x, y: r0 * r0 <= (x - cx) ** 2 + (y - cy) ** 2 <= r1 * r1


def wedge(cx, cy, r0, r1, a0, a1):
    """A ring between two angles, degrees clockwise from +x because y grows down."""
    def f(x, y):
        d = (x - cx) ** 2 + (y - cy) ** 2
        if not r0 * r0 <= d <= r1 * r1:
            return False
        a = math.degrees(math.atan2(y - cy, x - cx)) % 360.0
        a0n, a1n = a0 % 360.0, a1 % 360.0
        return a0n <= a <= a1n if a0n <= a1n else (a >= a0n or a <= a1n)
    return f


def bar(x0, y0, x1, y1, w):
    """A thick segment, square ends."""
    dx, dy = x1 - x0, y1 - y0
    l2 = dx * dx + dy * dy

    def f(x, y):
        t = min(max(((x - x0) * dx + (y - y0) * dy) / l2, 0.0), 1.0)
        px, py = x0 + t * dx, y0 + t * dy
        return (x - px) ** 2 + (y - py) ** 2 <= (w / 2) ** 2
    return f


def triangle(ax, ay, bx, by, cx, cy):
    """The filled triangle with the three vertices, by barycentric test."""
    def f(x, y):
        d = (by - cy) * (ax - cx) + (cx - bx) * (ay - cy)
        if d == 0:
            return False
        a = ((by - cy) * (x - cx) + (cx - bx) * (y - cy)) / d
        b = ((cy - ay) * (x - cx) + (ax - cx) * (y - cy)) / d
        return a >= 0 and b >= 0 and a + b <= 1
    return f


def union(*shapes):
    return lambda x, y: any(s(x, y) for s in shapes)


def minus(base, cut):
    return lambda x, y: base(x, y) and not cut(x, y)


def around(shape, r):
    """`shape` grown by r: the halo that keeps a slash off what it crosses."""
    offs = [(i / 2.0, j / 2.0)
            for i in range(-int(r * 2), int(r * 2) + 1)
            for j in range(-int(r * 2), int(r * 2) + 1)
            if (i / 2.0) ** 2 + (j / 2.0) ** 2 <= r * r]
    return lambda x, y: any(shape(x + ox, y + oy) for ox, oy in offs)


def raster(shape):
    grid = []
    for py in range(N):
        row = []
        for px in range(N):
            hits = 0
            for sy in range(SS):
                for sx in range(SS):
                    if shape(px + (sx + 0.5) / SS, py + (sy + 0.5) / SS):
                        hits += 1
            row.append(1 if hits * 2 >= SS * SS else 0)
        grid.append(row)
    return grid


# ---- the icons ------------------------------------------------------------
#
# One slash, shared by every `off`: the same diagonal at the same angle is what
# makes "off" read as one idea across the set, and the halo around it is what
# keeps the thing it crosses legible instead of half-eaten.

SLASH = bar(2.9, 2.9, 13.1, 13.1, 1.6)
CUT = around(SLASH, 0.6)


def off(shape):
    return union(minus(shape, CUT), SLASH)


MIC = union(
    capsule(5.5, 1.5, 10.5, 9.0, 2.5),          # the capsule, taller than wide
    wedge(8, 8.2, 3.3, 4.7, 0, 180),            # the cradle around its foot
    bar(8, 12.4, 8, 14.2, 1.2),                 # stem
    bar(5.0, 14.5, 11.0, 14.5, 1.3),            # base
)

WIFI = union(
    disc(8, 12.4, 1.7),                         # the link's own point
    wedge(8, 12.4, 2.9, 4.0, 210, 330),
    wedge(8, 12.4, 5.9, 7.0, 210, 330),
)

# Bluetooth is the bind-rune of H and B: two teeth pointing up and down,
# joined by the H crossbar. The crossbar is the widest element and sticks out
# past the teeth's corners, which is what makes the rune read as an H, not a
# diamond.
BLUETOOTH = union(
    triangle(8.0, 1.0, 4.0, 7.0, 12.0, 7.0),    # the upper tooth
    triangle(8.0, 15.0, 4.0, 9.0, 12.0, 9.0),   # the lower tooth
    bar(3.0, 8.0, 13.0, 8.0, 2.0),              # the H crossbar, protruding
)

# A speaker is a cone that opens into a body, with two sound arcs leaving the
# body's right side. The `off` form carries the same slash every `off` does.
SPEAKER = union(
    triangle(0.0, 8.0, 6.0, 2.5, 6.0, 13.5),    # the cone, apex left
    capsule(5.5, 3.0, 9.0, 13.0, 1.6),          # the body
    wedge(9.5, 8.0, 1.5, 2.5, -60, 60),         # the inner sound wave
    wedge(9.5, 8.0, 3.5, 4.5, -60, 60),         # the outer sound wave
)

# Healthy is a filled medallion, working a hollow one, failed a warning. Three
# silhouettes rather than three colours: a person in sunlight reads the shape.
OK = disc(8, 8, 5.2)
BUSY = ring(8, 8, 3.4, 5.2)


def failed():
    def body(x, y):
        if y < 2.0 or y > 13.4:
            return False
        left = 8 + (2.3 - 8) * (y - 2.0) / (13.4 - 2.0)
        right = 8 + (13.7 - 8) * (y - 2.0) / (13.4 - 2.0)
        return left <= x <= right

    mark = union(bar(8, 7.0, 8, 9.7, 1.2), disc(8, 11.3, 0.75))
    return minus(body, union(around(mark, 0.35), mark))


def ap():
    return union(WIFI, bar(11.6, 3.2, 14.4, 3.2, 1.2), bar(13.0, 1.8, 13.0, 4.6, 1.2))


# The table, in codepoint order. The name is the code the panel draws by; the
# stand-in is what a row read back over the cable says in its place, two
# characters because the glyph is two cells and a dump keeps its columns.
ICONS = [
    ('LISTENING',          'l+', MIC),
    ('LISTENING_OFF',      'l-', off(MIC)),
    ('HEALTH_OK',    'h+', OK),
    ('HEALTH_BUSY',  'h>', BUSY),
    ('HEALTH_FAULT', 'h!', failed()),
    ('HEALTH_OFF',   'h-', off(BUSY)),
    ('WIFI',         'w*', WIFI),
    ('WIFI_OFF',     'w-', off(WIFI)),
    ('WIFI_AP',      'w+', ap()),
    ('BLUETOOTH',      'b*', BLUETOOTH),
    ('BLUETOOTH_OFF',  'b-', off(BLUETOOTH)),
    ('SPEAKER',        's*', SPEAKER),
    ('SPEAKER_OFF',    's-', off(SPEAKER)),
]


def header(icons):
    out = []
    out.append('/* Generated by `tools/gen-icons.py`; edit the shapes there. */')
    out.append('#ifndef KNOT_ICON_H')
    out.append('#define KNOT_ICON_H')
    out.append('')
    out.append('#include <stdint.h>')
    out.append('')
    out.append('/* The pictograms the character grid draws beside its letters. A glyph is')
    out.append(' * 16x16 - two cells wide, one bit a pixel - so it is drawn by')
    out.append(' * `screen_text` from its codepoint and nothing else knows it is not a')
    out.append(' * letter. */')
    out.append('typedef enum {')
    for name, _, _ in icons:
        out.append('    KNOT_ICON_%s,' % name)
    out.append('    KNOT_ICON_COUNT')
    out.append('} knot_icon_t;')
    out.append('')
    out.append('#define KNOT_ICON_CP_FIRST 0x%04xu' % CP_FIRST)
    out.append('#define KNOT_ICON_CP_LAST  0x%04xu' % (CP_FIRST + len(icons) - 1))
    out.append('')
    out.append('/* 16x16, one glyph per 32 bytes, top row first, MSB leftmost, in')
    out.append(' * `knot_icon_t` order. */')
    out.append('extern const uint8_t knot_icon_rows[KNOT_ICON_COUNT][32];')
    out.append('')
    out.append('/* The codepoint that names each icon, in the same order. */')
    out.append('extern const uint16_t knot_icon_cp[KNOT_ICON_COUNT];')
    out.append('')
    out.append('/* The icon a codepoint names, or -1 when it names none. */')
    out.append('int knot_icon_of(uint32_t cp);')
    out.append('')
    out.append('/* What a row says in place of the glyph: two characters, because the')
    out.append(' * glyph is two cells and a dump keeps its columns. NULL for a codepoint')
    out.append(' * that is not an icon. */')
    out.append('const char *knot_icon_standin(uint32_t cp);')
    out.append('')
    out.append('#endif')
    out.append('')
    return '\n'.join(out)


def data(icons):
    out = []
    out.append('/* Generated by `tools/gen-icons.py`; edit the shapes there. */')
    out.append('#include "icon.h"')
    out.append('')
    out.append('const uint16_t knot_icon_cp[KNOT_ICON_COUNT] = {')
    for i, (name, _, _) in enumerate(icons):
        tail = '  /* %s */' % name.lower()
        out.append('    0x%04x,%s' % (CP_FIRST + i, tail))
    out.append('};')
    out.append('')
    out.append('const uint8_t knot_icon_rows[KNOT_ICON_COUNT][32] = {')
    for name, _, shape in icons:
        grid = raster(shape)
        rows = []
        for y in range(N):
            hi = sum(grid[y][x] << (7 - x) for x in range(8))
            lo = sum(grid[y][x] << (15 - x) for x in range(8, 16))
            rows.append('0x%02x, 0x%02x' % (hi, lo))
        out.append('    {  /* %s */' % name.lower())
        for y in range(0, N, 4):
            out.append('        ' + ', '.join(rows[y:y + 4]) + ',')
        out.append('    },')
    out.append('};')
    out.append('')
    out.append('_Static_assert(sizeof knot_icon_cp / sizeof knot_icon_cp[0] ==')
    out.append('                   KNOT_ICON_COUNT, "one codepoint an icon");')
    out.append('')
    out.append('int knot_icon_of(uint32_t cp)')
    out.append('{')
    out.append('    if (cp < KNOT_ICON_CP_FIRST || cp > KNOT_ICON_CP_LAST)')
    out.append('        return -1;')
    out.append('    return (int)(cp - KNOT_ICON_CP_FIRST);')
    out.append('}')
    out.append('')
    out.append('const char *knot_icon_standin(uint32_t cp)')
    out.append('{')
    out.append('    static const char STANDIN[KNOT_ICON_COUNT][3] = {')
    for name, standin, _ in icons:
        out.append('        { \'%s\', \'%s\', 0 },  /* %s */' %
                   (standin[0], standin[1], name.lower()))
    out.append('    };')
    out.append('')
    out.append('    const int i = knot_icon_of(cp);')
    out.append('')
    out.append('    return i < 0 ? 0 : STANDIN[i];')
    out.append('}')
    out.append('')
    return '\n'.join(out)


def ascii_preview(icons):
    grids = [(name, raster(shape)) for name, _, shape in icons]
    for y in range(N):
        print('  '.join(''.join('#' if g[y][x] else '.' for x in range(N))
                        for _, g in grids))
    print('  '.join(name.ljust(N) for name, _ in grids))


def main(argv):
    if '--ascii' in argv:
        ascii_preview(ICONS)
        return 0

    HEADER.write_text(header(ICONS), encoding='utf-8')
    DATA.write_text(data(ICONS), encoding='utf-8')
    print('icons %d, header + data written' % len(ICONS))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
