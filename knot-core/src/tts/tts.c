#include "tts/tts.h"

#include "knot/tts.h"

#include "asr/asr.h"

#include "knot/audio.h"
#include "knot/audio_mem.h"
#include "knot/board_config.h"
#include "knot/config.h"
#include "knot/fail.h"
#include "knot/log.h"
#include "knot/net.h"
#include "knot/rtos.h"
#include "knot/ws.h"
#include "knot/settings.h"
#include "knot/time.h"
#include "knot/tool.h"
#include "knot_internal.h"
#include "settings/schema.h"
#include "text/text.h"

#include "card/store_route.h"
#include "tools/fstool.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The port's recursive mutex, not a platform header: this file is core and
 * the host test builds it without a kernel. It is held only around the state
 * handover, never across a card or panel operation. */
static bool g_task;

static void tts_lock(void)
{
    knot_mutex_lock();
}

static void tts_unlock(void)
{
    knot_mutex_unlock();
}

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

#define HOLD_MAX  4096u
#define SAVE_MAX  2048u
#define SAVE_STEP 512u
#define INPUT_MAX 1024u
#define TTS_PATH_MAX 96u
#define HEAD_MAX  64u
#define TAIL_MAX  256u
#define PCM_RATE  KNOT_SPEECH_RATE
#define FRAME_MAX 4096u
#define PIECE_MAX 400u
/* How much text without a sentence end is enough to send anyway. */
#define PIECE_CLOSE 240u

enum tts_state {
    TTS_IDLE = 0,
    TTS_QUEUED,
    TTS_OPEN,
    TTS_DRAIN,
    TTS_CLOSING,
    TTS_STREAM
};

enum tts_mode {
    TTS_MODE_HTTP = 0,
    TTS_MODE_WS
};

enum body_part {
    BODY_HEAD = 0,
    BODY_TEXT,
    BODY_TAIL
};

static struct {
    enum tts_state state;
    enum tts_mode mode;
    bool ws_fin;
    bool ws_fin_sent;
    bool save_gave_up;
    bool bad;
    bool net_done;
    bool audio_ok;
    bool stream_open;
    bool owns_stream;
    bool played;
    /* A failure reason plus the host that failed: the service's `message` can
     * be 79 chars and the host 69, so 160 keeps both whole. */
    char last[160];
    knot_fail_t fail;             /* the last answer's failure, classified */
    uint32_t started_ms;
    uint32_t response_ms;
    uint32_t note_ms;             /* when the rhythm line was last written */
    uint32_t note_heard;          /* samples heard at that line */
    uint32_t note_text;           /* text bytes sent at that line */
    uint32_t note_skipped;
    uint32_t short_frames;        /* binary frames that were not a whole slice */
    uint32_t note_under;
    uint32_t dry_since;           /* when the cushion emptied with the text whole */
    int net_status;

    char queue[KNOT_TTS_QUEUE_MAX];
    uint16_t queue_len;
    uint16_t asked;

    char head[HEAD_MAX];
    char tail[TAIL_MAX];
    uint16_t head_len;
    uint16_t tail_len;
    uint16_t head_at;
    uint16_t text_at;
    uint16_t tail_at;
    enum body_part part;
    uint8_t pend[2];
    uint8_t pend_n;
    uint8_t pend_at;

    int16_t hold[HOLD_MAX];
    size_t hold_n;
    uint32_t heard;
    int32_t peak;

    int16_t save[SAVE_MAX];
    size_t save_n;
    FILE *f;
    uint32_t data_bytes;

    uint8_t input[INPUT_MAX];
    size_t input_n;

    uint8_t frame[FRAME_MAX];
    size_t frame_n;
    size_t frame_at;
} g KNOT_EXT_RAM_BSS;

/* The debug page reads this. It is the module's own lines, not a second log
 * the page invents: every `tts_trace` is also a `knot_log`, so the cable and
 * the page stay on the same words. */
#define TRACE_N 64u

static struct {
    uint32_t seq;
    uint32_t at[TRACE_N];
    uint8_t level[TRACE_N];
    char line[TRACE_N][KNOT_TTS_TRACE_LINE];
} s_tr KNOT_EXT_RAM_BSS;

static void tts_trace(int level, const char *fmt, ...)
{
    char msg[KNOT_TTS_TRACE_LINE];
    va_list ap;

    va_start(ap, fmt);
    int n = vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;

    const uint32_t at = knot_time_mono_ms();

    knot_log(level, "%s", msg);

    knot_lock();
    uint32_t seq = ++s_tr.seq;
    unsigned i = (unsigned)((seq - 1u) % TRACE_N);

    snprintf(s_tr.line[i], KNOT_TTS_TRACE_LINE, "%s", msg);
    s_tr.level[i] = (uint8_t)level;
    s_tr.at[i] = at;
    knot_unlock();
}

unsigned knot_tts_trace_read(uint32_t since, knot_tts_trace_t *out, unsigned cap,
                             uint32_t *cursor, bool *lost)
{
    if (cursor)
        *cursor = since;
    if (lost)
        *lost = false;
    if (!out || cap == 0)
        return 0;

    knot_lock();

    uint32_t seq = s_tr.seq;
    uint32_t first = seq > TRACE_N ? seq - TRACE_N + 1u : (seq ? 1u : 0u);

    if (since == 0)
        since = first ? first - 1u : 0u;
    else if (first && since + 1u < first) {
        if (lost)
            *lost = true;
        since = first - 1u;
    } else if (since > seq) {
        /* A cursor from before a reset names a line this boot never wrote. */
        if (lost)
            *lost = true;
        since = seq;
    }

    unsigned n = 0;

    for (uint32_t s = since + 1u; s <= seq && n < cap; s++) {
        unsigned i = (unsigned)((s - 1u) % TRACE_N);

        out[n].seq = s;
        out[n].ms = s_tr.at[i];
        out[n].level = s_tr.level[i];
        snprintf(out[n].text, KNOT_TTS_TRACE_LINE, "%s", s_tr.line[i]);
        n++;
    }

    knot_unlock();

    if (cursor)
        *cursor = since + n;
    return n;
}

/* The ends a sentence has, as the service splits them. Twice in this system:
 * this side decides when a piece is whole, and the gateway decides when to
 * synthesize. The two lists have to name the same characters, or a piece goes
 * out that the gateway then keeps waiting behind. */
