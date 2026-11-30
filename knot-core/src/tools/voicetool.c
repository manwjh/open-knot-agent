#include "tools/voicetool.h"

#include "knot_internal.h"

#include "knot/op.h"
#include "knot/transform.h"
#include "knot/meeting.h"
#include "knot/app.h"

#include "asr/asr.h"
#include "voice/intake.h"
#include "knot/args.h"
#include "knot/settings.h"

#include "knot/audio.h"
#include "knot/capture.h"
#include "knot/rtos.h"
#include "knot/ws.h"
#include "knot/mic.h"
#include "knot/config.h"
#include "text/text.h"
#include "tts/tts.h"
#include "voice/ear.h"
#include "voice/voice.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* A transcription the model asked for is in flight. It is the tool's own
 * progress, not the module's: the module knows its request, and this knows that
 * a turn is waiting on the answer. */
static bool g_waiting;
static int g_rc;
static char g_words[KNOT_ASR_TEXT_MAX];

/* A ring with words to say after it: the tune is ringing now, and the words are
 * spoken once it is done. The ring itself is the player's own task; this flag
 * and the text beside it are what `knot_voicetool_poll` watches to know when
 * the say may start. */
static bool g_ringing;
static char g_ring_say[KNOT_TTS_TEXT_MAX + 1u];

static void tool_text(const char *text, size_t n, bool final, void *user)
{
    size_t keep;

    (void)user;

    if (!final || !text || n == 0)
        return;

    keep = n < sizeof g_words - 1u ? n : knot_text_whole(text, sizeof g_words - 1u);
    memcpy(g_words, text, keep);
    g_words[keep] = '\0';
}

static void tool_end(int status, const char *note, void *user)
{
    (void)note;
    (void)user;
    g_rc = status == 0 ? 1 : -1;
}

static const knot_asr_sink_t TOOL_SINK = { tool_text, tool_end, NULL };

static knot_asr_fmt_t tool_fmt(void)
{
    return KNOT_ASR_PCM16;
}

/* A translation the model asked for is at the no-identity endpoint. Its answer
 * is spoken through the same slot the answer uses, chosen rather than default,
 * so the turn does not say it a second time. */
static bool g_translating;

/* Room for the meeting's one-line status in the answer to `status`. */
#define MEETING_LINE_MAX 128u

/* One direction's line, appended to what is already there. A half this build
 * does not have writes nothing rather than saying it is missing: the row's own
 * gate already said that. */
static size_t append(size_t at, char *out, size_t cap, const char *fmt, ...)
{
    va_list ap;
    int n;

    if (at + 1 >= cap)
        return at;

    va_start(ap, fmt);
    n = vsnprintf(out + at, cap - at, fmt, ap);
    va_end(ap);

    if (n < 0)
        return at;

    at += (size_t)n;
    return at < cap ? at : cap - 1;
}

/* What was heard, as the microphone's own row answered it. */
static size_t heard(size_t at, char *out, size_t cap)
{
    knot_mic_view_t mic;

    if (!knot_mic_view(&mic))
        return at;

    switch (mic.state) {
    case KNOT_MIC_RECORDING:
        return append(at, out, cap, "recording %s, %u.%u s, level %d dBFS",
                      mic.file, (unsigned)(mic.take_ms / 1000u),
                      (unsigned)(mic.take_ms % 1000u / 100u), (int)mic.level_db);
    case KNOT_MIC_LISTENING:
        if (!mic.card)
            return append(at, out, cap,
                          "listening, but there is no volume to record onto");
        at = append(at, out, cap,
                    "listening, floor %d dBFS at thr0 %d / thr1 %d dBFS, "
                    "%u take%s so far", (int)mic.floor_db, (int)mic.thr0_db,
                    (int)mic.thr1_db, (unsigned)mic.takes,
                    mic.takes == 1 ? "" : "s");

        /* The one that just ended, because a file that closed is no longer in
         * the prompt and this is the only place its name can be read back. */
        if (mic.last[0])
            at = append(at, out, cap, ", last %s %u.%u s", mic.last,
                        (unsigned)(mic.last_ms / 1000u),
                        (unsigned)(mic.last_ms % 1000u / 100u));
        return at;
    default:
        return append(at, out, cap, "off, the microphone is closed");
    }
}

/* What is being said, with the position the pipeline has read rather than what
 * the speaker has finished: the difference is one buffer, and a position that
 * lagged it would look like a stall. */
static size_t speaking(size_t at, char *out, size_t cap)
{
    knot_play_view_t play;

    if (!knot_play_view(&play))
        return at;

    if (play.state == KNOT_PLAY_PLAYING)
        return append(at, out, cap, "playing %s, %u.%u of %u.%u s", play.file,
                      (unsigned)(play.pos_ms / 1000u),
                      (unsigned)(play.pos_ms % 1000u / 100u),
                      (unsigned)(play.dur_ms / 1000u),
                      (unsigned)(play.dur_ms % 1000u / 100u));

    const char *last = knot_voice_last();

    if (last && last[0])
        return append(at, out, cap, "idle, %u played; %s",
                      (unsigned)play.plays, last);

    return append(at, out, cap, "idle, %u played", (unsigned)play.plays);
}

