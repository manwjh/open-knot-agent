#include "screen.h"

#include "font.h"

#include <string.h>

/* The palette: seven inks on one paper, so a face names an intent and never a
 * value, and a different panel is one table. The badge is not an eighth hue: it
 * is the mark used as a cell's paper, with the text ink on top of it. The paper
 * is black and for now the
 * only paper there is - a terminal reads best as ink on nothing, and the panel
 * stops lighting a cell that has no text in it - except for the bar, which is a
 * band rather than a line, and so names a paper of its own: a deep green, dark
 * enough that the white words on it keep better than 10:1 and light enough that
 * the row still reads as a band.
 *
 * The greys are a ladder rather than three unrelated greys: paper, dim, text at
 * roughly a quarter and nine tenths of white, so a face can rank its own lines by
 * brightness alone and a screenshot in greyscale still reads in the same order.
 * Every hue means one thing and nothing else - the mark is the brand, accent is
 * the board speaking, warn and error are the two ways a turn can go wrong - which
 * is what keeps a screen with seven colours from looking like a rainbow. */
static const uint16_t INK_RGB[INK_COUNT] = {
    0x5AEB,     /* dim: grey, for timestamps and chrome */
    0xE71C,     /* text */
    0x47F8,     /* accent: the board's own voice */
    0xFD20,     /* warn */
    0xF9C7,     /* error */
    0xC201,     /* mark: the orange the artwork is drawn in */
    0x09C4,     /* bar: the green the navigation and status rows are filled with */
    0x0000,     /* paper */
    0xC201,     /* badge: the mark, used as a cell's paper; the glyph is text */
};

/* The box a codepoint without a glyph leaves behind. */
static const uint8_t BOX[KNOT_FONT_CELL_H] = {
    0x7C, 0x82, 0x82, 0x82, 0x82, 0x82, 0x82, 0x82,
    0x82, 0x82, 0x82, 0x82, 0x82, 0x7C, 0x00, 0x00,
};

/* The ordered matrix: a 4x4 cell of thresholds spread as evenly as four steps
 * per axis allow, so any sixteen-point ramp is reproduced by area rather than by
 * value. It is the whole of the panel's shading and it is read once per pixel. */
static const uint8_t BAYER[16] = {
     0,  8,  2, 10,
    12,  4, 14,  6,
     3, 11,  1,  9,
    15,  7, 13,  5,
};

uint16_t screen_ink_rgb(screen_ink_t ink)
{
    return INK_RGB[ink < INK_COUNT ? ink : INK_TEXT];
}

/* One channel of a mix, in the channel's own width: red and blue carry five bits
 * and green six, so the step between colours is not the same number twice. */
static unsigned channel(uint16_t a, uint16_t b, unsigned bits, unsigned shift, unsigned k)
{
    const unsigned mask = (1u << bits) - 1u;
    const unsigned ca = (a >> shift) & mask;
    const unsigned cb = (b >> shift) & mask;

    return (ca * (SCREEN_SHADES - 1u - k) + cb * k) / (SCREEN_SHADES - 1u);
}

static void screen_ramp_rgb(uint16_t from, uint16_t to, uint16_t ramp[SCREEN_SHADES])
{
    for (unsigned k = 0; k < SCREEN_SHADES; k++)
        ramp[k] = (uint16_t)(channel(from, to, 5, 11, k) << 11 |
                             channel(from, to, 6, 5, k) << 5 |
                             channel(from, to, 5, 0, k));
}

static uint16_t screen_shade_rgb(const uint16_t ramp[SCREEN_SHADES], unsigned t, int x, int y)
{
    /* The matrix lifts a pixel by up to one whole step, so a coverage that falls
     * between two colours lands on both - which is the point of it. */
    const unsigned at = (t * SCREEN_SHADES + BAYER[(y & 3) * 4 + (x & 3)]) >> 8;

    return ramp[at < SCREEN_SHADES ? at : SCREEN_SHADES - 1];
}

uint32_t screen_fingerprint(const uint16_t *px, int count)
{
    uint32_t h = 2166136261u;

    for (int i = 0; i < count; i++)
        h = (h ^ px[i]) * 16777619u;
    return h;
}

uint16_t screen_paper_rgb(void)
{
    return INK_RGB[INK_PAPER];
}