static size_t sentence_end_at(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];

        if (c == '.' || c == '!' || c == '?' || c == '\n' || c == '\r')
            return i + 1u;
        if (i + 2u < n && c == 0xE3 && (unsigned char)s[i + 1] == 0x80 &&
            (unsigned char)s[i + 2] == 0x82)          /* 。 */
            return i + 3u;
        if (i + 2u < n && c == 0xEF && (unsigned char)s[i + 1] == 0xBC &&
            ((unsigned char)s[i + 2] == 0x81 ||       /* ！ */
             (unsigned char)s[i + 2] == 0x9F ||       /* ？ */
             (unsigned char)s[i + 2] == 0x8E))        /* ． */
            return i + 3u;
    }
    return 0;
}

static bool has_words(const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        char ch = s[i];

        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n')
            return true;
    }
    return false;
}

static uint32_t sample_rate(void)
{
    return PCM_RATE;
}

static bool http_speech(const char *url)
{
    return url && (strncmp(url, "http://", 7) == 0 ||
                   strncmp(url, "https://", 8) == 0);
}

static const char *post_why(int rc)
{
    switch (rc) {
    case KNOT_NET_NO_CLOCK:
        return "the clock cannot judge a certificate";
    case KNOT_NET_NO_LINK:
        return "the board has no address yet";
    case KNOT_NET_BAD_URL:
        return "tools.base cannot become a request";
    case KNOT_NET_NO_SOCKET:
        return "the socket refused the speech request";
    case KNOT_NET_NO_ROUTE:
        return "the speech host did not answer";
    default:
        return "the speech request would not start";
    }
}

/* The same return codes, reduced to a `knot_fail_t`: the spoken words stay in
 * `post_why`, and this is the machine-readable part for telemetry and the
 * shared failure vocabulary. */
static knot_fail_t post_fail(int rc)
{
    switch (rc) {
    case KNOT_NET_NO_LINK:
        return KNOT_FAIL_OFFLINE;
    case KNOT_NET_BAD_URL:
        return KNOT_FAIL_MODEL;
    case KNOT_NET_NO_SOCKET:
    case KNOT_NET_NO_ROUTE:
        return KNOT_FAIL_UNREACHABLE;
    default:
        return KNOT_FAIL_INTERNAL;
    }
}

static uint8_t escape_byte(uint8_t c, uint8_t out[2])
{
    switch (c) {
    case '"':  out[0] = '\\'; out[1] = '"';  return 2;
    case '\\': out[0] = '\\'; out[1] = '\\'; return 2;
    case '\n': out[0] = '\\'; out[1] = 'n'; return 2;
    case '\r': out[0] = '\\'; out[1] = 'r'; return 2;
    case '\t': out[0] = '\\'; out[1] = 't'; return 2;
    default:
        if (c < 0x20)
            return 0;
        out[0] = c;
        return 1;
    }
}

static bool escaped_setting(const char *value, char *out, size_t cap)
{
    size_t n;

    if (!value || !value[0])
        return false;
    n = knot_escape(out, cap, value, strlen(value));
    if (n >= cap)
        return false;
    out[n] = '\0';
    return true;
}

static bool text_sendable(void)
{
    for (uint16_t i = 0; i < g.queue_len; i++) {
        uint8_t tmp[2];

        if (escape_byte((uint8_t)g.queue[i], tmp) == 0)
            return false;
    }
    return true;
}

static bool wav_path(char *full, size_t cap)
{
    const char *root = knot_voice_root();

    if (root && root[0]) {
        int n = snprintf(full, cap, "%s%s", root, KNOT_TTS_FILE);

        return n > 0 && (size_t)n < cap;
    }
    return knot_path_abs(KNOT_TTS_FILE, full, cap);
}

static void wav_header(uint8_t h[44], uint32_t data_bytes)
{
    uint32_t rate = sample_rate();
    uint32_t bytes_per_sec = rate * KNOT_AUDIO_SAMPLE_BYTES;
    uint32_t riff = 36u + data_bytes;

    memset(h, 0, 44);
    memcpy(h, "RIFF", 4);
    h[4] = (uint8_t)riff;
    h[5] = (uint8_t)(riff >> 8);
    h[6] = (uint8_t)(riff >> 16);
    h[7] = (uint8_t)(riff >> 24);
    memcpy(h + 8, "WAVE", 4);
    memcpy(h + 12, "fmt ", 4);
    h[16] = 16;
    h[20] = 1;
    h[22] = 1;
    h[24] = (uint8_t)rate;
    h[25] = (uint8_t)(rate >> 8);
    h[26] = (uint8_t)(rate >> 16);
    h[27] = (uint8_t)(rate >> 24);
    h[28] = (uint8_t)bytes_per_sec;
    h[29] = (uint8_t)(bytes_per_sec >> 8);
    h[30] = (uint8_t)(bytes_per_sec >> 16);
    h[31] = (uint8_t)(bytes_per_sec >> 24);
    h[32] = KNOT_AUDIO_SAMPLE_BYTES;
    h[34] = 16;
    memcpy(h + 36, "data", 4);
    h[40] = (uint8_t)data_bytes;
    h[41] = (uint8_t)(data_bytes >> 8);
    h[42] = (uint8_t)(data_bytes >> 16);
    h[43] = (uint8_t)(data_bytes >> 24);
}

static void save_close(bool keep)
{
    char full[TTS_PATH_MAX];
    bool have = wav_path(full, sizeof full);

    knot_lock();
    if (g.f) {
        if (keep && g.data_bytes > 0) {
            uint8_t h[44];

            wav_header(h, g.data_bytes);
            if (fseek(g.f, 0, SEEK_SET) == 0)
                (void)fwrite(h, 1, sizeof h, g.f);
        }
        fclose(g.f);
        g.f = NULL;
        if (have && (!keep || g.data_bytes == 0))
            remove(full);
    }
    knot_unlock();

    g.save_n = 0;
    if (!keep || g.data_bytes == 0)
        g.data_bytes = 0;
}

static void save_open(void)
{
    char full[TTS_PATH_MAX];
    char dir[TTS_PATH_MAX];
    uint8_t h[44];

    if (g.f || g.save_gave_up || !knot_settings_voice_save())
        return;
    if (!wav_path(full, sizeof full)) {
        tts_trace(KNOT_LOG_WARN, "tts: no volume for %s; playback continues",
                 KNOT_TTS_FILE);
        g.save_gave_up = true;
        return;
    }

    const char *root = knot_voice_root();

    if (root && root[0])
        snprintf(dir, sizeof dir, "%s", full);

    knot_lock();
    if (root && root[0])
        (void)knot_fs_make_dirs(root, dir);
    g.f = fopen(full, "wb+");
    if (g.f) {
        wav_header(h, 0);
        if (fwrite(h, 1, sizeof h, g.f) != sizeof h) {
            fclose(g.f);
            g.f = NULL;
            remove(full);
        }
    }
    knot_unlock();

    if (!g.f) {
        tts_trace(KNOT_LOG_WARN, "tts: cannot write %s; playback continues",
                 KNOT_TTS_FILE);
        g.save_gave_up = true;
        return;
    }
    g.data_bytes = 0;
}

