#include "channel.h"

#include "bus/bus.h"
#include "knot/board_config.h"
#include "knot_internal.h"

/* The faces this build has. A board with no socket is not a special case: its
 * net face reads zero and discards. A board whose cable is only a log and
 * rescue port leaves it out here, so no business frame blocks on that cable. */
static const struct {
    long (*read)(char *buf, size_t cap);
} FACES[] = {
#if KNOT_BOARD_CABLE_LINK
    { knot_io_read },
#endif
    { knot_io_read_net },
};

#define FACE_COUNT (sizeof FACES / sizeof FACES[0])

/* The face that is not reading, as an index no face has. */
#define NO_FACE FACE_COUNT

/* How long a face may stay silent before the buffer is taken back from it.
 *
 * Silence, not length: the deadline is renewed by every byte the owning face
 * delivers, so a line typed a character at a time survives as long as the typing
 * continues - a settings row is written by hand, and a timer on total duration
 * would cut it in the middle of a word.
 *
 * A second is generous for a stalled frame and still bounded, which is all the
 * waiting face needs. Nothing is lost by making it long: a socket that is not
 * read stops the sender (lwIP closes its window), and the cable's 4 KB ring
 * holds everything a person types. */
#define HOLD_MS 1000u

static knot_channel_line_t g_on_line;

static struct {
    char line[KNOT_LINE_MAX];
    uint16_t len;
    uint8_t from;        /* the face the line in flight belongs to */
    bool dropping;       /* past a limit: discard until the newline */
    uint8_t skip;        /* faces whose half line was lost: discard to the newline */
    uint32_t due_ms;     /* when the line in flight has to be finished by */
} g_in;

void knot_channel_init(void)
{
    g_in.from = NO_FACE;
    g_in.len = 0;
    g_in.dropping = false;
    g_in.skip = 0;
}

void knot_channel_on_line(knot_channel_line_t handler)
{
    g_on_line = handler;
}

/* One byte of whichever face owns the buffer.
 *
 * A line is never shared: the first byte after a newline names the face that
 * owns the buffer until that line ends, and the other face is not read in the
 * meantime. */
static void take(uint8_t from, char ch)
{
    /* The head of this line was lost with the buffer: nothing left of it can be
     * read as a frame, so the rest goes too - up to the newline that ends it. */
    if (g_in.skip & (1u << from)) {
        if (ch == '\n')
            g_in.skip &= (uint8_t)~(1u << from);
        return;
    }

    if (ch == '\n') {
        if (g_in.from == from && !g_in.dropping && g_on_line)
            g_on_line(g_in.line, g_in.len);

        g_in.from = NO_FACE;
        g_in.len = 0;
        g_in.dropping = false;
        return;
    }

    if (g_in.from == NO_FACE) {
        g_in.from = from;
        g_in.len = 0;
        g_in.dropping = false;
        g_in.due_ms = knot_time_mono_ms() + HOLD_MS;
    }

    /* Ownership is already settled: `pump` drains only the face that holds the
     * line, and the block above gave it to this one when nobody held it. */
    if (g_in.dropping)
        return;             /* this face is over a line it could not keep whole */

    if (g_in.len + 1 < sizeof g_in.line) {
        g_in.line[g_in.len++] = ch;
        return;
    }

    /* Over a line, so the frame goes whole - and so does everything up to its
     * newline. Restarting the buffer halfway through would hand the remainder to
     * the frame reader as a frame, which is noise about a line nobody sent. */
    g_in.dropping = true;
    g_in.len = 0;
}

static void drain(uint8_t from)
{
    char buf[96];

    /* Until the face is empty, not one chunk of it. One read per step caps the
     * link at 96 bytes per 10 ms, which is under what the cable itself carries
     * and well under a socket - a 1 KB frame would take a tenth of a second just
     * to reassemble. Both rings are bounded, so this ends. */
    for (;;) {
        long n = FACES[from].read(buf, sizeof buf);

        if (n <= 0)
            return;

        /* Bytes from the face that owns the buffer are what keeps it: the
         * deadline measures silence, so a line that is still arriving is never
         * taken away. */
        if (g_in.from == from)
            g_in.due_ms = knot_time_mono_ms() + HOLD_MS;

        for (long i = 0; i < n; i++)
            take(from, buf[i]);
    }
}

void knot_channel_pump(void)
{
    /* A line whose tail never came is a source that stopped mid-frame. The
     * buffer is one, so it is taken back rather than held against the other face
     * for as long as that source stays quiet - and that source is then read
     * past its newline, because what is left of the line has no head. */
    if (g_in.from != NO_FACE
        && (int32_t)(knot_time_mono_ms() - g_in.due_ms) >= 0) {
        g_in.skip |= (uint8_t)(1u << g_in.from);
        g_in.from = NO_FACE;
        g_in.len = 0;
        g_in.dropping = false;
    }

    /* Which face may read is settled before the read rather than after: the face
     * that has to wait is simply not drained this step, and its bytes are still
     * there on the next one. */
    for (uint8_t i = 0; i < FACE_COUNT; i++) {
        if (g_in.from == NO_FACE || g_in.from == i)
            drain(i);
    }
}

void knot_channel_frame(const char *t, const char *k, const char *id, const char *v)
{
    char line[KNOT_LINE_MAX];
    size_t n = knot_frame_encode(line, sizeof line, t, k, id, v);

    /* One frame, one write: a value that will not fit its line is refused
     * outright, because a half frame is worse than a missing one. */
    if (n == 0) {
        knot_log(KNOT_LOG_WARN, "%s frame too long for a line", t);
        return;
    }

#if KNOT_BOARD_CABLE_LINK
    knot_io_write_all(line, n);
#else
    knot_io_write_net(line, n);
#endif

    /* After the faces, so a reader that keeps a copy is never the reason a frame
     * did not reach the cable or the socket. */
    knot_bus_stream_emit(t, id, line, n);
}
