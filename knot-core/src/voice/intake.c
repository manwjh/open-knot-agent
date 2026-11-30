#include "voice/intake.h"

#include "asr/asr.h"
#include "knot/audio.h"
#include "knot/capture.h"
#include "knot/canvasapp.h"
#include "knot/latency.h"
#include "knot/log.h"
#include "knot/meeting.h"
#include "knot/translate.h"
#include "knot/settings.h"
#include "knot/time.h"
#include "knot/view.h"
#include "knot_internal.h"
#include "voice/chat.h"
#include "voice/ear.h"
#include "voice/owner.h"
#include "voice/voice.h"

#include <stdio.h>
#include <string.h>

/* The one transcription session.
 *
 * A finished take, or the microphone while somebody is still talking, becomes
 * the next question, one line on a path, or a line of minutes. ASR does not
 * know which. This file is the only place that opens the session. A tool that
 * asked for a file keeps its own and is left alone while it is busy.
 *
 * The speaker is physics, not a second switch: while it is playing, the
 * microphone would transcribe the board, so the session stays shut. A quiet
 * speaker is the person's.
 */

/* A meeting take is offered this many times, then the minutes say it was lost.
 * Bounded because a refusal that repeats forever is a loop that never stops. */
#define INTAKE_MEET_TRIES 4u

/* A take file that does not open is retried on a backoff, not on every idle
 * step: a missing or corrupt file would otherwise put a card read and a
 * warning in the loop a hundred times a second. After this many attempts the
 * wait grows; the take stays last, so a new sentence replaces it. */
#define INTAKE_FILE_TRIES 10u
#define INTAKE_FILE_BACKOFF_MS 2000u
#define INTAKE_FILE_SLOW_MS 30000u

static bool g_own;
static bool g_live;
static bool g_deaf;
static bool g_listening;
static bool g_was_armed;         /* armed() at the previous poll step */

/* The key task writes one request; the loop keeps it set until the round has
 * been cancelled or its ASR tail has been confirmed. */
enum {
    INTAKE_REQUEST_NONE = 0,
    INTAKE_REQUEST_CONFIRM,
    INTAKE_REQUEST_CANCEL
};
static volatile uint8_t g_request;

static uint8_t g_tries;
static uint32_t g_risk_at;
static char g_sent[KNOT_MIC_FILE_MAX];
static char g_inflight[KNOT_MIC_FILE_MAX];
static char g_retry_take[KNOT_MIC_FILE_MAX];
static uint32_t g_retry_at;
static uint8_t g_retry;

/* A live session (the A-key chat's streaming socket) that fails to connect is
 * re-opened with a growing wait, mirroring the file path's backoff above: a
 * refusing gateway used to become a handshake storm that leaked internal RAM
 * down to the watchdog. */
static uint32_t g_live_retry_at;
static uint8_t g_live_fails;

/* A live stream has no file to pin a sentence's destination to, so the path a
 * sentence is aimed at is read when its first words arrive. A later
 * `hear to=path` cannot then re-aim a sentence that was already spoken: the
 * finish_text that comes back after the ear moved still lands on the path that
 * was named when the words were said. */
static bool g_live_sentence;
static char g_live_path[KNOT_EAR_PATH_MAX];

/* The finished sentences of the question in hand, and the draft the recognizer
 * has not settled yet. They are asked together when the owning app confirms,
 * with VAD silence available to apps that choose automatic confirmation. A
 * sentence the wire refused stays here. */
static char g_take[KNOT_ASR_TEXT_MAX];
static size_t g_take_len;
static bool g_take_has;
static char g_draft[KNOT_ASR_TEXT_MAX];
static size_t g_draft_len;
static uint32_t g_draft_at;
static volatile uint32_t g_quiet_at;
static volatile bool g_heard;    /* the room held speech during this round */

static knot_asr_fmt_t chosen_fmt(void)
{
    return KNOT_ASR_PCM16;
}

/* The live session's reconnect pacing: 3 s, 6 s, 12 s, 24 s, then 30 s. A
 * connect that lands resets `g_live_fails`, so one blip costs one 3 s wait,
 * not a permanent one. */
static uint32_t live_backoff_ms(void)
{
    uint32_t ms = 3000u;

    for (uint8_t i = 0; i < g_live_fails && i < 4u; i++)
        ms *= 2u;
    return ms > 30000u ? 30000u : ms;
}

void knot_intake_confirm(void)
{
    g_request = INTAKE_REQUEST_CONFIRM;
}

void knot_intake_cancel(void)
{
    g_request = INTAKE_REQUEST_CANCEL;
}

void knot_intake_reset(void)
{
    g_heard = false;
    g_quiet_at = 0;
    knot_capture_reset_vad();
}

