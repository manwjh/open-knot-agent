#!/usr/bin/env python3
"""Build `src/view/font_data.c`: the glyphs the character grid draws with.

Both faces are one bit per pixel and drawn on this grid, so the generator copies
pixels and decides nothing:

* Wide characters come from ZhengGeDianHei-16,
  `assets/font/zhengge-dianhei-16.bdf` - a 16 px dot-matrix gothic over the whole
  GB2312 repertoire, SIL OFL 1.1, v1.0.0 of
  github.com/yzdnn/ZhengGeDianHei-16.
* ASCII comes from Terminus, `assets/font/terminus-8x16.bdf`.

    python3 tools/gen-view-font.py

The output is what is committed; neither source is read at build time.
"""

import pathlib
import sys

# The repository root, so the generator works from any directory.
ROOT = pathlib.Path(__file__).resolve().parents[1]
ASCII_BDF = ROOT / 'assets/font/terminus-8x16.bdf'
WIDE_BDF = ROOT / 'assets/font/zhengge-dianhei-16.bdf'
OUTPUT = ROOT / 'src/view/font_data.c'

CELL_H = 16
NARROW = 8
WIDE = 16

# Terminus draws on this baseline but declares no ascent of its own; the wide
# face declares one and is placed by it.
BASELINE_ROW = CELL_H - 4

# Codepoints the grid may be asked to draw beyond GB2312 itself. Chinese text
# mixes in Latin-1 units and signs, smart punctuation, CJK punctuation and the
# fullwidth forms, and a codepoint with no glyph draws as an empty box.
EXTRA_BLOCKS = ((0x00A0, 0x0100), (0x2000, 0x2070), (0x2100, 0x2150),
                (0x3000, 0x3040), (0xFF00, 0xFFF0))

# Glyphs the vendored face cannot supply, drawn here because the tables must
# cover the charset the product claims: one CJK glyph is byte-identical to a
# different one in that face, and the third pinyin tone is absent while the
# other three are present.
OVERRIDES = {
    0x02C7: (                     # ˇ, the caron the face never drew
        '................',
        '.#....#.........',
        '..####..........',
        '...##...........',
        '................',
        '................',
        '................',
        '................',
        '................',
        '................',
        '................',
        '................',
        '................',
        '................',
        '................',
        '................',
    ),
    0x8476: (                     # U+8476, redrawn as a corrected glyph
        '....#.....#.....',
        '###############.',
        '....#..#..#.....',
        '.#############..',
        '................',
        '...#########....',
        '...#.......#....',
        '...#########....',
        '................',
        '.#############..',
        '.#...........#..',
        '.......#........',
        '.......#........',
        '.......#........',
        '....###.........',
        '................',
    ),
}


def parse_bdf(path):
    """The face's ascent, and every glyph it holds: codepoint -> (rows, box).

    `rows` are the bitmap rows as written, `box` is the glyph's (width, height,
    x offset, y offset) from its BBX. The ascent is 0 when the face omits it."""
    ascent = 0
    glyphs = {}
    cp = box = None
    rows = []
    drawing = False

    for line in path.read_text(encoding='latin-1').splitlines():
        field = line.split()
        if not field:
            continue

        if drawing:
            if field[0] == 'ENDCHAR':
                drawing = False
                if cp is not None and box is not None:
                    glyphs[cp] = (rows, box)
                cp = box = None
            else:
                rows.append(field[0])
        elif field[0] == 'FONT_ASCENT':
            ascent = int(field[1])
        elif field[0] == 'ENCODING':
            cp = int(field[1])
        elif field[0] == 'BBX':
            box = tuple(int(v) for v in field[1:5])
        elif field[0] == 'BITMAP':
            rows, drawing = [], True

    return ascent, glyphs


def place(rows, box, width, baseline):
    """One glyph's bitmap dropped into a `width` x 16 cell, sitting on `baseline`."""
    box_w, box_h, left, bottom = box
    cell = [[0] * width for _ in range(CELL_H)]

    for y in range(min(box_h, len(rows))):
        hex_row = rows[y]
        if not hex_row:
            continue
        value = int(hex_row, 16)
        bits = len(hex_row) * 4

        for x in range(min(box_w, bits)):
            if not (value >> (bits - 1 - x)) & 1:
                continue
            row, col = baseline - bottom - box_h + y, left + x
            if 0 <= row < CELL_H and 0 <= col < width:
                cell[row][col] = 1
    return cell


