#include "app_def.h"

#include "knot/audio.h"
#include "knot_internal.h"
#include "tts/tts.h"
#include "voice/chat.h"

/* The agent: the conversation page. It runs turns, owns the chat, and speaks
 * its answers. Leaving it is leaving its voice, so the chat, the answer being
 * spoken and the speech being generated all stop with the page. */

int app_agent_leave(void)
{
    if (knot_chat_on())
        (void)knot_chat_set(false);
    knot_play_stop();
    knot_tts_cancel();
    return 0;
}

knot_app_state_t app_agent_state(void)
{
    /* The agent's service is the turn pipeline, ready whenever its page is up.
     * Busy is not a lifecycle: the turn's work is the status row's word, so the
     * health icon stays still while the board works instead of flickering with
     * every token. */
    return knot_app_is_agent() ? KNOT_APP_ON : KNOT_APP_OFF;
}

void app_agent_key_a(void)
{
    (void)knot_chat_toggle();
}

void app_agent_key_b(void)
{
    /* Half duplex: the B short press is the interrupt, and the answer's voice
     * is part of what it interrupts. */
    if (knot_core.ready &&
        (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question))
        knot_loop_cancel();
    knot_play_stop();
}

void app_agent_stop(void)
{
    if (knot_core.ready &&
        (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question))
        knot_loop_cancel();
    knot_play_stop();
    knot_tts_cancel();
}
