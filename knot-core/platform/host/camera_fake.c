#include "host.h"

#include "knot/camera.h"
#include "knot/store.h"

#include <string.h>

/* The camera the host does not have, made attachable so a suite can prove the
 * vision path without a sensor. Off by default: the host demo and every bank
 * that was written before the camera existed must keep the tool table they had,
 * and a fake that is always present would silently add a row to all of them.
 *
 * The frame is a JPEG's first and last markers around a deterministic fill. It
 * is not a photograph, and nothing on the host decodes it: what a suite reads
 * back is the request framing - the data URL, the base64 and the model - which
 * is the part of a look the firmware owns. */

#define FRAME_BYTES 601u

static bool g_attached;
static unsigned g_captures;

void knot_host_camera_attach(bool on)
{
    g_attached = on;
}

unsigned knot_host_camera_captures(void)
{
    return g_captures;
}

bool knot_camera_present(void)
{
    return g_attached;
}

const char *knot_camera_name(void)
{
    return g_attached ? "FAKE2145" : NULL;
}

int knot_camera_open(void)
{
    return g_attached ? 0 : -1;
}

/* The fake's preview: a small RGB565 gradient, so a suite can drive the
 * terminal's photo row on a host that has no sensor. It is painted once the
 * first frame is taken and kept for the next call, the way the board's own
 * buffer is. */
#define FAKE_FRAME_W 64
#define FAKE_FRAME_H 48

static uint16_t g_frame[FAKE_FRAME_W * FAKE_FRAME_H];

const uint16_t *knot_camera_frame(int *w, int *h)
{
    if (!g_attached || g_captures == 0)
        return NULL;

    for (int y = 0; y < FAKE_FRAME_H; y++) {
        for (int x = 0; x < FAKE_FRAME_W; x++) {
            uint16_t r = (uint16_t)(x * 31 / (FAKE_FRAME_W - 1));
            uint16_t g = (uint16_t)(y * 63 / (FAKE_FRAME_H - 1));
            uint16_t b = (uint16_t)((x + y) % 32);

            g_frame[y * FAKE_FRAME_W + x] =
                (uint16_t)((r << 11) | (g << 5) | b);
        }
    }

    if (w)
        *w = FAKE_FRAME_W;
    if (h)
        *h = FAKE_FRAME_H;
    return g_frame;
}

long knot_camera_capture(const char *full_path)
{
    uint8_t frame[FRAME_BYTES];

    if (!g_attached || !full_path)
        return -1;

    /* A JPEG's two markers at the edges, and a pattern that makes a byte out of
     * place visible in a request dump. The size is above the module's minimum
     * for a real frame, so a host look exercises the same checks a board does. */
    for (size_t i = 0; i < sizeof frame; i++)
        frame[i] = (uint8_t)(i * 7u + 11u);

    frame[0] = 0xFF;
    frame[1] = 0xD8;
    frame[2] = 0xFF;
    frame[3] = 0xE0;
    frame[sizeof frame - 2u] = 0xFF;
    frame[sizeof frame - 1u] = 0xD9;

    const char *root = knot_store_root();
    const char *rel = full_path;

    if (root && root[0] && strncmp(rel, root, strlen(root)) == 0)
        rel += strlen(root);

    while (*rel == '/')
        rel++;

    long wrote = knot_file_write(rel, frame, sizeof frame);

    if (wrote == (long)sizeof frame)
        g_captures++;

    return wrote;
}