static void save_pump(size_t samples)
{
    size_t wrote;

    if (!g.f || g.save_n == 0)
        return;
    if (samples > g.save_n)
        samples = g.save_n;

    knot_lock();
    wrote = fwrite(g.save, sizeof g.save[0], samples, g.f);
    knot_unlock();

    if (wrote != samples) {
        tts_trace(KNOT_LOG_WARN, "tts: the card stopped taking the copy");
        save_close(false);
        g.save_gave_up = true;
        return;
    }

    g.data_bytes += (uint32_t)(wrote * sizeof g.save[0]);
    g.save_n -= wrote;
    if (g.save_n)
        memmove(g.save, g.save + wrote, g.save_n * sizeof g.save[0]);
}

static bool enqueue_save(const int16_t *pcm, size_t n)
{
    if (!knot_settings_voice_save() || g.save_gave_up)
        return true;
    if (n > SAVE_MAX - g.save_n)
        return false;
    memcpy(g.save + g.save_n, pcm, n * sizeof pcm[0]);
    g.save_n += n;
    return true;
}

static void save_step(void)
{
    if (g.save_n > 0)
        save_open();
    save_pump(SAVE_STEP);
}

static void flush_play(void)
{
    long wrote;

    if (g.hold_n == 0)
        return;

    if (!g.stream_open) {
        if (!knot_play_stream_open(sample_rate())) {
            tts_trace(KNOT_LOG_WARN, "tts: the player ring refused to open");
            g.hold_n = 0;
            g.bad = true;
            snprintf(g.last, sizeof g.last, "the player refused the samples");
            return;
        }
        knot_play_answer(true);
        g.stream_open = true;
        g.owns_stream = true;
        g.played = false;
    }

    wrote = knot_play_stream_write(g.hold, g.hold_n);
    if (wrote < 0) {
        tts_trace(KNOT_LOG_WARN, "tts: the player ring would not take the samples");
        g.hold_n = 0;
        g.bad = true;
        snprintf(g.last, sizeof g.last, "the player refused the samples");
        return;
    }

    if ((size_t)wrote < g.hold_n) {
        memmove(g.hold, g.hold + wrote,
                (g.hold_n - (size_t)wrote) * sizeof g.hold[0]);
        g.hold_n -= (size_t)wrote;
    } else {
        g.hold_n = 0;
    }
}

static void commit_play(void)
{
    flush_play();
    if (!g.stream_open || g.played || g.bad)
        return;
    knot_play_stream_commit();
    g.played = true;
}

static void play_end(bool now)
{
    if (!g.stream_open && !g.owns_stream)
        return;
    if (g.stream_open) {
        knot_play_stream_close();
        g.stream_open = false;
    }
    g.played = false;
    if (now) {
        if (knot_play_stream_live())
            knot_play_stop();
        g.owns_stream = false;
    } else if (!knot_play_stream_live()) {
        g.owns_stream = false;
    }
}

static size_t output_room(void)
{
    size_t room = HOLD_MAX - g.hold_n;

    if (knot_settings_voice_save() && !g.save_gave_up &&
        SAVE_MAX - g.save_n < room)
        room = SAVE_MAX - g.save_n;
    return room < 512u ? room : 512u;
}

static bool emit(const int16_t *pcm, size_t n)
{
    if (n > HOLD_MAX - g.hold_n || !enqueue_save(pcm, n)) {
        tts_trace(KNOT_LOG_ERROR, "tts: a sample queue would overflow");
        g.bad = true;
        return false;
    }

    memcpy(g.hold + g.hold_n, pcm, n * sizeof pcm[0]);
    g.hold_n += n;
    g.heard += (uint32_t)n;
    for (size_t i = 0; i < n; i++) {
        int32_t v = pcm[i];

        if (v < 0)
            v = -v;
        if (v > g.peak)
            g.peak = v;
    }
    flush_play();
    if (g.hold_n > 0)
        commit_play();
    return true;
}

static void pump_input(void)
{
    int16_t pcm[512];
    size_t room = output_room();
    size_t bytes = g.input_n & ~1u;

    if (bytes > room * sizeof pcm[0])
        bytes = room * sizeof pcm[0];
    if (bytes == 0)
        return;

    memcpy(pcm, g.input, bytes);
    g.input_n -= bytes;
    if (g.input_n)
        memmove(g.input, g.input + bytes, g.input_n);
    (void)emit(pcm, bytes / sizeof pcm[0]);
}

static void on_delta(const char *bytes, size_t len, void *user)
{
    const char *type = knot_net_content_type();

    (void)user;
    if (!type || strncmp(type, "audio/pcm", 9) != 0) {
        g.bad = true;
        snprintf(g.last, sizeof g.last, "the service returned non-PCM audio");
        return;
    }
    if (len > sizeof g.input - g.input_n) {
        g.bad = true;
        snprintf(g.last, sizeof g.last, "the speech input queue overflowed");
        return;
    }
    memcpy(g.input + g.input_n, bytes, len);
    g.input_n += len;
    pump_input();
}

static void on_net_done(int status, void *user)
{
    const char *type = knot_net_content_type();

    (void)user;
    g.net_status = status;
    g.audio_ok = status == 200 && type && strncmp(type, "audio/pcm", 9) == 0;
    g.net_done = true;
    g.response_ms = knot_time_mono_ms();
    tts_trace(KNOT_LOG_DEBUG, "tts: response done at %u ms, status %d, %u samples",
             (unsigned)knot_time_mono_ms(), status, (unsigned)g.heard);
}

static const knot_net_sink_t SINK = { on_delta, on_net_done, NULL, false };

/* The answer is spoken in the owner's language. Unset, it follows the language
 * the last take was heard in, as the speech service named it, and falls back to
 * the built-in voice language. */
static const char *reply_language(void)
{
    const char *language = knot_settings_owner_lang();

    if (!language || !language[0]) {
        const char *heard = knot_asr_language();

        language = heard && heard[0] ? heard : "Chinese";
    }
    return language;
}

