#include "app_def.h"

#include "knot/audio.h"
#include "knot/canvasapp.h"
#include "knot/view.h"
#include "knot_internal.h"
#include "tts/tts.h"
#include "voice/chat.h"

/* The canvas app: the whiteboard as its own page, running turns on the same
 * loop with a thin system line and the one `screen` tool. Entering does not
 * open the microphone - a cold page has nothing to listen to - so its A short
 * is the same conversation key the agent wears. */

int app_canvas_enter(void)
{
    knot_canvas_start();
    return 0;
}

int app_canvas_leave(void)
{
    knot_canvas_stop();

    /* The canvas borrows the agent's chat key, so leaving the page leaves that
     * chat too, the same way the agent's own leave does: the ear, the answer
     * being spoken and the speech being generated all stop with the page. */
    if (knot_chat_on())
        (void)knot_chat_set(false);
    knot_play_stop();
    knot_tts_cancel();
    return 0;
}

knot_app_state_t app_canvas_state(void)
{
    if (knot_app_armed_for("canvas") && !knot_canvas_on())
        return KNOT_APP_STARTING;

    if (knot_canvas_on()) {
        const bool working = knot_core.state != KNOT_STATE_IDLE ||
                             knot_core.has_question;
        return working ? KNOT_APP_BUSY : KNOT_APP_ON;
    }
    return KNOT_APP_OFF;
}

void app_canvas_key_a(void)
{
    /* The A key is the same conversation key the agent wears, but one press
     * engages the voice for exactly one instruction: opening the chat engages
     * the cold page, and the closing press - or the instruction finishing on
     * its own - drops the engagement, so the next instruction wants the A key
     * again. */
    if (knot_chat_toggle())
        knot_canvas_voice_engage();
    else
        knot_canvas_voice_disengage();
}

static void cancel_turn(void)
{
    if (knot_core.ready &&
        (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question))
        knot_loop_cancel();
}

void app_canvas_key_b(void)
{
    /* The B short is the interrupt, the same half-duplex rule as the agent's:
     * the answer's voice is part of what it interrupts. */
    cancel_turn();
    knot_play_stop();
}

void app_canvas_stop(void)
{
    cancel_turn();
    knot_play_stop();
    knot_tts_cancel();
}

void app_canvas_post(void)
{
    /* The canvas page is the picture itself: entering it brings the board in
     * front, blank or already drawn. The face switch above hid it; this brings
     * it back, and the scene outlives the page. */
    char why[128];

    (void)knot_view_canvas_front(why, sizeof why);
}
