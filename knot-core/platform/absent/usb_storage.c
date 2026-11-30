/* The USB drive's execution half, on a build that has none.
 *
 * Two boards reach this file: the ESP32 one, whose silicon has no USB device
 * peripheral at all, and any build that leaves `KNOT_USB_STORAGE` off - the
 * agent image, now that the drive lives in the provisioning image. Both need
 * the same answers, because the provisioning boot asks for the drive
 * unconditionally and must not be told, at compile time, which image it is on.
 *
 * The ask itself - `knot_board_usb_request` - is not here: it is the image
 * switch's, in the board's `boot_switch.c`, because asking for the drive is a
 * matter of naming the provisioning slot, not of owning a USB peripheral.
 *
 * "Cannot" is a value here, exactly as it is for the microphone and the card. */

#include "knot/board.h"

#include <stddef.h>

int knot_board_usb_open(char *why, size_t cap)
{
    if (why && cap)
        why[0] = '\0';

    return -1;
}

void knot_board_usb_serve(void)
{
    /* Unreachable: a boot only serves after `open` answered 0. Empty rather than
     * a hang, so a future caller that ignores the return cannot wedge a board
     * with no way back. */
}

bool knot_board_usb_mounted(void)
{
    return false;
}

bool knot_board_usb_ejecting(void)
{
    return false;
}
