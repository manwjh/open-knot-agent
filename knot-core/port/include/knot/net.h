#ifndef KNOT_NET_H
#define KNOT_NET_H

#include "knot/fail.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Fill up to cap bytes; return how many, 0 when done. */
typedef size_t (*knot_source_t)(void *ctx, char *out, size_t cap);

/* The widest URL the transport can carry: a host it can name, a port it can
 * send as a number, and a path that fits the request line. A setting is judged
 * against these, so a URL that is accepted is one that can become a request. */
#define KNOT_NET_URL_HOST_MAX 63u
#define KNOT_NET_URL_PORT_MAX 65535u
#define KNOT_NET_URL_PATH_MAX 159u

typedef struct {
    void (*on_delta)(const char *bytes, size_t len, void *user);
    void (*on_done)(int status, void *user);
    void *user;
    /* A turn must never see a refusal body as if the model had said it, so one
     * is kept out of `on_delta` by default. A caller that is filing the answer
     * rather than reading it wants the whole thing, refusal included. */
    bool refusals;
} knot_net_sink_t;

/* Why a request did not start. A turn that fails has to say which of these it
 * was: "the request did not start" is the one message nobody can act on, and a
 * board whose clock has no fix is a different problem from one with no address. */
enum {
    KNOT_NET_STARTED  = 0,
    KNOT_NET_BUSY     = -1,   /* a request is already open */
    KNOT_NET_NO_CLOCK = -2,   /* a certificate cannot be judged against 1970 */
    KNOT_NET_NO_LINK  = -3,   /* the board itself has no address to send from */
    KNOT_NET_BAD_URL  = -4,   /* the setting will never become a request */
    KNOT_NET_NO_SOCKET= -5,   /* the socket itself refused */
    KNOT_NET_NO_ROUTE = -6    /* the board has an address; this host does not
                               * resolve or accept a connection. A wrong endpoint
                               * sends a person to check Wi-Fi, so the two are
                               * kept apart */
};

/* A request that starts and then ends with no answer reports one of these
 * through `on_done`, where an HTTP status would otherwise stand. Both arrive as
 * negative numbers, and telling them apart is the point: a peer that hung up is
 * waited out, a board that could not hold one handshake is a board to free
 * something on. */
#define KNOT_NET_END_EARLY   (-1)  /* the network or the peer ended it */
#define KNOT_NET_END_NO_ROOM (-2)  /* this heap could not hold one handshake */
#define KNOT_NET_END_STALL   (-3)  /* the peer stopped answering mid-request */

/* Start a request, returning KNOT_NET_STARTED or one of the reasons above.
 * Deltas arrive while knot_net_poll() is called. */
int  knot_net_post(const char *url, const char *auth, const char *body_type,
                   knot_source_t src, void *src_ctx, const knot_net_sink_t *sink);

/* The same request with its own patience for the first response byte. A tool
 * inside a turn has a deadline above it, so a look cannot borrow the model's
 * four-minute wait: the tool would be marked late while the request stayed open
 * and held the wire. `wait_ms` 0 means `llm.wait`. */
int  knot_net_post_wait(const char *url, const char *auth, const char *body_type,
                        knot_source_t src, void *src_ctx,
                        const knot_net_sink_t *sink, uint32_t wait_ms);

/* The same POST with a known body length. A body that has one is sent with
 * `Content-Length`, not chunked framing: an ordinary JSON client sends the
 * former, and a site that parses one form and not the other answers
 * 500/internal to the one it does not expect. `body_len` 0 keeps chunked. */
int  knot_net_post_len(const char *url, const char *auth, const char *body_type,
                       size_t body_len, knot_source_t src, void *src_ctx,
                       const knot_net_sink_t *sink, uint32_t wait_ms);

/* Fetch a resource with no body, carrying `auth` verbatim when it is set.
 *
 * `owned` says who is waiting on the answer. An owned fetch is what the caller's
 * step is blocked on, so a second request is the failure to report; an unowned
 * one yields the wire to a turn, learns it lost through `on_done(-1)`, and is
 * asked again later - which is what a background lookup wants and a tool does
 * not. */
int  knot_net_get(const char *url, const char *auth, bool owned,
                  const knot_net_sink_t *sink);

/* The same GET with its own patience for the first response byte. A tool that
 * has a twenty-second silence bound must not inherit the model's four-minute
 * one; a feed that never sends a head otherwise holds the wire long after the
 * tool's own clock says the host is gone. */
int  knot_net_get_wait(const char *url, const char *auth, bool owned,
                       const knot_net_sink_t *sink, uint32_t wait_ms);

