#include "face.h"

#include "knot/board.h"
#include "knot/time.h"

#include <stdio.h>
#include <string.h>

/* The USB card: one boot spent as a card reader instead of a console.
 *
 * Three moments share this face:
 *
 *   - the hand-over, when the settings card's B long leaves it up while the
 *     board restarts as a disk;
 *   - the drive itself, once the boot has arrived, while a host is reading or
 *     writing; and
 *   - the eject, once A or B has been pressed and the board is waiting for the
 *     host's writes to settle before it resets.
 *
 * Each is "the board is becoming / is a disk / is letting go", so the face
 * reads the two facts that change between them - whether a host has enumerated
 * the drive, and whether an eject has been asked for - and animates around
 * them. It is not an app and it owns no resource; no key is acted on here,
 * because a key that could cancel it would have to un-ask a board that has
 * already handed the card over. A hand-over the board refused sends the glass
 * back to the settings card, so this face stays up only while the drive is
 * really coming. */

/* A four-cell band sweeps a ten-cell track, back and forth: the drive is live
 * and the host can read or write at any moment. It is the panel's one moving
 * thing in this personality - a static "ready" would read as a board that has
 * stopped. */
static void track(char *out, size_t cap, uint32_t now)
{
    enum { INNER = 10, FILL = 4, SPAN = INNER - FILL + 1, CYCLE = 2 * SPAN - 2 };
    const uint32_t step = (now / 110u) % CYCLE;
    const int pos = step <= (uint32_t)(SPAN - 1) ? (int)step
                                                  : (CYCLE - (int)step);

    char band[INNER + 1];
    for (int i = 0; i < INNER; i++)
        band[i] = (i >= pos && i < pos + FILL) ? '=' : '-';
    band[INNER] = '\0';

    snprintf(out, cap, "[%s]", band);
}

static void draw(screen_t *s, const knot_view_status_t *status)
{
    (void)status;

    const int top = screen_main_top(s);
    const int bottom = screen_main_bottom(s);

    if (bottom < top)
        return;

    screen_fill(s, INK_PAPER);

    const bool ejecting = knot_board_usb_ejecting();
    const bool mounted = knot_board_usb_mounted();
    const uint32_t now = knot_time_mono_ms();

    screen_center(s, top, "USB DRIVE", INK_ACCENT);

    if (ejecting) {
        char eject[24];
        const int n = (int)((now / 350u) % 4u);   /* a breathing ellipsis */

        snprintf(eject, sizeof eject, "Ejecting%.*s", n, "...");
        screen_center(s, top + 2, eject, INK_TEXT);
        screen_center(s, top + 4, "Waiting for the host", INK_DIM);
        screen_center(s, top + 5, "to finish writing", INK_DIM);
        screen_center(s, bottom, "Keep the cable in", INK_DIM);
    } else if (mounted) {
        char band[16];

        screen_center(s, top + 2, "Connected", INK_TEXT);
        track(band, sizeof band, now);
        screen_center(s, top + 4, band, INK_MARK);
        screen_center(s, top + 6, "Ready for files", INK_DIM);
        screen_center(s, bottom, "Press A/B: back", INK_DIM);
    } else {
        char wait[32];
        const int n = (int)((now / 350u) % 4u);   /* a breathing ellipsis */

        snprintf(wait, sizeof wait, "Waiting for a PC%.*s", n, "...");
        screen_center(s, top + 2, wait, INK_TEXT);
        screen_center(s, top + 4, "Plug the cable in", INK_DIM);
        screen_center(s, top + 5, "and the drive appears", INK_DIM);
        screen_center(s, bottom, "Press A/B: back", INK_DIM);
    }
}

static void enter(screen_t *s)
{
    /* One cell, every row: this face is a card, not the terminal. */
    screen_zoom_foot(s, 1, 1, 1);
}

static void status(screen_t *s, const knot_view_status_t *st)
{
    (void)st;
    (void)view_status_text(s, 0, "USB", INK_ACCENT);
}

const view_face_t view_face_usb = {
    .name = "usb",
    .enter = enter,
    .draw = draw,
    .status = status,
};