static bool armed(void)
{
    int sink = knot_ear_armed();

    return sink == KNOT_EAR_TURN || sink == KNOT_EAR_PATH;
}

static bool speaker_playing(void)
{
    return knot_speaking();
}

/* The recorder is still growing the current file. A four-second ceiling split
 * is a storage boundary, not the end of what the person said, so a live
 * session must not treat a changed `last` name as a finished utterance while
 * this is true. */
static bool take_finished(const knot_mic_view_t *mic)
{
    return mic->state != KNOT_MIC_RECORDING;
}

static bool room_risk(void)
{
    return knot_voice_busy() || speaker_playing();
}

/* True while the speaker is in the room. Half duplex is the only path: the
 * microphone's upload waits until the speaker is quiet, and the first quiet
 * frame does not upload the utterance the speaker just filled. The translate
 * page's B key speaks a translation on purpose whatever voice.speak says, so
 * it closes the room here too, or the board would transcribe its own speech. */
static bool room_deaf(void)
{
    bool risk = room_risk();

    if ((knot_mouth_speak() || knot_translate_listening()) && risk) {
        uint32_t now = knot_time_mono_ms();

        if (g_risk_at == 0)
            g_risk_at = now;
        if (now - g_risk_at > 150u)
            g_deaf = true;

        return true;
    }

    g_risk_at = 0;

    if (!g_deaf)
        return false;

    if (!risk)
        g_deaf = false;

    return true;
}

static bool ws_url(void)
{
    const char *url = knot_settings_asr_url();

    return url && (strncmp(url, "ws://", 5) == 0 ||
                   strncmp(url, "wss://", 6) == 0);
}

static bool meeting_socket(void)
{
    return knot_meeting_on() && ws_url();
}

static void draft_clear(void)
{
    g_draft_len = 0;
    g_draft[0] = '\0';
    g_draft_at = 0;
}

/* The sentence just handed to the core. The recognizer's final copy of that
 * same snapshot is not a second command: a quiet draft of the leave word
 * already moved the glass, and the final would move it again. A later
 * snapshot, even
 * one that reads the same, is a new utterance. */
static char g_spent[KNOT_Q_MAX];
static size_t g_spent_len;
static bool g_spent_on;

static void spend(const char *text, size_t n)
{
    if (n >= sizeof g_spent)
        n = sizeof g_spent - 1u;
    memcpy(g_spent, text, n);
    g_spent[n] = '\0';
    g_spent_len = n;
    g_spent_on = true;
}

static bool spent_echo(const char *text, size_t n)
{
    return g_spent_on && n == g_spent_len && memcmp(g_spent, text, n) == 0;
}

static void take_clear(void)
{
    g_take_len = 0;
    g_take[0] = '\0';
    g_take_has = false;
    g_quiet_at = 0;
    g_heard = false;
    draft_clear();
}

/* A code point, and how many bytes it occupied. An ill-formed byte counts as
 * itself so a bad snapshot cannot stall the walk. */
static size_t one_cp(const char *s, size_t n, uint32_t *cp)
{
    const unsigned char *u = (const unsigned char *)s;

    if (n == 0)
        return 0;
    if (u[0] < 0x80u) {
        *cp = u[0];
        return 1;
    }
    if ((u[0] & 0xE0u) == 0xC0u && n >= 2u && (u[1] & 0xC0u) == 0x80u) {
        *cp = ((uint32_t)(u[0] & 0x1Fu) << 6) | (u[1] & 0x3Fu);
        return 2;
    }
    if ((u[0] & 0xF0u) == 0xE0u && n >= 3u &&
        (u[1] & 0xC0u) == 0x80u && (u[2] & 0xC0u) == 0x80u) {
        *cp = ((uint32_t)(u[0] & 0x0Fu) << 12) |
              ((uint32_t)(u[1] & 0x3Fu) << 6) | (u[2] & 0x3Fu);
        return 3;
    }
    if ((u[0] & 0xF8u) == 0xF0u && n >= 4u &&
        (u[1] & 0xC0u) == 0x80u && (u[2] & 0xC0u) == 0x80u &&
        (u[3] & 0xC0u) == 0x80u) {
        *cp = ((uint32_t)(u[0] & 0x07u) << 18) |
              ((uint32_t)(u[1] & 0x3Fu) << 12) |
              ((uint32_t)(u[2] & 0x3Fu) << 6) | (u[3] & 0x3Fu);
        return 4;
    }
    *cp = u[0];
    return 1;
}

/* Punctuation and spaces carry no words. A filler sitting in them is still a
 * filler. */
