#include "asr/asr.h"

#include "knot/log.h"

#include <stdio.h>

/* A build that turned the speech path off. The header still answers, so a
 * caller links and is told there is nothing here. */

static const char WHY[] = "this build has no speech path";

static char g_note[96];

bool knot_asr_open(knot_asr_fmt_t fmt, const knot_asr_sink_t *sink)
{
    (void)fmt;
    (void)sink;
    knot_log(KNOT_LOG_WARN, "asr: %s", WHY);
    snprintf(g_note, sizeof g_note, "%s", WHY);
    return false;
}

bool knot_asr_begin(void)
{
    knot_log(KNOT_LOG_WARN, "asr: %s", WHY);
    snprintf(g_note, sizeof g_note, "%s", WHY);
    return false;
}

bool knot_asr_begin_preroll(void)
{
    return knot_asr_begin();
}

bool knot_asr_open_file(const char *path, knot_asr_fmt_t fmt,
                        const knot_asr_sink_t *sink)
{
    (void)path;
    (void)fmt;
    (void)sink;
    knot_log(KNOT_LOG_WARN, "asr: %s", WHY);
    snprintf(g_note, sizeof g_note, "%s", WHY);
    return false;
}

void knot_asr_write(const int16_t *pcm, size_t samples)
{
    (void)pcm;
    (void)samples;
}

void knot_asr_end(void)
{
}

void knot_asr_poll(void)
{
}

void knot_asr_interrupt(void)
{
}

/* A build with no session has nothing to cancel and nothing to end; the
 * request is dropped rather than logged, because the caller may be the panel
 * task on every frame of a page that is not even listening. */
void knot_asr_interrupt_async(void)
{
}

void knot_asr_end_async(void)
{
}

bool knot_asr_busy(void)
{
    return false;
}

bool knot_asr_capturing(void)
{
    return false;
}

bool knot_asr_ending(void)
{
    return false;
}

const char *knot_asr_last(void)
{
    return "";
}

const char *knot_asr_note(void)
{
    return g_note[0] ? g_note : WHY;
}

knot_fail_t knot_asr_fail(void)
{
    return KNOT_FAIL_MODEL;
}

const char *knot_asr_language(void)
{
    return "";
}

void knot_asr_explain(const char *why)
{
    if (!why)
        return;

    snprintf(g_note, sizeof g_note, "%s", why);
}

uint32_t knot_asr_dropped(void)
{
    return 0;
}

knot_asr_phase_t knot_asr_phase(void)
{
    return KNOT_ASR_PHASE_IDLE;
}

const char *knot_asr_take(void)
{
    return "";
}

size_t knot_asr_status(char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;

    out[0] = '\0';
    return 0;
}
