#include "board_gate.h"

#include "knot/gate.h"
#include "knot/log.h"
#include "knot/rtos.h"
#include "knot/time.h"

#include "lwip/sockets.h"

#include <stdio.h>
#include <string.h>

/* The access gate: in-memory only, one grant, one pending ask.
 *
 * A client whose address is granted may keep reading while it stays active -
 * each served request refreshes the grant. After `GATE_IDLE_MS` of silence the
 * grant lapses, which is how a closed browser "ends" the visit: HTTP is
 * stateless, so the close itself is invisible and only the silence says it.
 *
 * A client that is not granted becomes the one pending ask (first one wins; a
 * second waits until the first is resolved and then becomes pending itself) and
 * is served the waiting page. The loop shows the ask on the panel; A grants and
 * B denies, and `GATE_PENDING_MS` denies on its own. */

#define GATE_IDLE_MS    60000u
#define GATE_PENDING_MS 30000u
#define IP_MAX          16u

static struct {
    bool armed;
    uint32_t granted_ip;    /* 0 = none */
    uint32_t granted_at;    /* last served request, monotonic ms */
    uint32_t pending_ip;    /* 0 = none */
    uint32_t pending_at;
} g;

static const char WAIT_PAGE[] =
    "<!doctype html><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
    "<meta http-equiv=\"refresh\" content=\"2\">"
    "<title>Waiting for approval</title>"
    "<body style=\"font-family:system-ui;text-align:center;margin-top:22vh;"
    "color:#1c1a16\">"
    "<p>Waiting for approval</p><p style=\"color:#6d695d\">"
    "Allow or deny it on the device.</p></body>";

static uint32_t peer_ip(httpd_req_t *req)
{
    int fd = httpd_req_to_sockfd(req);
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;

    if (fd < 0 || getpeername(fd, (struct sockaddr *)&ss, &sl) != 0)
        return 0;
    if (ss.ss_family == AF_INET)
        return ((struct sockaddr_in *)&ss)->sin_addr.s_addr;
    return 0;
}

static void ip_text(uint32_t ip, char *out, size_t cap)
{
    /* `s_addr` is network byte order, so the first octet is the most-significant
     * byte; shifting reads it the same on either endianness. */
    snprintf(out, cap, "%u.%u.%u.%u",
             (unsigned)((ip >> 24) & 0xffu),
             (unsigned)((ip >> 16) & 0xffu),
             (unsigned)((ip >> 8) & 0xffu),
             (unsigned)(ip & 0xffu));
}

static void on_allow(void)
{
    knot_lock();
    g.granted_ip = g.pending_ip;
    g.granted_at = knot_time_mono_ms();
    g.pending_ip = 0;
    knot_unlock();
}

static void on_deny(void)
{
    knot_lock();
    g.pending_ip = 0;
    knot_unlock();
}

void k10_gate_init(void)
{
    knot_gate_handlers(on_allow, on_deny);
}

void k10_gate_arm(bool on)
{
    knot_lock();
    g.armed = on;
    if (!on) {
        g.granted_ip = 0;
        g.pending_ip = 0;
    }
    knot_unlock();

    if (on)
        knot_log(KNOT_LOG_INFO, "gate: armed");
    else if (knot_gate_pending())
        knot_gate_dismiss();
}

/* One line in every HTTP handler. True means serve; false means the waiting
 * page is already on the wire and the handler must return without its body. */
bool k10_gate_pass(httpd_req_t *req)
{
    uint32_t ip;
    bool grant;

    knot_lock();
    bool armed = g.armed;
    knot_unlock();
    if (!armed)
        return true;

    ip = peer_ip(req);
    if (ip == 0)
        return true;            /* nothing to identify: serve, never lock out */

    knot_lock();
    grant = g.granted_ip == ip &&
            (int32_t)(knot_time_mono_ms() - g.granted_at) < (int32_t)GATE_IDLE_MS;
    if (grant) {
        g.granted_at = knot_time_mono_ms();
    } else if (g.pending_ip == 0) {
        g.pending_ip = ip;
        g.pending_at = knot_time_mono_ms();
    }
    knot_unlock();

    if (grant)
        return true;

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, WAIT_PAGE, sizeof WAIT_PAGE - 1u);
    return false;
}

/* The loop's half: show the ask when one appears, drop it when the answer or
 * the timeout clears it. */
void k10_gate_poll(void)
{
    uint32_t pending;

    knot_lock();
    if (g.pending_ip &&
        (int32_t)(knot_time_mono_ms() - g.pending_at) >= (int32_t)GATE_PENDING_MS) {
        knot_log(KNOT_LOG_INFO, "gate: the ask timed out");
        g.pending_ip = 0;        /* auto-deny */
    }
    pending = g.pending_ip;
    knot_unlock();

    if (pending && !knot_gate_pending()) {
        char who[IP_MAX];

        ip_text(pending, who, sizeof who);
        knot_gate_prompt(who);
        knot_log(KNOT_LOG_INFO, "gate: asking about %s", who);
    } else if (!pending && knot_gate_pending()) {
        knot_gate_dismiss();
    }
}