def art(rows):
    """A hand-drawn cell, refused unless it has the geometry the grid assumes."""
    if len(rows) != CELL_H or any(len(row) != WIDE for row in rows):
        raise SystemExit(f'gen-view-font: override art is not {WIDE}x{CELL_H}')
    return [[1 if pixel == '#' else 0 for pixel in row] for row in rows]


def pack(cell, width):
    """The cell's rows as bytes, MSB leftmost, one byte per eight pixels."""
    out = []
    for row in cell:
        for i in range(0, width, 8):
            byte = 0
            for b in range(8):
                if i + b < width and row[i + b]:
                    byte |= 0x80 >> b
            out.append(byte)
    return out


def gb2312_codepoints():
    """Every codepoint the GB2312 charset can spell, symbols and hanzi alike."""
    out = set()

    for lead in range(0xA1, 0xFF):
        for trail in range(0xA1, 0xFF):
            try:
                out.add(ord(bytes((lead, trail)).decode('gb2312')))
            except UnicodeDecodeError:
                continue
    return out


def wide_cells():
    """One 16x16 cell per wide codepoint the grid may draw, in search order."""
    ascent, glyphs = parse_bdf(WIDE_BDF)

    wanted = gb2312_codepoints()
    for low, high in EXTRA_BLOCKS:
        wanted.update(range(low, high))

    cells = {cp: art(rows) for cp, rows in OVERRIDES.items()}
    for cp in wanted - cells.keys():
        if cp in glyphs:
            cells[cp] = place(*glyphs[cp], WIDE, ascent)

    return [(cp, pack(cells[cp], WIDE)) for cp in sorted(cells)]


def ascii_cells():
    """Printable ASCII as 8x16 cells; a codepoint the face lacks draws as a gap."""
    _, glyphs = parse_bdf(ASCII_BDF)
    gap = [[0] * NARROW for _ in range(CELL_H)]

    cells = {}
    for cp in range(0x20, 0x7F):
        cells[cp] = pack(place(*glyphs[cp], NARROW, BASELINE_ROW) if cp in glyphs else gap,
                         NARROW)
    return sorted(cells.items())


def main():
    ascii_rows = ascii_cells()
    wide_rows = wide_cells()

    out = []
    out.append('/* Generated glyphs: `tools/gen-view-font.py` writes this file and nothing')
    out.append(' * else should. ASCII is Terminus at 8x16; the wide characters are')
    out.append(' * ZhengGeDianHei-16, a 16 px dot-matrix gothic over GB2312. */')
    out.append('')
    out.append('#include "font.h"')
    out.append('')
    out.append('const size_t knot_font_wide_count = %d;' % len(wide_rows))
    out.append('')
    out.append('/* Printable ASCII 0x20..0x7e, 8x16, one glyph per 16 bytes, top row first. */')
    out.append('const uint8_t knot_font_ascii[][KNOT_FONT_ASCII_BYTES] = {')

    for cp, row in ascii_rows:
        out.append('    { %s },  /* %s */' % (
            ', '.join('0x%02x' % b for b in row), repr(chr(cp))))

    out.append('};')
    out.append('')
    out.append('/* Codepoints in the order their glyphs are stored, for the binary search. */')
    out.append('const uint16_t knot_font_wide_cp[] = {')
    for i in range(0, len(wide_rows), 12):
        out.append('    ' + ', '.join('0x%04x' % cp for cp, _ in wide_rows[i:i + 12]) + ',')
    out.append('};')
    out.append('')
    out.append('/* 16x16, one glyph per 32 bytes, top row first, MSB leftmost. */')
    out.append('const uint8_t knot_font_wide[][KNOT_FONT_WIDE_BYTES] = {')
    for cp, row in wide_rows:
        out.append('    { %s },  /* U+%04X */' % (
            ', '.join('0x%02x' % b for b in row), cp))
    out.append('};')
    out.append('')

    OUTPUT.write_text('\n'.join(out), encoding='utf-8')
    print('ascii %d glyphs, %d bytes' % (len(ascii_rows), len(ascii_rows) * 16))
    print('wide  %d glyphs, %d bytes' % (len(wide_rows), len(wide_rows) * 32))


if __name__ == '__main__':
    sys.exit(main())