#define HEARD   "heard: "
#define SPEAK   "speaking: "

/* Both directions in one answer, because a person asking "what is the voice path
 * doing" is asking about the board and not about one of its devices. */
static knot_tool_rc_t state(char *out, size_t cap, size_t *used, const char *args,
                            size_t len)
{
    knot_mic_view_t mic;
    knot_play_view_t play;

    (void)args;
    (void)len;
    bool has_mic = knot_mic_view(&mic);
    bool has_play = knot_play_view(&play);

    if (!has_mic && !has_play)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "this board neither hears nor speaks\n");

    size_t at = 0;

    if (has_mic)
        at = append(at, out, cap, HEARD);
    if (has_mic)
        at = heard(at, out, cap);

    if (has_mic && has_play)
        at = append(at, out, cap, "\n");

    if (has_play)
        at = append(at, out, cap, SPEAK);
    if (has_play)
        at = speaking(at, out, cap);

    /* The answer's own voice, beside the playback it uses: whether an answer is
     * read aloud is a different question from what the speaker is playing, and
     * a person asking about "the voice" is asking both. */
    if (has_play) {
        at = append(at, out, cap, "\nspeak: ");

        if (at + 1 < cap) {
            size_t n = knot_voice_status(out + at, cap - at);

            at = n < cap - at ? at + n : cap - 1;
        }
        if (knot_voice_busy())
            at = append(at, out, cap, ", tts busy");
        at = append(at, out, cap, "\nvolume: %u%%",
                    (unsigned)knot_settings_voice_volume());
        at = append(at, out, cap,
                    "\nstream: %u underruns, %u silence samples, max gap %u ms"
                    "\nstream: %u skipped, %u frames dropped, checksum %08x,"
                    " max delta %u"
                    "\ntiming: response %u ms, first underrun %u ms, last %u ms",
                    (unsigned)knot_play_stream_underruns(),
                    (unsigned)knot_play_stream_silence(),
                    (unsigned)knot_play_stream_max_gap_ms(),
                    (unsigned)knot_play_stream_skipped(),
                    (unsigned)knot_ws_dropped(),
                    (unsigned)knot_play_stream_checksum(),
                    (unsigned)knot_play_stream_max_delta(),
                    (unsigned)knot_tts_response_ms(),
                    (unsigned)knot_play_stream_first_underrun_ms(),
                    (unsigned)knot_play_stream_last_underrun_ms());
    }

    /* The input half. It is shown even when the output is off, because a board
     * with a microphone still has a direction to report. */
    at = append(at, out, cap, "\nasr: ");

    if (at + 1 < cap) {
        size_t n = knot_intake_status(out + at, cap - at);

        at = n < cap - at ? at + n : cap - 1;
    }

    /* And what the microphone's words are being kept for, when they are being
     * kept: a meeting is the one state in which a take is not a question. */
    char meeting[MEETING_LINE_MAX] = "";
    size_t mn = knot_meeting_status(meeting, sizeof meeting);

    if (mn >= sizeof meeting)
        mn = sizeof meeting - 1u;

    at = append(at, out, cap, "\nmeeting: %.*s", (int)mn, meeting);

    *used = at;
    return KNOT_TOOL_DONE;
}

/* A `config` key the caller left out keeps its current value, so moving one
 * threshold does not restate the other three. */
static bool whole(const char *args, size_t len, const char *key, long *out)
{
    long value;

    switch (knot_arg_int(args, len, key, &value)) {
    case KNOT_ARG_OK:
        *out = value;
        return true;
    case KNOT_ARG_ABSENT:
        return true;
    default:
        return false;
    }
}

static knot_tool_rc_t configure(char *out, size_t cap, size_t *used,
                                const char *args, size_t len)
{
    knot_mic_view_t mic;
    long thr0, thr1, t0, t1;

    if (!knot_mic_view(&mic))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "this board has no microphone\n");

    thr0 = mic.thr0_db;
    thr1 = mic.thr1_db;
    t0 = mic.t0_ms;
    t1 = mic.t1_ms;

    if (!whole(args, len, "thr0", &thr0) || !whole(args, len, "thr1", &thr1) ||
        !whole(args, len, "t0", &t0) || !whole(args, len, "t1", &t1))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "a threshold or time is not a number this board can "
                           "hold\n");

    if (!knot_rec_config((int)thr0, (int)thr1, (uint32_t)t0, (uint32_t)t1))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "refused: thr0 must be under thr1, both -96..0 dBFS, "
                           "t1 at least one frame and not over t0\n");

    /* The audio task owns the judgement and takes these on its next frame, so
     * this is what will be in force by the time anything is heard. */
    return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                       "thr0 %ld / thr1 %ld dBFS, t0 %ld / t1 %ld ms\n", thr0,
                       thr1, t0, t1);
}