static bool build_ends(void)
{
    char voice[KNOT_VOICE_MAX * 2u + 1u];
    char lang[KNOT_LANG_MAX * 2u + 1u];
    const char *language = reply_language();
    int n;

    if (!escaped_setting(knot_settings_voice_voice(), voice, sizeof voice) ||
        !escaped_setting(language, lang, sizeof lang))
        return false;

    n = snprintf(g.head, sizeof g.head, "{\"text\":\"");
    if (n <= 0 || (size_t)n >= sizeof g.head)
        return false;
    g.head_len = (uint16_t)n;

    n = snprintf(g.tail, sizeof g.tail,
                 "\",\"voice_id\":\"%s\",\"format\":\"pcm\","
                 "\"filter_markdown\":true,\"language\":\"%s\"}",
                 voice, lang);
    if (n <= 0 || (size_t)n >= sizeof g.tail)
        return false;
    g.tail_len = (uint16_t)n;
    g.head_at = 0;
    g.text_at = 0;
    g.tail_at = 0;
    g.part = BODY_HEAD;
    g.pend_n = 0;
    g.pend_at = 0;
    return true;
}

static size_t body_src(void *ctx, char *out, size_t cap)
{
    size_t wrote = 0;

    (void)ctx;
    while (wrote < cap) {
        if (g.pend_at < g.pend_n) {
            out[wrote++] = (char)g.pend[g.pend_at++];
            if (g.pend_at == g.pend_n) {
                g.pend_n = 0;
                g.pend_at = 0;
            }
            continue;
        }
        if (g.part == BODY_HEAD) {
            if (g.head_at >= g.head_len) {
                g.part = BODY_TEXT;
                continue;
            }
            out[wrote++] = g.head[g.head_at++];
            continue;
        }
        if (g.part == BODY_TEXT) {
            uint8_t tmp[2];
            uint8_t k;

            if (g.text_at >= g.queue_len) {
                g.part = BODY_TAIL;
                continue;
            }
            k = escape_byte((uint8_t)g.queue[g.text_at++], tmp);
            if (k == 0)
                continue;
            out[wrote++] = (char)tmp[0];
            if (k == 2) {
                g.pend[0] = tmp[1];
                g.pend_n = 1;
                g.pend_at = 0;
            }
            continue;
        }
        if (g.tail_at >= g.tail_len)
            return wrote;
        out[wrote++] = g.tail[g.tail_at++];
    }
    return wrote;
}

static void close_ws(void)
{
    if (g.mode != TTS_MODE_WS)
        return;
    knot_ws_close();
    g.mode = TTS_MODE_HTTP;
}

static void reset_block(void)
{
    close_ws();
    if (g.f)
        save_close(false);

    g.state = TTS_IDLE;
    g.mode = TTS_MODE_HTTP;
    g.ws_fin = false;
    g.ws_fin_sent = false;
    g.frame_n = 0;
    g.frame_at = 0;
    g.save_gave_up = false;
    g.bad = false;
    g.net_done = false;
    g.audio_ok = false;
    g.net_status = 0;
    g.started_ms = 0;
    g.dry_since = 0;
    g.note_ms = 0;
    g.note_heard = 0;
    g.note_text = 0;
    g.note_skipped = 0;
    g.note_under = 0;
    g.short_frames = 0;
    g.queue_len = 0;
    g.asked = 0;
    g.head_len = 0;
    g.tail_len = 0;
    g.head_at = 0;
    g.text_at = 0;
    g.tail_at = 0;
    g.part = BODY_HEAD;
    g.pend_n = 0;
    g.pend_at = 0;
    g.hold_n = 0;
    g.heard = 0;
    g.peak = 0;
    g.save_n = 0;
    g.data_bytes = 0;
    g.played = false;
    g.input_n = 0;
}

static void end_block(bool keep_save)
{
    commit_play();
    if (keep_save) {
        if (g.save_n > 0)
            save_open();
        save_pump(SAVE_MAX);
        save_close(true);
    } else {
        save_close(false);
    }
    play_end(false);
    reset_block();
}

static void give_up(knot_fail_t kind, const char *why);

static void finish_ok(void)
{
    flush_play();
    if (!g.audio_ok) {
        give_up(KNOT_FAIL_SERVER, "the service returned non-PCM audio");
        return;
    }
    if (g.net_done && g.net_status == 200 && g.input_n == 1u)
        g.input_n = 0;
    if (g.input_n > 0 || g.hold_n > 0) {
        g.state = TTS_DRAIN;
        return;
    }
    if (g.heard == 0) {
        give_up(KNOT_FAIL_SERVER, "the service returned no audio");
        return;
    }
    /* One line per answer, and the one a person reads first: what was heard,
     * what the socket lost and what the player passed over. A smooth answer is
     * all three of the last numbers at zero. */
    tts_trace(KNOT_LOG_INFO,
              "tts: stream closed, %s, %u samples, peak %d, %u dropped, "
              "%u passed over, %u dry, max jump %u, %u short frames, "
              "clock %u/%u ms",
              g.owns_stream ? "audio in the ring" : "no audio",
              (unsigned)g.heard, (int)g.peak, (unsigned)knot_ws_dropped(),
              (unsigned)knot_play_stream_skipped(),
              (unsigned)knot_play_stream_underruns(),
              (unsigned)knot_play_stream_max_delta(),
              (unsigned)g.short_frames,
              (unsigned)knot_play_stream_played_ms(),
              (unsigned)knot_play_stream_wall_ms());
    end_block(true);
}

static void give_up(knot_fail_t kind, const char *why)
{
    if (g.state == TTS_IDLE)
        return;
    g.fail = kind;
    if (why && why[0]) {
        char host[80];
        knot_url_host(knot_settings_voice_url(), host, sizeof host);
        if (host[0])
            snprintf(g.last, sizeof g.last, "%s (%s)", why, host);
        else
            snprintf(g.last, sizeof g.last, "%s", why);
        tts_trace(KNOT_LOG_WARN, "tts: %s", why);
    }
    if (g.state == TTS_OPEN)
        knot_net_cancel();
    close_ws();
    g.net_done = false;
    g.input_n = 0;
    flush_play();
    if (g.hold_n > 0) {
        g.state = TTS_CLOSING;
        return;
    }
    end_block(false);
}

