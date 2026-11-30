#include "agentmail/agentmail.h"

#include "knot/board_config.h"
#include "knot/log.h"
#include "knot/net.h"
#include "knot/store.h"
#include "knot/time.h"
#include "settings/schema.h"

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* The conversation, one line at a time.
 *
 * SMTP's order is the protocol: the peer speaks first, every answer is a line
 * with a code, and a step that has not been answered is a step that has not
 * happened. That is written here as a step and the code it takes rather than as
 * a call that blocks, because the loop has to keep stepping while a server
 * thinks.
 *
 * Nothing is composed until the send starts, and nothing is composed twice: the
 * head is built once into `head`, the text with it, and the attachment is read
 * from the volume as the socket takes it, so a 500 KB photo never sits in RAM
 * beside the message that carries it.
 */

/* Twenty-five seconds, under the tool deadline the loop enforces: a send that
 * hits this gives its own words back instead of being cut off mid-sentence by
 * the layer above.
 *
 * A send asked for in the seconds after a boot arrives before the radio has an
 * address, which is the normal case for a person who presses send and for a
 * cable call. Failing then would be reporting the board's boot as a network
 * fault, so the first step waits for the link - bounded, because a board that
 * cannot join must still answer. */
#define DEADLINE_MS 24000u
/* Under the cable's own twenty-five seconds: a person who opens the port resets
 * the board, and the radio takes about that long to have an address again. */
#define LINK_WAIT_MS 20000u

/* The message's pieces, in the order they go up. The text is encoded straight
 * out of the caller's buffer rather than into the head: that is what keeps this
 * module's own memory down to the headers a message needs. */
enum {
    P_HEAD = 0,
    P_TEXT,
    P_ATTACH_HEAD,
    P_ATTACH,
    P_TAIL,
    P_END
};

enum {
    S_IDLE = 0,
    S_DIAL,         /* waiting for the board to have an address, then dialling */
    S_GREET,        /* the peer speaks first */
    S_EHLO,
    S_STARTTLS,
    S_AUTH,
    S_AUTH_USER,
    S_AUTH_PASS,
    S_MAIL,
    S_RCPT,
    S_DATA,
    S_BODY,
    S_DOT,
    S_DONE,
    /* The reading side: IMAP, a tagged dialogue. Numbers past the sending steps
     * so neither dialogue depends on the other's arithmetic. */
    S_IMAP_DIAL = 40,
    S_IMAP_GREET,
    S_IMAP_LOGIN,
    S_IMAP_EXAMINE,
    S_IMAP_FETCH,
    S_IMAP_QUIT,
    S_IMAP_DONE
};

enum { VERB_SEND = 0, VERB_INBOX };

/* Inside a multipart body: between parts, in a part's headers, in its body, or
 * past the closing delimiter. */
enum { PART_NONE = 0, PART_HEAD, PART_BODY, PART_END };

/* How many messages a listing may name, and how much the answer may hold: the
 * answer is one page of a turn, and a mailbox is not the place to spend it. */
#define INBOX_KEEP 8u
#define INBOX_ANS  1200u

typedef struct {
    uint8_t rem[3];
    uint8_t rem_len;
    uint16_t col;
} b64_t;

static struct {
    knot_agentmail_msg_t msg;

    uint8_t step;
    bool await;              /* a reply is the next thing to happen */
    bool secure;             /* the channel is encrypted */
    bool failed;
    uint32_t started;        /* mono ms, for the deadline */

    char out[520];
    size_t out_len;
    size_t out_pos;

    char line[KNOT_AGENTMAIL_LINE_MAX];
    size_t line_len;
    /* Bytes already read and not yet handed back as lines. A TCP segment carries
     * whatever the peer had ready: a LIST reply arrives as its status line and
     * the whole block in one read, and a reader that returned the first line and
     * dropped the rest would wait out the deadline for a block it already had. */
    char rx[520];
    size_t rx_len;
    size_t rx_pos;
    char code[4];
    char last[KNOT_AGENTMAIL_LINE_MAX];
    bool multi;

    char head[KNOT_AGENTMAIL_HEAD_MAX];
    size_t head_len;
    size_t head_pos;
    uint8_t part;            /* which piece of the message is going out */
    size_t text_at;          /* how much of the body has been encoded */
    b64_t text_b64;
    char att_head[320];
    size_t att_head_len;
    size_t att_head_pos;
    char tail[64];
    size_t tail_len;
    size_t tail_pos;
    char boundary[48];
    char name[64];           /* the attachment's file name, sanitised */

    knot_file_t *att;
    long att_at;             /* how far into the attachment the send has read */
    b64_t att_b64;
    bool att_done;
    uint8_t att_in[192];

    size_t sent;             /* bytes handed to the transport, message and all */
    char result[192];

    /* The reading side: which of the two dialogues is running, the mailbox it
     * is reading, and the one page it will answer with. */
    uint8_t verb;
    uint8_t want;
    uint32_t next;           /* the sequence number being fetched, newest first */
    uint32_t exists;         /* messages the server named in INBOX */
    uint32_t cur_size;       /* RFC822.SIZE of the message being listed */
    char h_from[64];
    char h_subject[160];
    char h_date[40];
    uint8_t h_last;          /* which of the three a folded line continues */
    char ans[INBOX_ANS];
    size_t ans_len;
    /* IMAP's dialogue is tagged, and a FETCH's answer arrives as a literal: a
     * byte count, then the bytes. These track the command in flight and how
     * many of the literal's bytes are still to come. */
    uint8_t tag;
    uint32_t lit_remaining;

    /* One message on its way to the volume: the raw bytes and, when the message
     * is a single plain part, the decoded text beside them. */
    bool reading;            /* the verb is reading one message, not a listing */
    uint32_t rd_seq;
    char rd_eml[96];
    char rd_txt[96];
    char rd_ctype[64];
    char rd_cte[20];
    char rd_boundary[72];    /* a multipart body's delimiter, when there is one */
    size_t rd_boundary_len;
    bool rd_blank;           /* the previous line ended the headers */
    bool rd_plain;           /* the one body is text/plain */
    bool rd_base64;
    bool rd_qp;
    bool rd_soft;            /* a quoted-printable line continued */
    uint8_t rd_part;         /* multipart: where the pump is inside a part */
    bool rd_part_plain;
    bool rd_part_b64;
    bool rd_part_qp;
    bool rd_got_text;        /* the first text part is already in the .txt */
    size_t rd_raw;           /* bytes written to the .eml */
    size_t rd_text;          /* bytes written to the .txt */
    char rbuf[520];
    size_t rlen;
    char tbuf[520];
    size_t tlen;
} g KNOT_EXT_RAM_BSS;

/* ---- base64, wrapped at 76 columns ----
 *
 * The text body and the attachment take the same encoder, and neither may hand
 * the transport a line the other side has to join: a MIME part is lines of at
 * most 76 characters, and the CRLF here is the only line ending that goes on the
 * wire.
 */

static const char B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static size_t put(char *out, size_t cap, size_t n, char c)
{
    if (n < cap)
        out[n++] = c;

    return n;
}

static size_t trip(b64_t *s, uint8_t a, uint8_t b, uint8_t c, bool have_b,
                   bool have_c, char *out, size_t cap, size_t n)
{
    unsigned v = ((unsigned)a << 16) | ((unsigned)(have_b ? b : 0) << 8) |
                 (unsigned)(have_c ? c : 0);

    n = put(out, cap, n, B64[(v >> 18) & 63u]);
    n = put(out, cap, n, B64[(v >> 12) & 63u]);
    n = put(out, cap, n, have_b ? B64[(v >> 6) & 63u] : '=');
    n = put(out, cap, n, have_c ? B64[v & 63u] : '=');

    s->col = (uint16_t)(s->col + 4u);

    if (s->col >= 76u) {
        n = put(out, cap, n, '\r');
        n = put(out, cap, n, '\n');
        s->col = 0;
    }

    return n;
}

/* What is left of a group stays until the next call completes it, so a part is
 * encoded across calls with no byte of the source held twice. */
static size_t b64_feed(b64_t *s, const uint8_t *in, size_t len, char *out, size_t cap)
{
    size_t n = 0;

    for (size_t i = 0; i < len; i++) {
        s->rem[s->rem_len++] = in[i];

        if (s->rem_len < 3)
            continue;

        n = trip(s, s->rem[0], s->rem[1], s->rem[2], true, true, out, cap, n);
        s->rem_len = 0;
    }

    return n;
}

static size_t b64_finish(b64_t *s, char *out, size_t cap)
{
    size_t n = 0;

    if (s->rem_len == 1) {
        n = trip(s, s->rem[0], 0, 0, false, false, out, cap, n);
        s->rem_len = 0;
    } else if (s->rem_len == 2) {
        n = trip(s, s->rem[0], s->rem[1], 0, true, false, out, cap, n);
        s->rem_len = 0;
    }

    if (s->col) {
        n = put(out, cap, n, '\r');
        n = put(out, cap, n, '\n');
        s->col = 0;
    }

    return n;
}

