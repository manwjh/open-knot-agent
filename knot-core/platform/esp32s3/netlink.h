#ifndef KNOT_NETLINK_H
#define KNOT_NETLINK_H

#include <stddef.h>

/* The link's second face: the same frames, carried by a socket instead of a
 * cable.
 *
 * Nothing above this header knows a socket exists. The core feeds and reads the
 * second face through `knot/io.h`, and this is only what the board has to answer
 * for it - accept, read, write, and notice a peer that left. */

/* Accept a peer, let go of one that went quiet, and open or close the port as
 * the station comes and goes. Called once per step from `knot_board_poll`, and
 * cheap when there is nothing to do: one comparison and one `accept`. */
void knot_netlink_poll(void);

/* Bytes out and in on the peer that is attached, 0 when there is none. The
 * write runs under the cable's lock, taken by `knot_io_write_net`; the read runs
 * on the loop task, which is the only reader, so neither takes one here. */
long knot_netlink_send(const char *buf, size_t len);
long knot_netlink_recv(char *buf, size_t cap);

#endif
