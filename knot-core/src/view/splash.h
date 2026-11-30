#ifndef KNOT_VIEW_SPLASH_H
#define KNOT_VIEW_SPLASH_H

#include <stdint.h>

#include "knot/view.h"
#include "face.h"

/* The boot face: the mark, the name and the one line under it.
 *
 * It is a picture face like the canvas - it owns every row of the panel and
 * wears no navigation or status row - so the whole of the boot screen is this module and the
 * bitmap beside it. The layout, the colours and the words live in `splash.c`;
 * the view learns none of them, and a different boot picture never reaches it. */

/* The square the layout reserves for the mark. The built-in table is what the
 * glass shows before the volume is mounted, and what it keeps when `logo.hex`
 * is absent or does not parse. `tools/gen-splash-logo.py` writes the table;
 * `tools/logo-sync.py` writes the file. */
#define KNOT_SPLASH_LOGO_W 128
#define KNOT_SPLASH_LOGO_H 128
#define KNOT_SPLASH_LOGO_BYTES (KNOT_SPLASH_LOGO_W / 8)
#define KNOT_SPLASH_LOGO_SIZE (KNOT_SPLASH_LOGO_H * KNOT_SPLASH_LOGO_BYTES)
#define KNOT_SPLASH_LOGO_PATH "logo.hex"

extern const uint8_t knot_splash_logo[KNOT_SPLASH_LOGO_H][KNOT_SPLASH_LOGO_BYTES];

/* Chosen while `g.face == -1`, which is why it is not in the face table: a face
 * a person cannot switch to is not one of the faces. */
extern const view_face_t view_face_splash;

void splash_set_hint(knot_view_hint_t hint);

/* The line under the mark while the boot works. It replaces the tagline for as
 * long as it is set, so a boot's steps do not stack up on the glass; the tagline
 * comes back when it is cleared. */
void splash_set_status(const char *text, bool strong);

/* Read `logo.hex` once the volume is mounted. A file that parses replaces the
 * built-in mark for the rest of this boot; a missing or empty one is written
 * from that mark. */
void splash_logo_bind(void);

#endif