static knot_tool_rc_t calibrate(char *out, size_t cap, size_t *used, const char *args,
                                size_t len)
{
    knot_mic_view_t mic;

    (void)args;
    (void)len;

    if (!knot_mic_view(&mic))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "this board has no microphone\n");

    /* A measurement needs a quiet room and a live microphone. While a take is
     * open the floor would be learned from the speaker. A closed microphone is
     * opened so the room can be read. */
    if (mic.state == KNOT_MIC_RECORDING)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "recording: wait for the take to end, then measure the "
                           "silence\n");

    if (mic.state == KNOT_MIC_OFF && !knot_rec_enable(true))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "refused: there is no volume to record onto\n");

    knot_rec_calibrate();
    return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                       "measuring the room for %u s; status reads the result\n",
                       KNOT_VAD_CAL_MS / 1000u);
}

/* What the microphone is actually delivering, not what the VAD thinks of it.
 * A take is opened by the gate; a microphone that reads zeros never opens one,
 * and "0 takes" then says nothing about which half is wrong. */
static knot_tool_rc_t meter(char *out, size_t cap, size_t *used, const char *args,
                            size_t len)
{
    knot_mic_view_t mic;
    int16_t pcm[320];
    bool opened = false;
    long n;

    (void)args;
    (void)len;

    if (!knot_mic_view(&mic))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "this board has no microphone\n");

    /* A diagnostic may read a closed microphone; it does not need a card and
     * it must not leave the capture path running afterwards. */
    if (mic.state == KNOT_MIC_OFF) {
        if (knot_mic_open(KNOT_AUDIO_RATE) != 0)
            return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                               "the microphone will not open\n");
        opened = true;
    }

    n = knot_mic_read(pcm, sizeof pcm / sizeof pcm[0]);

    if (opened)
        knot_mic_close();

    if (n < 0)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "no samples: the microphone read failed\n");
    if (n == 0)
        return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                           "no samples this frame (the I2S ring was empty)\n");

    int32_t peak = 0;
    int64_t sum = 0;

    for (long i = 0; i < n; i++) {
        int32_t v = pcm[i];
        int32_t a = v < 0 ? -v : v;
        if (a > peak) peak = a;
        sum += (int64_t)v * v;
    }

    long rms = 0;
    int64_t mean = sum / n;
    int32_t r = 0;
    while ((int64_t)r * r < mean && r < 32767) r++;
    rms = r;

    int left = 0, right = 0;
    knot_mic_last_peaks(&left, &right);

    return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                       "read %ld frames, peak %ld, rms %ld (16-bit); L %d R %d\n",
                       n, (long)peak, rms, left, right);
}

static knot_tool_rc_t play(char *out, size_t cap, size_t *used,
                           const char *args, size_t len)
{
    knot_play_view_t v;
    char path[KNOT_MIC_FILE_MAX] = "";

    if (!knot_play_view(&v))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "this board has no speaker\n");

    switch (knot_arg_text(args, len, "path", path, sizeof path)) {
    case KNOT_ARG_LONG:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "no path is that long: name a file under "
                           KNOT_VOICE_PLAY "\n");
    default:
        break;
    }

    if (!knot_play_file(path))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "refused: there is no volume to play from\n");

    /* The task resolves the name and opens the file, so this says what was
     * asked rather than what will be true a frame later; `status` reads back
     * the answer to "which file". */
    if (!path[0])
        return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                           "playing the oldest file waiting in " KNOT_VOICE_PLAY
                           "\n");

    return knot_reply(out, cap, used, KNOT_TOOL_DONE, "playing %s\n", path);
}

/* A tone is the one sound this board makes out of nothing but its own devices:
 * no card, no file, no bytes to read. It is what answers "can the speaker still
 * say anything" on a board whose volume is empty, and what a microphone in an
 * empty room can be given to hear. */
static knot_tool_rc_t tone(char *out, size_t cap, size_t *used, const char *args,
                           size_t len)
{
    knot_play_view_t v;
    long hz = 440;
    long ms = 1000;

    if (!knot_play_view(&v))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "this board has no speaker\n");

    if (!whole(args, len, "hz", &hz) || !whole(args, len, "ms", &ms))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "a frequency or a length is not a number this board "
                           "can hold\n");

    if (hz < 100 || hz > 4000)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "refused: hz is 100..4000\n");
    if (ms < 100 || ms > 10000)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "refused: ms is 100..10000\n");

    knot_play_tone((unsigned)hz, (unsigned)ms);
    return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                       "sounding %ld Hz for %ld ms\n", hz, ms);
}

/* A named ringtone: one of the five tunes the board makes out of its own sine
 * table, so it needs no card and no file - an alarm sounds on a board whose
 * volume is empty. With `text`, the words are said once the tune has rung
 * rather than over it; the poll below waits for the ring to end, then speaks. */
