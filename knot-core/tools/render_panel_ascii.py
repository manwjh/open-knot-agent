#!/usr/bin/env python3
"""Render a panel PPM (P6, 240x320) back into an ASCII cell grid for review.

The K10 panel is 240x320 with an 8x16 glyph cell, i.e. a 30x20 grid. Each cell
is classified by the dominant non-paper colour among its pixels, and printed as
one character so the layout can be read as text.
"""
import sys

CW, CH = 8, 16

def rgb565(p):
    return (p[0] >> 3) << 11 | (p[1] >> 2) << 5 | (p[2] >> 3)

def classify(v):
    # approximate match against the palette, by Euclidean distance in RGB565
    pal = {
        ' ': 0x0000,  # paper black
        '#': 0x09C4,  # bar green
        '.': 0x5AEB,  # dim grey
        'W': 0xE71C,  # text white
        'c': 0x47F8,  # accent cyan
        'o': 0xC201,  # badge/mark orange
        '!': 0xF9C7,  # error
        '?': 0xFD20,  # warn
    }
    best, bd = ' ', 1 << 30
    for ch, pv in pal.items():
        d = abs(((v >> 11) & 31) - ((pv >> 11) & 31)) + \
            abs(((v >> 5) & 63) - ((pv >> 5) & 63)) + \
            abs((v & 31) - (pv & 31))
        if d < bd:
            bd, best = d, ch
    return best

def main(path):
    with open(path, 'rb') as f:
        hdr = f.readline().decode().strip()
        dims = f.readline().decode().strip()
        while dims.startswith('#'):
            dims = f.readline().decode().strip()
        maxv = f.readline().decode().strip()
        w, h = map(int, dims.split())
        data = f.read()
    print(f"# {path}: {hdr} {w}x{h} maxv={maxv}")
    cols, rows = w // CW, h // CH
    for r in range(rows):
        line = []
        for c in range(cols):
            # dominant colour over the cell's pixels
            cnt = {}
            for y in range(r * CH, r * CH + CH):
                base = (y * w + c * CW) * 3
                for x in range(CW):
                    i = base + x * 3
                    ch = classify(rgb565(data[i:i+3]))
                    cnt[ch] = cnt.get(ch, 0) + 1
            # pick the most common non-space colour if any covers a real glyph
            best = ' '
            bestn = 0
            for ch, n in cnt.items():
                if ch != ' ' and n > bestn:
                    best, bestn = ch, n
            line.append(best)
        print(f"{r:2d} |" + ''.join(line) + '|')

if __name__ == '__main__':
    main(sys.argv[1])