static bool is_punct(uint32_t cp)
{
    if (cp <= 0x20u)
        return true;
    if (cp < 0x80u)
        return cp == '.' || cp == ',' || cp == '!' || cp == '?' || cp == ';' ||
               cp == ':' || cp == '\'' || cp == '"' || cp == '~' || cp == '-' ||
               cp == '(' || cp == ')' || cp == '[' || cp == ']';
    return cp == 0x3002u || cp == 0x3001u || cp == 0xFF0Cu || cp == 0xFF01u ||
           cp == 0xFF1Fu || cp == 0xFF0Eu || cp == 0x2026u || cp == 0x00B7u ||
           cp == 0x2014u || cp == 0x3000u;
}

/* The five breath sounds a Chinese recognizer may write down: a breath, not a
 * question. */
static bool han_filler(uint32_t cp)
{
    return cp == 0x55EFu || cp == 0x554Au || cp == 0x54E6u || cp == 0x5443u ||
           cp == 0x5514u;
}

/* uh, um, er, hmm, mm, and the repeats of each. okay, yes, no, and oh are words. */
static bool filler_word(const char *s, size_t n)
{
    char b[8];

    if (n == 0 || n >= sizeof b)
        return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];

        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        b[i] = c;
    }
    b[n] = '\0';
    return strcmp(b, "uh") == 0 || strcmp(b, "uhh") == 0 ||
           strcmp(b, "um") == 0 || strcmp(b, "umm") == 0 ||
           strcmp(b, "er") == 0 || strcmp(b, "hmm") == 0 ||
           strcmp(b, "hmmm") == 0 || strcmp(b, "mm") == 0 ||
           strcmp(b, "mmm") == 0 || strcmp(b, "mhm") == 0;
}

/* Where the words start, past a leading filler. `n` means the whole snapshot
 * was a filler. */
static size_t skip_fillers(const char *s, size_t n)
{
    size_t i = 0;

    while (i < n) {
        uint32_t cp = 0;
        size_t k = one_cp(s + i, n - i, &cp);

        if (k == 0)
            break;
        if (is_punct(cp) || han_filler(cp)) {
            i += k;
            continue;
        }
        if (cp < 0x80u &&
            ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z'))) {
            size_t w = 0;

            while (i + w < n) {
                unsigned char c = (unsigned char)s[i + w];

                if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')))
                    break;
                w++;
            }
            if (!filler_word(s + i, w))
                return i;
            i += w;
            continue;
        }
        return i;
    }
    return n;
}

/* One finished sentence of the take in hand. A take longer than one question
 * keeps what fits and says so, on a character edge. */
static void take_add(const char *text, size_t n)
{
    size_t room = sizeof g_take - 1u - g_take_len;

    /* Never cut the service's words: a sentence that does not fit is not
     * added, and the log says why. */
    if (n > room) {
        knot_log(KNOT_LOG_WARN, "asr: the take outgrew its question");
        return;
    }
    memcpy(g_take + g_take_len, text, n);
    g_take_len += n;
    g_take[g_take_len] = '\0';
    g_take_has = true;
}

/* The sentences in hand became the turn's question. The take is cleared only
 * when the question is accepted, so a busy wire leaves the words to retry.
 * True when the question was handed over; a refusal leaves the words in place
 * so the caller does not close the sentence out from under them. */
static bool turn_ask(void)
{
    if (!g_take_has)
        return false;
    /* A cold canvas page has not been engaged by a turn, so the room's noise is
     * not a drawing. The words are dropped rather than opened as a turn, and
     * the log says so: the one gap a person can hit is speaking before the A
     * key has engaged the page, and silence would hide it. */
    if (knot_canvas_on() && !knot_canvas_wants_voice()) {
        knot_log(KNOT_LOG_INFO,
                 "asr: a cold canvas page drops the words; press A to engage");
        take_clear();
        return false;
    }
    /* Marked first: accepting the sentence can close the recognizer, and its
     * final arrives before this function returns. */
    spend(g_take, g_take_len);
    if (!knot_wire_ask_text(g_take, g_take_len)) {
        g_spent_on = false;
        knot_log(KNOT_LOG_WARN, "asr: the words did not become a question");
        return false;
    }
    take_clear();
    return true;
}

static bool draft_covered(void)
{
    if (g_draft_len == 0)
        return true;
    if (!g_take_has || g_take_len < g_draft_len)
        return false;
    if (memcmp(g_take + g_take_len - g_draft_len, g_draft, g_draft_len) == 0)
        return true;
    return memcmp(g_take, g_draft, g_draft_len) == 0;
}

/* The turn owner's sink. The VAD's auto-end takes only a draft that had already
 * settled when the silence began; the explicit A key takes whatever is there. */
bool knot_turn_commit(bool confirmed)
{
    if (!draft_covered()) {
        if (confirmed || (g_draft_len > 0 && g_draft_at <= g_quiet_at))
            take_add(g_draft, g_draft_len);
    }
    if (!draft_covered())
        return false;
    if (!turn_ask())
        return false;
    if (knot_chat_on())
        (void)knot_chat_set(false);
    return true;
}