static knot_tool_rc_t ring(char *out, size_t cap, size_t *used, const char *args,
                           size_t len)
{
    knot_play_view_t v;
    char name[16] = "";
    char text[KNOT_TTS_TEXT_MAX + 1u] = "";

    if (!knot_play_view(&v))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "this board has no speaker\n");

    switch (knot_arg_text(args, len, "name", name, sizeof name)) {
    case KNOT_ARG_ABSENT:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "ring needs name: alarm, remind, notify, warn or "
                           "call\n");
    case KNOT_ARG_LONG:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "no ring is called that\n");
    case KNOT_ARG_OK:
        break;
    }

    switch (knot_arg_text(args, len, "text", text, sizeof text)) {
    case KNOT_ARG_LONG:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "ring: text is too long\n");
    default:
        break;
    }

    if (!knot_play_ring(name))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "no ring %s: alarm, remind, notify, warn or call\n",
                           name);

    /* Words follow the tune. The tune is the player's own task; this call
     * returns RUNNING and the poll says the words once the speaker is quiet. */
    if (text[0]) {
        snprintf(g_ring_say, sizeof g_ring_say, "%s", text);
        g_ringing = true;
        return KNOT_TOOL_RUNNING;
    }

    return knot_reply(out, cap, used, KNOT_TOOL_DONE, "sounding the %s ring\n",
                       name);
}

/* The speaker's digital gain, as the one number a person or a model sets:
 * 0 mutes, 100 is full. It is the `voice.volume` setting, so it survives a
 * reboot and the console's `set` reaches the same slot. The player applies it
 * to the next chunk, so it changes the sound already queued rather than only
 * the next file. */
static knot_tool_rc_t volume_set(char *out, size_t cap, size_t *used,
                                 const char *args, size_t len)
{
    knot_play_view_t v;
    long vol;

    if (!knot_play_view(&v))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "this board has no speaker\n");

    switch (knot_arg_int(args, len, "volume", &vol)) {
    case KNOT_ARG_ABSENT:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "volume needs volume=0..100\n");
    case KNOT_ARG_LONG:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "volume is not a number this board can hold\n");
    case KNOT_ARG_OK:
        break;
    }

    if (vol < 0 || vol > 100)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "refused: volume is 0..100\n");

    char value[4];

    snprintf(value, sizeof value, "%ld", vol);

    if (knot_settings_set("voice.volume", value) != KNOT_SET_OK)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "refused: the volume did not store\n");

    return knot_reply(out, cap, used, KNOT_TOOL_DONE, "speaker volume %ld%%\n",
                      vol);
}

/* Where the next heard sentence goes. The pipeline does not decide: a call
 * arms it, and it holds until the power goes or the call asks for the cable
 * back. Arming opens the microphone. Giving the ear back to a cable that is
 * not listening closes it, unless a meeting still owns the same microphone. */
static knot_tool_rc_t hear(char *out, size_t cap, size_t *used, const char *args,
                           size_t len)
{
    char to[16] = "";
    char path[96] = "";

    switch (knot_arg_text(args, len, "to", to, sizeof to)) {
    case KNOT_ARG_ABSENT:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "hear needs to=turn, to=keep or to=path\n");
    case KNOT_ARG_LONG:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "hear: to is not one of turn, keep, path\n");
    case KNOT_ARG_OK:
        break;
    }

    if (knot_meeting_on() && strcmp(to, "cable") != 0)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "a meeting owns the microphone\n");

    /* Recording a file is the recorder's business; turning a sentence into a
     * question is the recognizer's, and a board without one cannot promise
     * words it will never receive. */
    if (!knot_settings_asr_enabled() &&
        (strcmp(to, "turn") == 0 || strcmp(to, "path") == 0))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "hear: the ASR service is not configured or unavailable\n");

    if (strcmp(to, "keep") == 0) {
        bool mic;

        knot_ear_set(KNOT_EAR_KEEP, NULL);
        mic = knot_rec_enable(true);
        return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                           mic ? "takes stay files\n"
                               : "armed; the microphone is not open\n");
    }

    if (strcmp(to, "turn") == 0) {
        bool mic;

        knot_ear_set(KNOT_EAR_TURN, NULL);
        mic = knot_rec_enable(true);
        return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                           mic ? "the next sentence opens a turn\n"
                               : "armed; the microphone is not open\n");
    }

    if (strcmp(to, "cable") == 0) {
        knot_ear_set(KNOT_EAR_ABSENT, NULL);
        if (!knot_meeting_on()) {
            if (knot_ear_wants_mic())
                (void)knot_rec_enable(true);
            else
                knot_rec_enable(false);
        }
        return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                           "a heard sentence follows the board setting\n");
    }

    if (strcmp(to, "path") != 0)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "hear: to is turn, keep or path\n");

    switch (knot_arg_text(args, len, "path", path, sizeof path)) {
    case KNOT_ARG_ABSENT:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "hear to=path needs path\n");
    case KNOT_ARG_LONG:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "hear: that path is too long\n");
    case KNOT_ARG_OK:
        break;
    }

    if (!knot_ear_set(KNOT_EAR_PATH, path))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "hear: that path will not take a line\n");

    (void)knot_rec_enable(true);
    return knot_reply(out, cap, used, KNOT_TOOL_DONE, "lines go to %s\n", path);
}

/* Whether later answers are spoken. A call holds until power-off. `to=off`
 * also stops the answer already being said; a file the person asked to hear
 * is left alone. */
