#ifndef KNOT_WS_H
#define KNOT_WS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One WebSocket connection, for a service that answers on a socket instead of
 * a request.
 *
 * The platform owns the socket, its handshake and its frames; this is the two
 * verbs a module needs and nothing else. `knot_ws_open` starts a connection and
 * returns: the platform's own task finishes the handshake, so the loop is never
 * parked on a network. `knot_ws_recv` is the loop's side and never blocks - it
 * hands back one whole text message, says there is none yet, or says the
 * connection has ended. A message that does not fit `cap` is truncated and
 * marked cut, because half a message is not a message.
 *
 * `knot_ws_send_text` hands one message to the platform. It may wait for the
 * transport to take it, bounded by the platform's own write timeout; a caller
 * that sends one piece per loop step keeps that wait to one piece.
 *
 * Only one connection is open at a time. The platform's close is safe to call
 * after a failed open and after a connection that already ended.
 */

/* One JSON service event. A board with external RAM may raise KNOT_WS_RX_MAX;
 * a message past the store is cut and marked rather than parsed as a prefix. */
#define KNOT_WS_MESSAGE_MAX 8192u

/* `authorization` is the header value (`Bearer …`), or NULL / "" when the
 * service takes none. The platform sends it on the upgrade. */
bool knot_ws_open(const char *url, const char *authorization);

/* One function, called on the socket task at the moment the handshake has
 * succeeded, before that task blocks to read the server's greeting. The task
 * already holds the lock a send from the loop would wait for, and the lock is
 * recursive, so a send made here leaves while the greeting is still unread.
 * NULL clears it. Close clears it too. Open keeps a hook installed for the
 * connection it is starting: its first step closes the previous socket, and
 * that close must not drop the hook that belongs to the new one. */
void knot_ws_on_connect(void (*fn)(void));

/* One text message. False when it was not written: the socket task may still
 * be reading, or the connection has already dropped. A drop is also visible
 * as `knot_ws_connected` going false. */
bool knot_ws_send_text(const char *text, size_t len);

/* One binary message, used for header-free PCM audio. */
bool knot_ws_send_binary(const uint8_t *data, size_t len);

/* 1: one message in `out` (NUL-terminated, whole characters not promised), 0:
 * none yet, -1: the connection ended and nothing is queued. `cut` says the
 * message was longer than `cap`. A binary frame is still returned here; the
 * caller that has to tell text from PCM uses `knot_ws_recv_ex`. */
int  knot_ws_recv(char *out, size_t cap, size_t *len, bool *cut);

/* The same read. `binary` is set when the frame is binary (PCM) rather than
 * text. NULL `binary` still returns the frame. */
int  knot_ws_recv_ex(char *out, size_t cap, size_t *len, bool *cut, bool *binary);

bool knot_ws_connected(void);

/* The connection ended in error rather than being closed by this side. */
bool knot_ws_failed(void);

/* The last handshake or socket error, or "" when there is none. The text
 * stays until the next open. */
const char *knot_ws_fault(void);

/* Frames that arrived whole and found every slot of their size taken. Zero on
 * every open, and not reset by a close: a reader asks after the stream has
 * ended what it lost.
 *
 * This port holds only what the loop has not picked up yet, so a count above
 * zero is the loop being late - not the service being fast. Each dropped frame
 * is a slice the speaker will never be asked to play. */
uint32_t knot_ws_dropped(void);

void knot_ws_close(void);

#endif