/* A whole value in one go: a credential, a subject run, one line. It ends with
 * the CRLF the encoder writes after the last group. */
static size_t b64_line(const char *in, size_t len, char *out, size_t cap)
{
    b64_t s = { { 0, 0, 0 }, 0, 0 };
    size_t n = b64_feed(&s, (const uint8_t *)in, len, out, cap);

    return n + b64_finish(&s, out + n, cap > n ? cap - n : 0);
}

/* ---- the message's headers ---- */

/* A header is one line, and a field that carries a newline carries another
 * header: a subject typed as "hi\r\nBcc: everyone" would send a second message
 * from a board nobody asked. Every value that lands in a header goes through
 * this, and the length the header can take is what truncates it. */
static void clean(char *out, size_t cap, const char *in, size_t max)
{
    size_t n = 0;

    for (; in && *in && n < max && n + 1 < cap; in++) {
        if (*in == '\r' || *in == '\n')
            continue;

        out[n++] = *in;
    }

    out[n] = '\0';
}

static bool ascii_only(const char *s)
{
    for (; s && *s; s++) {
        if ((unsigned char)*s >= 0x80u)
            return false;
    }

    return true;
}

static size_t utf8_step(const char *s)
{
    unsigned char c = (unsigned char)*s;

    if (c < 0x80u)
        return 1;
    if ((c & 0xE0u) == 0xC0u)
        return 2;
    if ((c & 0xF0u) == 0xE0u)
        return 3;
    if ((c & 0xF8u) == 0xF0u)
        return 4;

    return 1;                   /* not a lead byte: pass it through */
}

/* A subject that is ASCII goes up as written; anything else goes up as encoded
 * words (RFC 2047), one per 45-byte run, cut on a character boundary so no
 * character arrives as two halves. Forty-five bytes is the widest that keeps a
 * word inside the 76-character line the encoding is specified against. */
static bool subject_header(char *out, size_t cap, const char *subj)
{
    size_t n = 0;

    if (ascii_only(subj)) {
        clean(out, cap, subj, cap - 1u);
        return true;
    }

    for (const char *at = subj; at && *at; ) {
        size_t take = 0;

        while (take < 45u && at[take]) {
            size_t step = utf8_step(at + take);

            if (take + step > 45u)
                break;
            take += step;
        }

        if (take == 0)
            return false;

        char enc[96];
        size_t len = b64_line(at, take, enc, sizeof enc - 2u);

        while (len > 0 && (enc[len - 1] == '\r' || enc[len - 1] == '\n'))
            len--;

        enc[len] = '\0';

        int wrote = snprintf(out + n, cap - n, "%s=?UTF-8?B?%s?=",
                             n ? " " : "", enc);

        if (wrote <= 0 || (size_t)wrote >= cap - n)
            return false;

        n += (size_t)wrote;
        at += take;
    }

    return true;
}

/* RFC 5322's date, in UTC. The board knows an offset for what it shows a
 * person; a message's date is not that - it is one instant, and +0000 is the
 * one spelling every reader agrees on. */
static void date_text(char *out, size_t cap, int64_t epoch)
{
    static const char *const DAY[] = { "Thu", "Fri", "Sat", "Sun", "Mon", "Tue", "Wed" };
    static const char *const MON[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };

    int64_t days = epoch / 86400;
    int64_t secs = epoch % 86400;

    if (secs < 0) {
        secs += 86400;
        days--;
    }

    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int year = (int)(yoe + (unsigned)era * 400u);
    unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    unsigned mp = (5u * doy + 2u) / 153u;
    unsigned day = doy - (153u * mp + 2u) / 5u + 1u;
    unsigned mon = mp < 10u ? mp + 3u : mp - 9u;

    if (mon <= 2u)
        year++;

    unsigned dow = (unsigned)(((days % 7) + 7) % 7);
    unsigned hh = (unsigned)(secs / 3600);
    unsigned mm = (unsigned)((secs % 3600) / 60);
    unsigned ss = (unsigned)(secs % 60);

    snprintf(out, cap, "%s, %02u %s %04d %02u:%02u:%02u +0000",
             DAY[dow], day, MON[mon - 1u], year, hh, mm, ss);
}

/* The recipient's domain, because that is the one the receiving server has in
 * front of it; an address with no domain leaves a name no one can mistake for a
 * real host. */
static void id_text(char *out, size_t cap, int64_t epoch, const char *addr)
{
    static unsigned seq;
    char domain[64] = "knot.invalid";
    const char *at = strrchr(addr ? addr : "", '@');

    if (at && at[1])
        clean(domain, sizeof domain, at + 1, 48);

    snprintf(out, cap, "knot.%08llx.%04x@%s",
             (unsigned long long)(epoch & 0xffffffff), seq++ & 0xffffu, domain);
}

/* One attachment's name, as a header may carry it: the file's own base name,
 * with anything a header cannot hold replaced rather than dropped, so a name
 * that arrives is a name that can be found again. */
static void attach_name(char *out, size_t cap, const char *path)
{
    const char *base = strrchr(path, '/');

    base = base ? base + 1 : path;

    size_t n = 0;

    for (; *base && n + 1 < cap; base++) {
        unsigned char c = (unsigned char)*base;

        out[n++] = (c > 0x20u && c < 0x7fu && c != '"' && c != '\\') ? (char)c : '_';
    }

    out[n] = '\0';

    if (n == 0)
        snprintf(out, cap, "attachment");
}

/* ---- composing, before the first command goes out ---- */

static bool attachment_open(void)
{
    const knot_agentmail_msg_t *m = &g.msg;

    if (!m->attach || !m->attach[0])
        return true;

    g.att = knot_file_open(m->attach);

    if (!g.att) {
        snprintf(g.result, sizeof g.result, "attach: %s cannot be opened", m->attach);
        return false;
    }

    g.att_at = 0;

    long size = knot_file_size(g.att);

    if (size <= 0) {
        snprintf(g.result, sizeof g.result, "attach: %s is empty", m->attach);
        return false;
    }

    /* The deadline is what this bounds: an attachment is read off the card at
     * about a hundred kilobytes a second while the same wire carries it. */
    if ((unsigned long)size > KNOT_AGENTMAIL_ATTACH_MAX) {
        snprintf(g.result, sizeof g.result, "attach: %s is larger than %u KB",
                 m->attach, (unsigned)(KNOT_AGENTMAIL_ATTACH_MAX / 1024u));
        return false;
    }

    attach_name(g.name, sizeof g.name, m->attach);
    return true;
}

/* One more piece of the head, with the room it needs checked once. */
static bool addf(const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(g.head + g.head_len, sizeof g.head - g.head_len, fmt, ap);
    va_end(ap);

    if (n <= 0 || (size_t)n >= sizeof g.head - g.head_len)
        return false;

    g.head_len += (size_t)n;
    return true;
}

static bool compose(void)
{
    const knot_agentmail_msg_t *m = &g.msg;
    char from[256];
    char to[256];
    char subj[KNOT_AGENTMAIL_LINE_MAX];
    char date[48];
    char id[96];
    char ctype[128];
    int64_t epoch;

    /* A message with no date is one most servers treat as suspect, and the
     * board's clock is also what names the boundary and the message id. */
    if (!knot_time_epoch(&epoch)) {
        snprintf(g.result, sizeof g.result, "no clock yet: a date and a message id need one");
        return false;
    }

    clean(from, sizeof from, m->from ? m->from : m->user, 200);
    clean(to, sizeof to, m->to, 200);

    if (!subject_header(subj, sizeof subj, m->subject)) {
        snprintf(g.result, sizeof g.result, "subject: that text is too long to encode");
        return false;
    }

    date_text(date, sizeof date, epoch);
    id_text(id, sizeof id, epoch, to);

    bool att = g.att != NULL;

    if (att) {
        snprintf(g.boundary, sizeof g.boundary, "knot-%08llx",
                 (unsigned long long)(epoch & 0xffffffff));
        snprintf(ctype, sizeof ctype, "multipart/mixed; boundary=\"%s\"", g.boundary);
    } else {
        snprintf(ctype, sizeof ctype, "text/plain; charset=UTF-8");
    }

    g.head_len = 0;

    if (!addf("From: %s\r\n"
              "To: %s\r\n"
              "Subject: %s\r\n"
              "Date: %s\r\n"
              "Message-ID: <%s>\r\n"
              "MIME-Version: 1.0\r\n"
              "Content-Type: %s\r\n",
              from, to, subj, date, id, ctype)) {
        snprintf(g.result, sizeof g.result, "the message head is longer than one page");
        return false;
    }

    if (att) {
        if (!addf("\r\n--%s\r\n"
                  "Content-Type: text/plain; charset=UTF-8\r\n"
                  "Content-Transfer-Encoding: base64\r\n\r\n", g.boundary)) {
            snprintf(g.result, sizeof g.result, "the message head is longer than one page");
            return false;
        }
    } else if (!addf("Content-Transfer-Encoding: base64\r\n\r\n")) {
        snprintf(g.result, sizeof g.result, "the message head is longer than one page");
        return false;
    }

    /* The attachment's head is its own piece, because it comes after the text
     * and the text is not in the head. */
    g.att_head[0] = '\0';

    if (att) {
        int wrote = snprintf(g.att_head, sizeof g.att_head,
                             "--%s\r\n"
                             "Content-Type: application/octet-stream; name=\"%s\"\r\n"
                             "Content-Transfer-Encoding: base64\r\n"
                             "Content-Disposition: attachment; filename=\"%s\"\r\n\r\n",
                             g.boundary, g.name, g.name);

        if (wrote <= 0 || (size_t)wrote >= sizeof g.att_head) {
            snprintf(g.result, sizeof g.result, "the attachment's head is longer than one page");
            return false;
        }

        snprintf(g.tail, sizeof g.tail, "--%s--\r\n", g.boundary);
    } else {
        g.tail[0] = '\0';
    }

    g.att_head_len = strlen(g.att_head);
    g.att_head_pos = 0;
    g.tail_len = strlen(g.tail);
    g.tail_pos = 0;
    g.head_pos = 0;
    g.part = P_HEAD;
    g.text_at = 0;
    g.text_b64 = (b64_t){ { 0, 0, 0 }, 0, 0 };
    return true;
}

