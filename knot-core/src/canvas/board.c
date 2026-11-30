#include "board.h"

#include "scene.h"

#include "knot/board_config.h"
#include "knot/log.h"
#include "knot/rtos.h"
#include "knot/time.h"

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

static knot_scene_t g_scene KNOT_EXT_RAM_BSS;

int knot_canvas_board_script(const char *text, uint32_t now_ms,
                             knot_scene_answer_t *answer, char *why, size_t cap)
{
    int queued;

    knot_lock();
    queued = knot_scene_script(&g_scene, text, now_ms, answer, why, cap);
    knot_unlock();
    return queued;
}

void knot_canvas_board_step(uint32_t now_ms)
{
    static uint32_t behind_since;

    knot_lock();
    knot_scene_step(&g_scene, now_ms);

    /* A replay that is due but has not landed is the one failure a person cannot
     * see: the panel looks like a picture, the log says the script was taken, and
     * nothing arrives. Said once per stall, not once per frame. */
    if (knot_scene_late(&g_scene, now_ms)) {
        if (!behind_since) {
            behind_since = now_ms;
        } else if (now_ms - behind_since > 2000) {
            behind_since = now_ms;
            knot_log(KNOT_LOG_ERROR,
                     "canvas: scene stalled t %u cursor %d count %d shapes %d",
                     (unsigned)knot_scene_elapsed(&g_scene, now_ms),
                     g_scene.cursor, g_scene.count, g_scene.canvas.count);
        }
    } else {
        behind_since = 0;
    }
    knot_unlock();
}

void knot_canvas_board_band(int y0, int rows, uint16_t *out)
{
    knot_lock();
    knot_canvas_band(&g_scene.canvas, y0, rows, out);
    knot_unlock();
}

void knot_canvas_board_stat(uint32_t now_ms, unsigned id, char *out, size_t cap)
{
    knot_lock();
    knot_scene_stat(&g_scene, now_ms, id, out, cap);
    knot_unlock();
}

size_t knot_canvas_board_summary(uint32_t now_ms, char *out, size_t cap)
{
    size_t n;

    knot_lock();
    n = knot_scene_summary(&g_scene, now_ms, out, cap);
    knot_unlock();
    return n;
}

int knot_canvas_board_photo(const char *name, int x, int y, int w, int h)
{
    const int index = knot_canvas_image_find(name);

    if (index < 0)
        return -1;

    knot_lock();
    int id = knot_scene_image(&g_scene, index, x, y, w, h, knot_time_mono_ms());

    if (id >= 0)
        knot_scene_show(&g_scene, true);
    knot_unlock();
    return id >= 0 ? 0 : -1;
}

bool knot_canvas_board_shown(void)
{
    bool shown;

    knot_lock();
    shown = knot_scene_shown(&g_scene);
    knot_unlock();
    return shown;
}

void knot_canvas_board_show(bool on)
{
    knot_lock();
    knot_scene_show(&g_scene, on);
    knot_unlock();
}

bool knot_canvas_board_drawn(void)
{
    bool drawn;

    knot_lock();
    drawn = knot_scene_drawn(&g_scene);
    knot_unlock();
    return drawn;
}
