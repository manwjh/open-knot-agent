#pragma once

#include <stdint.h>

/* The last frame the board turned into a preview, as 320x240 RGB565. NULL before
 * the first capture. The pixels are the board's own buffer (PSRAM); they stay
 * valid until the next capture. This is how the cable can pull the picture the
 * panel is showing without a second transport. */
const uint16_t *k10_camera_photo(int *w, int *h);
