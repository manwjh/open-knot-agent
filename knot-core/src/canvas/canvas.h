#ifndef KNOT_CANVAS_MODEL_H
#define KNOT_CANVAS_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/board_config.h"
#include "knot/view.h"    /* KNOT_FONT_CELL_H: the chrome above and below */

/* The canvas: one picture, described by what was drawn rather than by pixels.
 *
 * A shape is geometry in canvas pixels, and a band of pixels is the only thing
 * ever computed from it. Nothing here holds a frame: 320x240 RGB565 would be
 * 153,600 bytes, and the board's whole heap is 164 KB. The caller passes the
 * band it wants filled, so the presenter can reuse the buffer it already owns
 * and a test can ask for one scanline.
 *
 * The pixel space is the panel's, taken from the board's config: a canvas that
 * carried its own numbers would be a second place to change when a board ships
 * a different glass.
 */
#define KNOT_CANVAS_WIDTH  KNOT_BOARD_PANEL_WIDTH
/* The picture lives in the main area: the navigation row above it and the
 * status row below it are chrome, so a shape is never hidden under a bar. */
#define KNOT_CANVAS_HEIGHT (KNOT_BOARD_PANEL_HEIGHT - 2 * KNOT_FONT_CELL_H)

/* A picture, not a photograph: a panda is nine shapes, a room with furniture is
 * twenty-five. Past this a picture is cheaper to express as several scenes. */
#define KNOT_CANVAS_SHAPES 48

/* Polygon and polyline vertices, shared by every shape that needs them. A
 * curved stroke bakes into `to` entries, so the pool follows the log: 512
 * vertices under 256 entries keeps the 2:1 room a `curve` samples into. */
#define KNOT_CANVAS_POINTS 512

/* The words a picture carries: its title, the names of its shapes and the text
 * it draws. One pool, because a name and a caption cost the same and splitting
 * them would let one run dry while the other sat full. */
#define KNOT_CANVAS_TEXT 512

/* The longest single string the pool will take, so one caption cannot spend it. */
#define KNOT_CANVAS_WORD 40

/* Stroke width in pixels, a hairline up to a marker. */
#define KNOT_CANVAS_PEN_MIN 1
#define KNOT_CANVAS_PEN_MAX 13

typedef enum {
    KNOT_SHAPE_NONE = 0,      /* a slot a deletion emptied; the id stays reserved */
    KNOT_SHAPE_RECT = 1,
    KNOT_SHAPE_ELLIPSE = 2,   /* circles, dots and ovals are all this, w by h */
    KNOT_SHAPE_POLY = 3,      /* three or more points */
    KNOT_SHAPE_LINE = 4,      /* two or more points, stroked */
    KNOT_SHAPE_TEXT = 5,      /* a run of glyphs at x,y */
    /* A rectangle of pixels from an image the caller published. The canvas keeps
     * a reference, never the pixels: the board owns the frame and the shape
     * samples it when a band is drawn. `first` is the image's registry index. */
    KNOT_SHAPE_IMAGE = 6
} knot_shape_kind_t;

#define KNOT_SHAPE_FILLED 1u
#define KNOT_SHAPE_STROKED 2u
/* Filled with the canvas's paper rather than a colour of its own: an erasure has
 * to survive a later `paper`, or a wipe turns into a coloured rectangle. */
#define KNOT_SHAPE_PAPER 4u

typedef struct {
    int16_t x, y;
} knot_point_t;

/* The box always contains the ink: a polyline's box covers its vertices widened
 * by half a pen. Culling reads only the box, so the invariant is what lets a
 * still picture be re-drawn band by band without touching shapes that are not
 * in this strip. */
typedef struct {
    int16_t  x, y, w, h;   /* canvas pixels, w and h positive */
    uint16_t fill;         /* RGB565, read when KNOT_SHAPE_FILLED is set */
    uint16_t stroke;       /* RGB565, read when it is not */
    uint16_t text;         /* offset into the pool; 0 when the shape has no words */
    uint8_t  kind;         /* knot_shape_kind_t */
    uint8_t  pen;          /* stroke width, KNOT_CANVAS_PEN_MIN..MAX */
    uint8_t  id;           /* the handle a command used; 0 is never issued */
    uint8_t  flags;
    uint16_t first;        /* first point this shape owns, when it owns any */
    uint16_t count;        /* points owned: 3+ for POLY, 2+ for LINE */
    /* A native closed orbit, in pixels and 10 ms ticks; zero period disables it. */
    int16_t  orbit_x, orbit_y, orbit_rx, orbit_ry;
    uint16_t orbit_due;
    uint16_t orbit_period;
    uint16_t text_wrap;    /* text column width in pixels; 0 means no wrapping */
    uint8_t  text_scale;   /* integer font scale; 0 is the legacy scale of one */
    uint8_t  text_missing; /* at least one codepoint has no glyph */
} knot_shape_t;

/* ---- images ----
 *
 * A drawing board that cannot carry a photograph is a drawing board with a hole
 * in it. The canvas keeps no frame - the whole point of the shape table is that a
 * band is computed, not stored - so an image is a name and a pointer the caller
 * keeps alive. The camera publishes its RGB565 frame under `camera`; any UI can
 * draw that name, and the shape samples the source at band time. Four names is
 * enough for a camera, a logo and whatever a skill brings.
 */
