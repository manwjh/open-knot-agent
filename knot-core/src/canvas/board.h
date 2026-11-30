#ifndef KNOT_CANVAS_BOARD_H
#define KNOT_CANVAS_BOARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "scene.h"

/* The board's one scene, reached through its own lock.
 *
 * Every entry point takes `knot_lock`, so the tool on the loop task and the
 * paint task can call them without agreeing on anything else. That is the whole
 * reason this file exists: the scene itself knows nothing about tasks.
 *
 * The picture outlives a turn: it is cleared by `clear`, put in front by `show`
 * and taken behind by `hide`, never by a turn ending. A canvas that forgot
 * everything between rounds would make "add the humidity curve to the chart"
 * impossible to ask for. */
int knot_canvas_board_script(const char *text, uint32_t now_ms,
                             knot_scene_answer_t *answer, char *why, size_t cap);
void knot_canvas_board_step(uint32_t now_ms);
void knot_canvas_board_band(int y0, int rows, uint16_t *out);
void knot_canvas_board_stat(uint32_t now_ms, unsigned id, char *out, size_t cap);

/* The scene's one-line summary, the head of `stat` without the per-shape list.
 * The handback carries this to the agent instead of cutting a full `stat` on a
 * separator it must not know about. Returns the bytes written. */
size_t knot_canvas_board_summary(uint32_t now_ms, char *out, size_t cap);

/* Put a published image on the board's scene at `x,y` and bring the picture in
 * front. The image must already be in the canvas registry (see
 * `knot_canvas_image`). A second call moves the same shape rather than spending
 * another slot. Answers 0, or -1 when the name is not published or the scene has
 * no room. */
int knot_canvas_board_photo(const char *name, int x, int y, int w, int h);

/* Whether the picture is in front of the panel. The view asks once a frame: a
 * canvas behind the panel is not stepped, so its clock does not run and no band
 * is computed for it. */
bool knot_canvas_board_shown(void);

/* Put it in front or take it behind. Drawing does the first by itself, so this is
 * the person's way back to the face underneath: the keys move what is on the
 * glass, and with a picture on top the move is to the text. */
void knot_canvas_board_show(bool on);

/* Whether a picture exists at all, behind the panel or in front of it. A board
 * whose picture was taken away still has one, and that is the fact the panel and
 * the cable both have to be able to state. */
bool knot_canvas_board_drawn(void);

#endif
