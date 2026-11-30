#ifndef KNOT_SCREEN_H
#define KNOT_SCREEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/view.h"

#include "icon.h"

/* The panel as a grid of character cells: the one surface the faces draw on.
 *
 * Text becomes pixels here and nowhere else, so a face never sees a
 * framebuffer, and a suite reads a whole screen back as text. The capacity and
 * the rectangle are `knot/view.h`'s, because a caller that reads a face back
 * needs them too: 600 cells, laid out in a rectangle that holds either
 * orientation of the same panel.
 *
 * A cell holds a codepoint rather than a byte, because one column of a grid
 * that must line up cannot be a variable number of bytes. A character that
 * occupies two columns is stored once, and its second column is marked
 * covered, so nothing can be written into half a glyph.
 *
 * Rows are not all one size. The first `head` rows and the last `foot` rows
 * take one cell; the rows between them take `zoom` cells. The navigation and
 * status rows stay as wide as the panel while the text between them is drawn
 * large enough to read from across a room. One cell is eight pixels across
 * whatever the row, so a body row is `zoom` cells per glyph and `cols / zoom`
 * of them across. */

/* Two cells is the largest body the panel carries: the navigation and status
 * rows stay one cell, and the body takes what is left. */
#define SCREEN_ZOOM_MAX 2

/* A wide glyph's second column, and an unmapped codepoint's box: both are
 * values no printable character has. */
#define SCREEN_COVERED 0xFFFFu
#define SCREEN_BOX     0xFFFEu

typedef enum {
    INK_DIM,
    INK_TEXT,
    INK_ACCENT,
    INK_WARN,
    INK_ERROR,
    INK_MARK,
    INK_BAR,
    INK_PAPER,
    /* Not a hue. The cell's paper is the mark and the glyph is ordinary text,
     * which is how the current app sits on the navigation row as a block rather
     * than a word. */
    INK_BADGE,
    INK_COUNT
} screen_ink_t;

/* The ink the spoken run of an answer is painted in. It is not an eighth hue:
 * accent is already the board's own voice, and the sentence the speaker reads
 * is that voice inside the text the board was already saying. A face that
 * draws an answer by hand names this, so a second panel or a different taste
 * moves the run without moving the meaning. */
#define SCREEN_INK_SAY INK_ACCENT

/* No dirty flags: a face redraws the whole face every frame and the presenter
 * compares that against what the panel already shows, so a face can clear and
 * repaint without the screen flickering and without a diff of its own.
 *
 * The cells are one flat row-major buffer, `cols` cells per row, sized by the
 * capacity rather than by a rectangle. A panel stood on its end holds the same
 * six hundred cells in a different shape - 40 by 15 landscape, 30 by 20 portrait
 * - so a rectangle of forty columns reserves the landscape's shape and then pays
 * for the portrait's rows on top of it: twenty rows of forty cells is 320 bytes
 * a grid that the portrait never uses, and the terminal keeps two grids. On a
 * board with no PSRAM, that is most of the room one handshake needs. */
typedef struct screen_t screen_t;

struct screen_t {
    int cols;                       /* cells across the one-cell rows */
    int rows;                       /* rows the panel holds at this geometry */
    int head;                       /* rows above this one take one cell */
    int foot;                       /* rows at the bottom that take one cell */
    int zoom;                       /* cells the body is drawn at */
    int px_h;                       /* the panel's height, which `zoom` divides */
    uint16_t cp[SCREEN_CELLS_MAX];  /* `row * cols + col`, the whole grid */
    uint8_t ink[SCREEN_CELLS_MAX];  /* ditto */
    uint8_t bg[SCREEN_MAX_ROWS];            /* a row's paper at its top; most rows take the panel's */
    uint8_t bg_bottom[SCREEN_MAX_ROWS];     /* ... and at its bottom: equal is a flat row */
    /* A row that is a picture rather than characters. `pic` is the picture's
     * number, zero for text; `pic_at` is the picture line its top pixel line
     * shows. A terminal puts a photograph in its conversation this way: the
     * cells stay blank, so the grid keeps one description of the row and the
     * presenter draws the pixels the face asked for. */
    uint16_t pic[SCREEN_MAX_ROWS];
    uint16_t pic_at[SCREEN_MAX_ROWS];
};

/* What a grid may cost: six ints of geometry, one cell's codepoint and ink for
 * every cell in the capacity, and one paper byte for each end of each row. The
 * terminal keeps two of these, and this board has no PSRAM, so a byte of slack
 * per row is a byte taken from the one contiguous run a handshake needs. The
 * assert is what makes "the grid grew" a build failure instead of a number
 * somebody has to remember to re-measure. */
#define SCREEN_GRID_MAX \
    (6 * (int)sizeof(int) + SCREEN_CELLS_MAX * 3 + SCREEN_MAX_ROWS * 6)

_Static_assert(sizeof(screen_t) <= (size_t)SCREEN_GRID_MAX,
               "the grid reserves more than the cells it holds");

/* The size the panel gave: `cols` by `rows` cells. False when the panel is
 * larger than the grid can hold, in which case the grid takes what it has -
 * the caller says so, because a face quietly missing its bottom rows reads as a
 * smaller panel rather than as a build that cannot drive this one. */
bool screen_size(screen_t *s, int cols, int rows);

/* How wide a row is in cells, and where it sits: the geometry a presenter draws
 * against, so no caller does this arithmetic twice. `screen_px` is the row's
 * height, which is one cell or `zoom` of them, and the last row takes whatever
 * height is left of the panel so no pixel line keeps the face before it. */
int screen_cols(const screen_t *s, int row);
int screen_px(const screen_t *s, int row);
int screen_top(const screen_t *s, int row);

