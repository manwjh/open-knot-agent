#include "splash.h"

#include "font.h"
#include "screen.h"

#include "knot/log.h"
#include "knot/rtos.h"
#include "knot/store.h"

#include <stdio.h>
#include <string.h>

/* The boot picture: the mark over a row of air, the name and the tagline.
 *
 * The mark is a bitmap because a picture has no glyphs. The two lines under it
 * are text and go through the grid like every other line the panel shows, so the
 * font, the rasteriser and the way a line is placed have one implementation and
 * one place to be wrong. The composition takes most of the grid it is given and
 * leaves margins above and below, so the same shape lands on a panel stood on its
 * end because the block is placed from the height it is handed.
 *
 * The mark is still. A boot picture that moves is a picture of an animation; the
 * one that sits there is a picture of the board. */
#define NAME    "open_muse_agent"
#define TAGLINE "a little agent, everywhere"

#define LOGO_CELLS  (KNOT_SPLASH_LOGO_H / KNOT_FONT_CELL_H)
#define GAP_CELLS   1
#define TEXT_CELLS  2
#define BLOCK_CELLS (LOGO_CELLS + GAP_CELLS + TEXT_CELLS)

/* A mark with a space between every byte is still under 8 KiB. A larger file
 * is not a mark, and the boot does not read it. */
#define LOGO_TEXT_MAX 8192

static const char HEX[] = "0123456789abcdef";

static struct {
    screen_t *grid;             /* what `enter` wrote, which `band` hands back */
    int rows;                   /* the grid the panel gave, for the vertical centre */
    const uint8_t *mark;        /* the built-in table, or `loaded` once a file parses */
    uint8_t loaded[KNOT_SPLASH_LOGO_SIZE];
    char status[SCREEN_MAX_COLS * 3 + 1];
    bool strong;
    knot_view_hint_t hint;
} g = {
    .rows = SCREEN_MAX_ROWS,
    .mark = &knot_splash_logo[0][0],
};

static int block_top(void)
{
    const int top = (g.rows - BLOCK_CELLS) / 2;

    return top > 0 ? top : 0;
}

static int name_row(void)
{
    return block_top() + LOGO_CELLS + GAP_CELLS;
}

static int tagline_row(void)
{
    return name_row() + 1;
}

/* One strip of the mark. The bitmap is handed out in the lines the presenter
 * asks for, and it is centred by pixels: a bitmapped mark has no cells to snap
 * to, and an even width on an even panel leaves equal margins only if it is
 * placed that way. */
static void logo_rows(int row, int first, int lines, int px_width, uint16_t *px)
{
    const int top = block_top();
    const int left = (px_width - KNOT_SPLASH_LOGO_W) / 2;
    const uint16_t ink = screen_ink_rgb(INK_MARK);
    const uint16_t paper = screen_paper_rgb();
    const int base = (row - top) * KNOT_FONT_CELL_H + first;

    for (int i = 0; i < px_width * lines; i++)
        px[i] = paper;

    if (row < top || row >= top + LOGO_CELLS)
        return;

    for (int y = 0; y < lines; y++) {
        const uint8_t *bits = g.mark + (size_t)(base + y) * KNOT_SPLASH_LOGO_BYTES;
        uint16_t *line = px + y * px_width;

        for (int x = 0; x < KNOT_SPLASH_LOGO_W; x++) {
            const int at = left + x;

            if (at >= 0 && at < px_width && (bits[x / 8] & (0x80u >> (x % 8))))
                line[at] = ink;
        }
    }
}

static bool band(int row, int first, int lines, int px_width, uint16_t *px, uint32_t *hash)
{
    if (row == name_row() || row == tagline_row())
        screen_render_lines(g.grid, row, first, lines, px);
    else
        logo_rows(row, first, lines, px_width, px);

    *hash = screen_fingerprint(px, px_width * lines);
    return true;
}

/* The grid is what a `view` command reads back over the cable, and a bitmap is
 * the one thing it cannot report. The two lines are, so the boot screen answers
 * "what does the panel say" with the words that are on it - and they are the
 * same two lines `band` renders, rather than a description of them. */
static void tagline_text(char *out, size_t cap)
{
    if (g.status[0]) {
        snprintf(out, cap, "%s", g.status);
        return;
    }

    const char *hint = view_provision_line(g.hint);

    if (hint)
        snprintf(out, cap, "%s", hint);
    else
        snprintf(out, cap, "%s", TAGLINE);
}

