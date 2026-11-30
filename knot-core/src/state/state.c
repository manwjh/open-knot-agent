#include "knot/state.h"

#include "asr/asr.h"
#include "knot/audio.h"
#include "knot/knot.h"
#include "knot/rtos.h"
#include "knot/time.h"
#include "tts/tts.h"
#include "voice/ear.h"
#include "voice/voice.h"

#include <stdio.h>
#include <string.h>

/* The refusal latch: the last intent that could not be honoured, as a short
 * sentence the panel can print. It is a level with a bound, not an event a
 * reader can miss - a refusal stays visible until the next intent clears it or
 * a few seconds pass, whichever comes first. */
#define KNOT_STATE_REFUSE_MS 3000u

static bool g_refused;
static char g_why[64];
static uint32_t g_refuse_at;

void knot_state_refuse(const char *why)
{
    knot_lock();
    g_refused = true;
    g_refuse_at = knot_time_mono_ms();
    snprintf(g_why, sizeof g_why, "%s", why ? why : "");
    knot_unlock();
}

void knot_state_clear(void)
{
    knot_lock();
    g_refused = false;
    g_why[0] = '\0';
    knot_unlock();
}

knot_work_t knot_state_work(bool tool_running, bool answer_owed,
                            bool hearing, bool settling)
{
    if (tool_running)
        return KNOT_WORK_EXEC;
    if (answer_owed)
        return KNOT_WORK_THINK;
    if (hearing || settling)
        return KNOT_WORK_LISTEN;
    return KNOT_WORK_IDLE;
}

knot_input_t knot_state_input(bool asr_audio, bool asr_ending, bool mic_open)
{
    if (asr_audio)
        return KNOT_IN_HEARING;
    if (asr_ending)
        return KNOT_IN_SETTLING;
    if (mic_open)
        return KNOT_IN_ARMING;
    return KNOT_IN_OFF;
}

/* The ear's state, composed from the live modules. The LED is the one surface
 * that reads this axis alone and reads it at 100 Hz, so it gets this lighter
 * entry instead of the full snapshot: the three facts it needs, and none of the
 * refusal latch, the page lifecycle, the mouth or the turn clock. */
knot_input_t knot_state_input_read(void)
{
    const bool asr_audio = knot_asr_busy() &&
                           knot_asr_phase() == KNOT_ASR_PHASE_AUDIO;
    const bool asr_ending = knot_asr_ending();
    const bool mic_open = knot_listening();

    return knot_state_input(asr_audio, asr_ending, mic_open);
}

knot_output_t knot_state_output(bool sound, bool synth)
{
    if (sound)
        return KNOT_OUT_SOUND;
    if (synth)
        return KNOT_OUT_SYNTH;
    return KNOT_OUT_QUIET;
}

const char *knot_work_name(knot_work_t w)
{
    switch (w) {
    case KNOT_WORK_LISTEN: return "LISTEN";
    case KNOT_WORK_THINK:  return "THINK";
    case KNOT_WORK_EXEC:   return "EXEC";
    default:               return "IDLE";
    }
}

const char *knot_input_name(knot_input_t i)
{
    switch (i) {
    case KNOT_IN_ARMING:   return "ARMING";
    case KNOT_IN_HEARING:  return "HEARING";
    case KNOT_IN_SETTLING: return "SETTLING";
    default:               return "OFF";
    }
}

const char *knot_output_name(knot_output_t o)
{
    switch (o) {
    case KNOT_OUT_SYNTH: return "SYNTH";
    case KNOT_OUT_SOUND: return "SOUND";
    default:             return "QUIET";
    }
}

void knot_state_read(knot_state_view_t *out)
{
    knot_agent_status_t agent;
    bool asr_audio;
    bool asr_ending;
    bool mic_open;
    bool sound;
    bool synth;
    bool tool_running;
    bool answer_owed;

    if (!out)
        return;

    memset(out, 0, sizeof *out);

    /* The refusal is a level with a bound, so a stale one dies here rather than
     * waiting for an intent that may never come. */
    knot_lock();
    if (g_refused && knot_time_mono_ms() - g_refuse_at > KNOT_STATE_REFUSE_MS) {
        g_refused = false;
        g_why[0] = '\0';
    }
    out->refused = g_refused;
    if (g_refused)
        snprintf(out->why, sizeof out->why, "%s", g_why);
    knot_unlock();

    /* The ear: speech is being turned into text only while the ASR session is
     * actually sending audio; a microphone that is merely open, or a take being
     * written for nobody to hear, is ARMING and not LISTEN. */
    asr_audio = knot_asr_busy() && knot_asr_phase() == KNOT_ASR_PHASE_AUDIO;
    asr_ending = knot_asr_ending();
    mic_open = knot_listening();

    /* The mouth's activity: an utterance is SYNTH from the moment it is queued
     * or fetched until the player opens, then SOUND. The switch (`voice_on`) is
     * a separate fact. */
    sound = knot_speaking();
    synth = !sound && (knot_tts_busy() || knot_tts_waiting() != 0);

    tool_running = knot_state() == KNOT_STATE_EXECUTE;
    answer_owed = knot_turn_owed();

    out->page = knot_app_name();
    out->page_state = knot_app_state(NULL);
    out->work = knot_state_work(tool_running, answer_owed, asr_audio, asr_ending);
    out->input = knot_state_input(asr_audio, asr_ending, mic_open);
    out->output = knot_state_output(sound, synth);
    out->voice_on = knot_mouth_speak();

    /* The clock the panel shows: the turn's, and only while one is owed. */
    knot_agent_status(&agent);
    out->elapsed_ms = agent.busy ? agent.elapsed_ms : 0;
}
