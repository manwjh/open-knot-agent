#include "knot/net.h"

#include "knot/board.h"

#include "knot/log.h"
#include "knot/settings.h"
#include "knot/time.h"

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#if CONFIG_MBEDTLS_DEBUG
#include "mbedtls/esp_debug.h"
#endif
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"

#include "lwip/netdb.h"
#include "lwip/sockets.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The transport never blocks: connect, handshake, send and read each resume
 * where the last poll left them. That is what lets a 40 KB answer cross the
 * board while the loop keeps stepping. */
typedef enum {
    NET_CLOSED,
    NET_CONNECT,
    NET_HANDSHAKE,
    NET_SEND_HEAD,
    NET_SEND_BODY,
    NET_SEND_END,
    NET_RECV_HEAD,
    NET_RECV_BODY,
    /* A channel of the caller's own: the connect and the handshake are this
     * file's, and the bytes after them are the caller's. See `knot_net_dial`. */
    NET_RAW,
    NET_DONE
} net_phase_t;

typedef enum { CHUNK_SIZE, CHUNK_DATA, CHUNK_CRLF } chunk_phase_t;

#define HOST_MAX  (KNOT_NET_URL_HOST_MAX + 1u)
#define PATH_MAX_ (KNOT_NET_URL_PATH_MAX + 1u)
#define IO_MAX    512
/* Slices of the body one poll may push. The socket's send buffer is the real
 * bound - a write it refuses ends the step - so this only caps how long a step
 * may spend here: sixteen slices are about 8 KB of a card that reads faster. */
#define BODY_SLICES_PER_STEP 16u

/* Two waits, because they answer different questions.
 *
 * Before the response head there is nothing to read yet: the model is thinking,
 * and the head arrives with its first token. How long that may take is a
 * product's patience, so it is the `llm.wait` setting (`knot_settings_llm_wait_ms`)
 * rather than a number compiled in here.
 *
 * Once the head is in, a body that goes quiet for a minute is a stream that died.
 * Waiting longer there only delays the retry, and one minute is already longer
 * than any gap a working stream shows.
 *
 * The same minute covers the handshake and the send. Those are not the model
 * thinking: a 4096-bit verify blocks this task, and the records of the
 * handshake are bytes on the wire. Fifteen seconds is shorter than that work,
 * and it is the same number the panel uses to say the turn is still alive, so
 * a live handshake was being declared dead at the moment it was announced. */
#define STALL_MS   60000u
#define HDR_MAX   768

static struct {
    net_phase_t phase;
    knot_net_sink_t sink;
    knot_source_t src;
    void *src_ctx;

    int fd;
    bool tls;
    bool tls_ready;
    bool reported;
    bool oversize;            /* a TLS record the input buffer refused */
    bool fetch;               /* a GET: no body, and nobody waits on it */
    /* A channel the caller drives byte for byte: no request, no response,
     * and none of the framing below. See `knot_net_dial`. */
    bool raw;
    bool borrowed;            /* started by knot_net_get, not by a turn */
    /* A session built once at boot and reset per request, rather than built and
     * freed per request: why is in front of `knot_net_init`. */
    bool ssl_open;
    bool ssl_used;
    /* The peer agreed to the socket outliving one response. */
    bool keep;
    /* The free heap when this connection's handshake began, 0 between
     * connections. See the reading in NET_HANDSHAKE for why it is taken there. */
    unsigned hs_heap;
    /* The monotonic time the handshake began, so a done handshake can name how
     * long it took: a resumed one is an order faster than a full one, and the
     * number is what tells the two apart in the log. */
    unsigned hs_ms;
    /* `llm.wait` for this request, in ms: how long the head may take to arrive. */
    unsigned think_ms;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;

    /* The session the last handshake negotiated, offered back on the next so a
     * request after the first resumes instead of paying the full handshake. The
     * verify of the peer's chain is the deepest this board ever goes, and a
     * resumed handshake skips it. One copy is kept, matched to the host it came
     * from: a changed endpoint is never offered a stranger's session. */
    mbedtls_ssl_session session;
    bool session_have;
    char session_host[HOST_MAX];

    char host[HOST_MAX];
    char path[PATH_MAX_];
    int port;

    /* The last name this board resolved, kept from one request to the next. A
     * lookup is a deep allocation - on this board deeper than the handshake that
     * follows it - and the endpoint is the same name for hours, so paying for it
     * every turn is a floor nobody can see the reason for. A name that will not
     * take a connection is forgotten, so one that moved is found again. */
    char dns_name[HOST_MAX];
    struct sockaddr_storage dns_addr;
    socklen_t dns_len;
    int dns_port;
    bool dns_have;

    char tx[IO_MAX];
    size_t tx_len;
    size_t tx_pos;
    size_t tx_body_len;      /* known body length; 0 means chunked */
    size_t tx_sent;
    bool tx_chunked;

    char rx[IO_MAX];
    size_t rx_len;
    size_t rx_pos;

    char hdr[HDR_MAX];
    size_t hdr_len;

    bool chunked;
    long content;             /* -1 when the length is not declared */
    long got;
    chunk_phase_t chunk;
    char size_line[12];
    size_t size_len;
    long chunk_left;

    int status;
    long delivered;

    /* The endpoint's own words when it refuses: a status on its own says a turn
     * failed, not which field it refused. */
    char err[160];
    size_t err_len;

    /* When the wire last carried a byte, so a peer that goes quiet after the
     * socket is up is a request that ends rather than one that never does. A
     * turn stuck in a handshake leaves the board busy for good: nothing in the
     * code times it out, and only a reboot clears it. */
    uint32_t moved_ms;
} g = { .phase = NET_CLOSED, .fd = -1, .content = -1, .port = 443 };

/* ---- socket, the way mbedTLS wants it ---- */

/* Handshake records travel through the bios, not through push/pull. A byte
 * that never reaches `moved_ms` is a handshake the stall clock treats as
 * silence, and the next poll then drops the request — the poll after the
 * handshake has already succeeded, and before the HTTP request is sent. */
static void note_io(int n)
{
    if (n > 0)
        g.moved_ms = knot_time_mono_ms();
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    int fd = *(int *)ctx;
    int n = send(fd, buf, len, 0);

    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return MBEDTLS_ERR_SSL_WANT_WRITE;
        return MBEDTLS_ERR_NET_SEND_FAILED;
    }
    note_io(n);
    return n;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    int fd = *(int *)ctx;
    int n = recv(fd, buf, len, 0);

    if (n == 0)
        return MBEDTLS_ERR_NET_CONN_RESET;
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return MBEDTLS_ERR_SSL_WANT_READ;
        return MBEDTLS_ERR_NET_RECV_FAILED;
    }
    note_io(n);
    return n;
}

