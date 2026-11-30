/* Render one canvas script to a PPM using the host or an optional native ThorVG
 * backend. `make canvas CANVAS_SCRIPT='...'` writes build/canvas.ppm. */
#include "canvas/canvas.h"
#include "canvas/curve.h"
#include "canvas/scene.h"
#include "view/font.h"

#include <stdio.h>
#include <string.h>

static knot_scene_t g_scene;
static uint16_t g_frame[KNOT_CANVAS_WIDTH * KNOT_CANVAS_HEIGHT];
static uint16_t g_image[32 * 32];

static void publish_image(void)
{
    static const uint16_t colours[4] = { 0xF800u, 0x07E0u, 0x001Fu, 0xFFE0u };

    for (int y = 0; y < 32; y++) {
        for (int x = 0; x < 32; x++) {
            g_image[y * 32 + x] = colours[(y >= 16) * 2 + (x >= 16)];
        }
    }
    knot_canvas_image("camera", g_image, 32, 32);
}

static int write_ppm(const char *path)
{
    FILE *f = fopen(path, "wb");

    if (!f) {
        return -1;
    }
    fprintf(f, "P6\n%d %d\n255\n", KNOT_CANVAS_WIDTH, KNOT_CANVAS_HEIGHT);
    for (size_t i = 0; i < sizeof g_frame / sizeof g_frame[0]; i++) {
        const uint16_t px = g_frame[i];

        fputc(((px >> 11) & 31) * 255 / 31, f);
        fputc(((px >> 5) & 63) * 255 / 63, f);
        fputc((px & 31) * 255 / 31, f);
    }
    return fclose(f);
}

int main(int argc, char **argv)
{
    static const char DEMO[] =
        "paper w; title \"Agent canvas\" n; image camera 40,180 330,500; "
        "rect 250,220 610,480 r; label 2 \"box\"; circle 760,330 150 b; "
        "path 100,700 c 6; to 350,580; to 650,760; to 900,620; "
        "text 380,770 \"draw / edit / play\" n";
    const char *script = argc > 1 ? argv[1] : DEMO;
    const char *out = argc > 2 ? argv[2] : "build/canvas.ppm";
    const knot_glyphs_t fonts = { KNOT_FONT_CELL_H, knot_font_glyph };
    knot_scene_answer_t answer;
    char why[256] = "";

    knot_canvas_glyphs(&fonts);
    knot_scene_plot(&knot_curve_plot);
    publish_image();
    knot_scene_reset(&g_scene);
    if (knot_scene_script(&g_scene, script, 0, &answer, why, sizeof why) < 0) {
        fprintf(stderr, "canvas: %s\n", why);
        return 1;
    }
    for (int y = 0; y < KNOT_CANVAS_HEIGHT; y += 8) {
        int rows = KNOT_CANVAS_HEIGHT - y < 8 ? KNOT_CANVAS_HEIGHT - y : 8;

        knot_canvas_band(&g_scene.canvas, y, rows,
                         g_frame + (size_t)y * KNOT_CANVAS_WIDTH);
    }
    if (write_ppm(out) != 0) {
        fprintf(stderr, "canvas: cannot write %s\n", out);
        return 1;
    }
    knot_scene_stat(&g_scene, 0, 0, why, sizeof why);
    puts(why);
    printf("canvas: %s\n", out);
    return 0;
}
