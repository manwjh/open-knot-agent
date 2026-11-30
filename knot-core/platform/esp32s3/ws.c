#include "knot/ws.h"

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "knot/board_config.h"
#include "knot/latency.h"
#include "knot/log.h"
#include "knot/rtos.h"
#include "knot/time.h"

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
 * flags are single writes and read without it. The assembled message is not
 * a DMA buffer; on a board with external RAM it lives there so the internal
 * pool stays available for the codec. */

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

#ifndef KNOT_WS_RX_MAX
#define KNOT_WS_RX_MAX KNOT_WS_MESSAGE_MAX
#endif

/* The gateway delivers the audio, the same audio again, and `response.done`
 * before the loop has copied the first one out.
 *
 * The jitter budget is the module's, not this port's. All that is held here is
 * what the loop has not picked up yet: one PCM slice is 2880 B down and 1920 B
 * up - both inside 4 KB. One slot is 60 ms of speech; thirty-two are 1.9 s,
 * which is the camera or a card transaction holding the loop while the player
 * keeps draining. The player's own jitter budget is raised with it.
 *
 * `response.done` and the session events are shorter than a slice and take the
 * same class. The large class stays for one long JSON event, and it is sized
 * by what a reader can take - the port's own message ceiling - rather than by
 * what the gateway might send. A frame that finds no slot of its size is
 * dropped, and counted: a courier that loses a parcel should not be silent. */
#define Q_LARGE 2u
#define Q_SMALL 32u
#define Q_ALL   (Q_LARGE + Q_SMALL)
#define SMALL_MAX 4095u

static struct {
    esp_websocket_client_handle_t client;
    void (*on_connect)(void);
    volatile bool connected;
    volatile bool failed;
    volatile bool ended;
    uint32_t opened_ms;
    unsigned tries;

    char large[Q_LARGE][KNOT_WS_RX_MAX];
    char small[Q_SMALL][SMALL_MAX + 1u];
    size_t msg_len[Q_ALL];
    bool msg_cut[Q_ALL];
    bool msg_bin[Q_ALL];
    bool busy[Q_ALL];
    uint8_t order[Q_ALL];
    uint8_t q_n;

    bool assembling;
    bool asm_bin;
    uint8_t asm_slot;
    size_t frag;
    bool frag_cut;
    bool dropping;
    uint32_t dropped;             /* frames that found no slot, this connection */
    char fault[96];
} g KNOT_EXT_RAM_BSS;

static char *slot_data(uint8_t slot)
{
    if (slot < Q_LARGE)
        return g.large[slot];
    return g.small[slot - Q_LARGE];
}

static size_t slot_room(uint8_t slot)
{
    size_t cap = slot < Q_LARGE ? (size_t)KNOT_WS_RX_MAX : SMALL_MAX + 1u;

    return cap - 1u;
}

static bool slot_free(uint8_t slot)
{
    if (g.busy[slot])
        return false;
    if (g.assembling && g.asm_slot == slot)
        return false;
    return true;
}

/* A short frame takes a short slot. It may use a large one when those are
 * full, so `response.done` is not dropped behind two audio pages. A long
 * frame never occupies a short slot. The last small slot is reserved for a
 * non-delta: transcription and audio deltas are disposable under pressure,
 * but their completed/done event is what releases the caller. */
static int claim(size_t payload, bool delta)
{
    uint8_t begin = payload <= SMALL_MAX ? Q_LARGE : 0u;
    uint8_t end = payload <= SMALL_MAX ? (uint8_t)Q_ALL : Q_LARGE;

    for (uint8_t i = begin; i < end; i++) {
        if (delta && i == Q_ALL - 1u)
            continue;
        if (slot_free(i))
            return (int)i;
    }

    if (payload <= SMALL_MAX) {
        for (uint8_t i = 0; i < Q_LARGE; i++) {
            if (slot_free(i))
                return (int)i;
        }
    }

    return -1;
}