static int pull(void *ctx, unsigned char *buf, size_t len)
{
    int n = g.tls ? mbedtls_ssl_read(&g.ssl, buf, len)
                  : bio_recv(ctx, buf, len);

    if (n > 0)
        g.moved_ms = knot_time_mono_ms();

    return n;
}

static int push(const unsigned char *buf, size_t len)
{
    int n = g.tls ? mbedtls_ssl_write(&g.ssl, buf, len)
                 : bio_send(&g.fd, buf, len);

    if (n > 0)
        g.moved_ms = knot_time_mono_ms();

    return n;
}

/* ---- an URL, split by hand: the loop has no room for a parser ---- */

static bool parse_url(const char *url)
{
    const char *rest;

    if (strncmp(url, "https://", 8) == 0) {
        g.tls = true;
        g.port = 443;
        rest = url + 8;
    } else if (strncmp(url, "http://", 7) == 0) {
        g.tls = false;
        g.port = 80;
        rest = url + 7;
    } else {
        return false;
    }

    size_t host_len = strcspn(rest, ":/");

    if (host_len == 0 || host_len >= sizeof g.host)
        return false;

    memcpy(g.host, rest, host_len);
    g.host[host_len] = '\0';
    rest += host_len;

    if (*rest == ':') {
        rest++;
        g.port = 0;
        while (*rest >= '0' && *rest <= '9')
            g.port = g.port * 10 + (*rest++ - '0');
        /* Sixteen bits, and the number has to survive being printed into the
         * service name handed to the resolver: above this it would be cut. */
        if (g.port == 0 || g.port > (int)KNOT_NET_URL_PORT_MAX)
            return false;
    }

    /* The path goes into the request line unread, so it has to be a path */
    if (*rest && *rest != '/')
        return false;

    const char *path = *rest ? rest : "/";

    if (strlen(path) >= sizeof g.path)
        return false;

    snprintf(g.path, sizeof g.path, "%s", path);
    return true;
}

static void close_socket(void)
{
    if (g.fd >= 0) {
        close(g.fd);
        g.fd = -1;
    }
}

/* Whether a socket the peer agreed to keep still reads as the connection it
 * was. A peer that said keep-alive and then closed after its stream leaves a
 * dead socket: the FIN is already waiting, so `select` reports it readable.
 * A genuinely idle socket reads nothing, which is the only state a request may
 * reuse. Any readable state is abandoned - a stray TLS record (a close_notify
 * the stream did not consume) is not the clean socket a reuse assumes, and the
 * price of giving it up is one fresh connection, not a turn sent into silence. */
static bool socket_alive(void)
{
    struct timeval now = { .tv_sec = 0, .tv_usec = 0 };
    fd_set rfds;

    FD_ZERO(&rfds);
    FD_SET(g.fd, &rfds);

    return select(g.fd + 1, &rfds, NULL, NULL, &now) == 0;
}

/* The half-built state has to go back too.
 *
 * The guard on `release_tls` is `tls_ready`, which is only set once the whole
 * context is up, so a setup that fails at its last step would keep the config,
 * the drbg and the entropy for the life of the board. A background lookup
 * retries on a timer, so a few minutes of that empties the heap and makes every
 * later attempt fail in turn. */
static void tls_free(void)
{
    mbedtls_ssl_free(&g.ssl);
    mbedtls_ssl_session_free(&g.session);
    g.session_have = false;
    mbedtls_ssl_config_free(&g.conf);
    mbedtls_ctr_drbg_free(&g.ctr_drbg);
    mbedtls_entropy_free(&g.entropy);
    g.ssl_open = false;
    g.ssl_used = false;
}

static void release_tls(void)
{
    /* The buffers stay. The next request resets the session and writes into the
     * same run; freeing it would hand that run back to a heap that has already
     * shown it cannot reassemble one. See `knot_net_init`. */
    g.tls_ready = false;
}

/* The turn hears about the end exactly once, whatever brought it there. */
static void finish(int status)
{
    if (g.reported)
        return;

    g.reported = true;
    g.status = status;

    /* The socket and the session outlive a complete answer when the peer
     * agreed to it; an error, a plain close or a half-read body takes the old
     * path. The next request reuses the connection, or finds it closed and
     * reconnects - the send or the first read is where a dead keep-alive
     * shows. */
    if (status == 200 && g.keep && g.tls_ready && g.fd >= 0) {
        g.reported = true;
        g.status = status;
    } else {
        g.keep = false;
        close_socket();
        release_tls();
    }

    /* The end is not announced here. An ending with no answer has already said
     * what it was where it happened - "cannot open the socket", the handshake,
     * the heap numbers, "nothing on the wire" - and the number this line used to
     * print was that same fact with the reason taken out: "-1" left on the panel
     * beneath the sentence that had just explained it, and nothing a reader
     * could look up. A status from the peer is the one thing only the transport
     * knows, so that is the one thing still said. */
    if (status > 0 && status != 200) {
        /* A borrowed fetch is the board's own errand, so its refusal is not the
         * news of the person holding the panel. */
        knot_log(g.borrowed ? KNOT_LOG_DEBUG : KNOT_LOG_WARN,
                 "the endpoint said %d", status);
    }

    if (g.err_len)
        knot_log(KNOT_LOG_DEBUG, "response: %s", g.err);

    if (g.sink.on_done)
        g.sink.on_done(status, g.sink.user);

    g.phase = NET_DONE;
}

static void fail(const char *why)
{
    knot_log(KNOT_LOG_ERROR, "%s", why);
    finish(-1);
}

/* The board's own heap, named as the reason a request ended. Two numbers say it:
 * the largest run there is, and the whole that is free. A reader who sees the
 * first fall short knows to free something - which "the connection ended early"
 * does not say, and which is the difference between waiting out a network and
 * fixing a board. */
static void no_room(const char *step)
{
    multi_heap_info_t info;

    heap_caps_get_info(&info, MALLOC_CAP_8BIT);
    knot_log(KNOT_LOG_ERROR, "%s: no room, %u B largest of %u B free",
             step, (unsigned)info.largest_free_block,
             (unsigned)info.total_free_bytes);
    finish(KNOT_NET_END_NO_ROOM);
}

/* ---- the request ---- */

