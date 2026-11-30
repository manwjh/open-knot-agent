#include "knot/ws.h"

#include "host.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define SENT_CAP 8192u
#define REPLY_CAP 4096u
#define Q_CAP 8

static struct {
    bool open;
    bool connected;
    bool failed;
    bool ended;
    void (*on_connect)(void);

    char q[Q_CAP][KNOT_WS_MESSAGE_MAX];
    size_t q_len[Q_CAP];
    bool q_cut[Q_CAP];
    bool q_bin[Q_CAP];
    unsigned q_n;
    unsigned q_at;
    char url[320];

    char reply[REPLY_CAP];
    bool have_reply;
    char sent[SENT_CAP];
    size_t sent_len;
    size_t audio;
    char format[16];
    uint8_t head[8];
    size_t head_n;
    unsigned opens;
    unsigned commits;
    uint32_t dropped;
} g;

static bool queue_raw(const void *data, size_t n, bool binary)
{
    unsigned slot;

    if (!data)
        return false;
    if (g.q_n >= Q_CAP) {
        g.dropped++;
        return false;
    }
    slot = (g.q_at + g.q_n) % Q_CAP;
    g.q_bin[slot] = binary;
    if (n > sizeof g.q[0] - 1u) {
        n = sizeof g.q[0] - 1u;
        g.q_cut[slot] = true;
    } else {
        g.q_cut[slot] = false;
    }
    memcpy(g.q[slot], data, n);
    g.q[slot][n] = '\0';
    g.q_len[slot] = n;
    g.q_n++;
    return true;
}

static bool queue(const char *text)
{
    if (!text)
        return false;
    return queue_raw(text, strlen(text), false);
}

const char *knot_host_ws_sent(size_t *len)
{
    if (len)
        *len = g.sent_len;
    return g.sent;
}

size_t knot_host_ws_audio(void)
{
    return g.audio;
}

const char *knot_host_ws_format(void)
{
    return g.format;
}

const uint8_t *knot_host_ws_audio_head(size_t *n)
{
    if (n)
        *n = g.head_n;
    return g.head;
}

unsigned knot_host_ws_opens(void)
{
    return g.opens;
}

unsigned knot_host_ws_commits(void)
{
    return g.commits;
}

void knot_host_ws_reply(const char *text)
{
    if (!text || !text[0]) {
        g.reply[0] = '\0';
        g.have_reply = false;
        return;
    }
    snprintf(g.reply, sizeof g.reply, "%s", text);
    g.have_reply = true;
}

void knot_host_ws_event(const char *json)
{
    if (json && json[0])
        queue(json);
}

void knot_host_ws_binary(const uint8_t *data, size_t len)
{
    if (data && len > 0)
        queue_raw(data, len, true);
}

const char *knot_host_ws_url(void)
{
    return g.url;
}

void knot_host_ws_clear(void)
{
    g.sent_len = 0;
    g.sent[0] = '\0';
    g.audio = 0;
    g.format[0] = '\0';
    g.head_n = 0;
    g.opens = 0;
    g.commits = 0;
}

static void record(const char *text, size_t len)
{
    size_t room = sizeof g.sent - g.sent_len;

    if (room < 2u)
        return;
    if (len + 1u >= room)
        len = room - 1u;
    memcpy(g.sent + g.sent_len, text, len);
    g.sent_len += len;
    g.sent[g.sent_len++] = '\n';
    g.sent[g.sent_len] = '\0';
}

bool knot_ws_open(const char *url, const char *authorization)
{
    (void)authorization;
    snprintf(g.url, sizeof g.url, "%s", url ? url : "");
    g.open = true;
    g.connected = true;
    g.opens++;
    g.failed = false;
    g.ended = false;
    g.q_n = 0;
    g.q_at = 0;
    g.dropped = 0;
    g.audio = 0;
    g.format[0] = '\0';
    g.head_n = 0;
    queue("{\"event\":\"session.created\",\"session_id\":\"sess-bench\"}");
    if (g.on_connect)
        g.on_connect();
    return true;
}

void knot_ws_on_connect(void (*fn)(void))
{
    g.on_connect = fn;
}

bool knot_ws_send_binary(const uint8_t *data, size_t len)
{
    if (!g.open || !g.connected || !data || len == 0)
        return false;
    g.audio += len;
    snprintf(g.format, sizeof g.format, "pcm");
    if (g.head_n == 0) {
        g.head_n = len < sizeof g.head ? len : sizeof g.head;
        memcpy(g.head, data, g.head_n);
    }
    return true;
}

bool knot_ws_send_text(const char *text, size_t len)
{
    if (!g.open || !g.connected || !text)
        return false;
    record(text, len);
    if (strstr(text, "\"event\":\"finish_audio\"") != NULL) {
        g.commits++;
        if (g.have_reply) {
            char event[REPLY_CAP + 128u];

            /* The service answers the way the real one does now: a draft, the
             * sentence it settled as, then the close. */
            snprintf(event, sizeof event, "{\"event\":\"text\",\"text\":\"%s\"}", g.reply);
            queue(event);
            snprintf(event, sizeof event,
                     "{\"event\":\"finish_text\",\"text\":\"%s\"}", g.reply);
            queue(event);
            queue("{\"event\":\"finish\",\"code\":\"success\"}");
        }
    }
    return true;
}

int knot_ws_recv_ex(char *out, size_t cap, size_t *len, bool *cut, bool *binary)
{
    if (len)
        *len = 0;
    if (cut)
        *cut = false;
    if (binary)
        *binary = false;
    if (g.q_n == 0) {
        if (g.failed || g.ended)
            return -1;
        return 0;
    }

    size_t n = g.q_len[g.q_at];
    bool was_cut = g.q_cut[g.q_at];

    if (binary)
        *binary = g.q_bin[g.q_at];
    if (out && cap > 0) {
        size_t keep = n < cap - 1u ? n : cap - 1u;

        memcpy(out, g.q[g.q_at], keep);
        out[keep] = '\0';
        if (len)
            *len = keep;
        if (cut)
            *cut = was_cut || keep < n;
    }
    g.q_at = (g.q_at + 1u) % Q_CAP;
    g.q_n--;
    return 1;
}

int knot_ws_recv(char *out, size_t cap, size_t *len, bool *cut)
{
    return knot_ws_recv_ex(out, cap, len, cut, NULL);
}

bool knot_ws_connected(void)
{
    return g.connected;
}

bool knot_ws_failed(void)
{
    return g.failed;
}

uint32_t knot_ws_dropped(void)
{
    return g.dropped;
}

const char *knot_ws_fault(void)
{
    return "";
}

void knot_ws_close(void)
{
    g.on_connect = NULL;
    g.open = false;
    g.connected = false;
    g.ended = true;
    g.q_n = 0;
}
