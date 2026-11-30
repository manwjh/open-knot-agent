#include "knot/web.h"

#include "knot/bus.h"
#include "knot/config.h"
#include "knot/frame.h"
#include "knot/knot.h"
#include "knot/log.h"
#include "knot/rtos.h"
#include "knot/session.h"
#include "knot/state.h"

#include "knot_internal.h"

#include <stdio.h>
#include <string.h>

/* The page's data plane, and the one owner of what a row means.
 *
 * The board hands over a buffer and an HTTP server; everything between the
 * session's frames and the JSON a page reads is here. That is the half every
 * board would write the same way, and the half that can be tested on a host:
 * `tests/web_test.c` drives the ring without a cable, a browser or a board.
 *
 * One write path and one read path, and they are different tasks (the loop emits
 * frames, the HTTP task polls), so the ring is behind the port's recursive lock.
 * The lock is held for a copy, never for a socket: a handler builds its reply and
 * sends it after the release. */

/* One frame as it was written to the wire, with the sequence number that lets a
 * page say where it read up to. `len` includes the newline the encoder writes. */
typedef struct {
    uint32_t seq;
    uint16_t len;
    char line[KNOT_LINE_MAX];
} row_t;

/* A board counts its ring in bytes, so this width is part of that count.
 * 4 + 2 + 1,024, rounded up to the struct's alignment. */
_Static_assert(sizeof(row_t) == 1032u, "a page row is 1032 bytes");

static struct {
    row_t *rows;
    unsigned count;
    char *ask;
    size_t ask_cap;
    uint32_t head;          /* the last frame's sequence number */
    uint16_t ask_len;
    bool ask_pending;
    bool ask_image;
    bool image_arm;
    bool cancel_pending;
} g;

/* The transport-bus slot this page holds, so the ring is fed once no matter how
 * many times the server comes up. */
static int g_bus_slot = -1;

/* The conversation, and nothing a page would draw as a second one. A `call view`
 * from the cable, a `mic` transition or a settings reply are the board's other
 * business; letting them into the ring would push an answer out of it.
 *
 * An `err` is the one type that needs its turn id: a refusal with an id belongs
 * to the conversation, while the console's settings rows (`agent.rounds: value
 * refused`, `unknown type`) belong to whoever was typing on the cable, and a
 * page that drew those would put a test run in the middle of the chat. */
static bool carried(const char *t, const char *id)
{
    if (strcmp(t, "err") == 0)
        return id && id[0];

    return strcmp(t, "state") == 0 || strcmp(t, "delta") == 0 ||
           strcmp(t, "drop") == 0 || strcmp(t, "say") == 0 ||
           strcmp(t, "ready") == 0 || strcmp(t, "ask") == 0;
}

/* One frame into the ring. The transport stream's reader calls it; a test that
 * wants the ring without a core calls it directly. */
void knot_web_sink(const char *t, const char *id, const char *line, size_t len)
{
    if (!g.rows || !carried(t, id) || len == 0 || len > KNOT_LINE_MAX)
        return;

    knot_lock();

    row_t *row = &g.rows[g.head % g.count];

    memcpy(row->line, line, len);
    row->len = (uint16_t)len;
    row->seq = ++g.head;

    knot_unlock();
}

static void observe(const char *t, const char *id, const char *line, size_t len)
{
    knot_web_sink(t, id, line, len);
}

/* A row this module is the author of: the question it accepted - the core never
 * echoes an `ask`, because on the cable the asker already knows what it said -
 * and the refusal it has to say when the core will not take one. */
static void note(const char *t, const char *v)
{
    char line[KNOT_LINE_MAX];
    size_t n = knot_frame_encode(line, sizeof line, t, "web", NULL, v);

    /* `web` is not a turn id: it is this face saying the row is its own, so the
     * refusal it reports is not mistaken for the console's. */
    if (n)
        knot_web_sink(t, "web", line, n);
}

unsigned knot_web_init(uint32_t *storage, size_t bytes)
{
    if (!storage)
        return 0;

    const size_t per = sizeof(row_t);

    if (bytes <= per)
        return 0;

    const unsigned count = (unsigned)((bytes - KNOT_LINE_MAX) / per);
    const size_t rest = bytes - (size_t)count * per;

    /* The tail of the buffer is the question slot, and a question is one frame's
     * value plus its NUL. A buffer that cannot hold both is not a ring. */
    if (count < 2 || rest < 768)
        return 0;

    g.rows = (row_t *)storage;
    g.count = count;
    g.ask = (char *)storage + (size_t)count * per;
    g.ask_cap = rest < KNOT_LINE_MAX ? rest : KNOT_LINE_MAX;
    g.head = 0;
    g.ask_len = 0;
    g.ask_pending = false;
    g.ask_image = false;
    g.image_arm = false;
    g.cancel_pending = false;

    /* The frame observer writes from whichever task emits; the page reads from
     * the HTTP task. The lock belongs to the port because only the port knows
     * what a task is. The bus slot is kept so an init that runs twice - a board
     * that reopens its server - subscribes once, not twice. */
    knot_lock_init();
    if (g_bus_slot < 0)
        g_bus_slot = knot_bus_stream_subscribe(observe);

    return count;
}