static bool build_head(const char *auth, const char *body_type)
{
    /* The body is streamed, so its length is not known when the head is
     * written; chunked framing is what lets a prompt bigger than RAM leave the
     * device at all. A GET has no body and must not announce one. */
    size_t n = 0;

    if (g.fetch)
        n += (size_t)snprintf(g.tx + n, sizeof g.tx - n,
                              "GET %s HTTP/1.1\r\n"
                              "Host: %s\r\n"
                              "User-Agent: knot-core\r\n"
                              "Accept: application/json\r\n"
                              "Connection: keep-alive\r\n",
                              g.path, g.host);
    else
        n += (size_t)snprintf(g.tx + n, sizeof g.tx - n,
                              "POST %s HTTP/1.1\r\n"
                              "Host: %s\r\n"
                              "User-Agent: knot-core\r\n"
                              "Accept: application/json, text/event-stream, audio/pcm\r\n"
                              "Content-Type: %s\r\n"
                              "Connection: keep-alive\r\n",
                              g.path, g.host, body_type);

    /* A body whose length is known goes out with `Content-Length`. Chunked
     * framing is for a body whose length is not (a prompt), and it is not what
     * an ordinary JSON client sends: a site that parses one form and not the
     * other answers 500/internal on the other. */
    if (g.tx_chunked)
        n += (size_t)snprintf(g.tx + n, sizeof g.tx - n,
                              "Transfer-Encoding: chunked\r\n");
    else
        n += (size_t)snprintf(g.tx + n, sizeof g.tx - n,
                              "Content-Length: %u\r\n", (unsigned)g.tx_body_len);

    /* A GET has no body; a credential, when there is one, goes out the same way
     * for either method. */
    if (auth && auth[0])
        n += (size_t)snprintf(g.tx + n, sizeof g.tx - n,
                              "Authorization: %s\r\n", auth);

    n += (size_t)snprintf(g.tx + n, sizeof g.tx - n, "\r\n");

    if (n >= sizeof g.tx)
        return false;

    g.tx_len = n;
    g.tx_pos = 0;
    return true;
}

/* ---- the socket ----
 *
 * Opening one is two questions: which address, and whether it takes a
 * connection. The address is worth remembering - see `dns_*` above - and the
 * connection is not, so they are separate steps with the retry between them. */

static bool dns_cached(const struct sockaddr_storage **addr, socklen_t *len)
{
    /* The port is part of the remembered address, and a bench stub changes it
     * between rounds while the name stays the same. */
    if (!g.dns_have || g.dns_port != g.port || strcmp(g.dns_name, g.host) != 0)
        return false;

    *addr = &g.dns_addr;
    *len = g.dns_len;
    return true;
}

static bool dns_resolve(struct sockaddr_storage *addr, socklen_t *len)
{
    struct addrinfo hints;
    struct addrinfo *found = NULL;
    char port[8];

    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(port, sizeof port, "%d", g.port);

    /* Name resolution blocks; it happens once per request and never between two
     * steps of one, so the loop tolerates the pause. */
    int rc = getaddrinfo(g.host, port, &hints, &found);

    /* Resolution is the first thing that needs a route, so its failure is where
     * "no address yet" and "no such host" are told apart from the 1970 clock. */
    if (rc != 0 || !found) {
        knot_log(KNOT_LOG_ERROR, "dns: %s (%d)", g.host, rc);
        return false;
    }

    memcpy(addr, found->ai_addr, found->ai_addrlen);
    *len = found->ai_addrlen;
    freeaddrinfo(found);

    memcpy(&g.dns_addr, addr, sizeof g.dns_addr);
    g.dns_len = *len;
    g.dns_port = g.port;
    snprintf(g.dns_name, sizeof g.dns_name, "%s", g.host);
    g.dns_have = true;

    /* The address structs this call owned are the socket path's own share of a
     * turn, paid before the handshake and named here so the floor can say which
     * of the two was deepest. */
    knot_board_heap_low("resolve");
    return true;
}

/* Whether the board itself has an address to send from. A host that will not
 * resolve while the board has one is a wrong endpoint, not a lost network, and
 * telling somebody to check Wi-Fi when the URL is wrong sends them to the wrong
 * place. */
static bool have_address(void)
{
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;

    return netif && esp_netif_get_ip_info(netif, &info) == ESP_OK && info.ip.addr != 0;
}

/* Why this host cannot be reached: the board's own missing address, or a name it
 * cannot find. Only the second one is about the setting. */
static int no_route(void)
{
    return have_address() ? KNOT_NET_NO_ROUTE : KNOT_NET_NO_LINK;
}

/* A socket pointed at `addr`, connect started. Answers 0 with the connect in
 * flight or done, or the reason no request can be made. */
static int socket_connect(const struct sockaddr_storage *addr, socklen_t len)
{
    g.fd = socket(AF_INET, SOCK_STREAM, 0);
    if (g.fd < 0) {
        knot_log(KNOT_LOG_ERROR, "socket: errno %d", errno);
        return KNOT_NET_NO_SOCKET;
    }

    /* Nagle holds a small segment until an earlier one is acknowledged, and a
     * request body leaves this file as a run of 512-byte slices: on a path whose
     * round trip is measured in hundreds of milliseconds that turns a prompt into
     * seconds of waiting, one slice per ack. The link on 7373 closed Nagle for
     * the same reason; this socket was the one place still paying it. */
    int on = 1;

    if (setsockopt(g.fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on) != 0)
        knot_log(KNOT_LOG_WARN, "net: model socket: no TCP_NODELAY, errno %d", errno);

    int flags = fcntl(g.fd, F_GETFL, 0);
    fcntl(g.fd, F_SETFL, flags | O_NONBLOCK);

    /* The socket's receive and send buffers are the largest thing a request
     * takes before its handshake, and they are lwIP's, not this file's: named
     * here so a floor reached while a request opened is not read as one the
     * handshake reached. */
    knot_board_heap_low("socket");

    int rc = connect(g.fd, (const struct sockaddr *)addr, len);

    if (rc == 0) {
        g.phase = NET_HANDSHAKE;
        return 0;
    }
    if (errno != EINPROGRESS) {
        knot_log(KNOT_LOG_ERROR, "connect: errno %d", errno);
        return no_route();
    }

    g.phase = NET_CONNECT;
    return 0;
}

static int open_socket(void)
{
    const struct sockaddr_storage *known = NULL;
    struct sockaddr_storage addr;
    socklen_t len = 0;

    if (dns_cached(&known, &len)) {
        int rc = socket_connect(known, len);

        if (rc != KNOT_NET_NO_ROUTE)
            return rc;

        /* A remembered address that will not take a connection is a memory, not
         * an answer: the name is looked up again for this same request, so a
         * name that moved costs a lookup instead of a turn. */
        g.dns_have = false;
        close_socket();
    }

    if (!dns_resolve(&addr, &len))
        return no_route();

    return socket_connect(&addr, len);
}

/* 1 when the connect finished, 0 while it is still in flight, -1 when it is
 * never going to. */