/* The body's cell size: rows above `head` and below the last `foot` rows keep
 * one cell. A switch of geometry blanks the grid, because no cell of the old
 * one is where the new one puts it. */
void screen_zoom(screen_t *s, int head, int zoom);
void screen_zoom_foot(screen_t *s, int head, int foot, int zoom);

/* The main area, in rows: the first and last body rows, and how many there
 * are. A face draws here and nowhere else; the chrome owns the rows outside. */
int screen_main_top(const screen_t *s);
int screen_main_px(const screen_t *s);
int screen_main_bottom(const screen_t *s);
int screen_main_rows(const screen_t *s);

/* Every cell blank. */
void screen_fill(screen_t *s, screen_ink_t paper);

/* The row blank, its paper climbing from `top` to `bottom` down its height: a
 * filled band lit at one end instead of a strip of tape. Both ends are named, so
 * `screen_clear_row` is the call that leaves them equal - and a row whose ends
 * are equal costs exactly what a flat row cost. */
void screen_shade_row(screen_t *s, int row, screen_ink_t top, screen_ink_t bottom);


void screen_put(screen_t *s, int col, int row, uint32_t cp, int width, screen_ink_t ink);

/* One line of UTF-8 at `col`, clipped at the right edge: wrapping is the
 * caller's, because where a line may break is what a log and an answer
 * disagree about. Returns the columns written. */
int screen_text(screen_t *s, int col, int row, const char *text, size_t len,
                screen_ink_t ink);

/* One icon at `col`, two cells wide, in one ink: a pictogram is a wide glyph,
 * so it lands in the grid exactly where a Chinese character would and the
 * presenter, the dump and the fingerprint never learn it was not text. Returns
 * the cells it took, or 0 when the row has no room for it. */
int screen_icon(screen_t *s, int col, int row, knot_icon_t icon, screen_ink_t ink);

/* The same text over `rows` rows, each one cleared to paper and filled up to the
 * row's width, a glyph never split across two. This is how a line wider than
 * the grid is shown whole: the terminal at twice the cell reads one wrapped line
 * as two rows rather than losing half of it. Returns the rows it took. */
int screen_block(screen_t *s, int row, int rows, const char *text, size_t len,
                 screen_ink_t ink);

/* The same block, with the run [from, to) of `text` painted in `mark`: the
 * answer's spoken sentence inside the answer's words. Offsets are the text's
 * own bytes, so the caller does not translate them for the wrap - a run that
 * crosses a row boundary keeps its colour on both rows. `from == to` marks
 * nothing, and that is what `screen_block` passes. */
int screen_block_marked(screen_t *s, int row, int rows, const char *text,
                        size_t len, screen_ink_t ink, size_t from, size_t to,
                        screen_ink_t mark);

/* `text` in the middle of `row`, clipped at both edges. */
void screen_center(screen_t *s, int row, const char *text, screen_ink_t ink);

void screen_clear_row(screen_t *s, int row, screen_ink_t paper);

/* Make `rows` rows from `row` a picture: `id` is what the presenter looks up,
 * and `src` is the picture line the first row's top pixel line shows.
 * `row_px` is that row's height, so a clipped band starts where it was cut.
 * The cells are blanked; the presenter never reads them on a picture row. */
void screen_photo(screen_t *s, int row, int rows, int id, int src, int row_px);

bool screen_same_row(const screen_t *a, const screen_t *b, int row);

/* One row moved whole, which is what the presenter does to the row it has just
 * put on the glass. */
void screen_copy_row(screen_t *dst, const screen_t *src, int row);

/* The row as UTF-8, covered halves dropped, for a suite to read back. */
const char *screen_line(const screen_t *s, int row);

/* One strip of a text row as RGB565, the panel's width across and `lines` pixel
 * lines tall, starting at `first`. The presenter owns the strip it is about to
 * send, not necessarily the whole row, so this is what it asks for. */
void screen_render_lines(const screen_t *s, int row, int first, int lines, uint16_t *out);

/* FNV-1a over a band of pixels: the fingerprint a picture face returns, so the
 * presenter can skip a row the panel already holds. */
uint32_t screen_fingerprint(const uint16_t *px, int count);

/* Columns `text` needs, which is what a caller wraps against. */

/* Rows `text` needs when a row is `cols` wide. A caller asks before it knows
 * which row the line ends on, because the newest line ends at the bottom. */
int screen_rows(const char *text, size_t len, int cols);

/* Bytes of the first row, the same cut `screen_block` wraps on. */
size_t screen_fit_row(const char *text, size_t len, int cols);

uint16_t screen_ink_rgb(screen_ink_t ink);
uint16_t screen_paper_rgb(void);

/* A panel with no framebuffer cannot blend two inks, so a shade between them is
 * made where it is drawn: a 4x4 ordered matrix decides, pixel by pixel, which of
 * sixteen steps a point of the ramp lands on. Four pixels is close enough that a
 * run of them reads as a gradient and far enough that it never reads as noise;
 * sixteen steps is what one matrix can tell apart.
 *
 * This is the whole of the panel's shading. A glow, a fade, a lit band and a
 * gradient fill are each a ramp plus a coverage, and none of them costs a
 * buffer: the arithmetic happens on the strip the caller already owns. */
#define SCREEN_SHADES 16

/* The sixteen colours between `from` and `to`, evenly spaced, `from` first. A
 * caller filling more than one pixel builds this once and indexes it, so the mix
 * is computed sixteen times per row rather than sixteen hundred: a pixel then
 * costs a multiply and a lookup. */

/* The shade at coverage `t` (0..255, where 0 is the ramp's first colour) for the
 * pixel at (x, y). The matrix is the only thing that differs between two pixels
 * of one shade, which is what makes a flat fill of it a dither. */

#endif