/* The message as it goes out: the head once, then the attachment as the card
 * gives it, then the MIME close. Zero means the last byte has been handed over.
 * The loop is there because finishing an empty encoder writes nothing and the
 * tail still has to follow. */
static size_t payload(char *out, size_t cap)
{
    for (;;) {
        if (g.part == P_HEAD) {
            size_t n = g.head_len - g.head_pos;

            if (n > cap)
                n = cap;

            memcpy(out, g.head + g.head_pos, n);
            g.head_pos += n;

            if (g.head_pos >= g.head_len)
                g.part = P_TEXT;

            return n;
        }

        if (g.part == P_TEXT) {
            size_t len = strlen(g.msg.body);

            if (g.text_at < len) {
                size_t take = len - g.text_at;

                if (take > sizeof g.att_in)
                    take = sizeof g.att_in;

                /* The caller's bytes, read where they are: the text is never
                 * held as a second copy of itself. */
                size_t n = b64_feed(&g.text_b64,
                                    (const uint8_t *)g.msg.body + g.text_at, take,
                                    out, cap);

                g.text_at += take;

                /* A slice shorter than three bytes writes nothing and stays in
                 * the encoder's carry: that is not the end of the message, so
                 * the loop moves on to what follows rather than reporting it. */
                if (n > 0)
                    return n;

                continue;
            }

            g.part = g.att ? P_ATTACH_HEAD : P_TAIL;

            size_t n = b64_finish(&g.text_b64, out, cap);

            if (n > 0)
                return n;

            continue;
        }

        if (g.part == P_ATTACH_HEAD) {
            size_t n = g.att_head_len - g.att_head_pos;

            if (n > cap)
                n = cap;

            memcpy(out, g.att_head + g.att_head_pos, n);
            g.att_head_pos += n;

            if (g.att_head_pos >= g.att_head_len)
                g.part = P_ATTACH;

            return n;
        }

        if (g.part == P_ATTACH) {
            long got = knot_file_read(g.att, g.att_at, g.att_in, sizeof g.att_in);

            if (got > 0) {
                g.att_at += got;
                return b64_feed(&g.att_b64, g.att_in, (size_t)got, out, cap);
            }

            g.part = P_TAIL;

            size_t n = b64_finish(&g.att_b64, out, cap);

            if (n > 0)
                return n;

            continue;
        }

        if (g.part == P_TAIL) {
            size_t n = g.tail_len - g.tail_pos;

            if (n > cap)
                n = cap;

            memcpy(out, g.tail + g.tail_pos, n);
            g.tail_pos += n;

            if (g.tail_pos >= g.tail_len)
                g.part = P_END;

            return n;
        }

        return 0;
    }
}

/* ---- the wire ---- */

static int flush_out(void)
{
    while (g.out_pos < g.out_len) {
        long n = knot_net_write(g.out + g.out_pos, g.out_len - g.out_pos);

        if (n < 0)
            return -1;
        if (n == 0)
            return 0;

        g.out_pos += (size_t)n;
        g.sent += (size_t)n;
    }

    g.out_len = 0;
    g.out_pos = 0;
    return 1;
}

static void sendf(const char *fmt, ...)
{
    va_list ap;
    int wrote;

    va_start(ap, fmt);
    wrote = vsnprintf(g.out, sizeof g.out, fmt, ap);
    va_end(ap);

    g.out_len = (wrote > 0 && (size_t)wrote < sizeof g.out) ? (size_t)wrote : 0;
    g.out_pos = 0;
}

static void send(const char *text)
{
    size_t n = strlen(text);

    if (n > sizeof g.out)
        n = sizeof g.out;

    memcpy(g.out, text, n);
    g.out_len = n;
    g.out_pos = 0;
}

/* A command that is one encoded value. The encoder's CRLF ends the last group,
 * and the one after it ends the command. */
static void send_b64(const char *value)
{
    size_t n = b64_line(value, strlen(value), g.out, sizeof g.out - 2u);

    /* The encoder ends its last line; a command is one line, so the ending it
     * wrote is replaced rather than followed by another. */
    while (n > 0 && (g.out[n - 1] == '\r' || g.out[n - 1] == '\n'))
        n--;

    g.out[n++] = '\r';
    g.out[n++] = '\n';
    g.out_len = n;
    g.out_pos = 0;
}

/* One whole line, without its CRLF: 1 when it is in `g.line`, 0 when none has
 * arrived, -1 when the peer is gone or the line is longer than the buffer. Both
 * dialogues read through this - SMTP's codes and IMAP's tagged answers are the
 * same bytes - and what each one does with the line is its own business.
 *
 * What a read returned beyond the line stays in `g.rx`: a peer may put a
 * greeting and a whole listing in one segment, and dropping the tail would be
 * waiting for bytes this board already has. */
static int read_line(void)
{
    for (;;) {
        char *nl = memchr(g.rx + g.rx_pos, '\n', g.rx_len - g.rx_pos);

        if (nl) {
            size_t len = (size_t)(nl - (g.rx + g.rx_pos));

            if (len >= sizeof g.line)
                return -1;

            memcpy(g.line, g.rx + g.rx_pos, len);

            if (len && g.line[len - 1] == '\r')
                len--;

            g.line[len] = '\0';
            g.rx_pos = (size_t)(nl - g.rx) + 1u;
            return 1;
        }

        if (g.rx_pos) {
            memmove(g.rx, g.rx + g.rx_pos, g.rx_len - g.rx_pos);
            g.rx_len -= g.rx_pos;
            g.rx_pos = 0;
        }

        if (g.rx_len >= sizeof g.rx)
            return -1;

        long got = knot_net_read(g.rx + g.rx_len, sizeof g.rx - g.rx_len);

        if (got < 0)
            return -1;
        if (got == 0)
            return 0;

        g.rx_len += (size_t)got;
    }
}

/* SMTP's answer: a code, possibly the first of a continued run. The last line of
 * the reply is kept whole, because a refusal's words are the diagnosis. */
static int reply(void)
{
    for (;;) {
        int rc = read_line();

        if (rc <= 0)
            return rc;

        size_t len = strlen(g.line);

        memcpy(g.last, g.line, len + 1);

        if (len < 3)
            return -1;

        if (!g.multi)
            memcpy(g.code, g.line, 3);

        g.code[3] = '\0';
        g.multi = g.line[3] == '-';

        if (!g.multi)
            return 1;
    }
}

static bool code_is(const char *codes)
{
    for (const char *at = codes; at && *at; at += 3) {
        if (memcmp(g.code, at, 3) == 0)
            return true;
    }

    return false;
}

static const char *step_word(uint8_t step)
{
    switch (step) {
    case S_GREET:     return "greeting";
    case S_EHLO:      return "ehlo";
    case S_STARTTLS:  return "starttls";
    case S_AUTH:
    case S_AUTH_USER:
    case S_AUTH_PASS: return "auth";
    case S_MAIL:      return "sender";
    case S_RCPT:      return "recipient";
    case S_DATA:      return "data";
    default:          return "delivery";
    }
}

static void close_all(void)
{
    if (g.att) {
        knot_file_close(g.att);
        g.att = NULL;
    }

    knot_net_hangup();
    g.step = S_IDLE;
    g.out_len = g.out_pos = 0;
    g.line_len = 0;
    g.multi = false;
}