size_t knot_web_rows(uint32_t since, char *out, size_t cap,
                     uint32_t *cursor, bool *lost)
{
    if (cursor)
        *cursor = 1;
    if (lost)
        *lost = false;

    /* The cursor is the first row this body could not carry. That number is
     * known only after the copy stops, so the rows are written past a lead
     * the envelope then occupies and slid back once the number is known. */
    /* The lead is sized for the envelope's worst case - a ten-digit cursor and
     * the longest of each word - because the rows are staged past it and slid
     * back, so a lead wider than the header would waste the page's own budget. */
    enum { LEAD = 140 };

    if (!out || cap < (size_t)LEAD + 2u)
        return 0;

    bool forgotten = false;
    bool idle = true;
    bool more = false;
    uint32_t next = 1;

    knot_lock();

    const uint32_t head = g.rows ? g.head : 0;
    const uint32_t oldest = g.rows && head > g.count ? head - g.count + 1u : 1u;

    if (since != 0 && since < oldest)
        forgotten = true;

    const uint32_t from = since != 0 && since > oldest ? since : oldest;

    next = head + 1u;
    /* A question the loop has not picked up yet is still a turn the page is
     * waiting on, so busy follows the turn, not the loop's raw state. */
    idle = !knot_turn_busy();

    size_t at = LEAD;

    for (uint32_t seq = from; g.rows && seq <= head; seq++) {
        const row_t *row = &g.rows[(seq - 1u) % g.count];

        if (row->seq != seq || row->len < 2u)
            continue;

        size_t n = row->len;

        if (row->line[n - 1u] == '\n')
            n--;

        /* A comma between rows, then the closing bracket and a terminator. */
        size_t comma = at == (size_t)LEAD ? 0u : 1u;

        if (at + comma + n + 3u > cap) {
            next = seq;         /* this one comes back on the next read */
            break;
        }

        if (comma)
            out[at++] = ',';
        memcpy(out + at, row->line, n);
        at += n;
    }

    more = next != head + 1u;

    knot_unlock();

    /* The words the page shows come from the one composed state, so the page
     * never translates the board's raw states into its own vocabulary. */
    knot_state_view_t st;

    knot_state_read(&st);

    int pn = snprintf(out, LEAD,
                      "{\"cursor\":%u,\"busy\":%s,\"lost\":%s,\"more\":%s,"
                      "\"work\":\"%s\",\"input\":\"%s\",\"output\":\"%s\","
                      "\"voice\":%s,\"rows\":[",
                      (unsigned)next, idle ? "false" : "true",
                      forgotten ? "true" : "false", more ? "true" : "false",
                      knot_work_name(st.work), knot_input_name(st.input),
                      knot_output_name(st.output), st.voice_on ? "true" : "false");

    if (pn < 0 || (size_t)pn >= (size_t)LEAD)
        return 0;

    memmove(out + (size_t)pn, out + LEAD, at - (size_t)LEAD);
    at = (size_t)pn + (at - (size_t)LEAD);
    out[at++] = ']';
    out[at++] = '}';
    out[at] = '\0';

    if (cursor)
        *cursor = next;
    if (lost)
        *lost = forgotten;

    return at;
}

void knot_web_image(bool on)
{
    if (!g.rows)
        return;

    knot_lock();
    g.image_arm = on;
    knot_unlock();
}

bool knot_web_ask(const char *text, size_t len)
{
    if (!g.rows || !text || len == 0 || len >= g.ask_cap)
        return false;

    knot_lock();

    bool waiting = g.ask_pending;

    if (!waiting) {
        memcpy(g.ask, text, len);
        g.ask[len] = '\0';
        g.ask_len = (uint16_t)len;
        g.ask_pending = true;
        g.ask_image = g.image_arm;
    }
    g.image_arm = false;

    knot_unlock();

    return !waiting;
}

void knot_web_cancel(void)
{
    if (!g.rows)
        return;

    knot_lock();
    g.cancel_pending = true;
    knot_unlock();
}

void knot_web_poll(void)
{
    if (!g.rows)
        return;

    /* The loop's own task, so one buffer is enough: the question is copied out
     * under the lock and the HTTP task may refill the slot immediately after. */
    static char text[KNOT_LINE_MAX];
    bool ask = false;
    bool image = false;
    bool cancel;

    knot_lock();

    if (g.ask_pending) {
        memcpy(text, g.ask, (size_t)g.ask_len + 1u);
        ask = true;
        image = g.ask_image;
        g.ask_pending = false;
        g.ask_image = false;
    }

    cancel = g.cancel_pending;
    g.cancel_pending = false;

    knot_unlock();

    if (cancel)
        knot_session_cancel();

    if (ask) {
        if (knot_session_ask(text, strlen(text))) {
            /* A turn, or a reading that may still become one, keeps the page
             * waiting: the turn's own idle is the close. A sentence the board
             * settled itself has no turn and no idle of its own, and the page
             * would otherwise wait forever on the ask it was just shown. */
            bool open = knot_core.has_question ||
                        knot_core.state != KNOT_STATE_IDLE ||
                        knot_wire_page_busy();

            if (image && open)
                knot_loop_attach_image();
            note("ask", text);
            if (!open)
                note("state", "idle");
        } else {
            note("err", knot_state() == KNOT_STATE_IDLE
                            ? "the board did not take the question" : "busy");
        }
    }
}
