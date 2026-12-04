#include "app_def.h"

#include "knot/latency.h"
#include "knot/meeting.h"
#include "knot/settings.h"
#include "knot/state.h"
#include "knot_internal.h"

/* The meeting app: the page is the folder, and the folder is asynchronous. A
 * start arms the folder's open; the loop opens it on the next step. Leaving a
 * meeting that is open first pauses it - the last sentence is flushed, but the
 * folder and its state file stay so re-entering resumes it - so the page switch
 * waits a step or two. A stop from B long or the cable finalizes instead, and
 * that is the only end: A short is the ear - it opens an idle or paused meeting
 * and closes an open one - and B short is the page's own pause/resume. Neither
 * short press stops. The flags below hold that in-flight state, and they are
 * why this app carries the callbacks it does. */

static bool g_meeting_arm;       /* a start asked the loop to open the folder */
static bool g_meeting_stopping;  /* a stop is closing the folder */
static bool g_meeting_pausing;   /* leaving the page paused, not stopped */

void knot_app_meeting_abandon(void)
{
    g_meeting_arm = false;
    g_meeting_stopping = false;
    g_meeting_pausing = false;
}

void knot_app_meeting_cancel(void)
{
    g_meeting_arm = false;
    g_meeting_stopping = false;
    g_meeting_pausing = false;
}

int knot_app_meeting_start(void)
{
    /* A meeting is minutes written from a recognizer's sentences: with the
     * capability off there is nothing to start, and the refusal names the
     * missing service rather than a folder that would open empty. */
    if (!knot_settings_asr_enabled()) {
        knot_app_refuse("the ASR service is not configured or unavailable");
        knot_state_refuse("the ASR service is not configured or unavailable");
        return -1;
    }

    /* The ended page is still showing the summary it owes. Starting under it
     * would clear the page and abandon the write, so the page is left alone
     * until the summary has landed - whether the request came from A, from B
     * long or from the cable. The summary page is the one thing a key cannot
     * interrupt: it is the meeting's only remaining words. */
    if (knot_meeting_ended() && !knot_meeting_summary_ready()) {
        knot_app_refuse("the meeting summary is still being written");
        knot_state_refuse("the meeting summary is still being written");
        return -1;
    }

    int rc = knot_app_request("meeting");

    if (rc != 0)
        return rc;

    /* The request cleared the arm: a page ask is not a start. This is. The
     * latency chain begins here, whether the start came from a key press or
     * from the cable: a start that only re-arms an open meeting would rewrite
     * a baseline that never moves. */
    if (!knot_meeting_on()) {
        knot_latency_reset();
        knot_latency_ts(KNOT_LAT_KEY);
    }

    g_meeting_arm = true;
    knot_app_fault_clear();
    return 0;
}

int knot_app_meeting_stop(void)
{
    /* A stop ends the meeting whether it is recording or paused. Idle (nothing
     * open) is not a stop. */
    if (!knot_meeting_on() && !knot_meeting_paused()) {
        g_meeting_stopping = false;
        return 0;
    }

    g_meeting_stopping = true;
    return 0;
}

int knot_app_meeting_toggle(void)
{
    if (g_meeting_stopping)
        return 0;

    if (knot_meeting_on())
        return knot_app_meeting_stop();

    return knot_app_meeting_start();
}

bool knot_app_meeting_stopping(void)
{
    return g_meeting_stopping;
}

/* A short is the ear, the same gesture every page carries: a closed ear opens
 * (an idle page opens a folder, a paused one resumes) and an open ear closes
 * into a pause. The meeting keeps its folder either way; A never ends it. */
void app_meeting_key_a(void)
{
    if (g_meeting_stopping || g_meeting_pausing || knot_meeting_settling())
        return;

    if (knot_meeting_on())
        g_meeting_pausing = true;
    else
        (void)knot_app_meeting_start();
}

/* B short is the pause/resume key: recording pauses, paused resumes. An idle
 * page has nothing for it - A short is the start. */
void app_meeting_key_b(void)
{
    if (g_meeting_stopping || g_meeting_pausing || knot_meeting_settling())
        return;

    if (knot_meeting_on()) {
        g_meeting_pausing = true;
    } else if (knot_meeting_paused()) {
        (void)knot_app_meeting_start();
    }
}

