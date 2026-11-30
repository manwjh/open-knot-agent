#include "voice/chat.h"
#include "voice/ear.h"
#include "voice/intake.h"
#include "voice/voice.h"

#include "knot/log.h"

#include <stdio.h>

/* A build that turned the speech path off: no synthesis request, no queue, and
 * no chat key. The microphone and the speaker may still be on - this board has
 * both - but nothing above them turns a take into a question or an answer into
 * a file, so the voice row is not offered and the key says why once.
 *
 * The whole header answers, including the chat key: a key press is a person
 * doing something, and a silent key is the one refusal they cannot see. */

static const char WHY[] = "this build has no speech path";

bool knot_voice_say(const char *text, size_t len)
{
    (void)text;
    (void)len;
    return false;
}

bool knot_voice_say_chosen(const char *text, size_t len)
{
    (void)text;
    (void)len;
    return false;
}

bool knot_voice_chosen(void)
{
    return false;
}

void knot_voice_unchoose(void)
{
}

bool knot_voice_say_stream(const char *text, size_t len)
{
    (void)text;
    (void)len;
    return false;
}

bool knot_voice_unstick(void)
{
    return false;
}

size_t knot_voice_feed(const char *text, size_t len)
{
    (void)text;
    (void)len;
    return 0;
}

void knot_voice_arm(void)
{
}

bool knot_voice_finish(size_t len)
{
    (void)len;
    return false;
}

void knot_voice_drop(void)
{
}

bool knot_voice_streaming(void)
{
    return false;
}

const char *knot_voice_last(void)
{
    return WHY;
}

void knot_voice_poll(void)
{
}

void knot_voice_interrupt(void)
{
}

void knot_voice_stop(void)
{
}

bool knot_voice_busy(void)
{
    return false;
}

/* The one "nothing is on the wire" predicate: a build with no speech path has
 * nothing to sound, transcribe or fetch, so the answer is always quiet. */
bool knot_voice_quiet(void)
{
    return true;
}

size_t knot_voice_status(char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;

    return (size_t)snprintf(out, cap, "off (this build has no speech path)");
}

bool knot_chat_on(void)
{
    return false;
}

bool knot_chat_set(bool on)
{
    (void)on;

    /* The one place a person can press something that has nowhere to go: the
     * key is on the board, the microphone opens, and nothing downstream would
     * carry the words. Better a line that says so than a key that looks dead. */
    knot_log(KNOT_LOG_WARN, "chat: %s", WHY);
    return false;
}

bool knot_chat_confirm(void)
{
    return false;
}

bool knot_chat_toggle(void)
{
    (void)knot_chat_set(true);
    return false;
}

void knot_ear_boot(void)
{
}

void knot_ear_key(bool down)
{
    (void)down;
}

bool knot_ear_set(int sink, const char *path)
{
    (void)sink;
    (void)path;
    return false;
}

int knot_ear_armed(void)
{
    return KNOT_EAR_KEEP;
}

const char *knot_ear_path(void)
{
    return "";
}

const char *knot_ear_who(void)
{
    return "";
}

/* A build with no speech path has no ear to open the microphone for; the
 * cable's `hear to=cable` and a page that stops listening must close it. */
bool knot_ear_wants_mic(void)
{
    return false;
}

bool knot_ear_keep_line(const char *text, size_t n)
{
    (void)text;
    (void)n;
    return false;
}

bool knot_ear_keep_line_to(const char *path, const char *text, size_t n)
{
    (void)path;
    (void)text;
    (void)n;
    return false;
}

void knot_mouth_set(int on)
{
    (void)on;
}

bool knot_mouth_speak(void)
{
    return false;
}

const char *knot_mouth_who(void)
{
    return "";
}

void knot_intake_poll(void)
{
}

void knot_intake_confirm(void)
{
}

void knot_intake_cancel(void)
{
}

bool knot_intake_file(const char *path)
{
    (void)path;
    return false;
}

size_t knot_intake_status(char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;

    return (size_t)snprintf(out, cap, "off (this build has no speech path)");
}