/* The body's cell size for a row: the rows above `head` keep one cell whatever
 * the body does, because a bar is read across and a paragraph is read from a
 * distance. */
static int row_zoom(const screen_t *s, int row)
{
    return row < s->head || row >= s->rows - s->foot ? 1 : s->zoom;
}

int screen_cols(const screen_t *s, int row)
{
    if (row < 0 || row >= s->rows)
        return 0;

    return s->cols / row_zoom(s, row);
}

int screen_top(const screen_t *s, int row)
{
    int y = 0;

    for (int r = 0; r < row && r < s->rows; r++)
        y += KNOT_FONT_CELL_H * row_zoom(s, r);

    return y;
}

int screen_px(const screen_t *s, int row)
{
    if (row < 0 || row >= s->rows)
        return 0;

    /* The foot rows are one cell, always: a status row that grew with the body
     * would stop being a row. The last body row takes the remainder a zoom
     * leaves, so no strip of the face before it survives on the glass. */
    if (row >= s->rows - s->foot)
        return KNOT_FONT_CELL_H;

    if (row == s->rows - s->foot - 1)
        return s->px_h - s->foot * KNOT_FONT_CELL_H - screen_top(s, row);

    return KNOT_FONT_CELL_H * row_zoom(s, row);
}

/* Every cell of one row blank, the whole row and not just the cells this panel
 * can reach: a row that narrows keeps no glyph of its wider self. */
static void blank(screen_t *s, int row, screen_ink_t paper)
{
    uint16_t *cp = s->cp + (size_t)row * (size_t)s->cols;
    uint8_t *ink = s->ink + (size_t)row * (size_t)s->cols;

    s->bg[row] = (uint8_t)paper;
    s->bg_bottom[row] = (uint8_t)paper;
    s->pic[row] = 0;
    s->pic_at[row] = 0;

    for (int c = 0; c < s->cols; c++) {
        cp[c] = 0;
        ink[c] = (uint8_t)paper;
    }
}

bool screen_size(screen_t *s, int cols, int rows)
{
    const bool fits = cols <= SCREEN_MAX_COLS && rows <= SCREEN_MAX_ROWS;

    s->cols = cols > SCREEN_MAX_COLS ? SCREEN_MAX_COLS : (cols > 0 ? cols : 0);
    s->rows = rows > SCREEN_MAX_ROWS ? SCREEN_MAX_ROWS : (rows > 0 ? rows : 0);
    s->px_h = s->rows * KNOT_FONT_CELL_H;
    s->head = 0;
    s->foot = 0;
    s->zoom = 1;

    screen_fill(s, INK_PAPER);

    return fits;
}

void screen_zoom_foot(screen_t *s, int head, int foot, int zoom)
{
    if (head < 0)
        head = 0;
    if (foot < 0)
        foot = 0;
    if (head + foot > SCREEN_MAX_ROWS)
        foot = SCREEN_MAX_ROWS - head;
    if (foot < 0)
        foot = 0;
    if (zoom < 1)
        zoom = 1;
    if (zoom > SCREEN_ZOOM_MAX)
        zoom = SCREEN_ZOOM_MAX;

    /* Rows are counted against the panel's height, and the last body row takes
     * what a rounded-down count leaves over. It is rounded down rather than up
     * on purpose: a body row is `zoom` cells of glyph, so half a cell left over
     * would be drawn as the top half of the lines it holds - the face's newest
     * line, truncated. A remainder becomes paper under a whole row instead.
     *
     * A body shorter than one cell still gets its row: a panel too short for the
     * zoom keeps a truncated line rather than no face at all. */
    const int cell = KNOT_FONT_CELL_H * zoom;
    const int body = s->px_h - (head + foot) * KNOT_FONT_CELL_H;
    int body_rows = body > 0 ? body / cell : 0;

    if (body > 0 && body_rows == 0)
        body_rows = 1;

    const int rows = head + body_rows + foot;

    s->head = head;
    s->foot = foot;
    s->zoom = zoom;
    s->rows = rows > SCREEN_MAX_ROWS ? SCREEN_MAX_ROWS : rows;

    screen_fill(s, INK_PAPER);
}