static knot_tool_rc_t fail(const char *why)
{
    g.failed = true;
    snprintf(g.result, sizeof g.result, "%s", why);
    knot_log(KNOT_LOG_WARN, "agentmail: %s", why);
    close_all();
    return KNOT_TOOL_FAILED;
}

/* The server answered, and the answer was not the one this step takes. Its own
 * words are the whole diagnosis - a 535 says which credential, a 550 which
 * mailbox - so the step's name goes in front of them and nothing is guessed. */
static knot_tool_rc_t rejected(const char *step)
{
    char text[384];

    /* The server's line is bounded by the reader above, but the compiler cannot
     * know that, so the widths here say what the result buffer holds. */
    snprintf(text, sizeof text, "%.24s: %.150s", step,
             g.last[0] ? g.last : (g.code[0] ? g.code : "no answer"));

    return fail(text);
}

/* The step's reply arrived. Whether it is the one this step takes, and what
 * happens next. */
static bool advance(void)
{
    switch (g.step) {
    case S_GREET:
        if (!code_is("220"))
            return false;
        g.step = S_EHLO;
        break;

    case S_EHLO:
        if (!code_is("250"))
            return false;
        if (g.msg.starttls && !g.secure)
            g.step = S_STARTTLS;
        else if (g.msg.user && g.msg.user[0])
            g.step = S_AUTH;
        else
            g.step = S_MAIL;
        break;

    case S_STARTTLS:
        if (!code_is("220"))
            return false;
        if (knot_net_starttls() != 0) {
            g.failed = true;
            snprintf(g.result, sizeof g.result,
                     "starttls: the channel could not be upgraded");
            close_all();
            return false;
        }
        g.secure = true;
        /* The capabilities that matter are the ones named after the upgrade, so
         * EHLO is asked again rather than remembered from before it. */
        g.step = S_EHLO;
        break;

    case S_AUTH:
        if (!code_is("334"))
            return false;
        g.step = S_AUTH_USER;
        break;

    case S_AUTH_USER:
        if (!code_is("334"))
            return false;
        g.step = S_AUTH_PASS;
        break;

    case S_AUTH_PASS:
        if (!code_is("235"))
            return false;
        g.step = S_MAIL;
        break;

    case S_MAIL:
        if (!code_is("250"))
            return false;
        g.step = S_RCPT;
        break;

    case S_RCPT:
        if (!code_is("250251"))
            return false;
        g.step = S_DATA;
        break;

    case S_DATA:
        if (!code_is("354"))
            return false;
        g.step = S_BODY;
        break;

    case S_DOT:
        if (!code_is("250"))
            return false;
        /* The message is taken. The close is politeness, not part of the answer:
         * a server that never says 221 to QUIT has still delivered. */
        send("QUIT\r\n");
        flush_out();
        g.step = S_DONE;
        break;

    default:
        return false;
    }

    g.await = false;
    return true;
}

/* The command this step sends. The step that starts the payload is not one. */
static bool act(void)
{
    char text[300];

    switch (g.step) {
    case S_EHLO:
        send("EHLO knot.local\r\n");
        break;

    case S_STARTTLS:
        send("STARTTLS\r\n");
        break;

    case S_AUTH:
        send("AUTH LOGIN\r\n");
        break;

    case S_AUTH_USER:
        send_b64(g.msg.user);
        break;

    case S_AUTH_PASS:
        send_b64(g.msg.pass);
        break;

    case S_MAIL:
        snprintf(text, sizeof text, "MAIL FROM:<%s>\r\n",
                 g.msg.from ? g.msg.from : g.msg.user);
        send(text);
        break;

    case S_RCPT:
        snprintf(text, sizeof text, "RCPT TO:<%s>\r\n", g.msg.to);
        send(text);
        break;

    case S_DATA:
        send("DATA\r\n");
        break;

    case S_DOT:
        send(".\r\n");
        break;

    default:
        return false;
    }

    g.await = true;
    return true;
}

/* ---- reading: IMAP, a tagged dialogue ----
 *
 * The account that sends is the account that reads, and it reads the way the
 * AgentMail standard spells it: IMAP over TLS on 993, LOGIN with the inbox
 * address and its key. What a turn needs is who wrote, when and about what; the
 * messages stay on the provider's server, because a board that takes a person's
 * mail off it is a board that has to keep it, and this one has 50 KB of
 * internal RAM to do that with.
 *
 * IMAP is a tagged dialogue rather than POP3's bare commands: every command
 * carries a tag (a1, a2, ...) and its answer ends with that tag plus OK, NO or
 * BAD. A FETCH's data arrives as a literal - a byte count, then the bytes, then
 * the rest of the line - which is the one part a line reader has to count
 * rather than split. The tags and the literal count are the reading side's two
 * extra facts; everything else is the same "one line, one step" discipline the
 * sending side already keeps.
 */

/* One base64 run, as a header's encoded word or a body part carries it. */
static size_t b64_decode(const char *in, size_t len, char *out, size_t cap)
{
    unsigned acc = 0;
    unsigned bits = 0;
    size_t n = 0;

    for (size_t i = 0; i < len; i++) {
        char c = in[i];
        unsigned v;

        if (c >= 'A' && c <= 'Z')
            v = (unsigned)(c - 'A');
        else if (c >= 'a' && c <= 'z')
            v = (unsigned)(c - 'a') + 26u;
        else if (c >= '0' && c <= '9')
            v = (unsigned)(c - '0') + 52u;
        else if (c == '+')
            v = 62u;
        else if (c == '/')
            v = 63u;
        else if (c == '=')
            break;
        else
            continue;

        acc = (acc << 6) | v;
        bits += 6u;

        if (bits >= 8u) {
            bits -= 8u;

            if (n < cap)
                out[n++] = (char)((acc >> bits) & 0xffu);
        }
    }

    return n;
}

/* One quoted-printable run, which is the other encoding a header word uses. */
static size_t qp_decode(const char *in, size_t len, char *out, size_t cap)
{
    size_t n = 0;

    for (size_t i = 0; i < len && n < cap; i++) {
        if (in[i] == '_') {
            out[n++] = ' ';
        } else if (in[i] == '=' && i + 2 < len) {
            unsigned hi = (unsigned)(in[i + 1]);
            unsigned lo = (unsigned)(in[i + 2]);

            hi = hi <= '9' ? hi - '0' : (hi | 0x20) - 'a' + 10u;
            lo = lo <= '9' ? lo - '0' : (lo | 0x20) - 'a' + 10u;

            out[n++] = (char)((hi << 4) | lo);
            i += 2;
        } else {
            out[n++] = in[i];
        }
    }

    return n;
}

/* A header's text, as a person reads it: ASCII goes through, and every encoded
 * word (=?UTF-8?B?…?=) is decoded where it stands. The subject a Chinese
 * mailbox sends is one of these. */
static void subject_decode(const char *in, char *out, size_t cap)
{
    size_t n = 0;

    while (in && *in && n + 1 < cap) {
        if (in[0] != '=' || in[1] != '?') {
            out[n++] = *in++;
            continue;
        }

        const char *enc = strstr(in + 2, "?=");

        if (!enc) {
            out[n++] = *in++;
            continue;
        }

        const char *second = memchr(in + 2, '?', (size_t)(enc - (in + 2)));

        if (!second || second + 2 >= enc) {
            out[n++] = *in++;
            continue;
        }

        char how = (char)(second[1] | 0x20);
        const char *text = second + 2;
        size_t text_len = (size_t)(enc - text);
        size_t got;

        if (how == 'b')
            got = b64_decode(text, text_len, out + n, cap - 1u - n);
        else if (how == 'q')
            got = qp_decode(text, text_len, out + n, cap - 1u - n);
        else
            got = 0;

        if (got == 0) {
            out[n++] = *in++;
            continue;
        }

        n += got;
        in = enc + 2;
    }

    out[n] = '\0';
}

static void trim_to(char *s)
{
    size_t len = strlen(s);

    while (len && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                   s[len - 1] == '\r' || s[len - 1] == '\n'))
        s[--len] = '\0';

    size_t lead = 0;

    while (s[lead] == ' ' || s[lead] == '\t')
        lead++;

    if (lead)
        memmove(s, s + lead, strlen(s) - lead + 1u);
}

/* The address inside a From header: `<…>` when it is there, the whole value
 * otherwise, which is what a bare address and a display name look like. */
static void addr_short(const char *in, char *out, size_t cap)
{
    const char *lt = strrchr(in, '<');
    const char *gt = lt ? strchr(lt, '>') : NULL;

    snprintf(out, cap, "%s", (lt && gt) ? "" : in);

    if (lt && gt) {
        size_t len = (size_t)(gt - lt - 1);

        if (len >= cap)
            len = cap - 1u;

        memcpy(out, lt + 1, len);
        out[len] = '\0';
    }

    trim_to(out);
}