static knot_tool_rc_t speak_arm(char *out, size_t cap, size_t *used,
                                const char *args, size_t len)
{
    char to[16] = "";

    switch (knot_arg_text(args, len, "to", to, sizeof to)) {
    case KNOT_ARG_ABSENT:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "speak needs to=on or to=off\n");
    case KNOT_ARG_LONG:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "speak: to is not on or off\n");
    case KNOT_ARG_OK:
        break;
    }

    if (strcmp(to, "on") == 0) {
        if (!knot_settings_tts_enabled())
            return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                               "speak: the TTS service is not configured or unavailable\n");
        knot_mouth_set(1);
        return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                           "later answers are spoken\n");
    }

    if (strcmp(to, "off") == 0) {
        knot_mouth_set(0);
        knot_voice_interrupt();
        return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                           "later answers stay text\n");
    }

    if (strcmp(to, "cable") == 0) {
        knot_mouth_set(-1);
        return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                           "later answers follow voice.speak\n");
    }

    return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                       "speak: to is on or off\n");
}

/* Say one block without a turn: the TTS path, but the words came from the
 * cable instead of a committed answer. With `voice.save` on it leaves the
 * known-good WAV the `stream` instrument reads. */
static knot_tool_rc_t say_text(char *out, size_t cap, size_t *used,
                               const char *args, size_t len)
{
    /* One past the conversion cap, so a block of exactly that many bytes
     * fits, terminator included. One more is refused. */
    char text[KNOT_TTS_TEXT_MAX + 1u] = "";

    switch (knot_arg_text(args, len, "text", text, sizeof text)) {
    case KNOT_ARG_ABSENT:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "say needs text: say text=\"...\"\n");
    case KNOT_ARG_LONG:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "say: text is too long\n");
    case KNOT_ARG_OK:
        break;
    }

    /* `chosen`, not `say`: these are the turn's words, so the answer is not
     * spoken on top of them. A capability that is off is named before the
     * module's generic refusal, so the model reads one reason rather than a
     * list of three. */
    if (!knot_settings_tts_enabled())
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "say: the TTS service is not configured or unavailable\n");

    if (!knot_voice_say_chosen(text, strlen(text)))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "say: refused (no speaker, no tools.base, or a "
                           "block is already in flight)\n");

    return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                       "queued %u B on the speaker\n",
                       (unsigned)strlen(text));
}

/* The take's own header, for the cable: the ASR service is only as good as the
 * container the recorder wrote, and a 256 KB body that the service rejects is
 * usually a header question. */
static knot_tool_rc_t wav_info(char *out, size_t cap, size_t *used,
                               const char *args, size_t len)
{
    char path[KNOT_MIC_FILE_MAX] = "";

    switch (knot_arg_text(args, len, "path", path, sizeof path)) {
    case KNOT_ARG_ABSENT:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "wavinfo needs path: wavinfo path=/voice/rec/...\n");
    case KNOT_ARG_LONG:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED, "wavinfo: path too long\n");
    case KNOT_ARG_OK:
        break;
    }

    const char *root = knot_voice_root();
    char full[KNOT_MIC_FILE_MAX + 16] = "";

    if (root && root[0])
        snprintf(full, sizeof full, "%s/%s", root, path[0] == '/' ? path + 1 : path);
    else
        snprintf(full, sizeof full, "%s", path);

    FILE *f = fopen(full, "rb");
    if (!f)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED, "wavinfo: no %s\n", full);

    uint8_t h[44];
    size_t n = fread(h, 1, sizeof h, f);
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fclose(f);

    if (n < 44)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED, "wavinfo: short file\n");

    uint16_t ch = (uint16_t)(h[22] | h[23] << 8);
    uint32_t rate = (uint32_t)h[24] | (uint32_t)h[25] << 8 |
                    (uint32_t)h[26] << 16 | (uint32_t)h[27] << 24;
    uint16_t bits = (uint16_t)(h[34] | h[35] << 8);
    uint32_t data = (uint32_t)h[40] | (uint32_t)h[41] << 8 |
                    (uint32_t)h[42] << 16 | (uint32_t)h[43] << 24;

    return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                       "wavinfo: %ld B, %c%c%c%c, %u Hz, %u ch, %u bit, data %u\n",
                       size, h[0], h[1], h[2], h[3],
                       (unsigned)rate, (unsigned)ch, (unsigned)bits,
                       (unsigned)data);
}

/* The same speech request as `say`, but it is not marked chosen: a committed
 * answer replaces it. */
static knot_tool_rc_t streamsay_text(char *out, size_t cap, size_t *used,
                                     const char *args, size_t len)
{
    char text[KNOT_TTS_TEXT_MAX + 1u] = "";

    switch (knot_arg_text(args, len, "text", text, sizeof text)) {
    case KNOT_ARG_ABSENT:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "streamsay needs text: streamsay text=\"...\"\n");
    case KNOT_ARG_LONG:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "streamsay: text is too long\n");
    case KNOT_ARG_OK:
        break;
    }

    if (!knot_settings_tts_enabled())
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "streamsay: the TTS service is not configured or unavailable\n");

    if (!knot_voice_say_stream(text, strlen(text)))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "streamsay: refused\n");

    return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                       "queued %u B for the player ring\n",
                       (unsigned)strlen(text));
}