/* `restart` is a draft that grew. A settled sentence does not: the quiet time
 * already running is the wait, and a late sentence must not add another. */
static void draft_store(const char *text, size_t n, bool restart)
{
    bool same = n == g_draft_len &&
                (n == 0 || memcmp(g_draft, text, n) == 0);

    if (n >= sizeof g_draft)
        n = sizeof g_draft - 1u;
    if (!same) {
        memcpy(g_draft, text, n);
        g_draft[n] = '\0';
        g_draft_len = n;
        g_draft_at = knot_time_mono_ms();
        if (restart)
            g_quiet_at = 0;
    }
}

static void show_words(const char *text, size_t n)
{
    if (knot_core.state == KNOT_STATE_IDLE && !knot_core.has_question)
        knot_view_hear(text, n);
}

/* The VAD's speech flag is the mouth: while it is true the person is talking,
 * and the question waits. It falls only after `t0` of silence, so the wait is
 * the VAD's own closing time, not a second hold on top of it. Whether there is
 * anything to say is the owner's commit, not this timer. */
static void arm_quiet(bool vad_speech)
{
    if (vad_speech) {
        g_quiet_at = 0;
        return;
    }
    if (g_quiet_at == 0)
        g_quiet_at = knot_time_mono_ms();
}

/* Ask on an explicit confirmation, or on VAD silence. An owner - the A-key chat
 * or the translate page - ends only after the room has held speech and gone
 * quiet; a bare cable turn ear uses the quiet edge alone, and a path ear never
 * auto-ends. The A key remains the explicit end for a soft or distant speaker
 * the VAD never opened. */
static bool maybe_ask(bool confirmed)
{
    const knot_voice_owner_t *owner = knot_voice_owner();

    if (knot_meeting_on())
        return false;
    if (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question)
        return false;

    if (owner) {
        if (!confirmed) {
            knot_capture_status_t cs;

            if (!owner->auto_end)
                return false;
            knot_capture_status(&cs);
            if (cs.vad == KNOT_CAPTURE_SPEECH)
                g_heard = true;
            if (!g_heard)
                return false;
            arm_quiet(cs.vad == KNOT_CAPTURE_SPEECH);
            if (g_quiet_at == 0)
                return false;
        } else if (g_own && knot_asr_busy()) {
            return false;
        }
        return owner->commit(confirmed);
    }

    /* No owner: a cable turn ear auto-ends on the quiet edge alone, a path ear
     * never does. */
    if (!confirmed && knot_ear_armed() == KNOT_EAR_PATH)
        return false;
    if (!g_take_has && g_draft_len == 0)
        return false;
    if (!confirmed) {
        knot_capture_status_t cs;

        knot_capture_status(&cs);
        arm_quiet(cs.vad == KNOT_CAPTURE_SPEECH);
        if (g_quiet_at == 0)
            return false;
    } else if (g_own && knot_asr_busy()) {
        return false;
    }
    return knot_turn_commit(confirmed);
}

/* A confirm closes the live audio window rather than cancelling it. Only after
 * the service's final text and close have arrived may the last uncovered draft
 * join the settled sentences and the whole input become one question. */
static void confirm_poll(void)
{
    if (g_own && knot_asr_busy()) {
        if (g_live && !knot_asr_ending())
            knot_asr_end();
        return;
    }

    if ((g_take_has || g_draft_len > 0) && !maybe_ask(true))
        return;

    g_request = INTAKE_REQUEST_NONE;
    g_spent_on = false;
    take_clear();
    knot_view_hear(NULL, 0);
    knot_asr_drain_pool();
}