/* `Wed, 18 Nov 2026 09:24:53 +0800` as `2026-11-18 09:24`: the part a person
 * scans a list by. A date that will not parse is kept as the header wrote it,
 * because a wrong date is worse than a long one. */
static void date_short(const char *in, char *out, size_t cap)
{
    static const char *const MON[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };

    char work[96];
    snprintf(work, sizeof work, "%s", in);
    trim_to(work);

    char *save = NULL;
    char *tok = strtok_r(work, " ", &save);
    char day[8] = "";
    char mon[8] = "";
    char year[8] = "";
    char clock[8] = "";
    char prev[32] = "";

    while (tok) {
        if (tok[0] >= '0' && tok[0] <= '9' && strlen(tok) == 4 && !year[0] && mon[0])
            snprintf(year, sizeof year, "%s", tok);
        else if (strchr(tok, ':') && !clock[0] && year[0])
            snprintf(clock, sizeof clock, "%.5s", tok);
        else if (!mon[0] && strlen(tok) == 3) {
            for (unsigned i = 0; i < 12u; i++) {
                if (strncmp(tok, MON[i], 3) == 0) {
                    unsigned d = 0;

                    for (const char *p = prev; *p >= '0' && *p <= '9'; p++)
                        d = d * 10u + (unsigned)(*p - '0');

                    snprintf(mon, sizeof mon, "%02u", i + 1u);
                    snprintf(day, sizeof day, "%02u", d);
                    break;
                }
            }
        }

        snprintf(prev, sizeof prev, "%s", tok);
        tok = strtok_r(NULL, " ", &save);
    }

    if (day[0] && mon[0] && year[0]) {
        snprintf(out, cap, "%s-%s-%s %s", year, mon, day, clock[0] ? clock : "");
        trim_to(out);
        return;
    }

    snprintf(out, cap, "%.31s", in);
}

static void ans_add(const char *line)
{
    size_t len = strlen(line);

    if (g.ans_len + len + 2u >= sizeof g.ans)
        return;

    memcpy(g.ans + g.ans_len, line, len);
    g.ans_len += len;
    g.ans[g.ans_len++] = '\n';
    g.ans[g.ans_len] = '\0';
}

/* One header line of the message being read. Folding - a continuation that
 * starts with a space - is appended to whichever field the last line filled. */
static void header_take(const char *line)
{
    if (line[0] == ' ' || line[0] == '\t') {
        char *slot = g.h_last == 1 ? g.h_from : g.h_last == 2 ? g.h_subject
                   : g.h_last == 3 ? g.h_date : NULL;

        if (slot) {
            size_t len = strlen(slot);

            snprintf(slot + len, (g.h_last == 1 ? sizeof g.h_from
                                 : g.h_last == 2 ? sizeof g.h_subject
                                 : sizeof g.h_date) - len, "%s", line);
        }

        return;
    }

    g.h_last = 0;

    if (strncasecmp(line, "From:", 5) == 0) {
        snprintf(g.h_from, sizeof g.h_from, "%s", line + 5);
        g.h_last = 1;
    } else if (strncasecmp(line, "Subject:", 8) == 0) {
        snprintf(g.h_subject, sizeof g.h_subject, "%s", line + 8);
        g.h_last = 2;
    } else if (strncasecmp(line, "Date:", 5) == 0) {
        snprintf(g.h_date, sizeof g.h_date, "%s", line + 5);
        g.h_last = 3;
    }
}

/* ---- IMAP's tagged dialogue ----
 *
 * Each command carries a tag, and its answer ends with the tag and a status.
 * The tag is the one fact that tells `a2 OK` apart from an untagged `* 2 ...`
 * line, so it is advanced once per command and read back by the same counter.
 */

static unsigned next_tag(void)
{
    return ++g.tag;
}

/* The completion line: `a<tag> OK|NO|BAD ...`. `NO` and `BAD` are both refusals,
 * and the server's own words after them are the diagnosis. */
static bool tag_line(bool *ok)
{
    char pre[8];
    int n = snprintf(pre, sizeof pre, "a%u ", (unsigned)g.tag);

    if (n <= 0 || strncmp(g.line, pre, (size_t)n) != 0)
        return false;

    const char *rest = g.line + n;

    if (strncmp(rest, "OK", 2) == 0) {
        *ok = true;
        return true;
    }
    if (strncmp(rest, "NO", 2) == 0 || strncmp(rest, "BAD", 2) == 0) {
        *ok = false;
        return true;
    }
    return false;
}

/* A literal spec `{NNN}`, wherever it stands in a response line. The peer sends
 * exactly NNN bytes after the line's CRLF, and only then the rest of the line. */
static bool literal_len(const char *line, uint32_t *n)
{
    const char *brace = strchr(line, '{');

    if (!brace)
        return false;

    const char *p = brace + 1;
    uint32_t v = 0;

    while (*p >= '0' && *p <= '9')
        v = v * 10u + (uint32_t)(*p++ - '0');

    if (*p != '}' || v == 0)
        return false;

    *n = v;
    return true;
}

/* A FETCH data line `* <seq> FETCH (…`. The sequence and, when the server named
 * it, the RFC822.SIZE are what a listing line is made of; the literal, when the
 * line carries one, is the header block or the body. */
static bool fetch_line(uint32_t *seq, uint32_t *lit)
{
    const char *at = g.line;

    if (strncmp(at, "* ", 2) != 0)
        return false;
    at += 2;

    if (*at < '0' || *at > '9')
        return false;

    *seq = 0;
    while (*at >= '0' && *at <= '9')
        *seq = *seq * 10u + (uint32_t)(*at++ - '0');

    if (strncmp(at, " FETCH ", 7) != 0)
        return false;

    const char *sz = strstr(at, "RFC822.SIZE ");
    if (sz) {
        const char *p = sz + 12u;

        g.cur_size = 0;
        while (*p >= '0' && *p <= '9')
            g.cur_size = g.cur_size * 10u + (uint32_t)(*p++ - '0');
    }

    *lit = 0;
    (void)literal_len(at, lit);
    return true;
}

/* An untagged `* <n> EXISTS`, which EXAMINE answers with. It is the count that
 * bounds the FETCH range: the newest message is sequence `exists`. */
static bool exists_line(uint32_t *n)
{
    const char *at = g.line;

    if (strncmp(at, "* ", 2) != 0)
        return false;
    at += 2;

    if (*at < '0' || *at > '9')
        return false;

    *n = 0;
    while (*at >= '0' && *at <= '9')
        *n = *n * 10u + (uint32_t)(*at++ - '0');

    return strncmp(at, " EXISTS", 7) == 0;
}

/* A value inside a quoted string, as LOGIN's two arguments are written. Quotes
 * and backslashes are escaped, and anything else - the address, the key - goes
 * through as it stands. */
static void quote_str(char *out, size_t cap, const char *in)
{
    size_t n = 0;

    if (cap == 0)
        return;

    out[n++] = '"';

    for (; in && *in && n + 2u < cap; in++) {
        if (*in == '"' || *in == '\\') {
            if (n + 1u < cap)
                out[n++] = '\\';
        }
        out[n++] = *in;
    }

    if (n + 1u < cap)
        out[n++] = '"';

    out[n < cap ? n : cap - 1u] = '\0';
}

/* LOGIN with the inbox address and its key, each as a quoted string. */
static void imap_login(void)
{
    char u[KNOT_AGENTMAIL_USER_MAX * 2u + 4u];
    char p[KNOT_AGENTMAIL_PASS_MAX * 2u + 4u];
    char cmd[sizeof u + sizeof p + 16u];

    quote_str(u, sizeof u, g.msg.user);
    quote_str(p, sizeof p, g.msg.pass);
    snprintf(cmd, sizeof cmd, "a%u LOGIN %s %s\r\n", next_tag(), u, p);
    send(cmd);
}

/* EXAMINE opens the mailbox read-only: no \Seen flag, no \Recent, nothing the
 * board has any business changing on a mailbox it is only reading. */
static void imap_examine(void)
{
    sendf("a%u EXAMINE \"INBOX\"\r\n", next_tag());
}

static void header_reset(void)
{
    g.h_from[0] = g.h_subject[0] = g.h_date[0] = '\0';
    g.h_last = 0;
    g.cur_size = 0;
}

/* One message's header fields and size. The header block is the one a listing
 * line is made of; BODY.PEEK leaves the message untouched on the server. */
static void imap_fetch_header(void)
{
    header_reset();
    sendf("a%u FETCH %u (RFC822.SIZE BODY.PEEK[HEADER.FIELDS (FROM SUBJECT DATE)])\r\n",
          next_tag(), (unsigned)g.next);
}

/* One message whole, BODY.PEEK so reading it does not mark it seen. */
static void imap_fetch_body(void)
{
    sendf("a%u FETCH %u (BODY.PEEK[])\r\n", next_tag(), (unsigned)g.rd_seq);
}

