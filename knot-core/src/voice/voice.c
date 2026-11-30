#include "voice/voice.h"

#include "asr/asr.h"
#include "tts/tts.h"
#include "voice/ear.h"

#include "knot/audio.h"
#include "knot/config.h"
#include "knot/log.h"
#include "knot/settings.h"
#include "knot/tool.h"
#include "knot/view.h"

#include <stdio.h>

/* The answer's policy, not the speech itself.
 *
 * Whether a committed answer is spoken, and whether this turn already chose
 * its own words, are facts about the turn. The request, the decode and the
 * playback live in `tts/` and will speak for any caller, including one that
 * arrives while `voice.speak` is off. This file is the turn's decision about
 * the answer, and the status line the cable already reads. */

static struct {
    bool chosen;
    bool automatic;
    bool streaming;
    bool feed_off;
} g;

static bool has_words(const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        char ch = s[i];

        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n')
            return true;
    }
    return false;
}

/* One utterance on the realtime socket: the text, then finish_text. The
 * service starts audio at a complete sentence. This is the path the apps
 * speak on. A whole HTTP post is not. */
static bool speak_socket(const char *text, size_t len)
{
    size_t n;

    if (!text || len == 0 || !has_words(text, len))
        return false;

    /* A board with no synthesis has no socket to open. `tts` holds the same
     * gate; asking here keeps a caller from reading "busy" for "off". */
    if (!knot_settings_tts_enabled()) {
        knot_log(KNOT_LOG_WARN, "voice: tts.enable is off");
        return false;
    }

    n = knot_tts_feed(text, len);
    if (n == 0)
        return false;
    if (n < len)
        knot_log(KNOT_LOG_INFO, "voice: speaking the first %u of %u B",
                 (unsigned)n, (unsigned)len);
    return knot_tts_finish(n);
}

bool knot_voice_say(const char *text, size_t len)
{
    if ((knot_caps_observed() & KNOT_CAP_SPEAKER) == 0)
        return false;
    if (!knot_mouth_speak() || knot_view_picture_front())
        return false;

    /* The answer is the whole of what should be said next. A block already
     * in flight is not part of it. */
    knot_tts_cancel();
    g.automatic = false;
    g.streaming = false;

    if (!speak_socket(text, len))
        return false;

    g.automatic = true;
    return true;
}

bool knot_voice_say_chosen(const char *text, size_t len)
{
    if (!speak_socket(text, len))
        return false;

    /* A refused call decides nothing. One that queued does, and it is not the
     * automatic answer: turning `voice.speak` off does not take the words back. */
    g.chosen = true;
    g.automatic = false;
    g.streaming = false;
    return true;
}

bool knot_voice_chosen(void)
{
    return g.chosen;
}

void knot_voice_unchoose(void)
{
    g.chosen = false;
}

bool knot_voice_say_stream(const char *text, size_t len)
{
    knot_tts_cancel();
    g.automatic = false;
    g.streaming = false;
    return speak_socket(text, len);
}

bool knot_voice_unstick(void)
{
    if (!g.streaming || knot_tts_busy() || knot_tts_waiting() > 0)
        return false;

    /* The socket died and took the queued prose with it. The next feed may
     * open another one; the caller resends from the start of the answer. */
    g.streaming = false;
    g.feed_off = false;
    g.automatic = false;
    return true;
}

const char *knot_voice_last(void)
{
    return knot_tts_last();
}

size_t knot_voice_feed(const char *text, size_t len)
{
    size_t n;

    if (g.feed_off || g.chosen || !knot_mouth_speak() || knot_view_picture_front())
        return 0;
    if (!text || len == 0)
        return 0;
    if ((knot_caps_observed() & KNOT_CAP_SPEAKER) == 0) {
        g.feed_off = true;
        return 0;
    }
    n = knot_tts_feed(text, len);
    if (n == 0) {
        g.feed_off = true;
        return 0;
    }
    g.streaming = true;
    g.automatic = true;
    return n;
}