static void on_text(const char *text, size_t n, bool final, void *user)
{
    (void)user;

    if (!g_own)
        return;

    /* A meeting keeps the words as they arrive: the draft is the current
     * sentence, and each finished sentence is added to the line. */
    if (knot_meeting_on()) {
        knot_meeting_hear(text, n, final);
        knot_view_touch();
        return;
    }

    /* A translation is a sentence, not a question. Confirmation closes capture
     * before the recognizer's tail arrives, so the settling state keeps this
     * session aimed here until the app has the whole input. */
    if (knot_translate_listening() || knot_translate_settling()) {
        knot_translate_hear(text, n, final);
        knot_view_touch();
        return;
    }

    /* Confirmation pins the words to the question they started under. Closing
     * the key may already have restored a path ear, but the ASR tail still
     * belongs to this input, not to that restored destination. */
    if (g_request != INTAKE_REQUEST_CONFIRM &&
        knot_ear_armed() == KNOT_EAR_PATH) {
        if (g_live) {
            /* Pin the path at the sentence's first words. The ear may be
             * re-aimed before the finish_text arrives, so the line goes where
             * the sentence was said, not where the ear points now. */
            if (!g_live_sentence && text && n > 0) {
                const char *p = knot_ear_path();

                snprintf(g_live_path, sizeof g_live_path, "%s", p ? p : "");
                g_live_sentence = true;
            }
            if (!final || !text || n == 0)
                return;
            if (!knot_ear_keep_line_to(g_live_path, text, n))
                knot_log(KNOT_LOG_WARN, "asr: the line was not kept");
            g_live_sentence = false;
            return;
        }
        if (!final || !text || n == 0)
            return;
        if (!knot_ear_keep_line(text, n))
            knot_log(KNOT_LOG_WARN, "asr: the line was not kept");
        return;
    }

    /* An empty snapshot is the service withdrawing the draft. The gray place
     * lets go of it, and a filler that was never a sentence is not one now. */
    if (!text || n == 0) {
        draft_clear();
        knot_view_hear(NULL, 0);
        return;
    }

    {
        size_t at = skip_fillers(text, n);

        /* A whole snapshot of a breath sound, or of "uh", is not words. It does
         * not paint, it does not join the question, and it does not keep the
         * wait open. */
        if (at >= n)
            return;

        if (!final) {
            /* A snapshot after the one we already asked is the next utterance,
             * including one that happens to use the same words. */
            g_spent_on = false;
            draft_store(text + at, n - at, true);
            show_words(text + at, n - at);
            return;
        }

        if (spent_echo(text + at, n - at)) {
            draft_clear();
            return;
        }

        /* finish_audio may settle a sentence that was already final. Append
         * each settled snapshot once; a genuinely new sentence still joins the
         * same input in arrival order. */
        bool same_draft = n - at == g_draft_len &&
                          memcmp(g_draft, text + at, n - at) == 0;

        if (!same_draft || !draft_covered())
            take_add(text + at, n - at);
        draft_store(text + at, n - at, false);
        show_words(text + at, n - at);
    }
}

static bool remember(const char *path);

static void on_end(int status, const char *note, void *user)
{
    char inflight[KNOT_MIC_FILE_MAX];
    bool was_live = g_live;

    (void)user;

    g_own = false;
    g_live = false;
    g_live_sentence = false;

    /* A live socket that died on connect is paced before the next open; any
     * other end (words, silence, a cancel) clears the pacing, because the
     * service was reachable. The failure kind is the module's own word, not a
     * string: `no words in the answer` and a cancel leave it KNOT_FAIL_NONE. */
    if (was_live) {
        if (knot_asr_fail() != KNOT_FAIL_NONE) {
            /* The wait is read before the counter moves, so the first blip
             * costs the 3 s step the comment names, not the 6 s one. */
            g_live_retry_at = knot_time_mono_ms() + live_backoff_ms();
            if (g_live_fails < 255u)
                g_live_fails++;
        } else {
            g_live_fails = 0;
            g_live_retry_at = 0;
        }
    }

    snprintf(inflight, sizeof inflight, "%s", g_inflight);
    g_inflight[0] = '\0';

    if (knot_meeting_on()) {
        take_clear();
        knot_meeting_heard(status, note);
        knot_view_touch();
        if (inflight[0])
            remember(inflight);
        return;
    }

    /* The words stay in the take. An explicit confirm asks them now that the
     * socket has closed; an automatic ear still waits for its quiet edge. A
     * success that carried no words is a finished take: it is not transcribed
     * again. A cancel drops what was gathered. Any other failure does too, and leaves
     * the file to be read again. */
    if (status == 0 && !knot_translate_listening() &&
        !knot_translate_settling()) {
        knot_capture_status_t cs;

        knot_capture_status(&cs);
        arm_quiet(cs.vad == KNOT_CAPTURE_SPEECH);
    } else if (note && strcmp(note, "no words in the answer") == 0) {
        draft_clear();
        knot_view_hear(NULL, 0);
    } else {
        if (status != 0)
            knot_view_hear(NULL, 0);
        take_clear();
    }

    if (!inflight[0])
        return;

    if (status == 0 ||
        (note && (strcmp(note, "cancelled") == 0 ||
                  strcmp(note, "no words in the answer") == 0))) {
        remember(inflight);
        g_tries = 0;
        return;
    }

    if (++g_tries >= INTAKE_MEET_TRIES) {
        knot_log(KNOT_LOG_WARN, "asr: %s was not transcribed", inflight);
        remember(inflight);
        g_tries = 0;
    }
}

static const knot_asr_sink_t SINK = { on_text, on_end, NULL };

/* One capture frame, on the capture task's fast side. It goes straight into
 * the ASR pool; the recorder is a separate consumer of the same frame, so a
 * card stall cannot delay the uplink. */
