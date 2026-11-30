#ifndef KNOT_BOARD_CONFIG_HOST_H
#define KNOT_BOARD_CONFIG_HOST_H

/* The host is not a board: it has no pins, no card and no radio, and the facts it
 * can answer are the ones a build needs before anything runs. The rest of the
 * core's questions are never asked here, because the files that ask them - the
 * ESP32 backend - are not part of this build.
 *
 * A backend a board does not have is the same story in the other direction: the
 * absent backends under `platform/absent/` answer "no" and ask nothing. */

/* The panel the RAM framebuffer stands in for. The environment block says the
 * same numbers in words; this is what the view and the canvas lay out against. */
#define KNOT_BOARD_PANEL_WIDTH  320
#define KNOT_BOARD_PANEL_HEIGHT 240

/* The suites capture the cable's frames; TCP is a real board's second face. */
#define KNOT_BOARD_CABLE_LINK   1

/* The host's memory is ordinary RAM, and the suites run the same caching path a
 * board with external RAM runs; a host that answered 0 would leave that path
 * unbuilt on the only machine the tests can use. */
#define KNOT_BOARD_EXT_RAM 1

#endif