static int connected(void)
{
    struct timeval now = { .tv_sec = 0, .tv_usec = 0 };
    fd_set waiting;
    int err = 0;
    socklen_t len = sizeof err;

    FD_ZERO(&waiting);
    FD_SET(g.fd, &waiting);

    if (select(g.fd + 1, NULL, &waiting, NULL, &now) <= 0)
        return 0;               /* still connecting */

    if (getsockopt(g.fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0)
        return -1;
    if (err != 0) {
        knot_log(KNOT_LOG_ERROR, "net: connect failed: %d", err);
        /* The address was a memory of a name, and this name no longer answers
         * there: the next request looks it up instead of being refused again. */
        g.dns_have = false;
        return -1;
    }

    g.phase = NET_HANDSHAKE;
    return 1;
}

/* Which step of the setup ran out, and what the heap looked like when it did.
 * "tls setup failed" alone says a session could not be built but not whether the
 * board was short of bytes or of one contiguous run of them, and those two are
 * fixed in opposite directions - one by freeing statics, the other by not
 * fragmenting. The in-buffer is the biggest single allocation in this file, so
 * its size is named with the number that has to hold it. */
static int setup_failed(const char *step)
{
    multi_heap_info_t info;

    heap_caps_get_info(&info, MALLOC_CAP_8BIT);
    knot_log(KNOT_LOG_ERROR, "net: tls setup failed at %s: %u B free, %u B largest, "
             "in-buffer needs %u",
             step, (unsigned)info.total_free_bytes, (unsigned)info.largest_free_block,
             (unsigned)MBEDTLS_SSL_IN_CONTENT_LEN);

    /* Half a session is worse than none: it is the leak that turns one failure
     * into every later failure. */
    tls_free();

    /* Whether this was the heap is not a guess: the session's first allocation is
     * the input buffer, so a largest run shorter than it is the answer, and it is
     * the same number the line above names. */
    return info.largest_free_block < MBEDTLS_SSL_IN_CONTENT_LEN ? KNOT_NET_END_NO_ROOM
                                                               : KNOT_NET_END_EARLY;
}

/* Build the one session this board will use, while the heap is still whole.
 *
 * The record buffers are the largest contiguous allocations here, and a session
 * built per request asks for them at whatever moment the request happens - by
 * which time the card, the audio path and this board's own first lookup have cut
 * the heap into pieces. Freeing the session at the end of a request hands those
 * pieces back in the shape they were taken, and the next setup needs a run a
 * little larger than the one it just released, so the first request succeeds and
 * the next one fails to start: a random network fault that is really a heap
 * shape.
 *
 * A static arena would be the obvious answer and does not fit: the image is
 * already 95% of DRAM. Building the session once at boot takes the same bytes
 * before anything can split them, and each request resets the session into the
 * same run. */
int knot_net_init(void)
{
    static const char pers[] = "knot-core";

    if (g.ssl_open)
        return 0;

    mbedtls_ssl_init(&g.ssl);
    mbedtls_ssl_session_init(&g.session);
    g.session_have = false;
    mbedtls_ssl_config_init(&g.conf);
    mbedtls_ctr_drbg_init(&g.ctr_drbg);
    mbedtls_entropy_init(&g.entropy);

    if (mbedtls_ctr_drbg_seed(&g.ctr_drbg, mbedtls_entropy_func, &g.entropy,
                              (const unsigned char *)pers, sizeof pers - 1) != 0)
        return setup_failed("drbg");
    if (mbedtls_ssl_config_defaults(&g.conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0)
        return setup_failed("config");

    mbedtls_ssl_conf_rng(&g.conf, mbedtls_ctr_drbg_random, &g.ctr_drbg);
    mbedtls_ssl_conf_authmode(&g.conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    if (esp_crt_bundle_attach(&g.conf) != ESP_OK)
        return setup_failed("cert bundle");

#if CONFIG_MBEDTLS_DEBUG
    mbedtls_esp_enable_debug_log(&g.conf, CONFIG_MBEDTLS_DEBUG_LEVEL);
#endif

    if (mbedtls_ssl_setup(&g.ssl, &g.conf) != 0)
        return setup_failed("buffers");

    g.ssl_open = true;
    return 0;
}

bool knot_net_linked(void)
{
    return have_address();
}

const char *knot_net_block(const char *url)
{
    /* A plain-HTTP request has no handshake to build, so the heap is not the
     * question for it - and a bench stub is the one endpoint a board with no
     * room for a session still has to reach. */
    if (!url || strncmp(url, "https://", 8) != 0)
        return NULL;

    if (g.ssl_open)
        return NULL;

    /* Asking again here would ask for the largest runs at the moment the heap is
     * most cut up, which is the failure the boot-time build exists to avoid. So
     * the answer is the boot's answer, stated where a turn can be refused before
     * it pays for a prompt. */
    return "no answer: this heap cannot hold one handshake; reset to try again";
}

/* A fresh connection over the session built at boot. Answers 0, or the reason a
 * request would have to end - `KNOT_NET_END_NO_ROOM` when the heap is what
 * refused, so the caller can say so instead of blaming the network. */
static int start_tls(void)
{
    if (!g.ssl_open) {
        int built = knot_net_init();

        if (built != 0)
            return built;
    }

    /* The first connection after boot is the one the setup was for; every later
     * one clears the same context instead of allocating a new one. */
    if (g.ssl_used) {
        int rc = mbedtls_ssl_session_reset(&g.ssl);

        if (rc == MBEDTLS_ERR_SSL_ALLOC_FAILED)
            return KNOT_NET_END_NO_ROOM;
        if (rc != 0) {
            knot_log(KNOT_LOG_ERROR, "net: tls session reset failed");
            return KNOT_NET_END_EARLY;
        }
    }
    g.ssl_used = true;

    if (mbedtls_ssl_set_hostname(&g.ssl, g.host) != 0) {
        knot_log(KNOT_LOG_ERROR, "net: tls hostname failed: %s", g.host);
        return KNOT_NET_END_EARLY;
    }

    /* Offer the saved session so this handshake resumes. A session for another
     * host is never offered, and a refused offer is not a fault: the peer drops
     * it and a full handshake follows. */
    if (g.session_have && strcmp(g.session_host, g.host) == 0) {
        if (mbedtls_ssl_set_session(&g.ssl, &g.session) == 0)
            knot_log(KNOT_LOG_INFO, "net: tls resume offered");
    }

    mbedtls_ssl_set_bio(&g.ssl, &g.fd, bio_send, bio_recv, NULL);
    g.tls_ready = true;
    return 0;
}

/* mbedtls reports a post-handshake NewSessionTicket as an error out of the next
 * read: the bytes were consumed, nothing failed, and the read has to be asked
 * again. Treating it as the end of the stream is how a large feed died as "no
 * usable response head" while the profile next to it answered. */
static bool retry_later(int n)
{
    return n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE ||
           n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET;
}

/* A record the input buffer cannot hold is refused in `ssl_fetch_input` before
 * any of it is parsed, and mbedtls reports that as BAD_INPUT_DATA - which every
 * caller here would otherwise fold into "the connection ended". The buffer is
 * sized from what this board's peer actually puts on the wire, so this firing
 * means that changed: a server whose `ssl_buffer_size` was raised, or one this
 * build has not met. Naming it is the difference between changing one number
 * and reading a closed socket. */
static bool oversized_record(int n)
{
    if (n != MBEDTLS_ERR_SSL_BAD_INPUT_DATA)
        return false;

    g.oversize = true;
    knot_log(KNOT_LOG_ERROR,
             "net: record larger than the %u B input buffer: raise "
             "CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN",
             (unsigned)MBEDTLS_SSL_IN_CONTENT_LEN);
    return true;
}

/* Writes what is left of g.tx: 1 when drained, 0 when the peer asked to wait,
 * -1 when the connection is gone. */
static int flush_tx(void)
{
    while (g.tx_pos < g.tx_len) {
        int n = push((const unsigned char *)g.tx + g.tx_pos, g.tx_len - g.tx_pos);

        if (retry_later(n))
            return 0;
        if (n < 0)
            return -1;
        /* A write of zero is progress of nothing: treating it as success loops
         * this `while` forever and freezes the loop's clock with it. */
        if (n == 0)
            return 0;

        g.tx_pos += (size_t)n;
    }
    /* A body leaves in slices, and the slice's pbufs are lwip's until the peer
     * takes them: the deepest a send goes is right after the last flush. */
    knot_board_heap_low("send");
    return 1;
}

/* Reads whatever is waiting into g.rx: bytes added, 0 when nothing came, -1 at
 * the end of the stream. */
static int fill_rx(void)
{
    if (g.rx_pos > 0) {
        memmove(g.rx, g.rx + g.rx_pos, g.rx_len - g.rx_pos);
        g.rx_len -= g.rx_pos;
        g.rx_pos = 0;
    }

    if (g.rx_len == sizeof g.rx)
        return 0;

    int n = pull(&g.fd, (unsigned char *)g.rx + g.rx_len, sizeof g.rx - g.rx_len);

    if (retry_later(n))
        return 0;
    if (n <= 0) {
        oversized_record(n);
        return -1;
    }

    g.rx_len += (size_t)n;
    /* The heap a record costs is held until the read returns it: the wake-up
     * behind the socket and its buffers are paid here, not in the turn's own
     * bytes. */
    knot_board_heap_low("recv");
    return n;
}

/* ---- the response body ---- */

static void deliver(const char *bytes, size_t len)
{
    if (len == 0)
        return;

    g.got += (long)len;
    g.delivered += (long)len;

    /* A refused request answers with why. A turn sees that reason in its log and
     * never as a delta: an error body must not reach the wire as if the model had
     * said it. A caller filing the answer gets the bytes, because the site's own
     * words are part of what it sent. A body that spans lines is flattened in the
     * log, which is a line. */
    if (g.status < 200 || g.status > 299) {
        for (size_t i = 0; i < len && g.err_len + 1 < sizeof g.err; i++)
            g.err[g.err_len++] = bytes[i] == '\r' || bytes[i] == '\n' ? ' ' : bytes[i];
        g.err[g.err_len] = '\0';

        if (!g.sink.refusals)
            return;
    }

    if (g.sink.on_delta)
        g.sink.on_delta(bytes, len, g.sink.user);
}

/* 1 when the body is complete. */
static int body_chunked(void)
{
    while (g.rx_pos < g.rx_len) {
        if (g.chunk == CHUNK_SIZE) {
            char c = g.rx[g.rx_pos++];

            if (c != '\n') {
                if (c != '\r' && g.size_len < sizeof g.size_line - 1)
                    g.size_line[g.size_len++] = c;
                continue;
            }

            g.size_line[g.size_len] = '\0';
            g.size_len = 0;

            long size = strtol(g.size_line, NULL, 16);

            if (size == 0)
                return 1;

            g.chunk_left = size;
            g.chunk = CHUNK_DATA;
            continue;
        }

        if (g.chunk == CHUNK_DATA) {
            size_t room = g.rx_len - g.rx_pos;
            size_t take = (size_t)g.chunk_left < room ? (size_t)g.chunk_left : room;

            deliver(g.rx + g.rx_pos, take);
            g.rx_pos += take;
            g.chunk_left -= (long)take;

            if (g.chunk_left == 0)
                g.chunk = CHUNK_CRLF;
            continue;
        }

        /* the CRLF that closes a chunk */
        if (g.rx[g.rx_pos++] == '\n')
            g.chunk = CHUNK_SIZE;
    }
    return 0;
}

/* The declared length, or the close of the connection when neither framing was
 * announced. 1 when the body is complete. */
static int body_plain(void)
{
    size_t take = g.rx_len - g.rx_pos;

    if (g.content >= 0) {
        long left = g.content - g.got;

        if (left <= 0)
            return 1;
        if ((long)take > left)
            take = (size_t)left;
    }

    deliver(g.rx + g.rx_pos, take);
    g.rx_pos += take;

    return g.content >= 0 && g.got >= g.content ? 1 : 0;
}

/* ---- the response head ---- */

static const char *header_value(const char *name)
{
    size_t name_len = strlen(name);
    const char *at = g.hdr;

    while ((at = strstr(at, "\r\n")) != NULL) {
        at += 2;
        if (strncasecmp(at, name, name_len) == 0 && at[name_len] == ':') {
            at += name_len + 1;
            while (*at == ' ' || *at == '\t')
                at++;
            return at;
        }
    }
    return NULL;
}

const char *knot_net_content_type(void)
{
    return header_value("Content-Type");
}

static bool head_complete(void)
{
    return g.hdr_len >= 4 && strstr(g.hdr, "\r\n\r\n") != NULL;
}

/* 1 when the head is in and parsed, 0 when more bytes are needed, -1 on a
 * broken response. */
static int read_head(void)
{
    while (!head_complete()) {
        /* Whatever trails the head in the same read is body, and it lands in rx,
         * so no single read may ask for more than rx can hold. */
        size_t room = sizeof g.hdr - 1 - g.hdr_len;

        if (room > sizeof g.rx - 1)
            room = sizeof g.rx - 1;
        if (room == 0)
            return -1;

        int n = pull(&g.fd, (unsigned char *)g.hdr + g.hdr_len, room);

        if (retry_later(n))
            return 0;
        if (n <= 0) {
            if (!oversized_record(n))
                knot_log(KNOT_LOG_DEBUG, "net: head read ended at %d after %u bytes",
                         n, (unsigned)g.hdr_len);
            return -1;
        }

        g.hdr_len += (size_t)n;
        g.hdr[g.hdr_len] = '\0';
    }

    if (g.hdr_len < 12 || strncmp(g.hdr, "HTTP/1.", 7) != 0)
        return -1;

    g.status = (g.hdr[9] - '0') * 100 + (g.hdr[10] - '0') * 10 + (g.hdr[11] - '0');

    /* HTTP/1.1 keeps the connection unless the response says otherwise. */
    g.keep = strcasestr(g.hdr, "Connection: close") == NULL;

    const char *te = header_value("Transfer-Encoding");
    const char *cl = header_value("Content-Length");

    g.chunked = te && strncasecmp(te, "chunked", 7) == 0;
    g.content = (cl && !g.chunked) ? strtol(cl, NULL, 10) : -1;
    g.got = 0;
    g.chunk = CHUNK_SIZE;
    g.size_len = 0;

    /* Anything the socket already gave past the head is the first body slice. */
    char *body = strstr(g.hdr, "\r\n\r\n") + 4;
    size_t skip = (size_t)(body - g.hdr);
    size_t rest = g.hdr_len - skip;

    memcpy(g.rx, body, rest);
    g.rx_len = rest;
    g.rx_pos = 0;

    g.phase = NET_RECV_BODY;
    return 1;
}

/* ---- what the loop calls ---- */

static bool open_request(void)
{
    return g.phase != NET_CLOSED && g.phase != NET_DONE;
}

static int start(const char *url, const char *auth, const char *body_type,
                 size_t body_len, knot_source_t src, void *ctx,
                 const knot_net_sink_t *sink, uint32_t wait_ms)
{
    g.sink = *sink;
    g.src = src;
    g.src_ctx = ctx;
    g.reported = false;
    g.oversize = false;
    g.tls = false;
    /* A socket the peer agreed to keep is still live: the reset below is the
     * new request's, and the connection is not the new request's. */
    if (!g.keep)
        g.tls_ready = false;
    g.raw = false;
    g.hs_heap = 0;
    g.rx_len = g.rx_pos = 0;
    g.hdr_len = 0;
    g.tx_len = g.tx_pos = 0;
    g.tx_body_len = body_len;
    g.tx_sent = 0;
    g.tx_chunked = body_len == 0;
    g.status = 0;
    g.err_len = 0;
    g.err[0] = '\0';
    g.moved_ms = knot_time_mono_ms();
    /* Taken once per request: a setting written while this one is in flight
     * governs the next request, not the ceiling already promised to this one. */
    g.think_ms = wait_ms ? wait_ms : knot_settings_llm_wait_ms();

    if (!parse_url(url))
        return KNOT_NET_BAD_URL;

    /* No date, no certificate - and only a certificate needs the date. A plain
     * HTTP request has nothing to judge against 1970, so it is attempted: a board
     * pointed at a stub on the bench has to work before its clock has a fix.
     * A turn says the refusal on the wire; a background fetch just tries again,
     * so for that one it is not an error. */
    if (g.tls) {
        int64_t now;

        if (!knot_time_epoch(&now)) {
            knot_log(g.borrowed ? KNOT_LOG_DEBUG : KNOT_LOG_ERROR,
                     "no clock: a certificate cannot be judged");
            return KNOT_NET_NO_CLOCK;
        }
    }

    if (!build_head(auth, body_type))
        return KNOT_NET_BAD_URL;

    /* A socket the peer agreed to keep is reused when it still probes alive and
     * still speaks to the host this request names. A streaming peer that said
     * keep-alive and then closed after its stream leaves a dead socket, and a
     * request sent into it would sit in silence for the whole `llm.wait` before
     * the loop's own retry reconnects - the stall a nudged second request
     * (ask-once-more after a false receipt) shows. The probe turns that dead
     * socket into a fresh connection here instead, so reuse pays for the peer
     * that keeps its word and costs one handshake for the one that does not.
     * The TLS session buffers are built once at boot and reused across the
     * reconnect, so a fresh connection costs a handshake, not a new allocation. */
    if (g.fd >= 0 && g.keep && g.tls_ready &&
        g.session_have && strcmp(g.session_host, g.host) == 0 &&
        socket_alive()) {
        /* The connection is the one this request names and the TLS session on
         * it is still the live one: the head is already built, so the send
         * starts here instead of a reconnect and a handshake. */
        knot_log(KNOT_LOG_INFO, "net: reuse connection (fd %d)", g.fd);
        g.phase = NET_SEND_HEAD;
    } else {
        if (g.fd >= 0) {
            /* The reason is the difference between a fault and a good socket
             * put aside for another host: a name that changed (one service
             * versus another) reconnects by design, a peer that closed or a
             * socket that no longer reads is the failure keep-alive exists to
             * survive. */
            const char *why = !g.keep ? "peer closed"
                            : !g.tls_ready ? "tls gone"
                            : (g.session_have && strcmp(g.session_host, g.host) != 0)
                                ? "host changed" : "dead socket";
            knot_log(KNOT_LOG_INFO, "net: reconnect (%s), dropping fd %d",
                     why, g.fd);
            close_socket();
            g.keep = false;
            release_tls();
        }

        int rc = open_socket();

        if (rc < 0) {
            fail("cannot open the socket");
            return rc;
        }
    }

    /* Name lookup blocks, and it runs after the clock above was started. A
     * slow resolver would otherwise reach the first poll already out of time
     * and be reported as a peer that never spoke. */
    g.moved_ms = knot_time_mono_ms();
    return KNOT_NET_STARTED;
}

size_t knot_net_last_error(char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;

    if (g.err_len == 0) {
        out[0] = '\0';
        return 0;
    }

    size_t n = g.err_len < cap - 1 ? g.err_len : cap - 1;

    memcpy(out, g.err, n);
    out[n] = '\0';
    return n;
}

int knot_net_post(const char *url, const char *auth, const char *body_type,
                  knot_source_t src, void *ctx, const knot_net_sink_t *sink)
{
    return knot_net_post_wait(url, auth, body_type, src, ctx, sink, 0);
}

int knot_net_post_wait(const char *url, const char *auth, const char *body_type,
                       knot_source_t src, void *ctx, const knot_net_sink_t *sink,
                       uint32_t wait_ms)
{
    return knot_net_post_len(url, auth, body_type, 0, src, ctx, sink, wait_ms);
}

int knot_net_post_len(const char *url, const char *auth, const char *body_type,
                      size_t body_len, knot_source_t src, void *ctx,
                      const knot_net_sink_t *sink, uint32_t wait_ms)
{
    if (open_request()) {
        /* A turn is what a person is waiting for, so it outranks a lookup
         * nobody asked for: the fetch is told it lost the wire and retries
         * later. Another turn, on the other hand, is a failure to report. */
        if (!g.borrowed) {
            knot_log(KNOT_LOG_WARN, "net: a request is already open");
            return KNOT_NET_BUSY;
        }
        knot_net_cancel();
    }

    g.fetch = false;
    g.borrowed = false;
    return start(url, auth, body_type, body_len, src, ctx, sink, wait_ms);
}

int knot_net_get_wait(const char *url, const char *auth, bool owned,
                     const knot_net_sink_t *sink, uint32_t wait_ms)
{
    if (open_request()) {
        /* An owned fetch is what the caller's step is blocked on, so nothing
         * else may finish first - but a background lookup already running is
         * exactly what it may take the wire from. */
        if (!owned || !g.borrowed)
            return KNOT_NET_BUSY;
        knot_net_cancel();
    }

    g.fetch = true;
    g.borrowed = !owned;
    return start(url, auth, NULL, 0, NULL, NULL, sink, wait_ms);
}

int knot_net_get(const char *url, const char *auth, bool owned,
                 const knot_net_sink_t *sink)
{
    return knot_net_get_wait(url, auth, owned, sink, 0);
}

/* ---- a channel of the caller's own ---- */

/* What a channel starts from is the request's own state minus the parts only a
 * request has: no sink, no source, no framing. Dialing while the wire carries
 * something is a tool that forgot to hang up, and it is worth the log line
 * because the value alone reads like a busy network. */
int knot_net_dial(const char *host, uint16_t port, bool tls)
{
    if (!host || !host[0] || port == 0 || strlen(host) >= sizeof g.host)
        return KNOT_NET_BAD_URL;

    if (open_request()) {
        knot_log(KNOT_LOG_WARN, "net: the wire is already carrying a request");
        return KNOT_NET_BUSY;
    }

    g.sink.on_delta = NULL;
    g.sink.on_done = NULL;
    g.sink.user = NULL;
    g.sink.refusals = false;
    g.src = NULL;
    g.src_ctx = NULL;
    g.reported = false;
    g.oversize = false;
    g.tls = tls;
    g.tls_ready = false;
    g.raw = true;
    g.fetch = false;
    g.borrowed = false;
    g.hs_heap = 0;
    g.rx_len = g.rx_pos = 0;
    g.hdr_len = 0;
    g.tx_len = g.tx_pos = 0;
    g.status = 0;
    g.chunked = false;
    g.content = -1;
    g.got = 0;
    g.err_len = 0;
    g.err[0] = '\0';
    g.moved_ms = knot_time_mono_ms();

    snprintf(g.host, sizeof g.host, "%s", host);
    g.port = (int)port;

    /* The same rule a request follows: a certificate needs a date to be judged
     * against, and a board with no fix says so instead of failing inside the
     * handshake where only the peer's silence is visible. */
    if (g.tls) {
        int64_t now;

        if (!knot_time_epoch(&now)) {
            g.raw = false;
            knot_log(KNOT_LOG_ERROR, "tls: no clock: a certificate cannot be judged");
            return KNOT_NET_NO_CLOCK;
        }
    }

    int rc = open_socket();

    if (rc < 0) {
        fail("cannot open the socket");
        return rc;
    }

    g.moved_ms = knot_time_mono_ms();
    return KNOT_NET_STARTED;
}

int knot_net_starttls(void)
{
    if (g.phase != NET_RAW)
        return KNOT_NET_BUSY;
    if (g.tls)
        return 0;

    int64_t now;

    if (!knot_time_epoch(&now)) {
        knot_log(KNOT_LOG_ERROR, "tls: no clock: a certificate cannot be judged");
        return KNOT_NET_NO_CLOCK;
    }

    /* The socket does not move: the handshake runs over the one already open,
     * which is the whole of what STARTTLS is. The phase is the change. */
    g.tls = true;
    g.tls_ready = false;
    g.hs_heap = 0;
    g.phase = NET_HANDSHAKE;
    return 0;
}

long knot_net_write(const char *buf, size_t len)
{
    if (g.phase == NET_DONE && g.raw)
        return -1;
    if (g.phase != NET_RAW || !buf || len == 0)
        return 0;

    int n = push((const unsigned char *)buf, len);

    if (retry_later(n))
        return 0;
    if (n <= 0) {
        fail("the channel ended while writing");
        return -1;
    }

    knot_board_heap_low("send");
    return n;
}

long knot_net_read(char *buf, size_t cap)
{
    if (g.phase == NET_DONE && g.raw)
        return -1;
    if (g.phase != NET_RAW || !buf || cap == 0)
        return 0;

    int n = pull(&g.fd, (unsigned char *)buf, cap);

    if (retry_later(n))
        return 0;
    if (n > 0)
        return n;

    /* A close and a reset are the same news: nothing more is coming, and the
     * caller has already had every byte the peer sent. This is the end of a
     * conversation, not a fault in the transport, so it is not logged as one. */
    if (n != 0 && n != MBEDTLS_ERR_NET_CONN_RESET)
        knot_log(KNOT_LOG_ERROR, "net: channel read: -0x%04x", (unsigned)-n);

    finish(-1);
    return -1;
}

void knot_net_hangup(void)
{
    if (!g.raw)
        return;

    if (g.phase == NET_CONNECT || g.phase == NET_HANDSHAKE || g.phase == NET_RAW)
        finish(-1);

    g.phase = NET_CLOSED;
    g.reported = false;
    g.raw = false;
}

long knot_net_poll(void)
{
    g.delivered = 0;

    unsigned wait = (g.phase == NET_RECV_HEAD) ? g.think_ms : STALL_MS;

    if (open_request() && knot_time_mono_ms() - g.moved_ms > wait) {
        knot_log(KNOT_LOG_WARN, "net: nothing on the wire for %u s", wait / 1000u);
        finish(KNOT_NET_END_STALL);
        return 0;
    }

    switch (g.phase) {
    case NET_CONNECT: {
        int rc = connected();

        if (rc < 0) {
            fail("no connection");
            return 0;
        }
        if (rc == 0)
            return 0;
        break;
    }

    case NET_HANDSHAKE: {
        if (g.tls && !g.tls_ready) {
            int built = start_tls();

            if (built == KNOT_NET_END_NO_ROOM) {
                no_room("tls session");
                return 0;
            }
            if (built != 0) {
                fail("tls setup failed");
                return 0;
            }
        }

        /* The reading is taken once, before the first byte of the handshake: the
         * state machine comes back here on every WANT_READ, and a value taken on
         * the way in of a resumed call would describe the middle of the handshake
         * rather than what it started with. */
        if (g.hs_heap == 0) {
            g.hs_heap = (unsigned)esp_get_free_heap_size();
            g.hs_ms = knot_time_mono_ms();
        }

        int rc = g.tls ? mbedtls_ssl_handshake(&g.ssl) : 0;

        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE)
            return 0;

        /* A handshake is the deepest this board ever goes: the peer's chain is
         * parsed and verified while the record buffers stand. It is checked here
         * rather than around the whole request because it is the phase that sets
         * the floor, and naming it is the difference between "the board ran short"
         * and "the handshake did". */
        knot_board_heap_low("handshake");

        /* How deep, and how much came back: a handshake that starts at 34 KB
         * free and ends at 34 KB still tells nothing about the floor it walked
         * over, and the floor is what the next handshake has to fit inside. */
        if (rc == 0 && g.tls && g.hs_heap) {
            multi_heap_info_t info;
            multi_heap_info_t internal;

            heap_caps_get_info(&info, MALLOC_CAP_8BIT);
            heap_caps_get_info(&internal, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            knot_log(KNOT_LOG_INFO,
                     "handshake: %u ms, %u B free, was %u, low %u, %u B largest; "
                     "internal %u B free, low %u, %u B largest",
                     (unsigned)(knot_time_mono_ms() - g.hs_ms),
                     (unsigned)info.total_free_bytes, g.hs_heap,
                     (unsigned)esp_get_minimum_free_heap_size(),
                     (unsigned)info.largest_free_block,
                     (unsigned)internal.total_free_bytes,
                     (unsigned)heap_caps_get_minimum_free_size(
                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                     (unsigned)internal.largest_free_block);
            g.hs_heap = 0;
        }

        /* Keep this handshake's session so the next request resumes it instead
         * of paying the full handshake again. A resumed session the peer drops
         * costs a full one next time, which is the case the peer-certificate
         * room is kept for. */
        if (rc == 0 && g.tls) {
            mbedtls_ssl_session_free(&g.session);
            g.session_have = false;
            if (mbedtls_ssl_get_session(&g.ssl, &g.session) == 0) {
                snprintf(g.session_host, sizeof g.session_host, "%s", g.host);
                g.session_have = true;
            }
        }

        if (rc != 0) {
            /* An allocation is the one handshake failure that is this board's
             * own, and it is worth its own words: the peer never said anything. */
            if (rc == MBEDTLS_ERR_SSL_ALLOC_FAILED) {
                no_room("handshake");
                return 0;
            }
            multi_heap_info_t info;

            heap_caps_get_info(&info, MALLOC_CAP_8BIT);
            knot_log(KNOT_LOG_ERROR, "handshake: -0x%04x, heap %u B free, %u B largest",
                     (unsigned)-rc, (unsigned)info.total_free_bytes,
                     (unsigned)info.largest_free_block);
            fail("handshake failed");
            return 0;
        }

        /* The verify of a 4096-bit chain runs in this call, after the last
         * record and before we get back here. That time is this task blocked,
         * not the peer gone quiet: the send that follows starts its own minute. */
        g.moved_ms = knot_time_mono_ms();
        g.phase = g.raw ? NET_RAW : NET_SEND_HEAD;
        break;
    }

    case NET_SEND_HEAD: {
        int rc = flush_tx();

        if (rc < 0) {
            fail("request head not sent");
            return 0;
        }
        if (rc == 0)
            return 0;

        g.tx_len = g.tx_pos = 0;
        /* A GET announces no body, so it must not send one either: the chunked
         * terminator would reach the server as a request body it never asked
         * for. */
        g.phase = g.fetch ? NET_RECV_HEAD : NET_SEND_BODY;
        break;
    }

    case NET_SEND_BODY: {
        /* A step is not free - the panel, the audio and the radio all take
         * their turn in it - so one 512-byte record per step makes a prompt wait
         * for every step of its length. This step keeps filling until the socket
         * says it is full, bounded so a turn cannot hold the loop here. */
        for (unsigned i = 0; i < BODY_SLICES_PER_STEP; i++) {
            if (g.tx_pos < g.tx_len) {
                int rc = flush_tx();

                if (rc < 0) {
                    fail("request body not sent");
                    return 0;
                }
                if (rc == 0)
                    break;              /* the socket's buffer is full for now */
                continue;               /* that slice is out; take the next */
            }

            if (!g.tx_chunked) {
                size_t left = g.tx_body_len - g.tx_sent;

                if (left == 0) {
                    g.phase = NET_SEND_END;
                    break;
                }

                size_t want = left < sizeof g.tx ? left : sizeof g.tx;
                size_t got = g.src ? g.src(g.src_ctx, g.tx, want) : 0;

                if (got == 0) {
                    fail("request body cut short");
                    return 0;
                }

                g.tx_sent += got;
                g.tx_len = got;
                g.tx_pos = 0;
                continue;
            }

            /* The source is pulled in slices, and its length line is written in
             * front of each one. */
            size_t want = g.src ? g.src(g.src_ctx, g.tx + 8, sizeof g.tx - 16) : 0;

            if (want == 0) {
                g.phase = NET_SEND_END;
                break;
            }

            int n = snprintf(g.tx, 8, "%zx\r\n", want);

            /* The payload was pulled past the length line, which is not always
             * the same width: close the gap before the framing goes out. */
            memmove(g.tx + n, g.tx + 8, want);
            memcpy(g.tx + n + want, "\r\n", 2);
            g.tx_len = (size_t)n + want + 2;
            g.tx_pos = 0;
        }
        break;
    }

    case NET_SEND_END: {
        if (!g.tx_chunked) {
            g.phase = NET_RECV_HEAD;
            break;
        }

        memcpy(g.tx, "0\r\n\r\n", 5);
        g.tx_len = 5;
        g.tx_pos = 0;

        int rc = flush_tx();

        if (rc < 0) {
            fail("end of body not sent");
            return 0;
        }
        if (rc == 0)
            return g.delivered;

        knot_log(KNOT_LOG_INFO, "net: request body sent, waiting for the head");
        g.phase = NET_RECV_HEAD;
        break;
    }

    case NET_RAW:
        /* Nothing to move. The connect and the handshake above are this file's;
         * the next byte is the caller's. The stall clock keeps running, so a
         * peer that never speaks ends the channel the way it ends a request. */
        break;

    case NET_RECV_HEAD: {
        int rc = read_head();

        if (rc < 0) {
            fail(g.oversize ? "record larger than the input buffer"
                            : "no usable response head");
            return 0;
        }
        break;
    }

    case NET_RECV_BODY: {
        if (g.chunked ? body_chunked() : body_plain()) {
            finish(g.status);
            break;
        }

        if (g.rx_pos >= g.rx_len && fill_rx() < 0) {
            /* EOF is a complete body only for an unchunked response. A chunked
             * body is complete only after its zero-length terminal chunk. */
            if (g.oversize)
                fail("record larger than the input buffer");
            else if (!g.chunked && (g.content < 0 || g.got >= g.content))
                finish(g.status);
            else
                fail("body cut short");
        }
        break;
    }

    default:
        break;
    }

    return g.delivered;
}

void knot_net_cancel(void)
{
    if (g.phase == NET_CLOSED)
        return;

    finish(-1);
    g.phase = NET_CLOSED;
    g.reported = false;
    g.raw = false;
}

/* The connect and the handshake are neither direction: not a byte of what the
 * person asked for has left the board yet. A borrowed fetch is the board's own
 * errand and is not reported: a panel that blinked while nothing a person asked
 * for was in flight would make the word mean nothing. */
knot_net_flow_t knot_net_flow(void)
{
    if (g.borrowed)
        return KNOT_NET_IDLE;

    switch (g.phase) {
    case NET_SEND_HEAD:
    case NET_SEND_BODY:
    case NET_SEND_END:
        return KNOT_NET_SENDING;
    case NET_RECV_HEAD:
    case NET_RECV_BODY:
        return KNOT_NET_RECEIVING;
    default:
        return KNOT_NET_IDLE;
    }
}