/* A message's headers are in: one line of the answer. */
static void message_done(void)
{
    char from[64];
    char subject[160];
    char when[40];
    char line[260];

    addr_short(g.h_from, from, sizeof from);
    subject_decode(g.h_subject, subject, sizeof subject);
    trim_to(subject);
    date_short(g.h_date, when, sizeof when);

    for (size_t i = 0; subject[i]; i++) {
        if (subject[i] == '\n' || subject[i] == '\r')
            subject[i] = ' ';
    }

    snprintf(line, sizeof line, "%.16s %.40s: %.70s (%lu B)", when,
             from[0] ? from : "unknown",
             subject[0] ? subject : "(no subject)",
             (unsigned long)g.cur_size);
    ans_add(line);
}

knot_tool_rc_t knot_agentmail_inbox_start(const knot_agentmail_inbox_t *in)
{
    if (!in || !in->host || !in->host[0] || in->port == 0 ||
        !in->user || !in->user[0] || !in->pass || !in->pass[0]) {
        snprintf(g.result, sizeof g.result, "no server, no account or no password");
        return KNOT_TOOL_FAILED;
    }

    if (g.step != S_IDLE) {
        snprintf(g.result, sizeof g.result, "an agentmail call is already running");
        return KNOT_TOOL_FAILED;
    }

    g.verb = VERB_INBOX;
    g.reading = false;
    g.msg = (knot_agentmail_msg_t){ 0 };
    g.msg.host = in->host;
    g.msg.port = in->port;
    g.msg.user = in->user;
    g.msg.pass = in->pass;
    /* 143 is the one plain port; everything else IMAP listens on (993 above
     * all) is TLS from the first byte. */
    g.msg.tls = in->port != 143;

    g.want = in->want ? (in->want > INBOX_KEEP ? INBOX_KEEP : in->want) : 5u;
    g.next = 0;
    g.exists = 0;
    g.cur_size = 0;
    g.tag = 0;
    g.lit_remaining = 0;
    g.h_from[0] = g.h_subject[0] = g.h_date[0] = '\0';
    g.h_last = 0;
    g.ans_len = 0;
    g.ans[0] = '\0';
    g.line_len = 0;

    g.failed = false;
    g.started = knot_time_mono_ms();
    g.result[0] = '\0';
    g.code[0] = '\0';
    g.last[0] = '\0';
    g.out_len = g.out_pos = 0;
    g.rx_len = g.rx_pos = 0;

    g.step = S_IMAP_DIAL;
    g.await = false;

    return KNOT_TOOL_RUNNING;
}

/* ---- one message, on its way to the volume ----
 *
 * A listing is what a turn reads; a message is what a person reads later. The
 * bytes arrive a line at a time, and they go out the same way: a batch is
 * appended when it is full, so a 12 KB message costs no 12 KB buffer. When the
 * message is one plain part, the decoded text is written beside the raw one,
 * because a base64 body read back with `fs` is not a message anyone can use.
 */

static bool raw_flush(void)
{
    if (g.rlen == 0)
        return true;

    if (knot_file_append(g.rd_eml, g.rbuf, g.rlen) != (long)g.rlen)
        return false;

    g.rd_raw += g.rlen;
    g.rlen = 0;
    return true;
}

static bool raw_put(const char *bytes, size_t n)
{
    if (n > sizeof g.rbuf)
        return false;

    if (g.rlen + n > sizeof g.rbuf && !raw_flush())
        return false;

    memcpy(g.rbuf + g.rlen, bytes, n);
    g.rlen += n;
    return true;
}

static bool text_flush(void)
{
    if (g.tlen == 0)
        return true;

    if (knot_file_append(g.rd_txt, g.tbuf, g.tlen) != (long)g.tlen)
        return false;

    g.rd_text += g.tlen;
    g.tlen = 0;
    return true;
}

static bool text_put(const char *bytes, size_t n)
{
    if (n > sizeof g.tbuf)
        return false;

    if (g.tlen + n > sizeof g.tbuf && !text_flush())
        return false;

    memcpy(g.tbuf + g.tlen, bytes, n);
    g.tlen += n;
    return true;
}

/* The part decision, made once the blank line has gone by. A message with a
 * boundary or an HTML body is stored raw and said so: splitting MIME on a board
 * with 50 KB of internal RAM is the next feature, not this one. */
static void ctype_take(const char *line)
{
    if (strncasecmp(line, "Content-Type:", 13) == 0)
        snprintf(g.rd_ctype, sizeof g.rd_ctype, "%s", line + 13);
    else if (strncasecmp(line, "Content-Transfer-Encoding:", 26) == 0)
        snprintf(g.rd_cte, sizeof g.rd_cte, "%s", line + 26);

    trim_to(g.rd_ctype);
    trim_to(g.rd_cte);
}

static void read_decide(void)
{
    g.rd_part = PART_NONE;
    g.rd_boundary[0] = '\0';
    g.rd_boundary_len = 0;

    if (strncasecmp(g.rd_ctype, "multipart/", 10) == 0) {
        const char *at = strcasestr(g.rd_ctype, "boundary=");

        if (at) {
            at += 9;

            size_t n = 0;

            if (*at == '"') {
                at++;

                while (at[n] && at[n] != '"' && n + 1 < sizeof g.rd_boundary)
                    n++;
            } else {
                while (at[n] && at[n] != ';' && at[n] != ' ' && n + 1 < sizeof g.rd_boundary)
                    n++;
            }

            memcpy(g.rd_boundary, at, n);
            g.rd_boundary[n] = '\0';
            g.rd_boundary_len = n;
        }

        /* A multipart with no boundary is one this board cannot walk. */
        g.rd_plain = false;
        g.rd_part = g.rd_boundary_len ? PART_HEAD : PART_END;
        return;
    }

    g.rd_plain = g.rd_ctype[0] == '\0' || strncasecmp(g.rd_ctype, "text/plain", 10) == 0;
    g.rd_base64 = strncasecmp(g.rd_cte, "base64", 6) == 0;
    g.rd_qp = strncasecmp(g.rd_cte, "quoted-printable", 16) == 0;
    g.rd_soft = false;
}

/* A multipart body line: the delimiters, the part headers that follow one, and
 * the bytes of a text/plain part. True when the line was part of that structure
 * and the plain-text pump should not see it. */
static bool read_multipart_line(const char *line)
{
    if (g.rd_boundary_len == 0 || strncmp(line, "--", 2) != 0 ||
        strncmp(line + 2, g.rd_boundary, g.rd_boundary_len) != 0)
        return false;

    const char *rest = line + 2 + g.rd_boundary_len;

    if (rest[0] == '-' && rest[1] == '-') {
        g.rd_part = PART_END;
        return true;
    }

    if (g.rd_part == PART_BODY && g.rd_part_plain && g.rd_text > 0)
        g.rd_got_text = true;

    g.rd_part = PART_HEAD;
    g.rd_part_plain = true;      /* a part with no Content-Type is text/plain */
    g.rd_part_b64 = false;
    g.rd_part_qp = false;
    return true;
}

/* One line of a part's headers, and the blank line that ends them. */
static void read_part_headers(const char *line)
{
    if (line[0] == '\0') {
        g.rd_part = PART_BODY;
        return;
    }

    if (strncasecmp(line, "Content-Type:", 13) == 0) {
        const char *v = line + 13;

        while (*v == ' ')
            v++;

        g.rd_part_plain = strncasecmp(v, "text/plain", 10) == 0;
    } else if (strncasecmp(line, "Content-Transfer-Encoding:", 26) == 0) {
        const char *v = line + 26;

        while (*v == ' ')
            v++;

        g.rd_part_b64 = strncasecmp(v, "base64", 6) == 0;
        g.rd_part_qp = strncasecmp(v, "quoted-printable", 16) == 0;
    }
}

/* A body line of a text/plain part, decoded. */
static bool read_part_text(const char *line)
{
    char plain[400];


    if (g.rd_got_text)
        return true;

    if (g.rd_part_b64) {
        size_t n = b64_decode(line, strlen(line), plain, sizeof plain);

        return text_put(plain, n);
    }

    if (g.rd_part_qp) {
        size_t n = qp_decode(line, strlen(line), plain, sizeof plain);

        if (n && plain[n - 1] == '\r')
            n--;

        if (n && plain[n - 1] == '=')
            return text_put(plain, n - 1);

        return text_put(plain, n) && text_put("\n", 1);
    }

    return text_put(line, strlen(line)) && text_put("\n", 1);
}