static void start(void)
{
    const char *url = knot_settings_voice_url();
    const char *auth;
    int rc;

    if (!url || !url[0]) {
        give_up(KNOT_FAIL_MODEL, "no tools.base");
        return;
    }
    if (!http_speech(url)) {
        give_up(KNOT_FAIL_MODEL, "tools.base is not the speech service");
        return;
    }
    if (!text_sendable() || !build_ends()) {
        give_up(KNOT_FAIL_INTERNAL, "the speech request could not be built");
        return;
    }

    g.net_done = false;
    g.net_status = 0;
    g.response_ms = 0;
    g.bad = false;
    g.heard = 0;
    g.peak = 0;
    g.input_n = 0;
    g.asked = g.queue_len;
    g.last[0] = '\0';
    g.fail = KNOT_FAIL_NONE;

    auth = knot_settings_voice_auth();
    rc = knot_net_post(url, auth && auth[0] ? auth : NULL, "application/json",
                       body_src, NULL, &SINK);
    if (rc == KNOT_NET_BUSY)
        return;
    if (rc != KNOT_NET_STARTED) {
        give_up(post_fail(rc), post_why(rc));
        return;
    }

    g.state = TTS_OPEN;
    g.started_ms = knot_time_mono_ms();
    tts_trace(KNOT_LOG_INFO, "tts: asking for %u B as pcm at %u ms",
             (unsigned)g.asked, (unsigned)g.started_ms);
}

static bool speech_ws_url(char *out, size_t cap);
static size_t append_queue(const char *text, size_t len);

static size_t tts_feed_locked(const char *text, size_t len)
{
    char url[320];
    const char *auth;
    size_t kept;

    if (!text || len == 0)
        return 0;

    /* A capability that is off refuses before a socket exists: streaming a
     * sentence into a board that cannot synthesise it would spend the wire
     * and still say nothing. `poll` closes a session the switch stranded. */
    if (!knot_settings_tts_enabled()) {
        snprintf(g.last, sizeof g.last,
                 "the TTS service is not configured or unavailable");
        return 0;
    }
    if (g.state == TTS_STREAM) {
        if (g.ws_fin)
            return 0;
        return append_queue(text, len);
    }
    if (g.state != TTS_IDLE)
        return 0;
    if ((knot_caps_observed() & KNOT_CAP_SPEAKER) == 0)
        return 0;
    if (!knot_settings_voice_url() || !knot_settings_voice_url()[0])
        return 0;
    if (knot_ws_connected())
        return 0;
    if (!speech_ws_url(url, sizeof url))
        return 0;

    if (g.owns_stream)
        play_end(true);
    reset_block();
    kept = append_queue(text, len);
    if (kept == 0)
        return 0;

    auth = knot_settings_voice_auth();
    g.mode = TTS_MODE_WS;
    g.state = TTS_STREAM;
    g.started_ms = knot_time_mono_ms();
    g.last[0] = '\0';
    g.text_at = 0;
    if (!knot_ws_open(url, auth && auth[0] ? auth : NULL)) {
        give_up(KNOT_FAIL_UNREACHABLE, "the speech socket would not start");
        return 0;
    }
    tts_trace(KNOT_LOG_INFO, "tts: stream opened, %u B", (unsigned)kept);
    return kept;
}

static bool tts_finish_locked(size_t keep)
{
    if (g.mode != TTS_MODE_WS || g.state != TTS_STREAM)
        return false;
    if (g.ws_fin)
        return true;
    if (keep < g.text_at || keep > g.queue_len) {
        knot_tts_cancel();
        return false;
    }
    g.queue_len = (uint16_t)keep;
    g.ws_fin = true;
    tts_trace(KNOT_LOG_INFO, "tts: stream finishing, %u B", (unsigned)keep);
    return true;
}

static bool tts_say_locked(const char *text, size_t len)
{
    const char *url;

    if (!text || len == 0)
        return false;
    if (!knot_settings_tts_enabled()) {
        snprintf(g.last, sizeof g.last,
                 "the TTS service is not configured or unavailable");
        return false;
    }
    if ((knot_caps_observed() & KNOT_CAP_SPEAKER) == 0)
        return false;
    url = knot_settings_voice_url();
    if (!url || !url[0] || !has_words(text, len) || g.state != TTS_IDLE)
        return false;

    if (len > KNOT_TTS_QUEUE_MAX) {
        size_t whole = knot_text_whole(text, KNOT_TTS_QUEUE_MAX);

        tts_trace(KNOT_LOG_INFO, "tts: speaking the first %u of %u B",
                 (unsigned)whole, (unsigned)len);
        len = whole;
    }
    if (len == 0)
        return false;
    if (g.owns_stream)
        play_end(true);
    reset_block();
    memcpy(g.queue, text, len);
    g.queue_len = (uint16_t)len;
    g.state = TTS_QUEUED;
    g.last[0] = '\0';
    tts_trace(KNOT_LOG_INFO, "tts: %u B accepted", (unsigned)len);
    return true;
}

static void tts_cancel_locked(void)
{
    if (g.state == TTS_OPEN)
        knot_net_cancel();
    close_ws();
    g.hold_n = 0;
    play_end(true);
    reset_block();
}

static void pump_frame(void)
{
    while (g.frame_at < g.frame_n && !g.bad) {
        size_t room = sizeof g.input - g.input_n;
        size_t n = g.frame_n - g.frame_at;

        if (room == 0)
            return;
        if (n > room)
            n = room;
        memcpy(g.input + g.input_n, g.frame + g.frame_at, n);
        g.input_n += n;
        g.frame_at += n;
        pump_input();
    }
    if (g.frame_at >= g.frame_n) {
        g.frame_n = 0;
        g.frame_at = 0;
    }
}

static void pump_output(void)
{
    pump_frame();
    save_step();
    flush_play();
    pump_input();
    flush_play();
}

static bool query_safe(const char *s)
{
    if (!s || !s[0])
        return false;
    for (const char *p = s; *p; p++) {
        char c = *p;

        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-')
            continue;
        return false;
    }
    return true;
}

/* The HTTP endpoint is derived from `tools.base`. The stream is that same path
 * on a socket. */
static bool speech_ws_url(char *out, size_t cap)
{
    const char *url = knot_settings_voice_url();
    const char *rest;
    const char *scheme;
    const char *join;
    const char *voice = knot_settings_voice_voice();
    const char *lang = reply_language();
    int n;

    if (!url)
        return false;
    if (strncmp(url, "https://", 8) == 0) {
        scheme = "wss://";
        rest = url + 8;
    } else if (strncmp(url, "http://", 7) == 0) {
        scheme = "ws://";
        rest = url + 7;
    } else {
        return false;
    }
    if (!query_safe(voice) || !query_safe(lang))
        return false;
    join = strchr(rest, '?') ? "&" : "?";
    n = snprintf(out, cap,
                 "%s%s%svoice_id=%s&format=pcm&filter_markdown=true&language=%s",
                 scheme, rest, join, voice, lang);
    return n > 0 && (size_t)n < cap;
}