static void on_frame(const int16_t *pcm, size_t samples)
{
    knot_asr_write(pcm, samples);
}

static void claim(const char *path)
{
    if (!path || !path[0]) {
        g_inflight[0] = '\0';
        return;
    }

    snprintf(g_inflight, sizeof g_inflight, "%s", path);
}

/* A closed take whose words never made it onto the wire must not be offered
 * again as a new question by the next arming. Losing the utterance is the
 * lesser fault: the alternative is asking about audio from minutes ago. A
 * take still being recorded is left alone; the next idle step sees it when it
 * closes. */
static void absorb_closed_take(void)
{
    knot_mic_view_t mic;

    if (knot_mic_view(&mic) && take_finished(&mic) && mic.last[0] &&
        strcmp(mic.last, g_sent) != 0)
        (void)remember(mic.last);
}

static void drop_ours(void)
{
    /* A turn, or the speaker, took the wire. The take already had its chance
     * or the question is already in flight; retrying it would ask twice. A
     * live take that was interrupted before it closed is not in `inflight`,
     * so the closed-take check below is what keeps it from resurfacing. */
    if (g_inflight[0])
        (void)remember(g_inflight);
    else
        absorb_closed_take();
    g_inflight[0] = '\0';

    if (g_own && knot_asr_busy())
        knot_asr_interrupt();

    g_own = false;
    g_live = false;
    g_live_sentence = false;
}

/* The ear's falling edge. The words the last round was carrying belong to a
 * conversation that is over: the gathered sentences, the spent echo guard,
 * the gray draft and the uplink pool's window are all discarded, so arming
 * the ear again starts from silence instead of replaying the tail of the
 * last one. */
static void intake_drop(void)
{
    take_clear();

    g_spent_len = 0;
    g_spent[0] = '\0';
    g_spent_on = false;

    /* The round is over: the quiet clock belongs to it, not to the next time
     * the ear is armed. */
    knot_view_hear(NULL, 0);
    knot_asr_drain_pool();
}

static bool remember(const char *path)
{
    if (!path)
        return false;

    snprintf(g_sent, sizeof g_sent, "%s", path);
    return true;
}

bool knot_intake_file(const char *path)
{
    if (!path || !path[0] || !armed()) {
        knot_asr_explain("refused: the ear is not taking words");
        return false;
    }

    if (knot_asr_busy() || knot_voice_busy() || speaker_playing()) {
        knot_asr_explain("refused: the wire or the speaker is busy");
        return false;
    }

    if (knot_core.state != KNOT_STATE_IDLE || knot_core.has_question) {
        knot_asr_explain("refused: a turn owns the core");
        return false;
    }

    if (!knot_asr_open_file(path, chosen_fmt(), &SINK))
        return false;

    take_clear();
    g_own = true;
    g_live = false;
    claim(path);
    return true;
}

/* A socket meeting is one continuous ASR take from start to stop. The
 * recorder is continuous for it, so silence stays in the same take and the
 * page keeps the room's level; only the person's stop ends the session. */
static void meeting_live_poll(const knot_mic_view_t *mic, bool have_mic)
{
    if (!have_mic) {
        drop_ours();
        return;
    }

    if (speaker_playing()) {
        drop_ours();
        return;
    }

    if (g_own && knot_asr_busy()) {
        if (knot_asr_capturing())
            return;

        if (mic->state == KNOT_MIC_OFF) {
            drop_ours();
        } else {
            (void)knot_asr_begin();
        }
        return;
    }

    g_own = false;
    g_live = false;

    if (mic->state == KNOT_MIC_OFF || knot_voice_busy())
        return;

    if (speaker_playing())
        return;

    if (mic->state == KNOT_MIC_LISTENING || mic->state == KNOT_MIC_RECORDING) {
        if (knot_asr_open(KNOT_ASR_PCM_STREAM, &SINK)) {
            g_own = true;
            g_live = true;
            (void)knot_asr_begin();
            knot_latency_ts(KNOT_LAT_ASR_OPEN);
        }
    }
}

