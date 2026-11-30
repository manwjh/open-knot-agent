#include "app_def.h"

#include "knot/audio.h"
#include "knot/settings.h"
#include "knot/state.h"
#include "knot/translate.h"
#include "knot/transform.h"

/* The translate page: two languages on one glass. Entering resumes the last
 * record; the A key opens the ear for one input, and a second press or this
 * app's VAD-silence policy confirms the joined text. The B short press toggles
 * the speaker, and the B long press closes the record and starts a fresh one.
 * Never a turn. */

int app_translate_enter(void)
{
    knot_translate_start();
    /* Re-entering resumes the last record, so a leave (or a reboot) continues
     * the same translation instead of starting a blank page. */
    knot_translate_resume();

    /* A page whose one input is speech opens without a recogniser, says so,
     * and keeps its glass: the archive of earlier exchanges is still worth
     * reading, and a refusal that bounced the person back to the agent would
     * hide the reason. The A key refuses with the same sentence. */
    if (!knot_settings_asr_enabled()) {
        knot_app_refuse("the ASR service is not configured or unavailable");
        knot_state_refuse("the ASR service is not configured or unavailable");
    }
    return 0;
}

int app_translate_leave(void)
{
    knot_translate_stop();
    /* A translation being spoken when the page is left stops with it: the
     * mouth is the one speaker the page borrows, the same as the agent's. */
    knot_play_stop();
    return 0;
}

knot_app_state_t app_translate_state(void)
{
    if (knot_app_armed_for("translate") && !knot_translate_on())
        return KNOT_APP_STARTING;

    if (knot_translate_settling() || knot_transform_busy())
        return KNOT_APP_BUSY;
    if (knot_translate_listening())
        return KNOT_APP_ON;
    return KNOT_APP_OFF;
}

void app_translate_key_a(void)
{
    /* The A key is the input, like the agent's: it opens the ear for one
     * sentence, and a second press confirms it. A sentence still translating
     * is its own settle - a click during it is ignored rather than taking the
     * wire out from under the answer. */
    if (knot_translate_settling() || knot_transform_busy())
        return;

    if (knot_translate_listening())
        (void)knot_translate_input(false);
    else
        (void)knot_translate_input(true);
}

void app_translate_key_b(void)
{
    /* The B key toggles the speaker: on speaks each translation that arrives,
     * off keeps the page silent. It is the same switch the navigation bar's
     * speaker icon reports. */
    (void)knot_translate_say_toggle();
}

void app_translate_stop(void)
{
    /* A long B closes the record: the transcript is archived and cleared, and
     * the page stays up, ready for a fresh record. */
    knot_translate_clear();
}