static size_t append_queue(const char *text, size_t len)
{
    size_t room = KNOT_TTS_QUEUE_MAX - g.queue_len;

    if (len > room) {
        len = knot_text_whole(text, room);
        if (len == 0)
            return 0;
    }
    memcpy(g.queue + g.queue_len, text, len);
    g.queue_len = (uint16_t)(g.queue_len + len);
    return len;
}

static bool json_field(const char *s, size_t n, const char *key,
                       char *out, size_t cap)
{
    char pat[24];
    int pn = snprintf(pat, sizeof pat, "\"%s\"", key);
    size_t klen;

    if (pn <= 0 || !out || cap == 0)
        return false;
    klen = (size_t)pn;
    for (size_t i = 0; i + klen < n; i++) {
        size_t o;

        if (memcmp(s + i, pat, klen) != 0)
            continue;
        i += klen;
        while (i < n && (s[i] == ' ' || s[i] == '\t'))
            i++;
        if (i >= n || s[i] != ':')
            continue;
        i++;
        while (i < n && (s[i] == ' ' || s[i] == '\t'))
            i++;
        if (i >= n || s[i] != '"')
            return false;
        i++;
        o = 0;
        while (i < n && s[i] != '"') {
            if (o + 1u < cap)
                out[o++] = s[i];
            i++;
        }
        out[o] = '\0';
        return i < n && s[i] == '"';
    }
    return false;
}

/* How long a send may take before it is worth saying so. A write on this
 * socket waits for a lock the socket task holds while it reads a frame, so a
 * slow one is the loop being held, not the service being busy. Naming it turns
 * the next stall into a measurement instead of a guess. */
#define SEND_SLOW_MS 100u

/* One line a second while a stream is open: the words in, the sound out, how
 * far behind the speaker the ring is, and what the two ends lost. A break in
 * the speech is a question about these rates - the module's verdicts alone
 * cannot tell a slow service from a slow loop, and a page reading only those
 * verdicts cannot either. */
#define NOTE_MS 1000u

static void note_rhythm(void)
{
    uint32_t now = knot_time_mono_ms();
    uint32_t heard = g.heard;
    uint32_t skipped = knot_play_stream_skipped();
    uint32_t under = knot_play_stream_underruns();

    if (g.note_ms == 0) {
        g.note_ms = now ? now : 1u;
        g.note_heard = heard;
        g.note_text = g.text_at;
        g.note_skipped = skipped;
        g.note_under = under;
        return;
    }
    if (now - g.note_ms < NOTE_MS)
        return;

    uint32_t ms = now - g.note_ms;
    /* A counter that went backwards is a stream that opened again, not a
     * negative loss; the delta is clamped rather than wrapped into four
     * billion samples of silence. */
    uint32_t dh = heard >= g.note_heard ? heard - g.note_heard : 0u;
    uint32_t dk = skipped >= g.note_skipped ? skipped - g.note_skipped : 0u;
    uint32_t du = under >= g.note_under ? under - g.note_under : 0u;
    uint32_t sound = dh * 1000u / PCM_RATE;
    uint32_t ring = knot_play_stream_queued() * 1000u / PCM_RATE;

    tts_trace(KNOT_LOG_DEBUG,
              "tts: %u ms, text +%u B, sound +%u ms, ring %u ms, "
              "under +%u, skip +%u, drop +%u",
              (unsigned)ms,
              (unsigned)(g.text_at >= g.note_text ? g.text_at - g.note_text : 0u),
              (unsigned)sound, (unsigned)ring, (unsigned)du, (unsigned)dk,
              (unsigned)knot_ws_dropped());

    g.note_ms = now;
    g.note_heard = heard;
    g.note_text = g.text_at;
    g.note_skipped = skipped;
    g.note_under = under;
}

static bool send_event(const char *what, const char *msg, size_t len)
{
    uint32_t asked = knot_time_mono_ms();
    bool sent = knot_ws_send_text(msg, len);
    uint32_t took = knot_time_mono_ms() - asked;

    if (took > SEND_SLOW_MS)
        tts_trace(KNOT_LOG_INFO, "tts: %s waited %u ms for the socket", what,
                  (unsigned)took);
    return sent;
}

/* One `text` event, or nothing when the unsent tail is only space and more
 * text may still arrive. A whitespace-only event is an empty utterance to the
 * service, and that ends the session. */
static bool send_text_piece(bool finishing)
{
    size_t from = g.text_at;
    size_t left;
    size_t n;
    char msg[960];
    size_t m = 0;
    static const char head[] = "{\"event\":\"text\",\"text\":\"";

    if (from >= g.queue_len)
        return true;
    left = (size_t)g.queue_len - from;

    /* A sentence, not a character. The gateway synthesizes one sentence per
     * text event, so an event per character buys no earlier audio and costs a
     * send the loop waits on. A piece goes out when it ends a sentence; a tail
     * with no ending waits until it is long enough that a clause is not held
     * back, and the last of it goes out when the answer does. */
    if (finishing) {
        n = left;
    } else {
        n = sentence_end_at(g.queue + from, left);
        if (n == 0) {
            if (left < PIECE_CLOSE) {
                return true;
            }
            n = left;
        }
    }
    if (n > PIECE_MAX) {
        n = knot_text_whole(g.queue + from, PIECE_MAX);
        if (n == 0)
            return true;
    }
    if (!has_words(g.queue + from, n)) {
        if (!finishing) {
            /* A blank line is not speech, and a whitespace-only `text` event
             * is an empty utterance the service reads as the end of the
             * session. Skip it without sending, but still move past it: the
             * sentence behind the gap would otherwise wait until the whole
             * answer ended before it was spoken. */
            g.text_at = (uint16_t)(from + n);
            return true;
        }
        g.text_at = g.queue_len;
        return true;
    }
    if (sizeof head - 1u >= sizeof msg)
        return false;
    memcpy(msg, head, sizeof head - 1u);
    m = sizeof head - 1u;
    for (size_t i = 0; i < n; i++) {
        uint8_t tmp[2];
        uint8_t k = escape_byte((uint8_t)g.queue[from + i], tmp);

        if (k == 0)
            continue;
        if (m + k + 2u >= sizeof msg)
            return false;
        msg[m++] = (char)tmp[0];
        if (k == 2)
            msg[m++] = (char)tmp[1];
    }
    msg[m++] = '"';
    msg[m++] = '}';
    if (!send_event("the text", msg, m))
        return false;
    g.text_at = (uint16_t)(from + n);
    tts_trace(KNOT_LOG_DEBUG, "tts: +%u B of text at %u ms, %u of %u",
              (unsigned)n, (unsigned)(knot_time_mono_ms() - g.started_ms),
              (unsigned)g.text_at, (unsigned)g.queue_len);
    return true;
}