#define KNOT_CANVAS_IMAGES 4
#define KNOT_CANVAS_IMAGE_NAME 16

typedef struct {
    char            name[KNOT_CANVAS_IMAGE_NAME];
    const uint16_t *rgb;       /* RGB565, red in the high bits */
    int             w, h;
} knot_canvas_image_t;

/* Publish (or replace) an image under `name`. The pixels are the caller's and
 * must outlive every band that names them; the canvas stores the pointer. 0 on
 * success, -1 when the name is too long, the size is empty, or the registry is
 * full and the name is new. */
int knot_canvas_image(const char *name, const uint16_t *rgb, int w, int h);

/* The index a name resolves to, or -1. */
int knot_canvas_image_find(const char *name);

/* The image at an index, or NULL. */
const knot_canvas_image_t *knot_canvas_image_at(int index);

/* Changes whenever a source is published, including a replacement in place. */
uint32_t knot_canvas_images_version(void);

/* The title is a property of the surface rather than a shape, so no shape can
 * cover it and a picture that only half arrived still says what it is. */
typedef struct {
    uint16_t paper;        /* the colour a band starts as */
    uint16_t title;        /* offset into the pool; 0 when there is no title */
    uint16_t title_ink;
    uint8_t  count;        /* slots written, including emptied ones */
    uint16_t points;       /* pool entries in use */
    uint16_t texts;        /* bytes of the pool in use */
    knot_shape_t shape[KNOT_CANVAS_SHAPES];
    knot_point_t point[KNOT_CANVAS_POINTS];
    char text[KNOT_CANVAS_TEXT];
    /* Monotonically changing content token for a caching render backend. */
    uint32_t version;
} knot_canvas_t;

/* Where a character's pixels come from. The canvas carries no font of its own:
 * the panel's face registers the one the board ships, and a build with no panel
 * leaves this unset, which draws no text rather than a guess. A glyph is a bitmap
 * eight pixels wide per byte of each row; `height` is its rows, `glyph` the cells
 * a codepoint takes, or 0 when there is none. */
typedef struct {
    int  height;
    int (*glyph)(uint32_t cp, const uint8_t **rows);
} knot_glyphs_t;

void knot_canvas_glyphs(const knot_glyphs_t *fonts);

/* One decoded character, and the bytes it took; 0 bytes means the sequence was
 * cut by the end of the buffer. The canvas decodes its own words because the
 * font's decoder belongs to the panel, and a build without one still has to know
 * how long a caption is. */
uint32_t knot_canvas_codepoint(const char *s, size_t avail, size_t *took);

/* A codepoint's glyph: the cells it takes and the rows behind it, or 0. */
int knot_canvas_glyph(uint32_t cp, const uint8_t **rows);

/* Rows in one glyph cell, 0 when no font is registered. */
int knot_canvas_glyph_height(void);

/* Copy `len` bytes into the pool and answer the offset, or 0 when it does not
 * fit. A string is stored once and read by every export of the picture. */
uint16_t knot_canvas_words(knot_canvas_t *c, const char *s, size_t len);

/* The words at an offset, or NULL. */
const char *knot_canvas_says(const knot_canvas_t *c, uint16_t at);

/* Pixels the words occupy: eight per cell, sixteen for a wide glyph. Zero when
 * no font is registered, which is also when a text shape has no box. */
int knot_canvas_text_width(const char *s);

#define KNOT_CANVAS_TEXT_LINES 16

typedef struct {
    uint16_t at, len, width;
} knot_text_line_t;

typedef struct {
    int width, height;
    uint8_t lines;
    bool missing;
    bool cut;
    knot_text_line_t line[KNOT_CANVAS_TEXT_LINES];
} knot_text_layout_t;

/* Lay out a UTF-8 string at an integer font scale. `wrap` is pixels, or zero for
 * one unwrapped line. Both renderers consume these same line ranges. */
void knot_canvas_text_layout(const char *words, int scale, int wrap,
                             knot_text_layout_t *out);

/* Where a shape's external label starts, shared by render backends. */
int knot_canvas_label_top(const knot_shape_t *s);

/* Fill `rows` pixel lines starting at canvas line `y0`. `out` holds
 * `rows * KNOT_CANVAS_WIDTH` pixels and is the caller's storage; there is no other.
 * Shapes paint in table order, so a later shape covers an earlier one. */
void knot_canvas_band(const knot_canvas_t *c, int y0, int rows, uint16_t *out);

/* The built-in renderer, also the fallback when an optional backend declines a
 * scene or cannot finish it. */
void knot_canvas_raster_band(const knot_canvas_t *c, int y0, int rows, uint16_t *out);

/* Optional ThorVG backend: 0 when `out` was filled, -1 to use the raster. */
int knot_canvas_thorvg_band(const knot_canvas_t *c, int y0, int rows, uint16_t *out);

/* Whether a panel this many pixels wide can carry the raster.
 *
 * A band is whole scanlines, so a panel only takes the picture when its width is
 * exactly the raster's: anything else would read each line from the tail of the
 * one before it. Kept here rather than in the presenter so the one board-shaped
 * question about a picture is answerable without a panel. */
bool knot_canvas_fits(int width);

#endif