/* Feed a TTS WAV into the live stream ring in network-sized chunks, at the
 * rate written in its header. This is the instrument: the file is known-good,
 * so what it measures is the streaming access layer, not the service. */
static knot_tool_rc_t stream_test(char *out, size_t cap, size_t *used,
                                  const char *args, size_t len)
{
    char path[KNOT_MIC_FILE_MAX] = "/voice/play/tts.wav";
    (void)args; (void)len;

    FILE *f = fopen(path, "rb");
    if (!f)
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "stream: no %s\n", path);

    uint8_t h[44];
    if (fread(h, 1, sizeof h, f) != sizeof h || memcmp(h, "RIFF", 4) != 0) {
        fclose(f);
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "stream: not a WAV\n");
    }

    uint32_t rate = (uint32_t)h[24] | (uint32_t)h[25] << 8 |
                    (uint32_t)h[26] << 16 | (uint32_t)h[27] << 24;

    if (rate != 24000 && rate != 16000) {
        fclose(f);
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "stream: rate %u unsupported\n", (unsigned)rate);
    }

    if (!knot_play_stream_open(rate)) {
        fclose(f);
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "stream: player refused\n");
    }

    uint8_t buf[1024];
    int16_t pcm[1024];
    size_t samples = 0;
    size_t carry = 0;
    uint8_t carry_byte[4] = {0};
    uint32_t pos = 0;

    while (1) {
        /* The speaker is the clock. The file used to be written as fast as the
         * ring took it, which was safe only while the ring was larger than any
         * file; the player now passes over whatever waits past its budget, so
         * the instrument waits for the ring the way the network does. */
        while (knot_play_stream_queued() >
               (uint32_t)(rate * KNOT_SPEECH_BUFFER_MS / 1000u))
            knot_delay_ms(5);

        size_t n = fread(buf + carry, 1, sizeof buf - carry, f);

        if (n == 0)
            break;

        size_t total = carry + n;
        size_t used_bytes = total - (total % 2);
        carry = total - used_bytes;
        if (carry)
            memcpy(carry_byte, buf + used_bytes, carry);

        size_t frames = used_bytes / 2;

        for (size_t i = 0; i < frames; i++)
            pcm[i] = (int16_t)((uint16_t)buf[2 * i] |
                               (uint16_t)buf[2 * i + 1] << 8);

        long wrote = knot_play_stream_write(pcm, frames);

        if (wrote < 0)
            break;
        samples += (size_t)wrote;
        if ((size_t)wrote < frames)
            break;

        pos += used_bytes;
        memcpy(buf, carry_byte, carry);
    }

    knot_play_stream_close();
    fclose(f);

    return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                       "stream: %u B, %u samples, underruns %u\n",
                       (unsigned)pos, (unsigned)samples,
                       (unsigned)knot_play_stream_underruns());
}

/* One file through the speech-input channel, for the cable rather than for a
 * person speaking: the same request and the same turn a take gets. */
static knot_tool_rc_t transcribe(char *out, size_t cap, size_t *used,
                                 const char *args, size_t len)
{
    char path[KNOT_MIC_FILE_MAX] = "";

    switch (knot_arg_text(args, len, "path", path, sizeof path)) {
    case KNOT_ARG_ABSENT:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "asr needs path: a card file with speech in it\n");
    case KNOT_ARG_LONG:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "asr: path is too long\n");
    case KNOT_ARG_OK:
        break;
    }

    /* The words come back here, not as a turn: the caller is already inside
     * one, and a second question would answer the person twice. There is no
     * room to protect either - a card file is not the microphone - so the
     * half-duplex rule that guards a take says nothing about this. */
    if (!knot_settings_asr_enabled())
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "asr: the ASR service is not configured or unavailable\n");

    if (!knot_asr_open_file(path, tool_fmt(), &TOOL_SINK)) {
        const char *why = knot_asr_note();

        return knot_reply(out, cap, used, KNOT_TOOL_FAILED, "refused: %s\n",
                           why && why[0] ? why : "the transcription did not start");
    }

    g_words[0] = '\0';
    g_rc = 0;
    g_waiting = true;

    /* Nothing is written: the answer arrives from `knot_voicetool_poll`, one
     * step at a time, because a transcription outlives one step. */
    return KNOT_TOOL_RUNNING;
}

/* The words of a translation request: one system line saying what to do and one
 * user line holding what to do it to. The text is escaped here because it is
 * the model's own words arriving a second time, and a quote in them must not
 * end the string it sits in. */