static bool delta_event(const esp_websocket_event_data_t *e)
{
    static const char mark[] = ".delta";

    if (!e || !e->data_ptr)
        return false;

    size_t n = e->data_len > 0 ? (size_t)e->data_len : 0u;

    if (n < sizeof mark - 1u)
        return false;

    for (size_t i = 0; i + sizeof mark - 1u <= n; i++) {
        if (memcmp(e->data_ptr + i, mark, sizeof mark - 1u) == 0)
            return true;
    }

    return false;
}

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
        knot_latency_ts(KNOT_LAT_WS_CONNECTED);
        knot_log(KNOT_LOG_INFO,
                 "ws: connected after %u ms, try %u, stack high %u words, "
                 "internal low %u B",
                 (unsigned)(knot_time_mono_ms() - g.opened_ms),
                 g.tries, (unsigned)uxTaskGetStackHighWaterMark(NULL),
                 (unsigned)heap_caps_get_minimum_free_size(
                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        /* The greeting is read under this same lock as soon as the callback
         * returns. The setup has to go out first, from this task. */
        if (g.on_connect)
            g.on_connect();
        break;

    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
        g.connected = false;
        g.ended = true;
        knot_log(KNOT_LOG_WARN, "ws: disconnected after %u ms, try %u",
                 (unsigned)(knot_time_mono_ms() - g.opened_ms), g.tries);
        break;

    case WEBSOCKET_EVENT_ERROR:
        g.failed = true;
        if (e) {
            snprintf(g.fault, sizeof g.fault, "sock errno %d, tls %d",
                     (int)e->error_handle.esp_transport_sock_errno,
                     (int)e->error_handle.esp_tls_last_esp_err);
        }
        knot_log(KNOT_LOG_WARN,
                 "ws: error after %u ms, try %u, %s",
                 (unsigned)(knot_time_mono_ms() - g.opened_ms), g.tries,
                 g.fault[0] ? g.fault : "no detail");
        break;

    case WEBSOCKET_EVENT_DATA: {
        size_t logged = 0;

        if (!e || e->op_code == 0x8 || e->op_code == 0x9 || e->op_code == 0xA)
            break;             /* close, ping, pong: the component answers */

        knot_lock();

        if (e->payload_offset == 0) {
            size_t whole = e->payload_len > 0 ? (size_t)e->payload_len : 0u;
            bool delta = delta_event(e);
            int slot = claim(whole, delta);

            g.frag = 0;
            g.frag_cut = false;
            g.asm_bin = e->op_code == 0x2;
            g.assembling = slot >= 0;
            g.dropping = slot < 0;
            if (slot >= 0)
                g.asm_slot = (uint8_t)slot;
            if (g.dropping) {
                g.dropped++;
                knot_log(delta ? KNOT_LOG_DEBUG : KNOT_LOG_WARN,
                         delta ? "ws: a delta was dropped" :
                                 "ws: a frame arrived with the queue full");
            }
        }

        if (!g.dropping && g.assembling) {
            uint8_t slot = g.asm_slot;
            size_t room = slot_room(slot) - g.frag;
            size_t n = e->data_len > 0 ? (size_t)e->data_len : 0u;

            if (n > room) {
                n = room;
                g.frag_cut = true;
            }
            if (n > 0 && e->data_ptr)
                memcpy(slot_data(slot) + g.frag, e->data_ptr, n);
            g.frag += n;

            if (e->payload_offset + e->data_len >= e->payload_len) {
                char *buf = slot_data(slot);

                buf[g.frag] = '\0';
                g.msg_len[slot] = g.frag;
                g.msg_cut[slot] = g.frag_cut;
                g.msg_bin[slot] = g.asm_bin;
                g.busy[slot] = true;
                g.order[g.q_n++] = slot;
                g.assembling = false;
                /* Audio pages are thousands of bytes. A session event is
                 * not, and it is the one that has to be seen before the
                 * gateway times out. */
                if (g.frag < 400u)
                    logged = g.frag;
                g.frag = 0;
            }
        } else if (g.dropping &&
                   e->payload_offset + e->data_len >= e->payload_len) {
            g.dropping = false;
        }

        knot_unlock();
        if (logged)
            knot_log(KNOT_LOG_INFO, "ws: message %u B", (unsigned)logged);
        break;
    }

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
    /* The component takes these two copies with malloc, before it creates the
     * task. A copy at or under 16384 B comes from internal RAM. The task
     * control block is internal as well and is allocated after the copies, so
     * two 1024 B copies left a 320 B hole and the task was refused. A size
     * above that line puts both copies in external RAM and leaves the hole
     * for the control block. The stack is a separate 4 KB, reserved in
     * internal `.bss` by `ws_stack.c`, which sees the task name; the name is
     * that contract. */
    cfg.task_stack = 4096;
    cfg.buffer_size = 20480;
    /* A redial every 500 ms turned a refusing gateway into a TLS-handshake
     * storm: ten handshakes in 100 s, the largest internal block down to
     * 14.8 KB, and one interrupt-watchdog reset on 2026-11-25. The retry
     * policy belongs to the ASR layer alone, so the component's own
     * auto-reconnect is off: a drop ends the session and the ASR reopens on
     * its exponential backoff, instead of the component redialing every 3 s
     * underneath it. */
    cfg.disable_auto_reconnect = true;
    cfg.network_timeout_ms = 10000;
    cfg.reconnect_timeout_ms = 3000;
    /* The socket task runs below the loop (tskIDLE_PRIORITY + 2): a TLS
     * handshake against the certificate bundle is long and CPU-heavy, and at
     * the component's default priority 5 it starves the loop during a
     * reconnect storm. */
    cfg.task_prio = 1;
    cfg.task_name = "ws";

    hdr[0] = '\0';
    if (authorization && authorization[0]) {
        int n = snprintf(hdr, sizeof hdr, "Authorization: %s\r\n",
                         authorization);

        if (n > 0 && (size_t)n < sizeof hdr)
            cfg.headers = hdr;
    }

    /* The component's default transport is TLS. A `ws://` URL over that asks
     * the TLS layer to connect to a plain socket and comes back as
     * ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST, which reads like a network fault
     * rather than the wrong transport. Pick the transport the scheme names. */
    g.fault[0] = '\0';
    g.dropped = 0;
    if (strncmp(url, "wss://", 6) == 0) {
        cfg.transport = WEBSOCKET_TRANSPORT_OVER_SSL;
        /* HTTPS already verifies with this bundle. A wss client that leaves
         * it unset has no CA, and the handshake fails before any event. */
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
    } else {
        cfg.transport = WEBSOCKET_TRANSPORT_OVER_TCP;
    }

    knot_log(KNOT_LOG_INFO, "ws: transport %d for %s", (int)cfg.transport, url);

    g.opened_ms = knot_time_mono_ms();
    g.tries++;

    {
        multi_heap_info_t in, ps;

        heap_caps_get_info(&in, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        heap_caps_get_info(&ps, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        knot_log(KNOT_LOG_INFO,
                 "ws: open try %u, internal %u/%u B, low %u, psram %u/%u B",
                 g.tries, (unsigned)in.total_free_bytes,
                 (unsigned)in.largest_free_block,
                 (unsigned)heap_caps_get_minimum_free_size(
                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)ps.total_free_bytes,
                 (unsigned)ps.largest_free_block);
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
        multi_heap_info_t info;

        heap_caps_get_info(&info, MALLOC_CAP_INTERNAL);
        knot_log(KNOT_LOG_WARN, "ws: the task was refused, %u B internal free, %u B largest",
                 (unsigned)info.total_free_bytes,
                 (unsigned)info.largest_free_block);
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

    if (g.q_n > 0) {
        uint8_t slot = g.order[0];
        size_t n = g.msg_len[slot];

        if (binary)
            *binary = g.msg_bin[slot];
        if (out && cap > 0) {
            size_t keep = n < cap - 1u ? n : cap - 1u;

            memcpy(out, slot_data(slot), keep);
            out[keep] = '\0';
            if (len)
                *len = keep;
            if (cut)
                *cut = g.msg_cut[slot] || keep < n;
        }

        g.q_n--;
        if (g.q_n > 0)
            memmove(g.order, g.order + 1, g.q_n);
        g.busy[slot] = false;
        g.msg_len[slot] = 0;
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
    return g.failed && g.q_n == 0;
}

const char *knot_ws_fault(void)
{
    return g.fault;
}

void knot_ws_close(void)
{
    g.on_connect = NULL;

    if (g.client) {
        /* A connected client's task sits in its 1 s read poll, and `stop`
         * alone only flags it: the loop would wait out the poll's timeout on
         * every ear falling edge. A close frame wakes the poll (the peer
         * answers), so the destroy below returns after a round trip instead of
         * a timeout. A client still connecting has no poll to wake - destroy
         * stops it directly. */
        if (g.connected)
            esp_websocket_client_close(g.client, pdMS_TO_TICKS(50));
        esp_websocket_client_destroy(g.client);
        g.client = NULL;
    }

    g.connected = false;
    g.failed = false;
    g.ended = false;

    knot_lock();
    g.q_n = 0;
    g.assembling = false;
    g.frag = 0;
    g.frag_cut = false;
    g.dropping = false;
    memset(g.busy, 0, sizeof g.busy);
    memset(g.msg_len, 0, sizeof g.msg_len);
    knot_unlock();
}

uint32_t knot_ws_dropped(void)
{
    return g.dropped;
}
