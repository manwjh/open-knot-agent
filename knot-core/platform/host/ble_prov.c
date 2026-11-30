/* The host has no BLE radio to advertise a provisioning service. The request
 * is refused, which is the same answer a board without the face gives. */

#include "knot/board.h"

#include <stdio.h>

int knot_board_ble_prov_request(const char *v, char *out, size_t cap)
{
    (void)v;

    if (out && cap)
        snprintf(out, cap, "this host has no BLE face");
    return -1;
}
