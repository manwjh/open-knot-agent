#ifndef KNOT_AGENTMAIL_H
#define KNOT_AGENTMAIL_H

#include "knot/tool.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One message out, over the channel the board dials itself.
 *
 * SMTP is a conversation rather than a request: the peer speaks first, every
 * step is a line with a code, and the order is the protocol. It runs here rather
 * than in the transport for that reason - the transport carries bytes, and this
 * file is the order they go in.
 *
 * What goes on the wire is text/plain, UTF-8, base64, with an optional
 * attachment read from the volume as it is sent. Base64 is not only for the
 * attachment: a body that went up as 8-bit would put whatever a person typed
 * into the DATA command, and a line beginning with a dot is the one line SMTP
 * reads as its own end. Base64 has no dot in its alphabet, so the encoding
 * removes the case rather than escaping it - and that is the reason it is the
 * only body encoding here. A part added later that goes up as 8-bit text would
 * have to stuff a leading dot, and this paragraph is where that starts.
 *
 * One send at a time, like every other use of the wire. A caller that starts a
 * second while one runs gets the first one's state back as a refusal.
 */

/* A reply line is 512 bytes by the standard and every server this board has met
 * stays inside a third of that. The head is the headers and the MIME preamble,
 * never the body, because internal RAM is the one thing this board cannot grow:
 * the text is encoded straight out of the caller's bytes and the attachment
 * straight off the volume. The text cap is the tool's, not the module's, and the
 * attachment cap is what keeps a 30-second tool deadline reachable on a card
 * that reads at about 100 KB/s. */
#define KNOT_AGENTMAIL_LINE_MAX   320u
#define KNOT_AGENTMAIL_HEAD_MAX  1792u
#define KNOT_AGENTMAIL_TEXT_MAX  1024u
#define KNOT_AGENTMAIL_ATTACH_MAX (512u * 1024u)

typedef struct {
    const char *host;     /* the server's name */
    uint16_t port;
    const char *user;     /* the account; the From when `from` is NULL */
    const char *pass;
    const char *from;     /* NULL: use `user` */
    const char *to;
    const char *subject;
    const char *body;
    const char *attach;   /* a volume path, or NULL */
    /* Implicit TLS from the first byte, as 465 does. */
    bool tls;
    /* Upgrade after the greeting, as 587 does. Ignored when `tls` is set. */
    bool starttls;
} knot_agentmail_msg_t;

/* The reading side: the same account, read with IMAP as the AgentMail standard
 * spells it. `want` is how many of the newest messages the answer names (0 takes
 * the default, five). The messages stay on the server - the answer is a listing,
 * and a board that copies a person's mail onto its flash is a board that has to
 * keep it. */
typedef struct {
    const char *host;
    uint16_t port;        /* 993 is IMAP over TLS; 143 is the one plain port */
    const char *user;
    const char *pass;
    uint8_t want;
} knot_agentmail_inbox_t;

knot_tool_rc_t knot_agentmail_inbox_start(const knot_agentmail_inbox_t *in);

/* One message, fetched whole onto the volume: `seq` is the number the listing
 * named. The raw message lands at `inbox/agentmail-<time>-<seq>.eml`, and when it is
 * one plain part the decoded text lands beside it. The answer names both. */
knot_tool_rc_t knot_agentmail_read_start(const knot_agentmail_inbox_t *in, unsigned seq);

/* What the read has to say: the message, and the files it left. */
const char *knot_agentmail_read_result(void);

/* What the listing has to say: one line per message, newest first. Empty before
 * the first read and while one runs. */
const char *knot_agentmail_inbox_result(void);

/* Dial and begin. `KNOT_TOOL_RUNNING` while it runs, `KNOT_TOOL_FAILED` with the
 * reason already in `knot_agentmail_result` when it cannot start. The strings in `m`
 * are read for the whole send: they are the caller's, not copies. */
knot_tool_rc_t knot_agentmail_start(const knot_agentmail_msg_t *m);

/* One step of the conversation. `KNOT_TOOL_RUNNING` until the server has taken
 * the message or said why not. */
knot_tool_rc_t knot_agentmail_poll(void);

/* What the last send has to say: one line, for the call's result. Empty before
 * the first send and while one runs. */
const char *knot_agentmail_result(void);

/* Close the wire without an answer, for a caller that gives up. Safe when
 * nothing runs. */
void knot_agentmail_cancel(void);

#endif
