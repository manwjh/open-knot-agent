#ifndef KNOT_FACE_H
#define KNOT_FACE_H

#include <stdbool.h>
#include <stdint.h>

/* The status struct is declared here, not included, so a face and the view do
 * not include each other: a face receives a pointer to it and reads the fields
 * through `knot/view.h`, which includes this header and then completes the
 * struct. */
typedef struct knot_view_status knot_view_status_t;

/* One face of the panel, as the public contract a board reads.
 *
 * A face draws and nothing else: it owns no buffer, no task and no pixel, so
 * the whole difference between two faces is what one frame puts on the glass.
 * A board registers one with `knot_view_face_register` and nothing else in the
 * core learns that a second face exists - the table it joins is a runtime list
 * the keys and the cable walk together.
 *
 * The screen is an opaque handle here (`screen_t` is a forward declaration). A
 * board's face is a picture face: it fills pixels through `band` and never
 * reaches into the grid, because the grid and the font are the view engine's
 * own and live behind the port. The text faces this firmware ships - the
 * terminal, the translation and the meeting - are built the same way, one
 * entry in the core's own table and one file each.
 */

/* The grid is defined inside the view; a face receives a pointer to it and
 * never its fields. */
typedef struct screen_t screen_t;

/* A face is named like a tool or a skill: one short word, the same cap. A name
 * past this is refused at registration, because it is what the cable reads back
 * and what a person types to switch to the face, and a longer one buys nothing
 * a short one cannot say. */
#define KNOT_FACE_NAME_MAX 24u

typedef struct {
    const char *name;

    /* Called once, when a switch lands on a frame boundary. This is where a face
     * states the geometry it draws at, because the grid it is handed still has
     * the size of the face before it. */
    void (*enter)(screen_t *s);

    /* The text grid, as every text face draws it. A face with `band` leaves this
     * empty, because its picture is pixels rather than glyphs. */
    void (*draw)(screen_t *s, const knot_view_status_t *status);

    /* The status row's content. The row's position and band are the presenter's;
     * what facts are key is this face's. */
    void (*status)(screen_t *s, const knot_view_status_t *status);

    /* A strip of pixels instead of glyphs, for a face that is a picture. `row`
     * is the character row and `first` the strip's first pixel line within it,
     * so `screen_top()` plus `first` is where it lands on the panel. Fills `px`
     * (panel width, RGB565) for `lines` pixel lines and returns a fingerprint of
     * what it produced, so the presenter can skip a strip the panel already
     * holds. False leaves the strip as it is. When present it owns the main
     * area's strips; the navigation and status rows are the presenter's, and the
     * band face is the full-panel splash. */
    bool (*band)(int row, int first, int lines, int px_width,
                 uint16_t *px, uint32_t *hash);

    /* A face that is the whole glass, not a page inside the chrome. The clock
     * is one: its companion, hour and next event need the rows the navigation
     * and status bars would otherwise hold, and it draws its own small status
     * icons. A full face still gets the enter/draw/band calls; the presenter
     * skips the two chrome rows. */
    bool full;

    /* A faster cadence for a face that moves. Zero keeps the presenter's
     * normal tempo. The clock asks for 50 ms so its blink, breath and orbiters
     * are not a slideshow; the rest of the pages keep the calm tempo. */
    uint16_t frame_ms;
} knot_face_t;

#endif