static void on_stream_text(const char *s, size_t n)
{
    char event[24];
    char code[40];

    if (!json_field(s, n, "event", event, sizeof event))
        return;
    if (strcmp(event, "finish") != 0)
        return;
    if (!json_field(s, n, "code", code, sizeof code) ||
        strcmp(code, "success") != 0) {
        char message[80];

        if (!json_field(s, n, "message", message, sizeof message) || !message[0])
            snprintf(message, sizeof message, "the service refused the speech");
        give_up(KNOT_FAIL_SERVER, message);
        return;
    }
    close_ws();
    pump_output();
    if (g.heard == 0 && g.input_n == 0 && g.frame_n == 0) {
        give_up(KNOT_FAIL_SERVER, "the service returned no audio");
        return;
    }
    g.net_done = true;
    g.net_status = 200;
    g.audio_ok = true;
    g.response_ms = knot_time_mono_ms();
    finish_ok();
}

/* One downlink slice, as the service cuts it: 60 ms of mono 16-bit PCM. */
#define SLICE_SAMPLES (KNOT_SPEECH_RATE / 1000u * KNOT_SPEECH_SLICE_MS)

/* The read buffer has to hold the slot the platform hands over: a message
 * larger than this is cut, and a cut audio frame ends the block rather than
 * being played as a prefix. Two numbers, one rule, asserted where both are
 * visible. */
_Static_assert(FRAME_MAX >= KNOT_SPEECH_SLICE_BYTES,
               "a speech slice does not fit the read buffer");

static size_t pending_samples(void)
{
    size_t n = g.hold_n + g.input_n / 2u;

    if (g.frame_n > g.frame_at)
        n += (g.frame_n - g.frame_at) / 2u;
    if (g.stream_open)
        n += (size_t)knot_play_stream_queued();
    return n;
}

/* The ring is the buffer, and the budget inside it belongs to the player: it
 * plays live and passes over what went stale. All this side has to know is the
 * wall at the ring's end - a reader that filled the last slice would leave the
 * writer holding samples it could not place - so the wall is one read short of
 * the ring and nothing else.
 *
 * The cushion is a different question and keeps its own number: it is the wait
 * before the first word, and it is what the player arms itself with. Sizing
 * this wall from it was the fault behind a socket queue that dropped audio
 * while thirty seconds of ring sat empty. */
static size_t playback_lead(void)
{
    size_t cap = knot_audio_stream_samples();

    return cap > 2u ? cap - SLICE_SAMPLES : 0u;
}

static bool playback_room(void)
{
    return pending_samples() + SLICE_SAMPLES <= playback_lead();
}

/* The cushion is empty and the text is whole: the service owes either audio
 * or an ending, and a stream that says neither has stopped rather than being
 * slow. Ten seconds is past any sentence a person sits through, and naming
 * the stall here costs one line instead of the deadline's three minutes of
 * silence the speaker would otherwise pad. */
#define DRY_MS 10000u

static bool watch_dry(void)
{
    uint32_t now = knot_time_mono_ms();

    if (!g.ws_fin || pending_samples() > 0) {
        g.dry_since = 0;
        return false;
    }
    if (g.dry_since == 0)
        g.dry_since = now ? now : 1u;
    if (now - g.dry_since <= DRY_MS)
        return false;

    tts_trace(KNOT_LOG_WARN,
              "tts: the stream is dry after %u ms, %u of %u B sent, %u in the "
              "ring, %u dropped",
              (unsigned)(now - g.dry_since), (unsigned)g.text_at,
              (unsigned)g.queue_len, (unsigned)knot_play_stream_queued(),
              (unsigned)knot_ws_dropped());
    give_up(KNOT_FAIL_STALL, "the speech stopped arriving");
    return true;
}

static void poll_stream(void)
{
    if (knot_time_mono_ms() - g.started_ms > KNOT_TTS_DEADLINE_MS) {
        give_up(KNOT_FAIL_STALL, "the service did not finish the sentence");
        return;
    }
    pump_output();
    if (g.bad) {
        give_up(KNOT_FAIL_SERVER, g.last[0] ? NULL : "the service refused the speech");
        return;
    }
    if (!knot_ws_connected()) {
        if (knot_ws_failed() || g.ws_fin_sent)
            give_up(KNOT_FAIL_OFFLINE, "the speech connection ended early");
        return;
    }

    /* The service paces PCM to playback. Take the next slice only while the
     * cushion can hold it; a frame that will not fit stays queued.
     *
     * The audio is read before any prose is written. A send waits for the
     * lock the socket task holds while it reads a frame, and that wait is the
     * one thing on this path that can last a second: a piece that cannot
     * leave yet must not decide whether the answer behind it is heard. */
    /* Eight slices a step: the service repays a synthesis pause by sending
     * back to back, and the port's queue is a step's worth of parcels. Draining
     * four would be enough for a sender that paces itself and not for one that
     * catches up. */
    for (unsigned i = 0; i < 8u && g.state == TTS_STREAM && g.frame_n == 0 &&
         playback_room(); i++) {
        size_t len = 0;
        bool cut = false;
        bool binary = false;
        int r = knot_ws_recv_ex((char *)g.frame, sizeof g.frame, &len, &cut,
                                &binary);

        if (r == 0)
            break;
        if (r < 0) {
            give_up(KNOT_FAIL_OFFLINE, "the speech connection ended early");
            return;
        }
        if (cut) {
            give_up(KNOT_FAIL_INTERNAL, binary ? "an audio frame was cut" : "the speech event was cut");
            return;
        }
        if (binary) {
            /* One frame is a slice: 60 ms at the speech rate. A frame shorter
             * than that is the tail of a synthesis unit, which the service is
             * entitled to send; more of them than units is a sender that does
             * not frame, and that count is how it shows. */
            if (len != KNOT_SPEECH_SLICE_BYTES)
                g.short_frames++;
            g.frame_n = len;
            g.frame_at = 0;
            g.audio_ok = true;
            pump_output();
            continue;
        }
        on_stream_text((const char *)g.frame, len);
    }
    if (g.state != TTS_STREAM)
        return;

    note_rhythm();

    if (watch_dry())
        return;

    /* A missed send lock is the socket task still reading. The connection is
     * still up, so the same piece is tried on the next step. A send that
     * dropped the socket is the refusal. */
    if (g.text_at < g.queue_len && !send_text_piece(g.ws_fin)) {
        if (!knot_ws_connected() || knot_ws_failed())
            give_up(KNOT_FAIL_OFFLINE, "the speech socket refused the text");
        return;
    }
    if (g.ws_fin && !g.ws_fin_sent && g.text_at >= g.queue_len) {
        static const char fin[] = "{\"event\":\"finish_text\"}";

        if (!send_event("the end", fin, sizeof fin - 1u)) {
            /* The ending waits for the same lock as the prose, and a lock
             * that is busy is a later step's try, not a dead socket. */
            if (!knot_ws_connected() || knot_ws_failed())
                give_up(KNOT_FAIL_OFFLINE, "the speech socket refused the end");
            return;
        }
        g.ws_fin_sent = true;
    }
}