void screen_zoom(screen_t *s, int head, int zoom)
{
    screen_zoom_foot(s, head, 0, zoom);
}

int screen_main_top(const screen_t *s)
{
    return s->head < s->rows ? s->head : s->rows;
}

int screen_main_px(const screen_t *s)
{
    return s->head < s->rows ? screen_top(s, s->head) : s->px_h;
}

int screen_main_rows(const screen_t *s)
{
    const int rows = s->rows - s->head - s->foot;

    return rows > 0 ? rows : 0;
}

int screen_main_bottom(const screen_t *s)
{
    const int rows = screen_main_rows(s);

    return rows > 0 ? s->head + rows - 1 : s->head - 1;
}

void screen_fill(screen_t *s, screen_ink_t paper)
{
    for (int r = 0; r < s->rows; r++)
        blank(s, r, paper);
}

void screen_clear_row(screen_t *s, int row, screen_ink_t paper)
{
    if (row >= 0 && row < s->rows)
        blank(s, row, paper);
}

void screen_photo(screen_t *s, int row, int rows, int id, int src, int row_px)
{
    if (!s || id <= 0 || rows <= 0 || row_px <= 0)
        return;

    for (int i = 0; i < rows; i++) {
        const int r = row + i;

        if (r < 0 || r >= s->rows)
            break;

        blank(s, r, INK_PAPER);
        s->pic[r] = (uint16_t)(id > 0xFFFF ? 0xFFFF : id);
        int at = src + i * row_px;

        s->pic_at[r] = (uint16_t)(at > 0xFFFF ? 0xFFFF : (at < 0 ? 0 : at));
    }
}

void screen_shade_row(screen_t *s, int row, screen_ink_t top, screen_ink_t bottom)
{
    if (row < 0 || row >= s->rows)
        return;

    blank(s, row, top);
    s->bg_bottom[row] = (uint8_t)bottom;
}

void screen_put(screen_t *s, int col, int row, uint32_t cp, int width, screen_ink_t ink)
{
    const int cols = screen_cols(s, row);

    if (row < 0 || row >= s->rows || col < 0 || col >= cols)
        return;

    uint16_t *cells = s->cp + (size_t)row * (size_t)s->cols;
    uint8_t *inks = s->ink + (size_t)row * (size_t)s->cols;

    /* A glyph's right half has no codepoint of its own, so writing over either
     * half has to take the whole glyph: half a character left on screen is
     * owned by nothing and would survive the redraw that replaced it. */
    if (cells[col] == SCREEN_COVERED && col > 0)
        cells[col - 1] = 0;
    if (cells[col] != SCREEN_COVERED && cells[col] != 0 && col + 1 < cols &&
        cells[col + 1] == SCREEN_COVERED)
        cells[col + 1] = 0;

    cells[col] = (uint16_t)cp;
    inks[col] = (uint8_t)ink;

    if (width == 2 && col + 1 < cols) {
        cells[col + 1] = SCREEN_COVERED;
        inks[col + 1] = (uint8_t)ink;
    }
}

/* One decoded character, and the bytes it took. 0 means "incomplete": a
 * sequence cut by the end of the buffer, which the caller sees again whole. */
static int step(const char *text, size_t len, size_t at, uint32_t *cp)
{
    size_t took = 0;

    *cp = knot_font_utf8(text + at, len - at, &took);
    if (took == 0)
        return 0;

    if (*cp < 0x20)
        *cp = 0;                    /* a control byte is one blank */
    else if (*cp == 0x7F)
        *cp = 0;
    else if (*cp > 0xFFFF)
        *cp = SCREEN_BOX;           /* the grid holds the basic plane */

    return (int)took;
}

/* The columns a character takes: one, or two when it has a wide glyph. */
static int cells_of(uint32_t cp)
{
    const uint8_t *rows;

    if (cp == 0)
        return 1;
    return knot_font_glyph(cp, &rows) == 2 ? 2 : 1;
}

/* The bytes of `text` one row can hold at `cols` cells, and the cells they take.
 * A glyph is never split across two rows, so this can stop one cell short of the
 * width - which is the rule `screen_text`, `screen_block` and `screen_rows` all
 * wrap by, and the reason they agree about where a line breaks.
 *
 * 0 bytes means nothing fits at all, which is what ends a wrap rather than
 * looping on it. */