static void paint_tagline(void)
{
    char line[SCREEN_MAX_COLS + 1];
    screen_ink_t ink;

    if (g.status[0])
        ink = g.strong ? INK_TEXT : INK_DIM;
    else
        ink = g.hint == KNOT_VIEW_HINT_NONE ? INK_DIM : INK_ACCENT;

    if (!g.grid)
        return;

    tagline_text(line, sizeof line);
    screen_center(g.grid, tagline_row(), line, ink);
}

void splash_set_status(const char *text, bool strong)
{
    const char *line = text ? text : "";

    if (strcmp(g.status, line) == 0 && g.strong == strong)
        return;

    snprintf(g.status, sizeof g.status, "%s", line);
    g.strong = strong;
    paint_tagline();
}

void splash_set_hint(knot_view_hint_t hint)
{
    if (hint == g.hint)
        return;

    g.hint = hint;
    paint_tagline();
}

static void enter(screen_t *s)
{
    /* The mark is a 128-pixel bitmap placed against a row's height, so this face
     * states one cell for every row: a picture is not a body of text. */
    screen_zoom(s, 0, 1);

    g.grid = s;
    g.rows = s->rows;
    screen_fill(s, INK_PAPER);
    screen_center(s, name_row(), NAME, INK_MARK);
    paint_tagline();
}

static int nibble(unsigned char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static bool space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

/* Whitespace aside, the file is exactly one mark: 2,048 bytes of hex. A short
 * file, a long one, or a byte that is not a digit leaves the built-in mark
 * where it is. */
static bool decode(knot_file_t *f, long size, uint8_t *out)
{
    char buf[128];
    long off = 0;
    int high = -1;
    size_t n = 0;

    if (size <= 0 || size > LOGO_TEXT_MAX)
        return false;

    while (off < size) {
        long got = knot_file_read(f, off, buf, sizeof buf);

        if (got <= 0)
            return false;

        for (long i = 0; i < got; i++) {
            unsigned char c = (unsigned char)buf[i];
            int digit;

            if (space(c))
                continue;

            digit = nibble(c);
            if (digit < 0)
                return false;
            if (high < 0) {
                high = digit;
                continue;
            }
            if (n >= KNOT_SPLASH_LOGO_SIZE)
                return false;
            out[n++] = (uint8_t)((high << 4) | digit);
            high = -1;
        }
        off += got;
    }

    return high < 0 && n == KNOT_SPLASH_LOGO_SIZE;
}

static size_t seed_fill(void *user, char *out, size_t cap)
{
    unsigned *row = user;
    size_t n = 0;

    while (*row < KNOT_SPLASH_LOGO_H) {
        const uint8_t *bits = knot_splash_logo[*row];

        if (n + KNOT_SPLASH_LOGO_BYTES * 2u + 1u > cap)
            break;

        for (int i = 0; i < KNOT_SPLASH_LOGO_BYTES; i++) {
            out[n++] = HEX[bits[i] >> 4];
            out[n++] = HEX[bits[i] & 0x0f];
        }
        out[n++] = '\n';
        (*row)++;
    }
    return n;
}

static void seed_logo(void)
{
    unsigned row = 0;
    long n = knot_file_write_stream(KNOT_SPLASH_LOGO_PATH, seed_fill, &row);

    if (n < 0)
        knot_log(KNOT_LOG_WARN, "logo.hex: not seeded");
}

void splash_logo_bind(void)
{
    knot_file_t *f;
    long size;

    if (!knot_store_open())
        return;

    f = knot_file_open(KNOT_SPLASH_LOGO_PATH);
    if (!f) {
        seed_logo();
        return;
    }

    size = knot_file_size(f);
    if (size <= 0) {
        knot_file_close(f);
        seed_logo();
        return;
    }

    if (!decode(f, size, g.loaded)) {
        knot_file_close(f);
        knot_log(KNOT_LOG_WARN, "logo.hex: does not parse");
        return;
    }
    knot_file_close(f);

    if (memcmp(g.loaded, knot_splash_logo, KNOT_SPLASH_LOGO_SIZE) == 0)
        return;

    /* The paint task reads `mark` for a whole frame. The bytes are finished
     * before the pointer moves, and the lock is the frame boundary. */
    knot_lock();
    g.mark = g.loaded;
    knot_unlock();
}

const view_face_t view_face_splash = {
    .name = "splash",
    .enter = enter,
    .band = band,
};
