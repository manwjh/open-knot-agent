#include "knot/meeting.h"

#include "knot/log.h"

/* A build that turned the speech path off: a meeting is a stream of takes whose
 * words are written down, and there is nothing here to hear them. The fold stays
 * in the tree because a board that links the `voice` row would otherwise need a
 * second shape for its status; this one answers "no meeting" every time. */

static const char WHY[] = "this build has no speech path";

bool knot_meeting_on(void)
{
    return false;
}

bool knot_meeting_paused(void)
{
    return false;
}

bool knot_meeting_settling(void)
{
    return false;
}

bool knot_meeting_open(char *out, size_t cap, size_t *used)
{
    (void)cap;

    if (used)
        *used = 0;
    if (out && cap)
        out[0] = '\0';

    knot_log(KNOT_LOG_WARN, "meeting: %s", WHY);
    return false;
}

void knot_meeting_close(void)
{
}

void knot_meeting_pause(void)
{
}

bool knot_meeting_resume(void)
{
    return false;
}

void knot_meeting_poll(void)
{
}

void knot_meeting_hear(const char *text, size_t n, bool final)
{
    (void)text;
    (void)n;
    (void)final;
}

void knot_meeting_heard(int status, const char *note)
{
    (void)status;
    (void)note;
}

bool knot_meeting_offer(const char *take)
{
    (void)take;
    return false;
}

void knot_meeting_unoffer(void)
{
}

bool knot_meeting_keep(const char *take, const char *words, size_t len, bool ok)
{
    (void)take;
    (void)words;
    (void)len;
    (void)ok;
    return false;
}

const char *knot_meeting_where(void)
{
    return "";
}

size_t knot_meeting_status(char *out, size_t cap)
{
    (void)out;
    (void)cap;
    return 0;
}

bool knot_meeting_summarizing(void)
{
    return false;
}

bool knot_meeting_summary_ready(void)
{
    return false;
}

bool knot_meeting_ended(void)
{
    return false;
}

size_t knot_meeting_summary_text(char *out, size_t cap)
{
    if (out && cap)
        out[0] = '\0';
    return 0;
}

int knot_meeting_rows(void)
{
    return 0;
}

size_t knot_meeting_row(int from_oldest, char *out, size_t cap)
{
    (void)from_oldest;

    if (out && cap)
        out[0] = '\0';
    return 0;
}

uint32_t knot_meeting_row_seq(int from_oldest)
{
    (void)from_oldest;
    return 0;
}

size_t knot_meeting_live(char *out, size_t cap)
{
    if (out && cap)
        out[0] = '\0';
    return 0;
}
