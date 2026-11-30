#include "face.h"

#include <string.h>

/* The BLE card: the board is about to restart into the provisioning image, so
 * the glass shows the one thing that is still true while the restart is on its
 * way.
 *
 * It is not an app and it owns no resource. It is the screen the settings
 * card's A long leaves behind on the way to BLE Wi-Fi provisioning, and it is
 * only ever reached once the request is already in flight: `knot_app_ble_prov`
 * has stopped the turn and the loop is about to name the provisioning slot. No
 * key is acted on here, because a key that could cancel it would have to un-ask
 * a board that is already restarting.
 *
 * It exists for the same reason the USB card does: while the board restarts
 * and shuts the Wi-Fi radio down, the settings card would otherwise keep
 * reading the station's state every frame and flash "no network" / "no net"
 * at the person for the one or two frames before the reset lands. This card has no live
 * facts to read, so the teardown passes invisibly. A request the board refused
 * sends the glass back to the settings card, so this card stays up only while
 * the provisioning boot is really coming. */

static void draw(screen_t *s, const knot_view_status_t *status)
{
    (void)status;

    const int top = screen_main_top(s);
    const int bottom = screen_main_bottom(s);

    if (bottom < top)
        return;

    screen_fill(s, INK_PAPER);
    screen_center(s, top, "BLE", INK_ACCENT);

    screen_center(s, top + 2, "Preparing pairing...", INK_TEXT);
    screen_center(s, top + 4, "The board restarts to pair", INK_DIM);
    screen_center(s, top + 5, "Wi-Fi over Bluetooth.", INK_DIM);
}

static void enter(screen_t *s)
{
    /* One cell, every row: this face is a card, not the terminal. */
    screen_zoom_foot(s, 1, 1, 1);
}

static void status(screen_t *s, const knot_view_status_t *st)
{
    (void)st;
    (void)view_status_text(s, 0, "BLE", INK_ACCENT);
}

const view_face_t view_face_ble = {
    .name = "ble",
    .enter = enter,
    .draw = draw,
    .status = status,
};