static void tts_poll_locked(void)
{
    /* The capability is not a preference: a switch turned off between two
     * polls takes back the block already queued or on the wire, so nothing
     * keeps arriving after the person said this board does not speak. */
    if (!knot_settings_tts_enabled()) {
        if (g.state != TTS_IDLE || g.owns_stream) {
            snprintf(g.last, sizeof g.last,
                     "the TTS service is not configured or unavailable");
            g.fail = KNOT_FAIL_NONE;
            tts_cancel_locked();
        }
        return;
    }

    if (g.state == TTS_IDLE) {
        if (g.owns_stream && !knot_play_stream_live())
            g.owns_stream = false;
        return;
    }
    if (g.state == TTS_DRAIN) {
        pump_output();
        if (g.bad) {
            give_up(KNOT_FAIL_SERVER, g.last[0] ? NULL : "the service refused the speech");
            return;
        }
        finish_ok();
        return;
    }
    if (g.state == TTS_CLOSING) {
        flush_play();
        if (g.hold_n > 0)
            return;
        end_block(false);
        return;
    }
    if (g.state == TTS_STREAM) {
        poll_stream();
        return;
    }
    if (g.state == TTS_QUEUED) {
        start();
        if (g.state != TTS_OPEN)
            return;
    }
    if (knot_time_mono_ms() - g.started_ms > KNOT_TTS_DEADLINE_MS) {
        give_up(KNOT_FAIL_STALL, "the service did not finish the sentence");
        return;
    }

    pump_output();
    if (g.bad) {
        give_up(KNOT_FAIL_SERVER, g.last[0] ? NULL : "the service refused the speech");
        return;
    }
    /* PCM needs 48 kB/s. One 512-byte read per 10 ms loop leaves almost no
     * scheduling margin, so drain a bounded four-slice budget each time. */
    for (unsigned i = 0; i < 4u && g.input_n < 2u && !g.net_done; i++) {
        (void)knot_net_poll();
        pump_output();
        if (g.bad) {
            give_up(KNOT_FAIL_SERVER, g.last[0] ? NULL : "the service refused the speech");
            return;
        }
    }
    if (!g.net_done)
        return;
    if (g.net_status != 200) {
        if (g.net_status < 0) {
            give_up(KNOT_FAIL_OFFLINE, "the speech connection ended early");
            return;
        }
        char why[80];

        snprintf(why, sizeof why, "the service answered %d", g.net_status);
        give_up(KNOT_FAIL_SERVER, why);
        return;
    }
    finish_ok();
}

size_t knot_tts_feed(const char *text, size_t len)
{
    size_t n;

    tts_lock();
    n = tts_feed_locked(text, len);
    tts_unlock();
    return n;
}

bool knot_tts_finish(size_t keep)
{
    bool ok;

    tts_lock();
    ok = tts_finish_locked(keep);
    tts_unlock();
    return ok;
}

bool knot_tts_say(const char *text, size_t len)
{
    bool ok;

    tts_lock();
    ok = tts_say_locked(text, len);
    tts_unlock();
    return ok;
}

void knot_tts_cancel(void)
{
    tts_lock();
    tts_cancel_locked();
    tts_unlock();
}

void knot_tts_poll(void)
{
    tts_lock();
    tts_poll_locked();
    tts_unlock();
}

bool knot_tts_task_on(void)
{
    return g_task;
}

static void tts_task(void *arg)
{
    (void)arg;

    for (;;) {
        knot_tts_poll();
        knot_delay_ms(2);
    }
}

int knot_tts_start_task(void)
{
    if (g_task)
        return 0;
    if (knot_task_start("tts", tts_task, NULL, 4096, KNOT_TASK_CORE) != 0)
        return -1;
    g_task = true;
    return 0;
}

bool knot_tts_busy(void)
{
    return g.state == TTS_OPEN || g.state == TTS_STREAM;
}

size_t knot_tts_waiting(void)
{
    return (g.state == TTS_QUEUED || g.state == TTS_DRAIN ||
            g.state == TTS_CLOSING) ? 1u : 0u;
}

const char *knot_tts_last(void)
{
    return g.last;
}

knot_fail_t knot_tts_fail(void)
{
    return g.fail;
}

uint32_t knot_tts_response_ms(void)
{
    return g.response_ms;
}

size_t knot_tts_status(char *out, size_t cap)
{
    const char *url;

    if (!out || cap == 0)
        return 0;
    if ((knot_caps_observed() & KNOT_CAP_SPEAKER) == 0)
        return (size_t)snprintf(out, cap, "no speaker");
    if (!knot_settings_tts_enabled())
        return (size_t)snprintf(out, cap, "not configured");
    switch (g.state) {
    case TTS_OPEN:
        return (size_t)snprintf(out, cap, "pcm, receiving %u B, %u samples",
                                (unsigned)g.asked, (unsigned)g.heard);
    case TTS_STREAM:
        /* The words have gone out and nothing has come back: the service is
         * still writing, and saying so is the difference between a person
         * waiting for an answer and a person listening to a fault. */
        if (!g.ws_fin && knot_play_stream_queued() == 0)
            return (size_t)snprintf(out, cap,
                                    "waiting for text, %u B, %u samples",
                                    (unsigned)g.queue_len, (unsigned)g.heard);
        return (size_t)snprintf(out, cap, "stream, %u B, %u samples",
                                (unsigned)g.queue_len, (unsigned)g.heard);
    case TTS_QUEUED:
    case TTS_DRAIN:
    case TTS_CLOSING:
        return (size_t)snprintf(out, cap, "1 waiting");
    case TTS_IDLE:
        break;
    }
    if (g.owns_stream && knot_play_stream_live())
        return (size_t)snprintf(out, cap, "pcm, saying");
    url = knot_settings_voice_url();
    if (!url || !url[0])
        return (size_t)snprintf(out, cap, "no tools.base");
    return (size_t)snprintf(out, cap, "pcm, %s in %s",
                            knot_settings_voice_voice(),
                            reply_language());
}
