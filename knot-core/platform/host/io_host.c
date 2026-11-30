#include "host.h"

#include "knot/frame.h"
#include "knot/io.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool g_capture;
static bool g_armed;

static char g_bytes[32u * 1024u];
static size_t g_bytes_len;
static char g_line[1024];
static size_t g_line_len;

void knot_host_io_capture(bool on)
{
    g_capture = on;
}

const char *knot_host_io_captured(size_t *len)
{
    /* Framed output is bytes, not a string, but a suite reads it with strstr;
     * the terminator sits past the length and never counts against it. */
    g_bytes[g_bytes_len] = '\0';

    if (len)
        *len = g_bytes_len;
    return g_bytes;
}

void knot_host_io_clear(void)
{
    g_bytes_len = 0;
    g_line_len = 0;
}

long knot_io_read(char *buf, size_t cap)
{
    if (!g_armed) {
        int flags = fcntl(STDIN_FILENO, F_GETFL, 0);
        fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK);
        g_armed = true;
    }

    ssize_t n = read(STDIN_FILENO, buf, cap);
    return n > 0 ? (long)n : 0;
}

/* A host build has no socket face: its bytes arrive on stdin, and a machine that
 * wants a socket runs a board. The core asks both faces unconditionally, so the
 * absence is an answer of zero rather than a build-time branch above it. */
long knot_io_read_net(char *buf, size_t cap)
{
    (void)buf;
    (void)cap;
    return 0;
}

long knot_io_write_net(const char *buf, size_t len)
{
    (void)buf;
    (void)len;
    return 0;
}

static bool frames_only(void)
{
    static int on = -1;

    if (on < 0)
        on = getenv("KNOT_FRAMES") != NULL;
    return on != 0;
}

static bool verbose(void)
{
    static int on = -1;

    if (on < 0)
        on = getenv("KNOT_VERBOSE") != NULL;
    return on != 0;
}

static bool io_quiet(void)
{
    static int on = -1;

    if (on < 0)
        on = getenv("KNOT_IO_QUIET") != NULL;
    return on != 0;
}

static void render(const char *line, size_t len)
{
    knot_frame_t f;

    if (!knot_frame_decode(line, len, &f))
        return;

    if (strcmp(f.t, "delta") == 0) {
        fputs(f.v, stdout);
        fflush(stdout);
    } else if (strcmp(f.t, "say") == 0 && !f.v[0]) {
        /* The empty chunk ends the answer: the deltas already printed the
         * words, and only this one closes the line. */
        fputs("\n", stdout);
        fflush(stdout);
    } else if (strcmp(f.t, "err") == 0) {
        printf("\n! %s\n", f.v);
        fflush(stdout);
    } else if (strcmp(f.t, "state") == 0 && verbose()) {
        printf("\n  . %s\n", f.v);
        fflush(stdout);
    }
}

long knot_io_write_all(const char *buf, size_t len)
{
    if (g_capture) {
        size_t room = sizeof g_bytes - 1 - g_bytes_len;

        if (len > room)
            len = room;
        memcpy(g_bytes + g_bytes_len, buf, len);
        g_bytes_len += len;
        return (long)len;
    }

    if (io_quiet())
        return (long)len;

    if (frames_only()) {
        fwrite(buf, 1, len, stdout);
        fflush(stdout);
        return (long)len;
    }

    for (size_t i = 0; i < len; i++) {
        char ch = buf[i];

        if (ch == '\n') {
            render(g_line, g_line_len);
            g_line_len = 0;
        } else if (g_line_len + 1 < sizeof g_line) {
            g_line[g_line_len++] = ch;
        } else {
            g_line_len = 0;
        }
    }
    return (long)len;
}
