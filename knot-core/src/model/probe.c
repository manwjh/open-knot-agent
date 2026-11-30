#include "knot/probe.h"

#include "knot_internal.h"

#include "asr/asr.h"
#include "voice/voice.h"

#include "knot/log.h"
#include "knot/transform.h"
#include "knot/net.h"
#include "knot/time.h"

#include <stdio.h>
#include <string.h>

/* The wait is the connection's, not a turn's: a probe that has not been answered
 * in twenty seconds is a wrong address, and holding the wire longer makes the
 * board look broken to the person watching the page. */
#define PROBE_WAIT_MS 20000u

static struct {
    bool want;
    bool open;
    bool done;
    bool ok;
    int status;
    uint32_t started;
    char note[64];
    char out[96];
    knot_net_sink_t sink;
} g;

static void set(const char *why)
{
    snprintf(g.note, sizeof g.note, "%s", why);
}

static void on_delta(const char *bytes, size_t len, void *user)
{
    (void)bytes;
    (void)len;
    (void)user;
}

static void on_done(int status, void *user)
{
    (void)user;
    g.status = status;
    g.done = true;
}

void knot_probe_request(void)
{
    if (g.want || g.open)
        return;

    g.want = true;
    g.done = false;
    g.ok = false;
    g.status = 0;
    g.note[0] = '\0';
}

void knot_probe_cancel(void)
{
    if (g.open) {
        knot_net_cancel();
        g.open = false;
        g.done = true;
        g.ok = false;
        set("cancelled");
    }

    g.want = false;
}

void knot_probe_view(knot_probe_view_t *out)
{
    if (!out)
        return;

    out->running = g.want || g.open;
    out->done = g.done;
    out->ok = g.ok;
    out->status = g.status;
    snprintf(out->note, sizeof out->note, "%s", g.note);
}

void knot_probe_poll(void)
{
    if (g.want && !g.open) {
        /* A turn, a voice take or a translation owns the wire when it has it:
         * the probe waits rather than taking it from a person. */
        if (knot_state() != KNOT_STATE_IDLE || !knot_voice_quiet() ||
            knot_transform_busy())
            return;

        static const char ASK[] = "[{\"role\":\"user\",\"content\":\"ping\"}]";

        if (!knot_model_begin_prompt(ASK, sizeof ASK - 1u, g.out, sizeof g.out)) {
            g.want = false;
            g.done = true;
            g.ok = false;
            set("the request could not be built");
            return;
        }

        g.sink.on_delta = on_delta;
        g.sink.on_done = on_done;
        g.sink.user = NULL;
        g.done = false;
        g.status = 0;
        g.started = knot_time_mono_ms();

        int rc = knot_net_post(knot_core.cfg.url, knot_core.cfg.auth,
                               "application/json", knot_model_source, NULL,
                               &g.sink);

        if (rc != KNOT_NET_STARTED) {
            knot_model_begin(false);
            g.want = false;
            g.done = true;
            g.ok = false;
            set("the wire is busy; try again");
            return;
        }

        g.want = false;
        g.open = true;
        return;
    }

    if (!g.open)
        return;

    if (knot_time_mono_ms() - g.started > PROBE_WAIT_MS) {
        knot_net_cancel();
        g.open = false;
        g.done = true;
        g.ok = false;
        set("no answer in 20 s");
        return;
    }

    long moved = knot_net_poll();

    if (moved < 0) {
        g.open = false;
        g.done = true;
        g.ok = false;
        set("the connection ended");
        return;
    }

    if (!g.done)
        return;

    g.open = false;

    if (g.status == 401 || g.status == 403) {
        g.ok = false;
        set("the endpoint refused the key");
        return;
    }

    if (g.status != 200) {
        g.ok = false;
        snprintf(g.note, sizeof g.note, "the endpoint said %d", g.status);
        return;
    }

    g.ok = true;
    set("the endpoint answered");
}
