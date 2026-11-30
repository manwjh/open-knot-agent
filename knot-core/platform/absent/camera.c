#include "knot/camera.h"

#include <stddef.h>

/* A board without a camera, or a build that turned `KNOT_CAMERA` off.
 *
 * The functions exist so the core links without a board implementation, and
 * `present` is the answer that keeps the row out of the table. Nothing here
 * logs: a board that never had a camera should not report a missing one on
 * every boot. */

bool knot_camera_present(void)
{
    return false;
}

int knot_camera_open(void)
{
    return -1;
}

void knot_camera_warm(void)
{
}

long knot_camera_capture(const char *full_path)
{
    (void)full_path;
    return -1;
}

const uint16_t *knot_camera_frame(int *w, int *h)
{
    (void)w;
    (void)h;
    return NULL;
}

const char *knot_camera_name(void)
{
    return NULL;
}