static size_t fit_one_row(const char *text, size_t len, int cols, int *cells)
{
    int at = 0;
    size_t i = 0;

    while (i < len) {
        uint32_t cp;
        int took = step(text, len, i, &cp);

        if (took == 0)
            break;

        const int width = cells_of(cp);

        if (at + width > cols)
            break;

        at += width;
        i += (size_t)took;
    }

    *cells = at;
    return i;
}

/* The first `len` bytes of `text` drawn at (col, row): the glyphs `fit_one_row`
 * counted, so the two cannot disagree about what fits. `base` is where those
 * bytes sit in the text the caller is drawing, which is how the marked run is
 * found: a caller with nothing to mark passes 0, 0, 0. */
static void put_run(screen_t *s, int col, int row, const char *text, size_t len,
                    size_t base, screen_ink_t ink, size_t from, size_t to,
                    screen_ink_t mark)
{
    const int cols = screen_cols(s, row);
    int at = col;

    for (size_t i = 0; i < len;) {
        uint32_t cp;
        int took = step(text, len, i, &cp);

        if (took == 0)
            break;
        const size_t pos = base + i;
        i += (size_t)took;

        if (cp == 0) {
            at++;
            continue;
        }

        const uint8_t *rows;
        int width = knot_font_glyph(cp, &rows);
        if (width == 0) {
            cp = SCREEN_BOX;
            width = 1;
        }
        if (at + width > cols)
            break;

        screen_put(s, at, row, cp, width,
                   (from < to && pos >= from && pos < to) ? mark : ink);
        at += width;
    }
}

int screen_text(screen_t *s, int col, int row, const char *text, size_t len,
                screen_ink_t ink)
{
    const int cols = screen_cols(s, row);
    int cells;
    size_t n;

    if (col < 0 || col >= cols)
        return 0;

    n = fit_one_row(text, len, cols - col, &cells);
    put_run(s, col, row, text, n, 0, ink, 0, 0, ink);
    return cells;
}

int screen_icon(screen_t *s, int col, int row, knot_icon_t icon, screen_ink_t ink)
{
    if (icon < 0 || icon >= KNOT_ICON_COUNT || row < 0 || row >= s->rows)
        return 0;
    if (col < 0 || col + 1 >= screen_cols(s, row))
        return 0;

    screen_put(s, col, row, knot_icon_cp[icon], 2, ink);
    return 2;
}

int screen_block(screen_t *s, int row, int rows, const char *text, size_t len,
                 screen_ink_t ink)
{
    return screen_block_marked(s, row, rows, text, len, ink, 0, 0, ink);
}

int screen_block_marked(screen_t *s, int row, int rows, const char *text,
                        size_t len, screen_ink_t ink, size_t from, size_t to,
                        screen_ink_t mark)
{
    int used = 0;
    size_t base = 0;

    while (used < rows) {
        const int at = row + used;
        int cells;
        size_t n = len ? fit_one_row(text, len, screen_cols(s, at), &cells) : 0;

        screen_clear_row(s, at, INK_PAPER);
        used++;

        if (n == 0)
            break;

        put_run(s, 0, at, text, n, base, ink, from, to, mark);
        text += n;
        len -= n;
        base += n;
    }

    return used;
}

static int screen_width(const char *text, size_t len)
{
    int cells = 0;

    for (size_t i = 0; i < len;) {
        uint32_t cp;
        int took = step(text, len, i, &cp);

        if (took == 0)
            break;
        i += (size_t)took;
        cells += cells_of(cp);
    }

    return cells;
}

int screen_rows(const char *text, size_t len, int cols)
{
    int rows = 0;

    while (rows == 0 || len > 0) {
        int cells;
        size_t n = fit_one_row(text, len, cols, &cells);

        rows++;
        if (n == 0)
            break;

        text += n;
        len -= n;
    }

    return rows;
}

size_t screen_fit_row(const char *text, size_t len, int cols)
{
    int cells;

    if (!text || cols < 1)
        return 0;

    return fit_one_row(text, len, cols, &cells);
}

