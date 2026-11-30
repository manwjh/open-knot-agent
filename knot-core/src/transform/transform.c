#include "knot/transform.h"

#include "knot/board_config.h"
#include "knot_internal.h"

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

#include "asr/asr.h"
#include "knot/log.h"
#include "knot/net.h"
#include "knot/time.h"
#include "text/text.h"
#include "voice/voice.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static struct {
    bool open;
    bool asked;
    bool done;
    int  status;
    int  verdict;                   /* 0 nothing yet, 1 words, -1 none */
    uint32_t started_ms;
    char req[KNOT_TRANSFORM_REQ_MAX];
    size_t req_len;
    char out[KNOT_TRANSFORM_OUT_MAX + 1u];
    char note[96];
    knot_net_sink_t sink;
} g KNOT_EXT_RAM_BSS;

static void set(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(g.note, sizeof g.note, fmt, ap);
    va_end(ap);
}

const char *knot_transform_note(void)
{
    return g.note;
}

static void on_delta(const char *bytes, size_t len, void *user)
{
    (void)user;
    knot_model_sse_feed(bytes, len);
}

static void on_done(int status, void *user)
{
    (void)user;
    g.status = status;
    g.done = true;
}

/* The wire refused the request. Each reason names a different thing to fix,
 * which is the whole point of telling them apart. */
static const char *start_reason(int rc)
{
    switch (rc) {
    case KNOT_NET_BUSY:    return "a request is already open";
    case KNOT_NET_NO_CLOCK: return "no clock: set the network and wait for a fix";
    case KNOT_NET_NO_LINK: return "no link: no address yet";
    case KNOT_NET_BAD_URL: return "the url will never become a request";
    case KNOT_NET_NO_SOCKET: return "the socket refused the request";
    case KNOT_NET_NO_ROUTE: return "no route to that host";
    default:               return "the transport would not start";
    }
}

bool knot_transform_ask(const char *messages, size_t len)
{
    if (!messages || len == 0) {
        set("no words to send");
        return false;
    }

    if (g.open) {
        set("one is already in flight");
        return false;
    }

    if (knot_voice_busy() || knot_asr_busy()) {
        set("the wire is busy");
        return false;
    }

    if (len > sizeof g.req) {
        set("the words are over %u B", (unsigned)sizeof g.req);
        return false;
    }

    memcpy(g.req, messages, len);
    g.req_len = len;

    if (!knot_model_begin_prompt(g.req, g.req_len, g.out, sizeof g.out)) {
        set("the message list is not one whole array");
        return false;
    }

    g.sink.on_delta = on_delta;
    g.sink.on_done = on_done;
    g.sink.user = NULL;

    g.done = false;
    g.status = 0;
    g.verdict = 0;
    g.open = true;
    g.asked = true;
    g.started_ms = knot_time_mono_ms();

    int rc = knot_net_post(knot_core.cfg.url, knot_core.cfg.auth,
                           "application/json", knot_model_source, NULL, &g.sink);

    if (rc != KNOT_NET_STARTED) {
        /* The mode is left clean: the next request is a turn's, and a caller's
         * buffer must not be where its answer tries to land. */
        knot_model_begin(false);
        g.open = false;
        g.asked = false;
        set("%s", start_reason(rc));
        return false;
    }

    return true;
}

void knot_transform_poll(void)
{
    if (!g.open)
        return;

    if (knot_time_mono_ms() - g.started_ms > KNOT_TRANSFORM_DEADLINE_MS) {
        knot_net_cancel();
        g.open = false;
        g.verdict = -1;
        set("the wait passed %u s", (unsigned)(KNOT_TRANSFORM_DEADLINE_MS / 1000u));
        return;
    }

    long moved = knot_net_poll();

    if (moved < 0) {
        knot_log(KNOT_LOG_WARN, "transform: the request ended early (%d)", (int)moved);
        g.open = false;
        g.verdict = -1;
        set("the transport ended (%d)", (int)moved);
        return;
    }

    if (!g.done)
        return;

    g.open = false;

    if (g.status != 200) {
        g.verdict = -1;
        set("the service said %d", g.status);
        return;
    }

    if (g.out[0] == '\0') {
        g.verdict = -1;
        set("the answer was empty");
        return;
    }

    g.verdict = 1;
    set("%u B", (unsigned)strlen(g.out));
}

void knot_transform_cancel(void)
{
    if (!g.open)
        return;

    knot_net_cancel();
    knot_model_begin(false);
    g.open = false;
    g.asked = false;
    g.verdict = -1;
    set("cancelled");
}

bool knot_transform_busy(void)
{
    return g.open;
}

int knot_transform_take(char *out, size_t cap, size_t *used)
{
    if (used)
        *used = 0;

    if (!g.asked || g.open || g.verdict == 0)
        return 0;

    const int rc = g.verdict;

    /* One shot: the words leave with the caller, and the next ask starts from
     * nothing rather than inheriting a sentence that was already taken. */
    g.asked = false;
    g.verdict = 0;

    if (rc == 1 && out && cap > 0) {
        size_t n = strlen(g.out);

        if (n + 1u > cap)
            n = knot_text_whole(g.out, cap - 1u);

        memcpy(out, g.out, n);
        out[n] = '\0';

        if (used)
            *used = n;
    }

    return rc;
}
