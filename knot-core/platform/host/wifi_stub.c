#include "knot/board.h"

/* The host has no radio. The Wi-Fi policy module is linked so the same core
 * compiles on the desk; the station calls answer "nothing to join". */

int knot_board_join(const char *ssid, const char *pass)
{
    (void)ssid;
    (void)pass;
    return -1;
}

void knot_board_leave(void)
{
}

bool knot_board_net_up(void)
{
    /* The desk tests answer from fixtures, so the host's network is up. A
     * board's own answer is the station's address. */
    return true;
}

bool knot_board_station_holding(void)
{
    return false;
}

int knot_board_sta_prepare(void)
{
    return -1;
}

bool knot_board_station_info(char *ssid, size_t ssid_cap,
                             char *ip, size_t ip_cap)
{
    (void)ssid;
    (void)ssid_cap;
    (void)ip;
    (void)ip_cap;
    return false;
}