/* ---- a channel of the caller's own ----
 *
 * Everything above speaks HTTP, and the transport is shaped for it: a request
 * head to write, a response head to read, a body in chunks. A protocol the board
 * speaks itself is not that shape - a line out, a line back, in an order only
 * the caller knows, and on some of them the peer speaks first. Folding that into
 * a POST would mean sending a head the peer never asked for and parsing a head
 * that is not there.
 *
 * So the same socket and the same one TLS session take a second mode: dial a
 * host and a port, write bytes, read bytes. What it keeps is everything that was
 * expensive - the session built once at boot, the resolver's memory, the stall
 * clock that ends a peer which stops answering - and what it drops is the shape,
 * which was never the transport's to own.
 *
 * It is still one wire. A request and a channel cannot be open at the same time
 * (`knot_net_dial` answers KNOT_NET_BUSY), the loop keeps calling
 * `knot_net_poll` to move the connect and the handshake, and a channel that goes
 * quiet ends on the same clock a request does. */

/* Dial `host:port`. `tls` is the peer that speaks TLS from its first byte, as
 * 465 does; a peer that wants STARTTLS is dialled plain and upgraded once it has
 * agreed. Answers KNOT_NET_STARTED or one of the reasons above, and
 * `KNOT_NET_BAD_URL` for a host that will not fit a name. The channel is up when
 * a poll has finished the connect and the handshake: a caller learns that from
 * its first write succeeding, and waits by being polled again. */
int  knot_net_dial(const char *host, uint16_t port, bool tls);

/* Upgrade the open channel in place, after the peer has said it accepts one.
 * The session is the one built at boot; the certificate is judged against the
 * host the channel was dialled to, never against a name the peer chose. Answers
 * 0, or the reason it could not start - the same reasons a dial gives. */
int  knot_net_starttls(void);

/* Bytes written, out of the channel the caller dialled. A positive number is a
 * transfer, 0 is "the socket took none this step", and -1 is a channel that is
 * gone. Retrying on 0 is what lets a protocol be a state machine rather than a
 * call that blocks. */
long knot_net_write(const char *buf, size_t len);

/* Bytes read, the same three answers. -1 is the peer gone or the channel
 * closed, which is a fact about the conversation and not an error to retry. */
long knot_net_read(char *buf, size_t cap);

/* Close it, and give the wire back. Safe before the first byte, after a failed
 * dial, and after a channel that already ended. */
void knot_net_hangup(void);

/* Advance the transfer. Bytes moved, 0 while idle, -1 on error. A channel of the
 * caller's own is advanced by this too: the connect and the handshake are the
 * poll's, and the protocol above it is the caller's, byte for byte. */
long knot_net_poll(void);

/* Which way the wire is carrying a request somebody is waiting on. A request is
 * two halves that mean opposite things to a reader - the prompt going up, the
 * answer coming down - and only the transport knows when the first ends and the
 * second begins. Idle is everything else: no request, one still negotiating its
 * connection, one that has ended, and a background fetch nobody is waiting on. */
typedef enum {
    KNOT_NET_IDLE,
    KNOT_NET_SENDING,     /* a request body going out */
    KNOT_NET_RECEIVING    /* an answer coming in */
} knot_net_flow_t;

knot_net_flow_t knot_net_flow(void);

/* The completed response's Content-Type, or NULL when it was absent. */
const char *knot_net_content_type(void);

void knot_net_cancel(void);

/* Take the record buffers while the heap is still one piece. Called at boot,
 * because a session built on demand asks for its largest runs at whatever
 * moment the request lands, and by then the card and the audio path have cut
 * the heap up. Idempotent; 0 once the session is built. */
int knot_net_init(void);

/* Whether a turn could start a request at all, asked before it builds a prompt.
 * NULL when it could; otherwise the words for why not.
 *
 * `url` is the endpoint the turn will use, because only an `https` request needs
 * a handshake: a board pointed at a stub on the bench can talk to it with a heap
 * that could never hold one, and refusing that would break exactly the setup
 * someone uses to find out whether their key works.
 *
 * The session is built once at boot and nothing after that gives its buffers
 * back, so a board that could not build one will not build one later. A turn
 * that asks anyway assembles a whole prompt before finding out, and that prompt
 * is the attempt this question exists to save. */
const char *knot_net_block(const char *url);

/* Whether the board has an address to send from. A saved network and the `wifi`
 * rows are how it got one, not the question itself: a board joined through its
 * own network list is on the wire with no ssid in the settings table, and a turn
 * needs the address rather than the name of the network it came from. Asked
 * before a prompt is built, so a board with nowhere to send refuses in a word. */
bool knot_net_linked(void);

/* Snippet of the last HTTP error body (empty when none). For turn diagnostics. */
size_t knot_net_last_error(char *out, size_t cap);

/* One HTTP failure as the board can act on it: the kind the person is told about
 * and the sentence the log keeps. Returns false when the status and the body say
 * nothing beyond the generic case, leaving the caller its own default. */
bool knot_http_fail(int http_status, const char *body, knot_fail_t *kind,
                   const char **text);

#endif
