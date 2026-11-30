#include "host.h"

#include "knot/log.h"
#include "knot/net.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The channel of the caller's own: see `knot_net_dial` at the foot of this
 * file. Its state is here rather than beside its verbs because `knot_net_poll`
 * has to know whether the wire is carrying a script instead of a response. */
static bool g_dialing;

#define FIXTURE_MAX (64u * 1024u)
#define RESPONSES   32
#define STEP        96u
/* What a suite can read back of the request. A take is larger than this; the
 * head, the first bytes of the file and the tail are what a framing check
 * needs, and the fake's job is still to answer, not to record. */
/* A whole assembled request, not a prefix of one: the exchange sits at the end
 * of the body, and a suite that reads it there is reading the artefact the loop
 * exists to build. */
#define BODY_CAP    (16u * 1024u)

static char g_fixture[FIXTURE_MAX];
static size_t g_len;
static size_t g_off[RESPONSES];
static size_t g_rlen[RESPONSES];
static int g_count;
static int g_next;

static size_t g_pos;
static size_t g_end;
static size_t g_step = STEP;
static const knot_net_sink_t *g_sink;

static char g_body[BODY_CAP];
static size_t g_body_len;
static const char *g_content_type = "audio/pcm";

static void add_response(size_t start, size_t end)
{
    if (g_count >= RESPONSES || end <= start)
        return;
    g_off[g_count] = start;
    g_rlen[g_count] = end - start;
    g_count++;
}

static void split(void)
{
    size_t start = 0;

    g_count = 0;
    for (size_t i = 0; i < g_len; ) {
        size_t line = i;
        while (i < g_len && g_fixture[i] != '\n')
            i++;
        if (i < g_len)
            i++;

        if (i - line >= 3 && memcmp(g_fixture + line, "---", 3) == 0) {
            add_response(start, line);
            start = i;
        }
    }
    add_response(start, g_len);
}

/* The fixture is read once per session and not once per process: a rewind ends
 * a session, and the next one may name a different file. */
static bool g_loaded;
static bool g_load_ok;
static char g_loaded_path[512];

/* A failed load with no file named must not stick once a suite names one. The
 * file is still read once per path: rewriting it is `knot_host_net_reload`. */
static bool load(void)
{
    const char *path = getenv("KNOT_FIXTURE");
    const bool same = path && path[0] ? strcmp(path, g_loaded_path) == 0
                                      : g_loaded_path[0] == '\0';

    if (g_loaded && !same) {
        g_loaded = false;
        g_next = 0;
    }
    if (g_loaded)
        return g_load_ok;
    g_loaded = true;
    g_loaded_path[0] = '\0';
    if (path && path[0])
        snprintf(g_loaded_path, sizeof g_loaded_path, "%s", path);

    if (!path) {
        knot_log(KNOT_LOG_ERROR, "net: KNOT_FIXTURE names no response file");
        return g_load_ok = false;
    }

    FILE *f = fopen(path, "rb");
    if (!f) {
        knot_log(KNOT_LOG_ERROR, "net: fixture %s not found", path);
        return g_load_ok = false;
    }

    g_len = fread(g_fixture, 1, sizeof g_fixture - 1, f);
    fclose(f);
    g_fixture[g_len] = '\0';
    split();

    knot_log(KNOT_LOG_INFO, "net: fixture %s: %d responses", path, g_count);
    return g_load_ok = g_count > 0;
}

/* The request's body is consumed and counted. A prefix of it is kept for a
 * suite that is checking what went on the wire: the fake still answers from the
 * fixture, so its reading of the body cannot change the answer. */
static long drain(knot_source_t src, void *ctx)
{
    char buf[256];
    size_t total = 0;
    size_t n;

    while ((n = src(ctx, buf, sizeof buf)) > 0) {
        size_t room = sizeof g_body - 1u - g_body_len;
        size_t keep = n < room ? n : room;

        if (keep > 0) {
            memcpy(g_body + g_body_len, buf, keep);
            g_body_len += keep;
            g_body[g_body_len] = '\0';
        }
        total += n;
    }

    return (long)total;
}