void screen_center(screen_t *s, int row, const char *text, screen_ink_t ink)
{
    size_t len = strlen(text);
    int width = screen_width(text, len);
    int from = (screen_cols(s, row) - width) / 2;

    screen_clear_row(s, row, INK_PAPER);
    screen_text(s, from > 0 ? from : 0, row, text, len, ink);
}

bool screen_same_row(const screen_t *a, const screen_t *b, int row)
{
    if (a->cols != b->cols || row < 0 || row >= a->rows || row >= b->rows)
        return false;

    const size_t at = (size_t)row * (size_t)a->cols;
    const size_t cells = (size_t)a->cols;

    return a->bg[row] == b->bg[row] &&
           a->bg_bottom[row] == b->bg_bottom[row] &&
           a->pic[row] == b->pic[row] &&
           a->pic_at[row] == b->pic_at[row] &&
           memcmp(a->cp + at, b->cp + at, cells * sizeof a->cp[0]) == 0 &&
           memcmp(a->ink + at, b->ink + at, cells) == 0;
}

void screen_copy_row(screen_t *dst, const screen_t *src, int row)
{
    if (row < 0 || row >= dst->rows || row >= src->rows || dst->cols != src->cols)
        return;

    const size_t at = (size_t)row * (size_t)src->cols;
    const size_t cells = (size_t)src->cols;

    memcpy(dst->cp + at, src->cp + at, cells * sizeof src->cp[0]);
    memcpy(dst->ink + at, src->ink + at, cells);
    dst->bg[row] = src->bg[row];
    dst->bg_bottom[row] = src->bg_bottom[row];
    dst->pic[row] = src->pic[row];
    dst->pic_at[row] = src->pic_at[row];
}

