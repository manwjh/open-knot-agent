#ifndef KNOT_CANVASAPP_H
#define KNOT_CANVASAPP_H

#include <stdbool.h>
#include <stddef.h>

/* The canvas app: the whiteboard as its own page, running turns on the same
 * loop with a thin system line and the one `screen` tool. Nothing it does is
 * written to the journal: the picture - the scene - is its memory, and a later
 * sentence reads what is drawn back with `screen stat` rather than from any
 * history. That is the whole of why it is cheaper and cleaner than a turn on
 * the agent page.
 *
 * The prompt is fixed in firmware: who the whiteboard is and how it works.
 * The drawing language lives in the `screen` tool's schema, not here. It never
 * loads SOUL, the agent roster, skills, memory seeds or the clue list, because
 * none of those describe a whiteboard. */

/* The longest the fixed prompt may be; the built-in string is shorter. */
#define KNOT_CANVAS_PROMPT_MAX 1536u

/* Whether the canvas app is the page. */
bool knot_canvas_on(void);

/* Enter and leave. Enter does not open the microphone: a cold page has nothing
 * to listen to, and ambient noise would otherwise become a drawing. Leave
 * cancels a turn in flight and keeps the picture: the scene outlives the page
 * and is emptied only by `clear` or a reboot. */
void knot_canvas_start(void);
void knot_canvas_stop(void);

/* Whether a voice turn may open on this page. True only while the page is
 * engaged: for the span of one instruction - one turn, or one spoken page act
 * (away / clear / a shape the words name) - and no longer. A cold page refuses
 * the room's noise, and one instruction does not leave the microphone open for
 * the next. */
bool knot_canvas_wants_voice(void);

/* Engage the page for one instruction: the person is present and the
 * microphone may open a turn. A turn that opened on it, and the A key's press,
 * both call this. The matching `knot_canvas_voice_disengage` runs when the
 * instruction is done, so the next one wants the A key again. */
void knot_canvas_voice_engage(void);

/* Drop the engagement once the one instruction is spent: the microphone is no
 * longer the page's, and the next spoken instruction wants the A key first. */
void knot_canvas_voice_disengage(void);

/* The thin system line, one fixed string. */
const char *knot_canvas_prompt(void);

#endif
