#include "voice/chat.h"

#include "voice/ear.h"
#include "voice/intake.h"
#include "voice/owner.h"
#include "voice/voice.h"

#include "knot/app.h"
#include "knot/audio.h"
#include "knot/log.h"
#include "knot/meeting.h"
#include "knot/settings.h"
#include "knot/state.h"
#include "knot/translate.h"
#include "knot_internal.h"

/* The chat key's state. One flag, written by the panel's task when the key goes
 * down and read by the transcription on the loop, which is the same split the
 * recorder and the player already keep for their own switches: an intention is
 * written where it is asked for, and the task that owns the device makes it
 * true on its next frame.
 *
 * Nothing else is stored, because there is nothing else to remember: the
 * microphone says whether it is open, the bar says whether it is listening, and
 * this flag says whether the words are meant for the board. */

static volatile bool g_on;

/* The A-key chat is the turn owner: VAD silence ends its input after the room
 * has held speech, and the words become a question. */
static const knot_voice_owner_t TURN_OWNER = {
    .name = "turn",
    .auto_end = true,
    .commit = knot_turn_commit,
};

bool knot_chat_on(void)
{
    return g_on;
}

static bool chat_set(bool on, bool confirm)
{
    knot_mic_view_t mic;

    if (on == g_on)
        return true;

    /* A meeting is the same microphone, and its takes are minutes rather than
     * questions. Neither a press that would open the room nor one that would
     * close it belongs to a conversation while that is going on. */
    if (knot_meeting_on()) {
        knot_log(KNOT_LOG_WARN, "chat: a meeting owns the microphone");
        knot_state_refuse("MEETING OWNS THE MIC");
        return g_on;
    }

    if (knot_translate_listening()) {
        knot_log(KNOT_LOG_WARN, "chat: the translate page owns the microphone");
        knot_state_refuse("TRANSLATE OWNS THE MIC");
        return g_on;
    }

    if (on) {
        /* The capability before the device: a board with no recogniser has no
         * reason to open the microphone for words, and the refusal names the
         * setting rather than a hardware fault nobody can repair. */
        if (!knot_settings_asr_enabled()) {
            knot_log(KNOT_LOG_WARN, "chat: asr.enable is off");
            knot_state_refuse("the ASR service is not configured or unavailable");
            return false;
        }

        /* The view answers false on a build with no microphone, which is the
         * one refusal the recorder cannot make for itself: it only knows about
         * the volume. */
        if (!knot_mic_view(&mic)) {
            knot_log(KNOT_LOG_WARN, "chat: this board has no microphone");
            knot_state_refuse("NO MICROPHONE");
            return false;
        }

        /* The chat key outranks the turn it interrupts. A press while the agent
         * is answering stops the turn first - the words are dropped, not held,
         * because speaking is the new intent - and `knot_voice_listen` below
         * stops the voice. The turn's own cancel lands on the loop's next step,
         * which only clears turn state, so the ear opened here stays open. */
        if (knot_core.ready &&
            (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question))
            knot_loop_cancel();

        /* Half duplex is inside this one entry: opening the ear stops the
         * answer that is sounding, then opens the microphone. */
        if (!knot_voice_listen(true)) {
            knot_log(KNOT_LOG_WARN, "chat: the microphone will not open");
            knot_state_refuse("MIC DID NOT OPEN");
            return false;
        }

        g_on = true;
        knot_state_clear();
        knot_ear_key(true);
        knot_voice_owner_set(&TURN_OWNER);
        knot_intake_reset();

        /* The canvas page already holds the microphone by being up (its
         * `base`), so the chat does not claim it again under the agent's name:
         * that claim is always refused and logged as if something failed. The
         * agenda's invited turn still runs on the agent's path, so it keeps the
         * ordinary claim. */
        if (!knot_app_is_canvas()) {
            char why[96];

            if (knot_res_claim("tui", KNOT_RES_MIC | KNOT_RES_ASR,
                               why, sizeof why) != 0)
                knot_log(KNOT_LOG_WARN, "chat: %s", why);
        }

        knot_log(KNOT_LOG_INFO, "chat: on; the next press confirms the input");

        /* The input half is what this key owns. An answer that is already going
         * out as text is a setting a person chose, and a key that silently
         * reversed it would be the wrong kind of surprise - but a chat with no
         * voice is worth saying out loud once. */
        if (!knot_settings_voice_speak())
            knot_log(KNOT_LOG_INFO, "chat: voice.speak is off, so only the input is on");

        return true;
    }

    if (confirm)
        knot_intake_confirm();
    else
        knot_intake_cancel();

    g_on = false;
    knot_ear_key(false);
    knot_voice_owner_set(NULL);
    if (!knot_app_is_canvas())
        knot_res_release("tui", KNOT_RES_MIC | KNOT_RES_ASR);

    /* No new audio is captured after this edge. Confirmation drains the ASR
     * window on the loop; cancellation interrupts it there instead. */
    knot_voice_listen(false);
    knot_log(KNOT_LOG_INFO, confirm ? "chat: confirming" : "chat: off");
    return true;
}

bool knot_chat_set(bool on)
{
    return chat_set(on, false);
}

bool knot_chat_confirm(void)
{
    return chat_set(false, true);
}

bool knot_chat_toggle(void)
{
    if (g_on)
        (void)knot_chat_confirm();
    else
        (void)knot_chat_set(true);
    return g_on;
}