void knot_voice_arm(void)
{
    if (g.streaming)
        knot_voice_drop();
    g.feed_off = false;
}

bool knot_voice_finish(size_t len)
{
    if (!g.streaming)
        return false;
    if (!knot_tts_finish(len)) {
        g.streaming = false;
        g.automatic = false;
        return false;
    }
    return true;
}

void knot_voice_drop(void)
{
    g.feed_off = true;
    if (!g.streaming)
        return;
    g.streaming = false;
    g.automatic = false;
    knot_tts_cancel();
}

bool knot_voice_streaming(void)
{
    return g.streaming;
}

void knot_voice_interrupt(void)
{
    g.automatic = false;
    g.streaming = false;
    g.feed_off = true;
    knot_tts_cancel();
}

void knot_voice_stop(void)
{
    knot_voice_interrupt();
    knot_play_stop();
}

bool knot_voice_busy(void)
{
    return knot_tts_busy();
}

void knot_voice_barge_in(void)
{
    /* Half duplex stops the whole mouth, not just the samples already in the
     * player: an answer still being synthesised would otherwise queue again
     * after the stop and speak on. `knot_voice_interrupt` cancels that
     * synthesis, and `knot_play_stop` drops what is sounding. */
    knot_voice_interrupt();
    knot_play_stop();
}

bool knot_voice_listen(bool on)
{
    if (on) {
        /* A meeting, a translation, a chat take and a `voice hear` all reach
         * this one entry, so the capability is asked here and nowhere else:
         * with `asr.enable` off the microphone does not open for speech, and
         * the caller's own refusal names the page's reason. */
        if (!knot_settings_asr_enabled()) {
            knot_log(KNOT_LOG_WARN, "voice: asr.enable is off");
            return false;
        }

        /* Half duplex: the ear cannot be open while the speaker is sounding.
         * The rule is inside the one entry, so a new microphone owner cannot
         * skip it. */
        knot_voice_barge_in();
        return knot_rec_enable(true);
    }

    return knot_rec_enable(false);
}

bool knot_voice_quiet(void)
{
    return !knot_speaking() && !knot_asr_busy() && !knot_voice_busy();
}

void knot_voice_poll(void)
{
    /* The capability is not a preference: turning synthesis off takes back the
     * block on the wire too, wherever it came from, and the next `voice poll`
     * finds an idle module. */
    if (!knot_settings_tts_enabled() &&
        (g.automatic || g.streaming || g.chosen || knot_tts_busy() ||
         knot_tts_waiting() > 0 || knot_play_stream_live())) {
        knot_log(KNOT_LOG_INFO, "voice: tts.enable is off; the mouth closes");
        g.chosen = false;
        knot_voice_interrupt();
        return;
    }

    if (knot_view_picture_front() &&
        (g.automatic || g.streaming || knot_tts_busy() || knot_play_stream_live())) {
        knot_voice_interrupt();
        return;
    }

    if (!knot_mouth_speak() && g.automatic &&
        (knot_tts_busy() || knot_tts_waiting() > 0 ||
         knot_play_stream_live())) {
        knot_log(KNOT_LOG_INFO, "voice: the mouth closed; the answer stops");
        knot_voice_interrupt();
        return;
    }

    if (!knot_tts_task_on())
        knot_tts_poll();

    if (!knot_tts_busy() && knot_tts_waiting() == 0 && !knot_play_stream_live()) {
        g.automatic = false;
        g.streaming = false;
    }
}

size_t knot_voice_status(char *out, size_t cap)
{
    char line[96];

    if (!out || cap == 0)
        return 0;

    if ((knot_caps_observed() & KNOT_CAP_SPEAKER) == 0)
        return (size_t)snprintf(out, cap, "no speaker");

    knot_tts_status(line, sizeof line);

    return (size_t)snprintf(out, cap, "auto %s%s, %s",
                            knot_mouth_speak() ? "on" : "off",
                            knot_mouth_who()[0] ? ", agent" : "", line);
}