static size_t put_utf8(char *out, size_t at, uint32_t cp)
{
    if (cp < 0x80) {
        out[at++] = (char)cp;
    } else if (cp < 0x800) {
        out[at++] = (char)(0xC0 | (cp >> 6));
        out[at++] = (char)(0x80 | (cp & 0x3F));
    } else {
        out[at++] = (char)(0xE0 | (cp >> 12));
        out[at++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[at++] = (char)(0x80 | (cp & 0x3F));
    }
    return at;
}

const char *screen_line(const screen_t *s, int row)
{
    static char line[SCREEN_MAX_COLS * 3 + 1];
    const int cols = screen_cols(s, row);
    size_t at = 0;

    if (row < 0 || row >= s->rows) {
        line[0] = '\0';
        return line;
    }

    for (int c = 0; c < cols; c++) {
        uint32_t cp = s->cp[(size_t)row * (size_t)s->cols + (size_t)c];

        if (cp == SCREEN_COVERED)
            continue;
        if (cp == SCREEN_BOX)
            cp = '?';
        if (cp == 0)
            cp = ' ';

        /* An icon is two cells and one codepoint, so it dumps as two
         * characters: a single letter would move every column after it and a
         * private use codepoint would be a box in a terminal. The pair is the
         * icon and its state - `l+`, `h-`, `w*` - which is what a person
         * reading the cable and a suite asserting on the row both need. */
        const char *standin = knot_icon_standin(cp);

        if (standin) {
            line[at++] = standin[0];
            line[at++] = standin[1];
            continue;
        }

        at = put_utf8(line, at, cp);
    }

    /* Trailing blanks are not part of what the row says. */
    while (at > 0 && line[at - 1] == ' ')
        at--;

    line[at] = '\0';
    return line;
}

/* The badge block: the whole cell, not only the strokes, so a space that
 * pads a short name is orange too and the block does not change width. */
static void fill_cell(uint16_t *out, int col, int stride, int lines,
                      uint16_t paper, int zoom)
{
    const int cell = KNOT_FONT_CELL_W * zoom;
    const int pixels = stride * KNOT_FONT_CELL_W;
    const int x0 = col * cell;
    const int n = x0 + cell <= pixels ? cell : pixels - x0;

    if (n <= 0)
        return;

    for (int y = 0; y < lines; y++) {
        uint16_t *line = out + (size_t)y * (size_t)pixels;

        for (int x = 0; x < n; x++)
            line[x0 + x] = paper;
    }
}

/* One glyph's lines `first`..`first + lines`: each source byte is eight pixels,
 * one per bit, and a body row at twice the cell writes each of them twice across.
 * Only the ink is written - the strip already holds the row's paper, and a glyph
 * that painted its own background would punch a flat hole in a band whose paper
 * climbs.
 *
 * The vertical doubling needs no code of its own: two output lines map to the
 * same source line, so the strip repeats a row simply by being taller. */
static void draw_glyph(const uint8_t *rows, int width, uint16_t *out, int at, int stride,
                       int first, int lines, uint16_t fg, int zoom)
{
    const int cell = KNOT_FONT_CELL_W * zoom;
    const int pixels = stride * KNOT_FONT_CELL_W;

    for (int y = 0; y < lines; y++) {
        const int src = (first + y) / zoom;

        if (src >= KNOT_FONT_CELL_H)
            continue;

        uint16_t *line = out + (size_t)y * (size_t)pixels;

        for (int bx = 0; bx < width; bx++) {
            const uint8_t bits = rows[src * width + bx];

            for (int b = 0; b < 8; b++) {
                if (!(bits & (0x80u >> b)))
                    continue;

                const int x = at * cell + (bx * 8 + b) * zoom;

                for (int dx = 0; dx < zoom; dx++) {
                    if (x + dx < pixels)
                        line[x + dx] = fg;
                }
            }
        }
    }
}

/* The strip's paper: flat for every row but the ones that climb. */
static void fill_paper(const screen_t *s, int row, int first, int lines, uint16_t *out)
{
    const int width = s->cols * KNOT_FONT_CELL_W;
    const bool known = row >= 0 && row < s->rows;
    const screen_ink_t top = known ? (screen_ink_t)s->bg[row] : INK_PAPER;
    const screen_ink_t bottom = known ? (screen_ink_t)s->bg_bottom[row] : INK_PAPER;

    if (top == bottom) {
        const uint16_t paper = screen_ink_rgb(top);

        for (size_t i = 0, pixels = (size_t)width * (size_t)lines; i < pixels; i++)
            out[i] = paper;
        return;
    }

    uint16_t ramp[SCREEN_SHADES];
    const int height = screen_px(s, row);

    screen_ramp_rgb(screen_ink_rgb(top), screen_ink_rgb(bottom), ramp);

    for (int y = 0; y < lines; y++) {
        const int line = first + y;
        const unsigned t = height > 1 ? (unsigned)line * 255u / (unsigned)(height - 1) : 0;
        uint16_t *px = out + (size_t)y * (size_t)width;

        for (int x = 0; x < width; x++)
            px[x] = screen_shade_rgb(ramp, t, x, line);
    }
}

void screen_render_lines(const screen_t *s, int row, int first, int lines, uint16_t *out)
{
    /* A row carries its own paper: the bar is filled, every other row is ink on
     * the panel's black. */
    const bool known = row >= 0 && row < s->rows;
    const int cols = screen_cols(s, row);
    const int zoom = row_zoom(s, row);
    const uint16_t *cells = known ? s->cp + (size_t)row * (size_t)s->cols : NULL;
    const uint8_t *inks = known ? s->ink + (size_t)row * (size_t)s->cols : NULL;

    fill_paper(s, row, first, lines, out);

    if (!known)
        return;

    /* The strip is as wide as the panel whatever the row: a body cell is `zoom`
     * cells wide and there are `s->cols / zoom` of them. */
    for (int c = 0; c < cols; c++) {
        uint32_t cp = cells[c];
        const uint8_t *rows = BOX;
        int width = 1;

        if (cp == 0 || cp == SCREEN_COVERED)
            continue;

        if (cp != SCREEN_BOX) {
            int found = knot_font_glyph(cp, &rows);

            if (found == 0)
                rows = BOX;
            else
                width = found;
        }

        uint16_t fg = screen_ink_rgb((screen_ink_t)inks[c]);

        if ((screen_ink_t)inks[c] == INK_BADGE) {
            const uint16_t paper = screen_ink_rgb(INK_MARK);

            for (int w = 0; w < width; w++)
                fill_cell(out, c + w, s->cols, lines, paper, zoom);
            fg = screen_ink_rgb(INK_TEXT);
        }

        draw_glyph(rows, width, out, c, s->cols, first, lines, fg, zoom);
        if (width == 2)
            c++;                    /* the second column is the same glyph */
    }
}
