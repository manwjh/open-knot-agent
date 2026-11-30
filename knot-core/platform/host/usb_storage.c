/* The host has no provisioning image to hand to a drive. The B long on the
 * agent still reaches the board request in a host build; it is refused, which
 * is the same answer a board without the provisioning slot gives.
 *
 * The two facts the USB face reads are made attachable, the way the camera and
 * the panel are, so a suite can draw the connected and ejecting cards a board
 * with no drive can never show. Off by default: the USB card stays on its
 * "waiting" state. */

#include "knot/board.h"

#include "host.h"

#include <stdbool.h>
#include <stdio.h>

static bool g_mounted;
static bool g_ejecting;

void knot_host_usb_attach(bool mounted, bool ejecting)
{
    g_mounted = mounted;
    g_ejecting = ejecting;
}

int knot_board_usb_request(const char *v, char *out, size_t cap)
{
    (void)v;

    if (out && cap)
        snprintf(out, cap, "this host has no USB face");
    return -1;
}

bool knot_board_usb_mounted(void)
{
    return g_mounted;
}

bool knot_board_usb_ejecting(void)
{
    return g_ejecting;
}