void knot_intake_poll(void)
{
    knot_mic_view_t mic;
    bool have_mic;
    bool now_armed;

    if (!g_listening) {
        knot_capture_listen(on_frame);
        g_listening = true;
    }

    /* A tool's session. Driving it is `knot_asr_poll`, already done this step.
     * A meeting is not somebody else: it is this session, with a different
     * place for the words. */
    if (knot_asr_busy() && !g_own)
        return;

    /* Close asked the live session to finish. Opening another one here would
     * keep the meeting from ever seeing a quiet wire. */
    if (knot_meeting_settling())
        return;

    now_armed = armed();

    if (g_request == INTAKE_REQUEST_CANCEL) {
        g_request = INTAKE_REQUEST_NONE;
        drop_ours();
        intake_drop();
        g_was_armed = now_armed;
        return;
    }

    /* Confirmation is a round of its own. It runs even though the key has
     * already restored the previous ear, and before the ordinary falling-edge
     * cancellation below can discard the words. */
    if (g_request == INTAKE_REQUEST_CONFIRM) {
        confirm_poll();
        g_was_armed = now_armed;
        return;
    }

    if (!knot_meeting_on() && !knot_translate_listening() &&
        !knot_translate_settling() &&
        (!now_armed || knot_core.has_question ||
         knot_core.state != KNOT_STATE_IDLE)) {
        drop_ours();
        if (!now_armed) {
            /* The falling edge drops the whole round: the words, the spent
             * echo guard, the draft and the pool's window. A step that is
             * already unarmed only re-clears the words. */
            if (g_was_armed)
                intake_drop();
            else
                take_clear();
            /* The ear no longer wants the microphone: hand it back so the
             * pool is not fed while the ear is down. */
            if (!knot_ear_wants_mic())
                (void)knot_rec_enable(false);
        }
        g_was_armed = now_armed;
        return;
    }

    /* The key just went down: the round starts at this edge, so the pool's
     * window moves here too. Without this, `begin_preroll` would step back over
     * the prewarmed silence the idle page captured before the press. */
    if (now_armed && !g_was_armed)
        knot_asr_drain_pool();

    g_was_armed = now_armed;

    have_mic = knot_mic_view(&mic);

    if (room_deaf()) {
        drop_ours();

        /* Only a take that actually closed is a thing to remember. A split
         * while the recorder is still recording has not finished the sentence
         * and must not be marked as already handled. */
        if (have_mic && mic.last[0] && take_finished(&mic))
            remember(mic.last);

        return;
    }

    /* A live meeting is one continuous take; its stop is the session end. */
    if (meeting_socket()) {
        meeting_live_poll(&mic, have_mic);
        return;
    }

    if (g_own && knot_asr_busy()) {
        if (g_live && have_mic && mic.state == KNOT_MIC_OFF &&
            !knot_translate_settling()) {
            drop_ours();
            return;
        }

        /* The take the live session is uploading is the one open now. Claim it
         * while it is open rather than when it closes: a four-second split
         * changes the name mid-sentence, and the end must remember the segment
         * that was actually last. A take that opens while this one is still
         * draining is the next sentence's, not this one's. */
        if (g_live && have_mic && mic.state == KNOT_MIC_RECORDING &&
            !knot_asr_ending() && mic.file[0] &&
            strcmp(mic.file, g_inflight) != 0)
            claim(mic.file);

        /* The session stays open while its owner listens. The VAD's quiet edge
         * after held speech is the automatic confirmation for every turn ear,
         * the A-key chat included; the A key is the explicit end for an ear the
         * VAD never opened. */
        if (g_live)
            maybe_ask(false);
        return;
    }

    g_own = false;
    g_live = false;

    /* Settling drains the session that was open at confirmation; it never
     * starts another one. The underlying ear may still want the microphone,
     * and reopening here would keep the translator waiting forever. */
    if (knot_translate_settling())
        return;

    /* A file that already came back, or a live session that ended with words
     * still in hand, is asked here. The socket ending is not the question. */
    if (g_take_has || g_draft_len > 0)
        maybe_ask(false);
    if (knot_core.has_question)
        return;

    if (knot_voice_busy() || !have_mic)
        return;

    /* A take file on the same realtime socket: one closed take, one request.
     * The recorder's storage split does not close a sentence; wait until the
     * switch or a failure ended the take. */
    if (!meeting_socket() && mic.state != KNOT_MIC_OFF && take_finished(&mic) &&
        mic.last[0] && strcmp(mic.last, g_sent) != 0) {
        if (speaker_playing())
            return;

        uint32_t now = knot_time_mono_ms();

        if (!knot_meeting_on()) {
            if (strcmp(g_retry_take, mic.last) != 0) {
                snprintf(g_retry_take, sizeof g_retry_take, "%s", mic.last);
                g_retry = 0;
                g_retry_at = 0;
            }
            if (g_retry_at != 0 && (int32_t)(now - g_retry_at) < 0)
                return;
        }

        if (knot_meeting_on() && !knot_meeting_offer(mic.last))
            return;

        if (!knot_asr_open_file(mic.last, chosen_fmt(), &SINK)) {
            if (knot_meeting_on()) {
                knot_meeting_unoffer();

                if (++g_tries >= INTAKE_MEET_TRIES) {
                    (void)knot_meeting_keep(mic.last, NULL, 0, false);
                    remember(mic.last);
                    g_tries = 0;
                }
            } else {
                uint32_t wait = g_retry >= INTAKE_FILE_TRIES
                              ? INTAKE_FILE_SLOW_MS
                              : INTAKE_FILE_BACKOFF_MS;

                if (g_retry < 255u)
                    g_retry++;
                if (g_retry == INTAKE_FILE_TRIES)
                    knot_log(KNOT_LOG_WARN,
                             "asr: %s is not opening; still trying", mic.last);
                g_retry_at = now + wait;
            }
            return;
        }

        g_retry = 0;
        g_retry_at = 0;
        g_retry_take[0] = '\0';
        claim(mic.last);
        g_own = true;
        g_live = false;
        return;
    }

    /* The socket can take frames as they are captured. A file endpoint cannot,
     * so it waits until the take has closed and goes through the path above. */
    if (!ws_url() || mic.state == KNOT_MIC_OFF)
        return;

    if (speaker_playing())
        return;

    /* The last live connect failed: hold off until the pacing lets us try
     * again, so a refusing gateway is not hammered every loop step. */
    if (g_live_retry_at != 0) {
        uint32_t now = knot_time_mono_ms();

        if ((int32_t)(now - g_live_retry_at) < 0)
            return;
        g_live_retry_at = 0;
    }

    if (!knot_asr_open(chosen_fmt(), &SINK))
        return;

    /* Step back over the frames already captured. The handshake sends them
     * once the session exists. */
    (void)knot_asr_begin_preroll();

    g_own = true;
    g_live = true;

    if (mic.state == KNOT_MIC_RECORDING && mic.file[0])
        claim(mic.file);

    /* The handshake runs while the pool holds what was said; the reader sends
     * it once `session.created` arrives. */
}

