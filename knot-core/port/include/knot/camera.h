#ifndef KNOT_CAMERA_H
#define KNOT_CAMERA_H

#include <stdbool.h>
#include <stdint.h>

/* The camera a board may have, and the one thing the core asks of it: write a
 * JPEG to a path the volume already holds.
 *
 * This is a port header, not a board header. A build with `CONFIG_KNOT_CAMERA=n`
 * compiles `platform/absent/camera.c` instead of a board's implementation:
 * `present` answers false, so the core never notes the capability, the `look`
 * row is not offered, and no camera code is linked. A board that has a sensor
 * provides this contract, because pins and reset lines are board facts and do
 * not belong in the core.
 *
 * The capture is synchronous and includes waking the sensor, letting exposure
 * settle, taking one frame, encoding it and closing the driver.
 * The tool contract allows a start to do bounded device work; it is the network
 * wait that has to move into `poll`, and it does. */

/* Whether this build was made with a camera. It says the board has one, not
 * that one answered: a sensor that is broken or unplugged is discovered by
 * `open` and `capture`, which report the reason, rather than by hiding the row
 * and leaving a person with no way to diagnose it. */
bool knot_camera_present(void);

/* Wake the sensor. 0 when a frame can be taken; safe to call more than once.
 * The board decides when this happens, so a build that never looks never turns
 * the camera on. */
int knot_camera_open(void);

/* Warm the sensor for the first shutter: open it and settle its exposure now,
 * in the background, so the first capture skips both and lands inside the hot
 * path. Idempotent and safe to call when no camera is present - a board without
 * one simply stays cold, and the first capture pays the settle as before. */
void knot_camera_warm(void);

/* One JPEG written whole to `full_path`, a VFS path with its mount included.
 * Answers the bytes written, or -1. The path is replaced if it exists; the
 * caller owns its name and may remove it.
 *
 * The frame is also left in the board's preview buffer for `knot_camera_frame`
 * to read; the terminal shows it as a row in the conversation, so no
 * full-panel preview covers the words. This is the one shutter - the `look`
 * tool and the photo key both call it. */
long knot_camera_capture(const char *full_path);

/* The RGB565 frame the last capture produced, for a face that wants to draw it
 * smaller than the panel: the photo key inserts a thumbnail into the terminal's
 * conversation, and the terminal scales it to the rows it has. The pixels belong
 * to the board and stay valid until the next capture; NULL when this backend has
 * no preview format or nothing has been taken. */
const uint16_t *knot_camera_frame(int *w, int *h);

/* The sensor's name, `GC2145` for the K10, for the cable and the prompt. NULL
 * when this build has no camera. */
const char *knot_camera_name(void);

#endif
