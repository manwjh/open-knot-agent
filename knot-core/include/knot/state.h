#ifndef KNOT_STATE_H
#define KNOT_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/app.h"

/* The one state a person reads, composed once from the modules below.
 *
 * The board has many facts - the microphone's device state, the loop's seven
 * states, the page's lifecycle, the TTS request's stage. A reader at the glass
 * does not want any of those; it wants the answers to a handful of questions,
 * in words that mean one thing. This module is the only place those words are
 * composed. A panel face, a web page, an endpoint and an LED all read this one
 * snapshot and never assemble their own.
 *
 * The axes are orthogonal on purpose:
 *
 *   work   what the page is doing for the person right now - the foreground.
 *   input  whether speech is being turned into text - the ear.
 *   output whether speech is being produced - the mouth's activity.
 *   voice  whether answers will be spoken at all - the switch, for expectation.
 *
 * `work` and `input` can both be about the ear: `work` says LISTEN only while
 * the input is HEARING or SETTLING, and the nav-row ear icon reads `input`.
 * They restate one fact, they never disagree about it, because both come from
 * the same snapshot.
 *
 * Nothing here writes to a module: it is a read-only projection. The one value
 * it owns is the refusal latch, which an intent's failure path sets and every
 * surface reads.
 */

/* The page's foreground work. Four words, in a fixed precedence: a tool running
 * beats a owed answer, an owed answer beats listening, listening beats idle. */
typedef enum {
    KNOT_WORK_IDLE = 0,   /* nothing owed, nothing heard */
    KNOT_WORK_LISTEN,     /* speech is being turned into text */
    KNOT_WORK_THINK,      /* the person is owed an answer */
    KNOT_WORK_EXEC        /* a tool is running */
} knot_work_t;

/* The ear. OFF when nothing can become text; ARMING while the microphone is
 * open but transcription has not begun; HEARING while audio is being sent;
 * SETTLING while capture is closed and the last words are still arriving. */
typedef enum {
    KNOT_IN_OFF = 0,
    KNOT_IN_ARMING,
    KNOT_IN_HEARING,
    KNOT_IN_SETTLING
} knot_input_t;

/* The mouth's activity, distinct from the switch (`voice`). QUIET when nothing
 * is being produced, SYNTH while an utterance is fetched or queued but not yet
 * sounding, SOUND while the player is emitting samples. */
typedef enum {
    KNOT_OUT_QUIET = 0,
    KNOT_OUT_SYNTH,
    KNOT_OUT_SOUND
} knot_output_t;

typedef struct {
    const char *page;            /* knot_app_name(); the page on the glass */
    knot_app_state_t page_state; /* the page's service lifecycle */
    knot_work_t work;
    knot_input_t input;
    knot_output_t output;
    bool voice_on;               /* the switch: answers will be spoken */
    bool refused;                /* the last intent was refused */
    char why[64];                /* the refusal in a person's words */
    uint32_t elapsed_ms;         /* the turn clock, 0 when no turn is owed */
} knot_state_view_t;

/* Pure projections, so a suite can enumerate every combination and the truth
 * table is a test rather than a hope. `settling` implies the ear is finishing,
 * so it counts as listening. */
knot_work_t knot_state_work(bool tool_running, bool answer_owed,
                            bool hearing, bool settling);
knot_input_t knot_state_input(bool asr_audio, bool asr_ending, bool mic_open);
knot_output_t knot_state_output(bool sound, bool synth);

/* The canonical words, for a panel row, a JSON field and a test to share. */
const char *knot_work_name(knot_work_t w);
const char *knot_input_name(knot_input_t i);
const char *knot_output_name(knot_output_t o);

/* The composed snapshot, read at draw time and never cached. */
void knot_state_read(knot_state_view_t *out);

/* The one axis the user LED reads: the ear's state, composed without the rest
 * of the snapshot. An LED task ticks this at 100 Hz, and it must not pay for
 * the refusal latch, the app's lifecycle, the mouth or the turn clock - so this
 * gathers the three ear facts and projects them, and skips everything
 * `knot_state_read` fills that a lamp has no use for. */
knot_input_t knot_state_input_read(void);

/* The refusal latch. An intent that cannot be honoured sets a short reason a
 * panel can print; it is cleared by the next intent or by `knot_state_clear`. */
void knot_state_refuse(const char *why);
void knot_state_clear(void);

#endif
