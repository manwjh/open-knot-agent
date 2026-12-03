#include "app_def.h"

#include "knot/audio.h"
#include "knot/knot.h"
#include "knot/settings.h"
#include "knot/state.h"
#include "knot_internal.h"
#include "tts/tts.h"
#include "voice/chat.h"
#include "voice/ear.h"
#include "voice/voice.h"

#include <string.h>

/* The agenda app: the clock and the schedule read as one surface. Entering it
 * holds no microphone, no turn, no wire, and it never speaks on its own. The A
 * key may borrow the ordinary chat for one command; that invited session has
 * the same interrupt and leaving rules as it has on the agent page. */

int app_agenda_enter(void)
{
    return 0;
}

int app_agenda_leave(void)
{
    if (knot_chat_on())
        (void)knot_chat_set(false);
    knot_play_stop();
    knot_tts_cancel();
    return 0;
}

knot_app_state_t app_agenda_state(void)
{
    if (knot_app_armed_for("agenda") && strcmp(knot_app_name(), "agenda") != 0)
        return KNOT_APP_STARTING;
    if (strcmp(knot_app_name(), "agenda") != 0)
        return KNOT_APP_OFF;
    if (knot_turn_busy() || knot_speaking())
        return KNOT_APP_BUSY;
    return KNOT_APP_ON;
}

void app_agenda_key_a(void)
{
    (void)knot_chat_toggle();
}

void app_agenda_key_b(void)
{
    /* A turn in flight is what B interrupts, the same half-duplex rule as the
     * agent's. With nothing in flight the same key is the mouth's switch: the
     * clock is the board at rest, and a person who wants it quiet should not
     * have to navigate to the agent first. */
    if (knot_core.ready &&
        (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question)) {
        knot_loop_cancel();
        knot_play_stop();
        return;
    }

    if (!knot_core.ready) {
        knot_play_stop();
        return;
    }

    const bool want = !knot_mouth_speak();

    if (want && !knot_settings_tts_enabled()) {
        knot_state_refuse("the TTS service is not configured or unavailable");
        knot_play_stop();
        return;
    }

    knot_mouth_set(want ? 1 : 0);

    if (!want)
        knot_voice_interrupt();
    knot_play_stop();
}

void app_agenda_stop(void)
{
    if (knot_turn_busy())
        knot_loop_cancel();
    knot_play_stop();
    knot_tts_cancel();
}