const char *knot_host_net_body(size_t *len)
{
    if (len)
        *len = g_body_len;

    return g_body;
}

void knot_host_net_body_clear(void)
{
    g_body_len = 0;
    g_body[0] = '\0';
}

void knot_host_net_reload(void)
{
    g_loaded = false;
    g_loaded_path[0] = '\0';
    g_next = 0;
    g_sink = NULL;
    g_content_type = "audio/pcm";
}

void knot_host_net_content_type(const char *type)
{
    g_content_type = type;
}

const char *knot_net_content_type(void)
{
    return g_content_type;
}

/* The next response in the fixture and the window it plays from. Running past
 * the end replays the last one rather than failing: a suite that asks one
 * question too many still sees an answer. */
static int open_response(void)
{
    const int pick = g_next < g_count ? g_next : g_count - 1;

    if (g_next >= g_count)
        knot_log(KNOT_LOG_WARN, "net: fixture exhausted, replaying the last response");
    g_next++;

    g_pos = g_off[pick];
    g_end = g_off[pick] + g_rlen[pick];

    return pick;
}

int knot_net_post(const char *url, const char *auth, const char *body_type,
                  knot_source_t src, void *src_ctx, const knot_net_sink_t *sink)
{
    (void)auth;
    (void)body_type;

    if (!load())
        return -1;

    g_body_len = 0;
    g_body[0] = '\0';

    const long sent = drain(src, src_ctx);
    const int pick = open_response();

    g_sink = sink;

    knot_log(KNOT_LOG_DEBUG, "%s: body %ld bytes, response %d", url, sent, pick);
    return 0;
}

/* The fake ignores a known length: it drains the source once and replays the
 * fixture, so framing is not part of what a host suite can see. */
int knot_net_post_len(const char *url, const char *auth, const char *body_type,
                      size_t body_len, knot_source_t src, void *src_ctx,
                      const knot_net_sink_t *sink, uint32_t wait_ms)
{
    (void)body_len;
    (void)wait_ms;
    return knot_net_post(url, auth, body_type, src, src_ctx, sink);
}

/* The fake ignores the caller's patience: a fixture is already on the bench, so
 * there is nothing to wait for. */
int knot_net_post_wait(const char *url, const char *auth, const char *body_type,
                       knot_source_t src, void *src_ctx,
                       const knot_net_sink_t *sink, uint32_t wait_ms)
{
    (void)wait_ms;
    return knot_net_post(url, auth, body_type, src, src_ctx, sink);
}

/* A GET replays the next response exactly as a POST does: the fake answers with
 * a body and does not care which method asked for it. The patience is ignored
 * for the same reason it is ignored on a POST: the fixture is already there. */
int knot_net_get_wait(const char *url, const char *auth, bool owned,
                      const knot_net_sink_t *sink, uint32_t wait_ms)
{
    (void)wait_ms;
    return knot_net_get(url, auth, owned, sink);
}

int knot_net_get(const char *url, const char *auth, bool owned,
                 const knot_net_sink_t *sink)
{
    (void)auth;
    (void)owned;

    if (!load())
        return -1;

    g_body_len = 0;
    g_body[0] = '\0';

    const int pick = open_response();

    g_sink = sink;

    knot_log(KNOT_LOG_DEBUG, "%s: get response %d", url, pick);
    return 0;
}

void knot_host_net_step(size_t bytes)
{
    g_step = bytes > 0 && bytes <= 512u ? bytes : STEP;
}

long knot_net_poll(void)
{
    /* A channel of the caller's own has no deltas to deliver: the script is
     * read, not pushed. */
    if (g_dialing)
        return 0;

    if (!g_sink)
        return 0;

    size_t remaining = g_end - g_pos;
    size_t n = remaining < g_step ? remaining : g_step;

    if (n > 0) {
        g_sink->on_delta(g_fixture + g_pos, n, g_sink->user);
        g_pos += n;
    }

    if (g_pos >= g_end) {
        const knot_net_sink_t *sink = g_sink;

        g_sink = NULL;
        sink->on_done(200, sink->user);
    }

    return (long)n;
}