static bool translate_body(const char *text, const char *to, char *out, size_t cap,
                           size_t *used)
{
    int n = snprintf(out, cap,
                     "[{\"role\":\"system\",\"content\":\"Translate the "
                     "user's text into %s. Answer with the translation "
                     "only.\"},"
                     "{\"role\":\"user\",\"content\":\"", to);

    if (n < 0 || (size_t)n >= cap)
        return false;

    size_t at = (size_t)n;
    size_t escaped = knot_escape(out + at, cap - at, text, strlen(text));

    if (escaped >= cap - at)
        return false;

    at += escaped;

    n = snprintf(out + at, cap - at, "\"}]");

    if (n < 0 || (size_t)n >= cap - at)
        return false;

    *used = at + (size_t)n;
    return true;
}

/* Asking for a translation is asking a model that has never met this board: no
 * skills, no journal, no tools. The sentence is the whole of its context, which
 * is what makes it cheaper and better than the turn that could have asked. */
static knot_tool_rc_t translate(char *out, size_t cap, size_t *used, const char *args,
                                size_t len)
{
    char text[320] = "";
    char to[24] = "English";
    char body[KNOT_TRANSFORM_REQ_MAX];
    size_t body_len = 0;

    switch (knot_arg_text(args, len, "text", text, sizeof text)) {
    case KNOT_ARG_ABSENT:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "translate needs text: the words to translate\n");
    case KNOT_ARG_LONG:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "translate: the text is too long for one request\n");
    case KNOT_ARG_OK:
        break;
    }

    switch (knot_arg_text(args, len, "to", to, sizeof to)) {
    case KNOT_ARG_LONG:
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "translate: that language name is too long\n");
    case KNOT_ARG_ABSENT:
    case KNOT_ARG_OK:
        break;
    }

    if (!translate_body(text, to, body, sizeof body, &body_len))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "translate: the request does not fit\n");

    if (!knot_transform_ask(body, body_len))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED, "translate: %s\n",
                           knot_transform_note());

    g_translating = true;
    return KNOT_TOOL_RUNNING;
}

static knot_tool_rc_t stop(char *out, size_t cap, size_t *used, const char *args,
                           size_t len)
{
    knot_play_view_t v;

    (void)args;
    (void)len;

    if (!knot_play_view(&v))
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                           "this board has no speaker\n");

    bool playing = v.state == KNOT_PLAY_PLAYING;

    /* Queued words are silenced too: `stop` is the person saying "be quiet",
     * and an answer that has not started yet is exactly what they mean. */
    knot_voice_stop();

    if (!playing)
        return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                           "nothing is being spoken\n");

    return knot_reply(out, cap, used, KNOT_TOOL_DONE, "stopping %s\n", v.file);
}

/* The meeting's three verbs: open one, close one, and read the state. They are
 * about the microphone, so they live here with it; what they open is a folder
 * and not a turn. */
static knot_tool_rc_t meeting_start(char *out, size_t cap, size_t *used,
                                    const char *args, size_t len)
{
    char said[160];
    size_t n = 0;

    (void)args;
    (void)len;

    bool ok = knot_meeting_open(said, sizeof said, &n);

    /* The page is the meeting. Opening the folder and staying on the agent
     * would be a meeting the person cannot see. */
    if (ok)
        (void)knot_app_set("meeting");

    return knot_reply(out, cap, used, ok ? KNOT_TOOL_DONE : KNOT_TOOL_FAILED,
                       "%s\n", n > 0 ? said : (ok ? "meeting open" : "refused"));
}

static knot_tool_rc_t meeting_stop(char *out, size_t cap, size_t *used,
                                   const char *args, size_t len)
{
    (void)args;
    (void)len;

    if (!knot_meeting_on())
        return knot_reply(out, cap, used, KNOT_TOOL_DONE, "no meeting is open\n");

    /* Close the folder, not the page. The page's own stop control and the
     * cable's `off` frame already leave the meeting page current; a cable
     * verb that jumped to the agent page would make the transcript disappear
     * at the moment it became readable. */
    knot_meeting_close();

    return knot_reply(out, cap, used, KNOT_TOOL_DONE, "meeting closed\n");
}

static knot_tool_rc_t meeting_read(char *out, size_t cap, size_t *used,
                                   const char *args, size_t len)
{
    char line[MEETING_LINE_MAX];
    size_t n = knot_meeting_status(line, sizeof line);

    (void)args;
    (void)len;

    if (n >= sizeof line)
        n = sizeof line - 1u;

    return knot_reply(out, cap, used, KNOT_TOOL_DONE, "meeting: %.*s\n", (int)n,
                       line);
}

static knot_tool_rc_t capture_state(char *out, size_t cap, size_t *used,
                                    const char *args, size_t len)
{
    knot_capture_status_t status;

    (void)args;
    (void)len;
    knot_capture_status(&status);

    return knot_reply(out, cap, used, KNOT_TOOL_DONE,
                       "active %s, vad %s, level %d dBFS, floor %d dBFS, "
                       "quiet %u ms, pending %u, sequence %u, dropped %u; "
                       "thr0 %d / thr1 %d dBFS, t0 %u / t1 %u ms\n",
                       status.active ? "on" : "off",
                       status.vad == KNOT_CAPTURE_SPEECH ? "speech" : "quiet",
                       status.level_db, status.floor_db,
                       (unsigned)status.quiet_ms,
                       (unsigned)status.pending,
                       (unsigned)status.sequence, (unsigned)status.dropped,
                       status.thr0_db, status.thr1_db,
                       (unsigned)status.t0_ms, (unsigned)status.t1_ms);
}