int app_meeting_enter(void)
{
    /* The page is the folder, and it opens either way. A board with no
     * recogniser shows the page with the reason on it: what a meeting needs is
     * speech, so there is nothing else the page could do, but the person can
     * read why the key refuses. */
    if (!knot_settings_asr_enabled()) {
        knot_app_refuse("the ASR service is not configured or unavailable");
        knot_state_refuse("the ASR service is not configured or unavailable");
        g_meeting_arm = false;
        return 0;
    }

    /* A paused meeting resumes when its page comes back; a fresh page has no
     * state file and stays idle. */
    if (!knot_meeting_on())
        (void)knot_meeting_resume();

    if (g_meeting_arm && !knot_meeting_on()) {
        char said[160];
        size_t n = 0;

        if (!knot_meeting_open(said, sizeof said, &n)) {
            knot_app_refuse(n > 0 ? said : "the meeting was refused");
            knot_state_refuse(n > 0 ? said : "MEETING REFUSED");
            g_meeting_arm = false;
            return -1;
        }
    }

    g_meeting_arm = false;
    return 0;
}

int app_meeting_leave(void)
{
    /* A start that was armed but never taken is dropped: leaving the page
     * abandons it. */
    g_meeting_arm = false;

    if (!knot_meeting_on())
        return 0;

    /* A stop already in flight runs to its finish; the target still waits. */
    if (g_meeting_stopping)
        return 1;

    /* Leaving the page pauses, not stops: the folder and its state file stay,
     * and re-entering resumes the same meeting. The live session settles the
     * same way a stop settles it, so the target stays armed meanwhile. */
    g_meeting_pausing = true;
    return 1;   /* pausing; the target stays armed */
}

bool app_meeting_poll(void)
{
    /* A meeting that has finished its last sentence holds the microphone no
     * longer; this is the release the close cannot do while it is settling. */
    if (!knot_meeting_on() && !knot_meeting_settling())
        knot_res_release("meeting", KNOT_RES_MIC | KNOT_RES_ASR);

    /* The explicit stop keeps the meeting page up. B long or the cable asks for
     * it, and the loop closes the folder - which asks the model for the summary
     * the page then shows. A sentence still arriving holds the close until its
     * final, so the request stays here until the meeting is really off. */
    if (g_meeting_stopping) {
        if (!knot_meeting_on() && !knot_meeting_paused()) {
            g_meeting_stopping = false;
            return true;
        }

        if (knot_core.state == KNOT_STATE_EXECUTE)
            return true;

        if (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question) {
            knot_loop_cancel();
            return true;
        }

        knot_meeting_close();
        if (!knot_meeting_on() && !knot_meeting_paused())
            g_meeting_stopping = false;
        return true;
    }

    /* Leaving the page - or a short press - pauses instead of stopping: the
     * folder and its state file stay, and the same settle as a close frees the
     * wire before the target app can take it. */
    if (g_meeting_pausing) {
        if (!knot_meeting_on()) {
            g_meeting_pausing = false;
            return true;
        }

        if (knot_core.state == KNOT_STATE_EXECUTE)
            return true;

        if (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question) {
            knot_loop_cancel();
            return true;
        }

        knot_meeting_pause();
        if (!knot_meeting_on())
            g_meeting_pausing = false;
        return true;
    }

    return false;
}

knot_app_state_t app_meeting_state(void)
{
    if (g_meeting_stopping || g_meeting_pausing || knot_meeting_settling())
        return KNOT_APP_STOPPING;

    /* A page ask is not a start. Starting is the armed folder, and an idle
     * meeting page is off: the service is not running. */
    if (g_meeting_arm && !knot_meeting_on())
        return KNOT_APP_STARTING;

    return knot_meeting_on() ? KNOT_APP_ON : KNOT_APP_OFF;
}

void app_meeting_stop(void)
{
    /* B long on the ended page starts the next meeting once the summary has
     * landed; while it is still being written the start is refused, so the
     * page is not cleared under the reader. */
    if (!knot_meeting_on() && knot_meeting_ended()) {
        (void)knot_app_meeting_start();
        return;
    }

    /* B long ends the meeting only when it is not recording: a meeting still
     * on must be paused first, so a stray hold never deletes the room's words.
     * Idle has nothing to end. */
    if (knot_meeting_on())
        return;

    (void)knot_app_meeting_stop();
}