/* One body line, decoded when the part says how. The raw copy is the pump's. */
static bool read_text_line(const char *line)
{
    if (!g.rd_plain)
        return true;

    char plain[400];

    if (g.rd_base64) {
        size_t n = b64_decode(line, strlen(line), plain, sizeof plain);

        return text_put(plain, n);
    }

    if (g.rd_qp) {
        size_t n = qp_decode(line, strlen(line), plain, sizeof plain);

        if (n && plain[n - 1] == '\r')
            n--;

        /* A line ending in a soft break continues on the next one. */
        if (n && plain[n - 1] == '=')
            return text_put(plain, n - 1);

        if (!text_put(plain, n))
            return false;

        return text_put("\n", 1);
    }

    return text_put(line, strlen(line)) && text_put("\n", 1);
}

knot_tool_rc_t knot_agentmail_read_start(const knot_agentmail_inbox_t *in, unsigned seq)
{
    if (!in || !in->host || !in->host[0] || in->port == 0 ||
        !in->user || !in->user[0] || !in->pass || !in->pass[0]) {
        snprintf(g.result, sizeof g.result, "no server, no account or no password");
        return KNOT_TOOL_FAILED;
    }

    if (seq == 0) {
        snprintf(g.result, sizeof g.result, "read needs the number the listing named");
        return KNOT_TOOL_FAILED;
    }

    if (g.step != S_IDLE) {
        snprintf(g.result, sizeof g.result, "an agentmail call is already running");
        return KNOT_TOOL_FAILED;
    }

    /* `/inbox` is where a delivery lands on this board, and it is the card's:
     * a board with no card has nowhere to put a message the person asked for. */
    if (!knot_file_mkdir("inbox")) {
        snprintf(g.result, sizeof g.result, "no volume: there is nowhere to put the message");
        return KNOT_TOOL_FAILED;
    }

    int64_t epoch = 0;

    knot_time_epoch(&epoch);

    g.verb = VERB_INBOX;
    g.reading = true;
    g.rd_seq = seq;
    g.rd_blank = false;
    g.rd_plain = false;
    g.rd_base64 = false;
    g.rd_qp = false;
    g.rd_soft = false;
    g.rd_got_text = false;
    g.rd_part = PART_NONE;
    g.rd_boundary_len = 0;
    g.rlen = 0;
    g.tlen = 0;
    g.rd_raw = 0;
    g.rd_text = 0;
    g.rd_ctype[0] = '\0';
    g.rd_cte[0] = '\0';
    g.tag = 0;
    g.lit_remaining = 0;
    g.next = 0;
    g.exists = 0;
    g.cur_size = 0;

    snprintf(g.rd_eml, sizeof g.rd_eml, "inbox/agentmail-%llu-%u.eml",
             (unsigned long long)epoch, seq);
    snprintf(g.rd_txt, sizeof g.rd_txt, "inbox/agentmail-%llu-%u.txt",
             (unsigned long long)epoch, seq);

    /* A name left by an earlier read is replaced rather than appended to. */
    knot_file_write(g.rd_eml, "", 0);
    knot_file_write(g.rd_txt, "", 0);

    g.msg = (knot_agentmail_msg_t){ 0 };
    g.msg.host = in->host;
    g.msg.port = in->port;
    g.msg.user = in->user;
    g.msg.pass = in->pass;
    g.msg.tls = in->port != 143;

    g.failed = false;
    g.started = knot_time_mono_ms();
    g.result[0] = '\0';
    g.ans[0] = '\0';
    g.ans_len = 0;
    g.code[0] = '\0';
    g.last[0] = '\0';
    g.out_len = g.out_pos = 0;
    g.rx_len = g.rx_pos = 0;
    g.line_len = 0;
    g.h_from[0] = g.h_subject[0] = g.h_date[0] = '\0';

    g.step = S_IMAP_DIAL;
    g.await = false;
    return KNOT_TOOL_RUNNING;
}

static void read_answer(void)
{
    char subject[160];
    char from[64];
    char when[40];
    char line[240];

    addr_short(g.h_from, from, sizeof from);
    subject_decode(g.h_subject, subject, sizeof subject);
    trim_to(subject);
    date_short(g.h_date, when, sizeof when);

    snprintf(line, sizeof line, "%u: %.70s\n%.16s %.40s\n", (unsigned)g.rd_seq,
             subject[0] ? subject : "(no subject)", when,
             from[0] ? from : "unknown");
    ans_add(line);

    snprintf(line, sizeof line, "%s (%lu B)\n", g.rd_eml, (unsigned long)g.rd_raw);
    ans_add(line);

    if (g.rd_text) {
        snprintf(line, sizeof line, "%s (%lu B)\n", g.rd_txt,
                 (unsigned long)g.rd_text);
    } else {
        snprintf(line, sizeof line, "the body is not one plain part: read the .eml\n");
    }

    ans_add(line);
}

static knot_tool_rc_t inbox_fail(const char *why)
{
    g.failed = true;
    snprintf(g.ans, sizeof g.ans, "%s", why);
    snprintf(g.result, sizeof g.result, "%s", why);
    knot_log(KNOT_LOG_WARN, "agentmail: %s", why);
    close_all();
    return KNOT_TOOL_FAILED;
}

/* One line of a message's body, from the FETCH literal. The raw bytes go to the
 * .eml and the decoded text to the .txt, as the POP3 RETR reader did; the only
 * difference is there is no dot-stuffing to strip. */
static bool read_body_line(const char *line)
{
    if (!raw_put(line, strlen(line)) || !raw_put("\r\n", 2))
        return false;

    if (!g.rd_blank) {
        if (line[0] == '\0') {
            g.rd_blank = true;
            read_decide();
        } else {
            header_take(line);
            ctype_take(line);
        }
        return true;
    }

    if (g.rd_part != PART_NONE) {
        if (read_multipart_line(line))
            return true;

        if (g.rd_part == PART_HEAD) {
            read_part_headers(line);
            return true;
        }

        if (g.rd_part == PART_BODY && g.rd_part_plain && !read_part_text(line))
            return false;

        return true;
    }

    return read_text_line(line);
}

/* The header FETCH that just completed: one line of the answer, and the next
 * message's headers are asked for, newest first. LOGOUT closes it when the
 * oldest of the named `want` has been listed. */
static void listing_step(void)
{
    message_done();

    if (g.next > 1u) {
        uint32_t first = g.exists >= g.want ? g.exists - g.want + 1u : 1u;

        if (g.next - 1u >= first) {
            g.next--;
            imap_fetch_header();
            return;
        }
    }

    sendf("a%u LOGOUT\r\n", next_tag());
    g.step = S_IMAP_QUIT;
}