/* The fake is not a wire: nothing on it crosses in slices, so it says idle. */
knot_net_flow_t knot_net_flow(void)
{
    return KNOT_NET_IDLE;
}

size_t knot_net_last_error(char *out, size_t cap)
{
    if (out && cap > 0)
        out[0] = '\0';
    return 0;
}

void knot_net_cancel(void)
{
    g_sink = NULL;
}

/* The board takes its record buffers at boot to keep them out of a fragmented
 * heap; the fake owns no buffers, so boot has nothing to do here. */
int knot_net_init(void)
{
    return 0;
}

/* The board's rule is that only an `https` request needs a session, so the fake
 * mirrors it rather than blocking everything: a suite then proves the loop hands
 * over the endpoint the turn will actually use, which is the part that lives in
 * the loop. Whoever changes one rule has the other in front of them here. */
static const char *g_block;

/* A host suite is on the wire unless it says otherwise: what a fake network
 * lacks is the address, which is the one state a suite has to arrange. */
static bool g_linked = true;

bool knot_net_linked(void)
{
    return g_linked;
}

void knot_host_net_linked(bool linked)
{
    g_linked = linked;
}

const char *knot_net_block(const char *url)
{
    if (!url || strncmp(url, "https://", 8) != 0)
        return NULL;

    return g_block;
}

void knot_host_net_block(const char *why)
{
    g_block = why;
}

/* ---- a channel of the caller's own ----
 *
 * The script is the peer: each read hands back the next line whole, and a
 * channel that has run out of lines says the peer hung up. A suite that has to
 * prove a partial line was reassembled writes the split into two scripts, which
 * is the same thing a wire does with a slow peer. */

#define DIAL_LINES  64
#define DIAL_MAX    (8u * 1024u)

static const char *g_lines[DIAL_LINES];
static int g_line_count;
static int g_line_next;
static char g_written[DIAL_MAX];
static size_t g_written_len;

void knot_host_net_script(const char *const *lines, int count)
{
    if (count < 0)
        count = 0;
    if (count > DIAL_LINES)
        count = DIAL_LINES;

    for (int i = 0; i < count; i++)
        g_lines[i] = lines[i];

    g_line_count = count;
    g_line_next = 0;
    g_written_len = 0;
    g_written[0] = '\0';
    g_dialing = false;
}

const char *knot_host_net_written(size_t *len)
{
    if (len)
        *len = g_written_len;

    return g_written;
}

int knot_net_dial(const char *host, uint16_t port, bool tls)
{
    (void)tls;

    if (!host || !host[0] || port == 0)
        return KNOT_NET_BAD_URL;

    if (g_dialing)
        return KNOT_NET_BUSY;

    g_dialing = true;
    g_line_next = 0;
    return KNOT_NET_STARTED;
}

int knot_net_starttls(void)
{
    /* Nothing to upgrade on the bench: the script already speaks whatever came
     * next, and the suite is checking the dialogue rather than the handshake. */
    return g_dialing ? 0 : KNOT_NET_BUSY;
}

long knot_net_write(const char *buf, size_t len)
{
    if (!g_dialing)
        return -1;

    size_t room = sizeof g_written - 1u - g_written_len;

    if (len > room)
        len = room;

    memcpy(g_written + g_written_len, buf, len);
    g_written_len += len;
    g_written[g_written_len] = '\0';
    return (long)len;
}

long knot_net_read(char *buf, size_t cap)
{
    if (!g_dialing)
        return -1;

    if (g_line_next >= g_line_count)
        return -1;              /* the script is over: the peer hung up */

    const char *line = g_lines[g_line_next++];
    size_t n = strlen(line);

    if (n > cap)
        n = cap;

    memcpy(buf, line, n);
    return (long)n;
}

void knot_net_hangup(void)
{
    g_dialing = false;
}
