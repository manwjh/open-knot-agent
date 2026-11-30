/* Image surfaces a scene may draw.
 *
 * A name and a pointer, not a copy: the camera's frame is 153,600 bytes and the
 * board already owns it, so the canvas's job is to remember where it is. The
 * registry is deliberately small and static; a picture that needs more than four
 * sources is a picture with a layout problem, not a reason to grow the heap.
 *
 * Writes happen under the view's lock (see `knot_view_image`), and reads happen
 * in a band under the same lock (see `knot_canvas_board_band`), so a publish and
 * a paint cannot disagree about which frame is current.
 */
#include "canvas.h"

#include <stdio.h>
#include <string.h>

static knot_canvas_image_t g_image[KNOT_CANVAS_IMAGES];
static uint32_t g_version;

uint32_t knot_canvas_images_version(void)
{
    return g_version;
}

int knot_canvas_image(const char *name, const uint16_t *rgb, int w, int h)
{
    if (!name || !name[0] || !rgb || w <= 0 || h <= 0)
        return -1;
    if (strlen(name) >= KNOT_CANVAS_IMAGE_NAME)
        return -1;

    int free_at = -1;

    for (int i = 0; i < KNOT_CANVAS_IMAGES; i++) {
        if (g_image[i].rgb && strcmp(g_image[i].name, name) == 0) {
            g_image[i].rgb = rgb;
            g_image[i].w = w;
            g_image[i].h = h;
            g_version++;
            return 0;
        }
        if (!g_image[i].rgb && free_at < 0)
            free_at = i;
    }

    if (free_at < 0)
        return -1;

    knot_canvas_image_t *im = &g_image[free_at];

    memset(im, 0, sizeof *im);
    snprintf(im->name, sizeof im->name, "%s", name);
    im->rgb = rgb;
    im->w = w;
    im->h = h;
    g_version++;
    return 0;
}

int knot_canvas_image_find(const char *name)
{
    if (!name || !name[0])
        return -1;

    for (int i = 0; i < KNOT_CANVAS_IMAGES; i++) {
        if (g_image[i].rgb && strcmp(g_image[i].name, name) == 0)
            return i;
    }
    return -1;
}

const knot_canvas_image_t *knot_canvas_image_at(int index)
{
    if (index < 0 || index >= KNOT_CANVAS_IMAGES || !g_image[index].rgb)
        return NULL;
    return &g_image[index];
}
