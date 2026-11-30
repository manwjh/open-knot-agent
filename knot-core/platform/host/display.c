#include "knot/display.h"

#include "host.h"

#include <stdbool.h>

/* The host has no panel. One can be switched on so a suite exercises the view
 * instead of the stand-in a board without a screen links, and what it draws goes
 * nowhere: a pixel nobody reads back is not evidence of anything. */
static bool g_open;

void knot_host_display_attach(bool on)
{
    g_open = on;
}

int knot_display_open(knot_display_t *out)
{
    if (!g_open)
        return -1;

    out->width = 320;
    out->height = 240;
    return 0;
}

void knot_display_blit(int x, int y, int w, int h, uint16_t *rgb)
{
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)rgb;
}

unsigned knot_display_buttons(void)
{
    return 0;
}

unsigned knot_display_held(void)
{
    return 0;
}
