#include "knot/ws.h"

#include "esp_crt_bundle.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"

#include "knot/rtos.h"

#include <stdio.h>
#include <string.h>

/* The ESP WebSocket, behind the port's two verbs.
 *
 * The component owns the socket, the upgrade, the frames and its task; this
 * file owns the one thing the loop must see: the last complete text message.
 * A message larger than the buffer is assembled up to it and marked cut rather
 * than handed back as a prefix.
 *
 * One connection is open at a time. The component's callbacks run on its own
 * task, so the message and the fragment cursor are under the core's lock; the
 * flags are single writes and read without it. */

static struct {
    esp_websocket_client_handle_t client;
    void (*on_connect)(void);
    volatile bool connected;
    volatile bool failed;
    volatile bool ended;

    char msg[KNOT_WS_MESSAGE_MAX];
    size_t msg_len;
    bool msg_ready;
    bool msg_cut;
    bool msg_bin;

    size_t frag;
    bool frag_cut;
    bool frag_bin;
} g;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)base;

    /* `stop` returns after the task has set its stopped bit, and the task can
     * still dispatch the close. That close belongs to the client that was
     * stopped. Once a new client is in `g.client`, accepting it marks the new
     * session ended. */
    if (arg != g.client)
        return;

    esp_websocket_event_data_t *e = data;

    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:
        g.connected = true;
        g.failed = false;
        g.ended = false;
        if (g.on_connect)
            g.on_connect();
        break;

    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
        g.connected = false;
        g.ended = true;
        break;

    case WEBSOCKET_EVENT_ERROR:
        g.failed = true;
        break;

    case WEBSOCKET_EVENT_DATA:
        if (!e || e->op_code == 0x8 || e->op_code == 0x9 || e->op_code == 0xA)
            break;             /* close, ping, pong: the component answers */

        knot_lock();

        if (e->payload_offset == 0) {
            g.frag = 0;
            g.frag_cut = false;
            g.frag_bin = e->op_code == 0x2;
        }

        size_t room = sizeof g.msg - 1u - g.frag;
        size_t n = e->data_len > 0 ? (size_t)e->data_len : 0;

        if (n > room) {
            n = room;
            g.frag_cut = true;
        }
        if (n > 0 && e->data_ptr)
            memcpy(g.msg + g.frag, e->data_ptr, n);
        g.frag += n;

        if (e->payload_offset + e->data_len >= e->payload_len) {
            g.msg[g.frag] = '\0';
            g.msg_len = g.frag;
            g.msg_ready = true;
            g.msg_cut = g.frag_cut;
            g.msg_bin = g.frag_bin;
            g.frag = 0;
        }

        knot_unlock();
        break;

    default:
        break;
    }
}

bool knot_ws_open(const char *url, const char *authorization)
{
    static char hdr[320];

    if (!url || !url[0])
        return false;

    /* Close drops the previous client and the hook with it. This hook was
     * installed for the socket about to start, so it has to come back. */
    void (*hook)(void) = g.on_connect;

    knot_ws_close();
    g.on_connect = hook;

    esp_websocket_client_config_t cfg = { 0 };

    cfg.uri = url;
    /* Same as the S3: the message is assembled outside this buffer, and the
     * task stack has to come from internal RAM after these two copies. */
    cfg.task_stack = 4096;
    cfg.buffer_size = 1024;
    cfg.disable_auto_reconnect = false;
    cfg.network_timeout_ms = 10000;
    /* 500 ms was a handshake storm on a refusing gateway; see the S3 note. */
    cfg.reconnect_timeout_ms = 3000;

    hdr[0] = '\0';
    if (authorization && authorization[0]) {
        int n = snprintf(hdr, sizeof hdr, "Authorization: %s\r\n",
                         authorization);

        if (n > 0 && (size_t)n < sizeof hdr)
            cfg.headers = hdr;
    }
    cfg.task_name = "asr-ws";

    /* The component's default transport is TLS. A `ws://` URL over that asks
     * the TLS layer to connect to a plain socket and comes back as
     * ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST, which reads like a network fault
     * rather than the wrong transport. Pick the transport the scheme names. */
    if (strncmp(url, "wss://", 6) == 0) {
        cfg.transport = WEBSOCKET_TRANSPORT_OVER_SSL;
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
    } else {
        cfg.transport = WEBSOCKET_TRANSPORT_OVER_TCP;
    }

    g.client = esp_websocket_client_init(&cfg);

    if (!g.client)
        return false;

    if (esp_websocket_register_events(g.client, WEBSOCKET_EVENT_ANY, on_event,
                                      g.client) != ESP_OK) {
        esp_websocket_client_destroy(g.client);
        g.client = NULL;
        return false;
    }

    if (esp_websocket_client_start(g.client) != ESP_OK) {
        esp_websocket_client_destroy(g.client);
        g.client = NULL;
        return false;
    }

    return true;
}

void knot_ws_on_connect(void (*fn)(void))
{
    g.on_connect = fn;
}

bool knot_ws_send_text(const char *text, size_t len)
{
    if (!g.client || !g.connected || !text || len == 0)
        return false;

    int sent = esp_websocket_client_send_text(g.client, text, (int)len,
                                              pdMS_TO_TICKS(200));

    /* A missed lock is the socket task still inside its read, holding the
     * same lock. That is not a dead connection: the caller retries. A write
     * that really fails aborts the socket and the disconnect event lands
     * before this returns. */
    return sent >= 0;
}

bool knot_ws_send_binary(const uint8_t *data, size_t len)
{
    if (!g.client || !g.connected || !data || len == 0)
        return false;

    int sent = esp_websocket_client_send_bin(g.client, (const char *)data, (int)len,
                                             pdMS_TO_TICKS(200));

    return sent >= 0;
}

int knot_ws_recv_ex(char *out, size_t cap, size_t *len, bool *cut, bool *binary)
{
    if (len)
        *len = 0;
    if (cut)
        *cut = false;
    if (binary)
        *binary = false;

    knot_lock();

    if (g.msg_ready) {
        size_t n = g.msg_len;

        if (binary)
            *binary = g.msg_bin;
        if (out && cap > 0) {
            size_t keep = n < cap - 1u ? n : cap - 1u;

            memcpy(out, g.msg, keep);
            out[keep] = '\0';
            if (len)
                *len = keep;
            if (cut)
                *cut = g.msg_cut || keep < n;
        }

        g.msg_ready = false;
        knot_unlock();
        return 1;
    }

    bool ended = g.ended || g.failed;

    knot_unlock();
    return ended ? -1 : 0;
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
    /* A close that arrived in the same event batch as the last message is not a
     * failure yet: the transcript is in `g.msg`, and a reader that gives up on
     * the flag before draining it turns a complete answer into "the connection
     * ended". The failure is real only once the buffer is empty. */
    return g.failed && !g.msg_ready;
}

const char *knot_ws_fault(void)
{
    return "";
}

void knot_ws_close(void)
{
    g.on_connect = NULL;

    if (g.client) {
        esp_websocket_client_stop(g.client);
        esp_websocket_client_destroy(g.client);
        g.client = NULL;
    }

    g.connected = false;
    g.failed = false;
    g.ended = false;

    knot_lock();
    g.msg_ready = false;
    g.msg_len = 0;
    g.frag = 0;
    g.frag_cut = false;
    knot_unlock();
}

uint32_t knot_ws_dropped(void)
{
    return 0;
}