/* The one list of this tool's verbs, in the order a refusal reads them. The
 * schema's enum has to carry every name here, and `op_test` is what refuses a
 * build that lets the two drift - which is how `say` and `asr` spent their first
 * life dispatched but invisible. */
static const knot_op_t OPS[] = {
    { "status",    state,          true  },
    { "config",    configure,      true  },
    { "calibrate", calibrate,      true  },
    /* The instruments: dispatched, never advertised. */
    { "meter",     meter,          false },
    { "capture",   capture_state,  false },
    { "streamsay", streamsay_text, false },
    { "stream",    stream_test,    false },
    { "wavinfo",   wav_info,       false },
    { "hear",      hear,           true  },
    { "speak",     speak_arm,      true  },
    { "say",       say_text,       true  },
    { "play",      play,           true  },
    { "tone",      tone,           true  },
    { "ring",      ring,           true  },
    { "volume",    volume_set,     true  },
    { "asr",       transcribe,     true  },
    { "translate", translate,      true  },
    { "meeting_on",  meeting_start, true },
    { "meeting_off", meeting_stop,  true },
    { "meeting",     meeting_read,  true },
    { "stop",      stop,           true  },
    { NULL,        NULL,           false }
};

/* The gate and the work are two functions so the console's row and a model's
 * call share the second half and differ only in who asked. */
static knot_tool_rc_t knot_voice_run(const char *args, size_t len, char *out, size_t cap,
                              size_t *used)
{
    *used = 0;
    out[0] = '\0';

    return knot_op_dispatch(OPS, args, len, out, cap, used);
}

knot_tool_rc_t knot_voicetool_poll(void *ctx)
{
    (void)ctx;

    if (g_translating) {
        char words[KNOT_TRANSFORM_OUT_MAX + 1u];
        size_t used = 0;

        knot_transform_poll();

        int rc = knot_transform_take(words, sizeof words, &used);

        if (rc == 0)
            return KNOT_TOOL_RUNNING;

        g_translating = false;

        if (rc < 0) {
            const char *why = knot_transform_note();

            knot_tool_emit("translate: ", 11);

            if (why && why[0])
                knot_tool_emit(why, strlen(why));

            knot_tool_emit("\n", 1);
            return KNOT_TOOL_FAILED;
        }

        /* Said, not just returned: the words go into the queue a document
         * would, and the turn does not say them a second time. */
        bool spoke = knot_voice_say_chosen(words, used);

        knot_tool_emit(words, used);
        knot_tool_emit(spoke ? "\n(speaking it)\n" : "\n(no speaker: not said)\n",
                       spoke ? 15u : 24u);

        return KNOT_TOOL_DONE;
    }

    /* A ring with words is ringing: say the words once the speaker is quiet.
     * The player advances itself on its own task; this poll only watches the
     * state and then hands the words over, the same path `say` uses. */
    if (g_ringing) {
        knot_play_view_t v;

        if (knot_play_view(&v) && v.state == KNOT_PLAY_PLAYING)
            return KNOT_TOOL_RUNNING;

        g_ringing = false;

        bool spoke = knot_voice_say_chosen(g_ring_say, strlen(g_ring_say));

        knot_tool_emit("ring: ", 6);
        knot_tool_emit(g_ring_say, strlen(g_ring_say));
        knot_tool_emit(spoke ? "\n(speaking it)\n" : "\n(no speaker: not said)\n",
                       spoke ? 15u : 24u);
        return KNOT_TOOL_DONE;
    }

    if (!g_waiting)
        return KNOT_TOOL_FAILED;

    /* The module's own step: nothing else advances it while a turn owns the
     * loop, because the idle poll is not running. */
    knot_asr_poll();

    if (knot_asr_busy())
        return KNOT_TOOL_RUNNING;

    g_waiting = false;

    if (g_rc < 0) {
        const char *why = knot_asr_note();

        knot_tool_emit("asr: ", 5);

        if (why && why[0])
            knot_tool_emit(why, strlen(why));

        knot_tool_emit("\n", 1);
        return KNOT_TOOL_FAILED;
    }

    knot_tool_emit("asr: ", 5);
    knot_tool_emit(g_words, strlen(g_words));
    knot_tool_emit("\n", 1);

    return KNOT_TOOL_DONE;
}

const knot_op_t *knot_voicetool_ops(size_t *count)
{
    if (count)
        *count = sizeof OPS / sizeof OPS[0] - 1u;

    return OPS;
}

knot_tool_rc_t knot_voice_start(const knot_args_t *args, void *ctx)
{
    char out[KNOT_VOICETOOL_TEXT_MAX];
    size_t used = 0;

    (void)ctx;

    knot_tool_rc_t rc = knot_voice_run(args ? args->json : NULL,
                                       args ? args->len : 0, out, sizeof out, &used);

    if (used > 0)
        knot_tool_emit(out, used);
    return rc;
}
