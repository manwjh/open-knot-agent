#include "canvas.h"

void knot_canvas_band(const knot_canvas_t *c, int y0, int rows, uint16_t *out)
{
#ifdef KNOT_CANVAS_THORVG
    if (knot_canvas_thorvg_band(c, y0, rows, out) == 0) {
        return;
    }
#endif
    knot_canvas_raster_band(c, y0, rows, out);
}
