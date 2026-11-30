#include "face.h"

#if KNOT_FACE_SETUP

#include <stdio.h>
#include <string.h>

/* The Wi-Fi card: what the station is connected to, and - when the board has
 * raised its own setup hotspot - the name, passphrase and page address that let
 * a person join it from a phone.
 *
 * It is a status face, not a console. The phone's page is where a network is
 * chosen; this face only says what the radio is doing and what to type into the
 * phone. It uses the main area under the navigation row, so the bar's heap and
 * hour stay out of the card while the person reads a passphrase.
 *
 * The facts arrive from the board - either handed to `knot_view_provision_open`
 * or fetched through the callback the board registered - and the face draws
 * them. It does not scan, listen or join. */

static void line(screen_t *s, int row, const char *text, screen_ink_t ink)
{
    if (row >= screen_main_top(s) && row <= screen_main_bottom(s) &&
        text && text[0])
        screen_text(s, 2, row, text, strlen(text), ink);
}

/* A label and its value on one row, when the value is short enough to fit. A
 * long SSID is clipped at the edge rather than pushed onto a line of its own,
 * because the next field is what a person is reading for. */
static void field(screen_t *s, int row, const char *label, const char *value,
                  screen_ink_t ink)
{
    char text[96];

    snprintf(text, sizeof text, "%s%s", label, value ? value : "");
    line(s, row, text, ink);
}

static void draw(screen_t *s, const knot_view_status_t *status)
{
    (void)status;

    const knot_view_provision_t *p = view_provision_state();
    const int top = screen_main_top(s);
    const int bottom = screen_main_bottom(s);

    if (bottom < top)
        return;

    screen_fill(s, INK_PAPER);
    screen_center(s, top, "Wi-Fi", INK_ACCENT);

    line(s, top + 2, "Station", INK_DIM);
    if (p && p->station[0]) {
        field(s, top + 3, "Connected: ", p->station, INK_ACCENT);
        if (p->address[0])
            field(s, top + 4, "Address:   ", p->address, INK_TEXT);
    } else {
        line(s, top + 3, "Not connected", INK_WARN);
        line(s, top + 4, "trying its saved networks", INK_DIM);
    }

    line(s, top + 6, "Setup hotspot", INK_DIM);
    if (p && p->ssid[0]) {
        field(s, top + 7, "Name:  ", p->ssid, INK_TEXT);
        if (p->pass[0])
            field(s, top + 8, "Pass:  ", p->pass, INK_TEXT);
        else
            line(s, top + 8, "Pass:  open network", INK_TEXT);
        if (p->url[0]) {
            char url[64];

            snprintf(url, sizeof url, "Page:  http://%s", p->url);
            line(s, top + 9, url, INK_ACCENT);
        }
    } else {
        line(s, top + 7, "Not open", INK_DIM);
        if (p && p->station[0])
            line(s, top + 8, "not needed while connected", INK_DIM);
        else
            line(s, top + 8, "trying its saved networks", INK_DIM);
    }

    if (p && p->state[0]) {
        int rows = screen_rows(p->state, strlen(p->state), s->cols - 4);
        const int room = bottom - (top + 11) + 1;

        if (rows > 3)
            rows = 3;
        if (rows > room)
            rows = room;

        if (rows > 0)
            screen_block(s, top + 11, rows, p->state, strlen(p->state),
                         p->failed ? INK_ERROR : INK_ACCENT);
    }

    if (p && p->ssid[0])
        screen_center(s, bottom, "Choose on the phone page.", INK_DIM);
    else if (p && p->station[0])
        screen_center(s, bottom, "The board is on this network.", INK_DIM);
    else
        screen_center(s, bottom, "The cable can set a network too.", INK_DIM);
}

static void enter(screen_t *s)
{
    /* One cell, every row: this face is a card, not the terminal, so it has no
     * body to enlarge; the navigation row and the status row stay one cell. */
    screen_zoom_foot(s, 1, 1, 1);
}

/* The setup page's key facts: that it is the setup page, whether the radio is a
 * station or a hotspot, and the address or the failure. */
static void status(screen_t *s, const knot_view_status_t *st)
{
    const knot_view_provision_t *p = view_provision_state();
    const char *where = p && p->failed ? "FAILED" :
                        p && p->ssid[0] ? "AP" :
                        p && p->station[0] ? "STATION" : "WAIT";
    screen_ink_t ink = p && p->failed ? INK_ERROR :
                       p && p->ssid[0] ? INK_ACCENT : INK_TEXT;
    const char *value = p && p->ssid[0] ? p->url :
                        p ? p->address : NULL;
    int at = 0;

    (void)st;

    at += view_status_text(s, at, "SETUP", INK_ACCENT);
    if (at > 0 && at < s->cols)
        at++;
    at += view_status_text(s, at, where, ink);
    if (at > 0 && at < s->cols)
        at++;
    if (value && value[0])
        (void)view_status_text(s, at, value, INK_TEXT);
}

const view_face_t view_face_setup = {
    .name = "setup",
    .enter = enter,
    .draw = draw,
    .status = status,
};

#endif /* KNOT_FACE_SETUP */