size_t knot_intake_status(char *out, size_t cap)
{
    int sink;
    const char *who;
    const char *url;
    char lead[120];
    char frag[96];

    if (!out || cap == 0)
        return 0;

    sink = knot_ear_armed();
    who = knot_ear_who();

    if (knot_meeting_on()) {
        snprintf(lead, sizeof lead, "on, meeting");
    } else if (knot_translate_listening()) {
        snprintf(lead, sizeof lead, "on, translate");
    } else if (sink == KNOT_EAR_KEEP) {
        if (who && strcmp(who, "agent") == 0)
            return (size_t)snprintf(out, cap, "keep, agent");
        return (size_t)snprintf(out, cap, "off");
    } else if (who && strcmp(who, "key") == 0)
        snprintf(lead, sizeof lead, "on, chat key");
    else if (who && strcmp(who, "agent") == 0 && sink == KNOT_EAR_PATH)
        snprintf(lead, sizeof lead, "on, agent, %s", knot_ear_path());
    else if (who && strcmp(who, "agent") == 0)
        snprintf(lead, sizeof lead, "on, agent");
    else
        snprintf(lead, sizeof lead, "on");

    /* Said only while the speaker is actually in the room. A quiet mouth that
     * is open is just listening; the phrase is the reason a take is held. */
    if (knot_mouth_speak() && room_risk()) {
        return (size_t)snprintf(out, cap, "%s, waits for voice.speak off", lead);
    }

    url = knot_settings_asr_url();

    if (!url || !url[0])
        return (size_t)snprintf(out, cap, "%s, no tools.base", lead);

    if (knot_asr_busy()) {
        size_t n = knot_asr_status(frag, sizeof frag);

        if (n == 0)
            return (size_t)snprintf(out, cap, "%s, transcribing", lead);

        return (size_t)snprintf(out, cap, "%s, %s", lead, frag);
    }

    if (knot_asr_last()[0]) {
        const char *lang = knot_asr_language();

        if (lang && lang[0])
            return (size_t)snprintf(out, cap,
                                    "%s, idle, last %s; heard \"%s\" (%s)",
                                    lead,
                                    knot_asr_take()[0] ? knot_asr_take() : "-",
                                    knot_asr_last(), lang);
        return (size_t)snprintf(out, cap, "%s, idle, last %s; heard \"%s\"",
                                lead,
                                knot_asr_take()[0] ? knot_asr_take() : "-",
                                knot_asr_last());
    }

    if (knot_asr_note()[0] && knot_asr_take()[0])
        return (size_t)snprintf(out, cap, "%s, idle, last %s; %s",
                                lead, knot_asr_take(), knot_asr_note());

    if (knot_asr_note()[0])
        return (size_t)snprintf(out, cap, "%s, idle; %s", lead,
                                knot_asr_note());

    if (knot_asr_take()[0])
        return (size_t)snprintf(out, cap, "%s, idle, last %s", lead,
                                knot_asr_take());

    return (size_t)snprintf(out, cap, "%s, idle", lead);
}