static knot_tool_rc_t imap_poll(void)
{
    if (g.step == S_IDLE)
        return g.failed ? KNOT_TOOL_FAILED : KNOT_TOOL_DONE;

    if (g.step == S_IMAP_DONE) {
        close_all();
        return KNOT_TOOL_DONE;
    }

    if (knot_time_mono_ms() - g.started > DEADLINE_MS) {
        char why[160];

        snprintf(why, sizeof why, "no answer from the mail server in 25 s"
                 " (step %u, last '%.48s')", (unsigned)g.step, g.line);
        return inbox_fail(why);
    }

    knot_net_poll();

    for (unsigned i = 0; i < 8u; i++) {
        if (g.out_pos < g.out_len) {
            int rc = flush_out();

            if (rc < 0)
                return inbox_fail("the server hung up");
            if (rc == 0)
                return KNOT_TOOL_RUNNING;

            continue;
        }

        if (g.step == S_IMAP_DIAL) {
            if (!knot_net_linked()) {
                if (knot_time_mono_ms() - g.started > LINK_WAIT_MS)
                    return inbox_fail("no link: the board has no address yet");

                return KNOT_TOOL_RUNNING;
            }

            int rc = knot_net_dial(g.msg.host, g.msg.port, g.msg.tls);

            if (rc != KNOT_NET_STARTED) {
                return inbox_fail(rc == KNOT_NET_NO_CLOCK
                                      ? "no clock yet: a certificate cannot be judged"
                                  : rc == KNOT_NET_NO_LINK
                                      ? "no link: the board has no address yet"
                                      : "the mail server could not be reached");
            }

            g.step = S_IMAP_GREET;
            continue;
        }

        /* The peer speaks first: `* OK ...`. Its own words are the refusal when
         * it says anything else. */
        if (g.step == S_IMAP_GREET) {
            int rc = read_line();

            if (rc < 0)
                return inbox_fail("the server hung up");
            if (rc == 0)
                return KNOT_TOOL_RUNNING;
            if (strncmp(g.line, "* OK", 4) != 0)
                return inbox_fail(g.line);

            imap_login();
            g.step = S_IMAP_LOGIN;
            continue;
        }

        if (g.step == S_IMAP_LOGIN) {
            int rc = read_line();

            if (rc < 0)
                return inbox_fail("the server hung up");
            if (rc == 0)
                return KNOT_TOOL_RUNNING;

            bool ok = false;

            if (tag_line(&ok)) {
                if (!ok)
                    return inbox_fail(g.line);

                imap_examine();
                g.step = S_IMAP_EXAMINE;
            }
            /* An untagged line before the tagged OK - a CAPABILITY, say - is the
             * server talking, not the answer; read on. */
            continue;
        }

        if (g.step == S_IMAP_EXAMINE) {
            int rc = read_line();

            if (rc < 0)
                return inbox_fail("the server hung up");
            if (rc == 0)
                return KNOT_TOOL_RUNNING;

            uint32_t n;

            if (exists_line(&n))
                g.exists = n;

            bool ok = false;

            if (tag_line(&ok)) {
                if (!ok)
                    return inbox_fail(g.line);

                if (g.reading) {
                    imap_fetch_body();
                } else if (g.exists == 0) {
                    ans_add("the inbox is empty");
                    sendf("a%u LOGOUT\r\n", next_tag());
                    g.step = S_IMAP_QUIT;
                } else {
                    char head[48];

                    g.want = g.want < g.exists ? g.want : (uint8_t)g.exists;
                    snprintf(head, sizeof head, "%u in the inbox, newest first:",
                             (unsigned)g.want);
                    ans_add(head);
                    g.next = g.exists;
                    imap_fetch_header();
                }

                g.step = S_IMAP_FETCH;
            }
            continue;
        }

        if (g.step == S_IMAP_FETCH) {
            int rc = read_line();

            if (rc < 0)
                return inbox_fail("the server hung up");
            if (rc == 0)
                return KNOT_TOOL_RUNNING;

            bool ok = false;

            if (tag_line(&ok)) {
                if (!ok)
                    return inbox_fail(g.line);

                if (g.reading) {
                    if (!raw_flush() || !text_flush())
                        return inbox_fail("no room on the volume for the message");

                    read_answer();
                    sendf("a%u LOGOUT\r\n", next_tag());
                    g.step = S_IMAP_QUIT;
                } else {
                    listing_step();
                }
                continue;
            }

            /* A literal line: the peer is mid-literal, so these bytes are the
             * header block or the message, not the dialogue. */
            if (g.lit_remaining) {
                uint32_t used = (uint32_t)strlen(g.line) + 2u;

                if (g.reading) {
                    if (!read_body_line(g.line))
                        return inbox_fail("no room on the volume for the message");
                } else {
                    header_take(g.line);
                }

                g.lit_remaining = used > g.lit_remaining ? 0u
                                : g.lit_remaining - used;
                continue;
            }

            /* A FETCH data line starts the next literal. */
            uint32_t seq, lit;

            if (fetch_line(&seq, &lit)) {
                if (g.reading)
                    g.rd_seq = seq;
                if (lit)
                    g.lit_remaining = lit;
                continue;
            }

            /* Anything else is the `)` that closed the last literal, an untagged
             * FLAGS line, or the like: nothing to keep. */
            continue;
        }

        if (g.step == S_IMAP_QUIT) {
            int rc = read_line();

            if (rc == 0)
                return KNOT_TOOL_RUNNING;

            /* The answer is already written; the LOGOUT close is politeness, and
             * the peer going quiet after it is the same news. */
            close_all();
            return KNOT_TOOL_DONE;
        }

        return inbox_fail("the reading went out of order");
    }

    return KNOT_TOOL_RUNNING;
}

const char *knot_agentmail_inbox_result(void)
{
    return g.ans;
}

const char *knot_agentmail_read_result(void)
{
    return g.ans;
}

const char *knot_agentmail_result(void)
{
    return g.result;
}

void knot_agentmail_cancel(void)
{
    if (g.step == S_IDLE)
        return;

    close_all();
}

knot_tool_rc_t knot_agentmail_start(const knot_agentmail_msg_t *m)
{
    if (!m || !m->host || !m->host[0] || m->port == 0 || !m->to || !m->to[0]) {
        snprintf(g.result, sizeof g.result, "no server or no recipient");
        return KNOT_TOOL_FAILED;
    }

    if (g.step != S_IDLE) {
        snprintf(g.result, sizeof g.result, "a send is already running");
        return KNOT_TOOL_FAILED;
    }

    if (!m->from && (!m->user || !strchr(m->user, '@'))) {
        snprintf(g.result, sizeof g.result,
                 "no from address: give the account's own address");
        return KNOT_TOOL_FAILED;
    }

    g.verb = VERB_SEND;
    g.msg = *m;
    g.failed = false;
    g.secure = m->tls;
    g.started = knot_time_mono_ms();
    g.sent = 0;
    g.multi = false;
    g.line_len = 0;
    g.code[0] = '\0';
    g.last[0] = '\0';
    g.out_len = g.out_pos = 0;
    g.rx_len = g.rx_pos = 0;
    g.att_b64 = (b64_t){ { 0, 0, 0 }, 0, 0 };
    g.att_done = false;
    g.att_at = 0;
    g.att = NULL;
    g.result[0] = '\0';

    if (!attachment_open()) {
        g.step = S_IDLE;
        return KNOT_TOOL_FAILED;
    }

    if (!compose()) {
        close_all();
        g.failed = true;
        return KNOT_TOOL_FAILED;
    }

    /* The dial itself is the poll's, so a board whose radio is still coming up
     * waits for it instead of failing the send it was just asked for. */
    g.step = S_DIAL;
    g.await = false;

    knot_log(KNOT_LOG_DEBUG, "agentmail: %s:%u -> %s", m->host, (unsigned)m->port, m->to);
    return KNOT_TOOL_RUNNING;
}

knot_tool_rc_t knot_agentmail_poll(void)
{
    /* Two dialogues, one wire: which one is running is the verb, and the state
     * numbers below tell the two apart. */
    if (g.verb == VERB_INBOX)
        return imap_poll();

    if (g.step == S_IDLE)
        return g.failed ? KNOT_TOOL_FAILED : KNOT_TOOL_DONE;

    if (g.step == S_DONE) {
        unsigned long ms = (unsigned long)(knot_time_mono_ms() - g.started);

        snprintf(g.result, sizeof g.result, "sent to %s: %u B in %lu ms",
                 g.msg.to, (unsigned)g.sent, ms);
        close_all();
        return KNOT_TOOL_DONE;
    }

    if (knot_time_mono_ms() - g.started > DEADLINE_MS)
        return fail("no answer from the server in 25 s");

    /* The connect and the handshake are the transport's; this step only asks it
     * to move them. Until they are done every write answers 0, which is what
     * the flush below waits on. */
    knot_net_poll();

    if (g.step == S_DIAL) {
        if (!knot_net_linked()) {
            if (knot_time_mono_ms() - g.started > LINK_WAIT_MS)
                return fail("no link: the board has no address yet");

            return KNOT_TOOL_RUNNING;
        }

        int rc = knot_net_dial(g.msg.host, g.msg.port, g.msg.tls);

        if (rc != KNOT_NET_STARTED) {
            close_all();

            switch (rc) {
            case KNOT_NET_BUSY:
                snprintf(g.result, sizeof g.result, "the wire is busy: ask again in a moment");
                break;
            case KNOT_NET_NO_CLOCK:
                snprintf(g.result, sizeof g.result,
                         "no clock yet: a certificate cannot be judged");
                break;
            case KNOT_NET_NO_LINK:
                snprintf(g.result, sizeof g.result, "no link: the board has no address yet");
                break;
            case KNOT_NET_BAD_URL:
                snprintf(g.result, sizeof g.result,
                         "that server name is not one this transport can dial");
                break;
            default:
                snprintf(g.result, sizeof g.result, "the server could not be reached");
                break;
            }

            g.failed = true;
            return KNOT_TOOL_FAILED;
        }

        g.step = S_GREET;
        g.await = true;
    }

    /* Bounded work per step: the loop has a panel and a radio to serve, and a
     * fast local server should not turn one step into the whole conversation. */
    for (unsigned i = 0; i < 8u; i++) {
        if (g.out_pos < g.out_len) {
            int rc = flush_out();

            if (rc < 0)
                return fail("the server hung up");
            if (rc == 0)
                return KNOT_TOOL_RUNNING;

            continue;
        }

        if (g.step == S_DONE)
            break;

        if (g.await) {
            int rc = reply();

            if (rc < 0)
                return fail("the server hung up");
            if (rc == 0)
                return KNOT_TOOL_RUNNING;

            uint8_t was = g.step;

            if (!advance()) {
                if (g.failed)
                    return KNOT_TOOL_FAILED;

                return rejected(step_word(was));
            }

            continue;
        }

        if (g.step == S_BODY) {
            size_t n = payload(g.out, sizeof g.out);

            if (n == 0) {
                g.step = S_DOT;
                continue;
            }

            g.out_len = n;
            g.out_pos = 0;
            continue;
        }

        if (!act()) {
            g.failed = true;
            snprintf(g.result, sizeof g.result, "the conversation went out of order");
            close_all();
            return KNOT_TOOL_FAILED;
        }
    }

    return KNOT_TOOL_RUNNING;
}
