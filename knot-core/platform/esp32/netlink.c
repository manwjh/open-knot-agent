#include "netlink.h"

#include "knot/board_config.h"
#include "knot/frame.h"
#include "knot/io.h"
#include "knot/log.h"
#include "knot/prompt.h"
#include "knot/time.h"

#include "knot/board.h"

#include "esp_app_desc.h"

#include "lwip/inet.h"
#include "lwip/sockets.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

/* A peer that says nothing for this long is gone: a phone that left the room, a
 * laptop that slept. TCP will not say so - its own keepalive is two hours away -
 * and a socket nobody notices is in force is a second peer refused for nothing. */
#define IDLE_MS (10u * 60u * 1000u)

/* How long to leave the port alone after a listen that failed. A port another
 * process holds does not become free in ten milliseconds, and a retry per step
 * would be a boot line sixty times a second. */
#define RETRY_MS 5000u

static struct {
    int listen_fd;
    int peer;
    uint32_t heard_ms;   /* the last byte from the peer, in either direction */
    uint32_t retry_ms;   /* when a refused listen may be tried again */
} g = { .listen_fd = -1, .peer = -1 };

static void drop_peer(int level, const char *why)
{
    if (g.peer < 0)
        return;

    /* Closed before the line is logged: `knot_log` writes through the same two
     * faces, and a notice about a peer must not be addressed to it. */
    close(g.peer);
    g.peer = -1;

    knot_log(level, "link over tcp: %s", why);
}

static void close_listener(void)
{
    if (g.listen_fd < 0)
        return;

    close(g.listen_fd);
    g.listen_fd = -1;
}

static int open_listener(void)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (fd < 0) {
        knot_log(KNOT_LOG_ERROR, "link: over tcp: no socket, errno %d", errno);
        return -1;
    }

    /* A board that reboots meets its own last connection in TIME_WAIT and must
     * still be able to listen on the port the client already knows. */
    int on = 1;

    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on) != 0)
        knot_log(KNOT_LOG_WARN, "link: over tcp: no SO_REUSEADDR, errno %d", errno);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(KNOT_BOARD_LINK_PORT);

    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        knot_log(KNOT_LOG_ERROR, "link: over tcp: port %u refused, errno %d",
                 (unsigned)KNOT_BOARD_LINK_PORT, errno);
        close(fd);
        return -1;
    }

    if (listen(fd, 1) != 0) {
        knot_log(KNOT_LOG_ERROR, "link: over tcp: listen refused, errno %d", errno);
        close(fd);
        return -1;
    }

    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);

    g.listen_fd = fd;
    knot_log(KNOT_LOG_INFO, "link: over tcp: listening on %u",
             (unsigned)KNOT_BOARD_LINK_PORT);
    return 0;
}

/* The cable is told at boot that the interface is up; a peer that attaches later
 * has to be told the same thing, and told on its own socket - re-emitting it
 * would put a second `ready` on a cable that already had one. */
static void greet(void)
{
    char line[96];
    size_t n = knot_frame_encode(line, sizeof line, "ready", NULL, NULL,
                                 esp_app_get_description()->version);

    if (n > 0)
        knot_io_write_net(line, n);

    {
        char status[96];
        char frame[160];

        if (knot_prompt_status_format(status, sizeof status) > 0) {
            n = knot_frame_encode(frame, sizeof frame, "cfg", "prompt.boot", NULL,
                                  status);
            if (n > 0)
                knot_io_write_net(frame, n);
        }
    }
}

static void take_peer(void)
{
    struct sockaddr_in addr;
    socklen_t len = sizeof addr;
    int fd = accept(g.listen_fd, (struct sockaddr *)&addr, &len);

    if (fd < 0)
        return;                 /* nobody waiting, which is the ordinary answer */

    /* One conversation at a time, because a turn has one owner and the core has
     * one channel: a second peer would be told `busy` for every question it
     * asked and would see the first peer's answers arriving. */
    if (g.peer >= 0) {
        close(fd);
        knot_log(KNOT_LOG_INFO, "link: over tcp: a second peer refused");
        return;
    }

    /* A frame is small and an answer is streamed: Nagle would hold each one for
     * up to 40 ms waiting for company, which a reader sees as stutter. */
    int on = 1;

    if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on) != 0)
        knot_log(KNOT_LOG_WARN, "link: over tcp: no TCP_NODELAY, errno %d", errno);

    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);

    g.peer = fd;
    g.heard_ms = knot_time_mono_ms();

    knot_log(KNOT_LOG_INFO, "link: over tcp: %s attached", inet_ntoa(addr.sin_addr));
    greet();
}

long knot_netlink_send(const char *buf, size_t len)
{
    if (g.peer < 0)
        return 0;

    int n = send(g.peer, buf, len, MSG_DONTWAIT);

    /* Whole or dropped. `send` can take part of a frame, and the rest of that
     * line would be followed by the next frame's first byte - so the peer is let
     * go instead, and the half line dies with the connection it was written on.
     * Finishing the frame needs a buffer to hold the rest, and that buffer is
     * exactly the kilobyte this design does not spend: a peer that cannot absorb
     * one frame is a peer that is not reading. */
    if (n != (int)len) {
        drop_peer(KNOT_LOG_WARN, n < 0 ? "the peer stopped reading"
                                       : "the peer is not keeping up");
        return 0;
    }

    g.heard_ms = knot_time_mono_ms();
    return (long)len;
}

long knot_netlink_recv(char *buf, size_t cap)
{
    if (g.peer < 0)
        return 0;

    int n = recv(g.peer, buf, cap, MSG_DONTWAIT);

    if (n > 0) {
        g.heard_ms = knot_time_mono_ms();
        return n;
    }

    if (n == 0) {
        drop_peer(KNOT_LOG_INFO, "the peer closed the connection");
        return 0;
    }

    /* A socket with nothing waiting and a socket whose peer is gone are one
     * answer to `recv` and two different facts; only the second is news. */
    if (errno != EAGAIN && errno != EWOULDBLOCK)
        drop_peer(KNOT_LOG_WARN, "the connection broke");

    return 0;
}

void knot_netlink_poll(void)
{
    /* No address, no link. A port bound before the station is up would be
     * accepted and never route, and a peer attached to it would sit looking at
     * a board that cannot answer - so the port follows the station rather than
     * the boot. */
    if (!knot_board_net_up()) {
        if (g.peer >= 0)
            drop_peer(KNOT_LOG_INFO, "the address went away");
        close_listener();
        return;
    }

    if (g.listen_fd < 0) {
        uint32_t now = knot_time_mono_ms();

        if ((int32_t)(now - g.retry_ms) < 0)
            return;

        if (open_listener() != 0)
            g.retry_ms = now + RETRY_MS;
        return;                 /* a fresh port accepts on the next step */
    }

    /* Accepting is not only how a peer arrives: it is also how a second one is
     * shown the door. A port that stops accepting leaves the newcomer in the
     * backlog, waiting on a board that will never answer it - and a client that
     * waits instead of being refused is the one failure a person cannot read. */
    take_peer();

    if (g.peer >= 0
        && (int32_t)(knot_time_mono_ms() - g.heard_ms) >= (int32_t)IDLE_MS)
        drop_peer(KNOT_LOG_INFO, "silent for ten minutes");
}
