#include "asr/asr.h"

#include "audio/rate.h"

#include "knot/asr.h"
#include "knot/audio.h"
#include "knot/board_config.h"
#include "knot/config.h"
#include "knot/fail.h"
#include "knot/latency.h"
#include "knot/log.h"
#include "knot/settings.h"
#include "knot/time.h"
#include "knot/ws.h"
#include "knot_internal.h"
#include "card/store_route.h"
#include "json/json.h"
#include "text/text.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

#define BODY_CAP KNOT_ASR_BODY_MAX
#define HEARD_CAP 96u
#define LANG_CAP 16u
#define NOTE_CAP 128u
#define WS_PCM_SAMPLES (KNOT_AUDIO_FRAME * 2u)
#define PCM_POLL_MAX 16u
#define WS_CONNECT_MS 30000u

enum { MODE_NONE = 0, MODE_WS };
enum { WS_CONNECT = 0, WS_AUDIO, WS_WAIT };

static struct {
    uint8_t mode;
    knot_asr_fmt_t fmt;
    bool open;
    bool accept;
    bool begun;
    bool ending;
    bool from_file;
    bool timed;
    bool finish_sent;
    bool text_seen;
    bool final_seen;
    volatile uint8_t stop_want;   /* 1 interrupt, 2 end: applied by the poll */
    uint32_t started_ms;

    knot_asr_sink_t out;
    char last_path[KNOT_MIC_FILE_MAX];
    FILE *f;

    char body[BODY_CAP];

    uint8_t ws_state;
    uint32_t wav_total;
    uint32_t wav_left;
    uint32_t audio_sent;
    uint16_t wav_rate;
    uint8_t pcm[WS_PCM_SAMPLES * 2u];

    /* A slice taken from the pool and not yet accepted by the socket. It is
     * the only piece that lives outside the pool, so a retry repeats exactly
     * one frame pair and never the timeline behind it. */
    int16_t pending[WS_PCM_SAMPLES];
    size_t pending_n;

    /* The uplink pool: the microphone's timeline. The capture task writes
     * each frame; the loop reads a window of it as the session's audio. One
     * writer and one reader, under the audio lock (never the core lock, so
     * storage cannot park the uplink). */
    int16_t pool[KNOT_ASR_POOL_SAMPLES];
    uint32_t pool_write;          /* samples ever written */
    uint32_t pool_floor;          /* the ear's last drop: no read steps before it */
    uint32_t pool_read;           /* the session's read cursor */
    uint32_t pool_end;            /* the session's end, set when it ends */
    uint32_t pool_lost;           /* frames the reader had to skip */
    bool degraded;                /* the live path lost audio */
    bool pool_active;             /* a session owns the pool's read window */

    char heard[HEARD_CAP];
    char note[NOTE_CAP];
    char lang[LANG_CAP];
    knot_fail_t fail;       /* the last session's failure, classified */
} g KNOT_EXT_RAM_BSS;

/* The debug page reads this ring. Every trace is also a log line, so the
 * cable and the page read the same words. */
#define TRACE_N 64u

static struct {
    uint32_t seq;
    uint32_t at[TRACE_N];
    uint8_t level[TRACE_N];
    char line[TRACE_N][KNOT_ASR_TRACE_LINE];
} s_tr KNOT_EXT_RAM_BSS;

static void asr_trace(int level, const char *fmt, ...)
{
    char msg[KNOT_ASR_TRACE_LINE];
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

    snprintf(s_tr.line[i], KNOT_ASR_TRACE_LINE, "%s", msg);
    s_tr.level[i] = (uint8_t)level;
    s_tr.at[i] = at;
    knot_unlock();
}

unsigned knot_asr_trace_read(uint32_t since, knot_asr_trace_t *out, unsigned cap,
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
        snprintf(out[n].text, KNOT_ASR_TRACE_LINE, "%s", s_tr.line[i]);
        n++;
    }

    knot_unlock();

    if (cursor)
        *cursor = since + n;
    return n;
}

static void close_file(void)
{
    knot_lock();
    if (g.f) {
        fclose(g.f);
        g.f = NULL;
    }
    knot_unlock();
}

static void clear_xfer(void)
{
    knot_lock();
    g.mode = MODE_NONE;
    g.open = false;
    g.accept = false;
    g.begun = false;
    g.ending = false;
    g.from_file = false;
    g.timed = false;
    g.finish_sent = false;
    g.text_seen = false;
    g.final_seen = false;
    g.ws_state = WS_CONNECT;
    g.wav_total = 0;
    g.wav_left = 0;
    g.audio_sent = 0;
    g.wav_rate = 0;
    g.pending_n = 0;          /* the old session's last slice is not the new one's */
    g.stop_want = 0;
    memset(&g.out, 0, sizeof g.out);
    knot_unlock();

    /* Close the session's window under the audio lock; the samples stay for
     * the next session. */
    knot_audio_lock();
    g.pool_active = false;
    g.pool_read = g.pool_write;
    g.pool_end = g.pool_write;
    knot_audio_unlock();

    close_file();
}

static void finish_session(int status)
{
    knot_asr_sink_t out;
    char note[NOTE_CAP];
    bool ws;

    /* Claim the session under the lock: the async request and a socket
     * failure can arrive from different tasks, and only one of them may close
     * the socket and call `on_end`. */
    knot_lock();
    if (!g.open) {
        knot_unlock();
        return;
    }
    g.open = false;
    out = g.out;
    snprintf(note, sizeof note, "%s", g.note);
    ws = g.mode == MODE_WS;
    knot_unlock();

    if (ws)
        knot_ws_close();

    if (!g.from_file) {
        knot_audio_lock();
        g.pool_active = false;
        knot_audio_unlock();
    }

    clear_xfer();
    asr_trace(status < 0 ? KNOT_LOG_WARN : KNOT_LOG_INFO,
              "asr: session end %d%s%s", status, note[0] ? " " : "", note);
    if (out.on_end)
        out.on_end(status, note, out.user);
}

static void emit_text(const char *text, size_t n, bool final)
{
    /* An empty snapshot is the service taking the draft back. A finished
     * sentence still has to have words. */
    if (!text || (n == 0 && final))
        return;
    if (n == 0) {
        if (g.out.on_text)
            g.out.on_text("", 0, false, g.out.user);
        return;
    }
    if (final) {
        size_t snip = knot_text_whole(text, sizeof g.heard - 1u);

        memcpy(g.heard, text, snip);
        g.heard[snip] = '\0';
        /* The preview cap must not cut a UTF-8 sequence. */
        asr_trace(KNOT_LOG_INFO, "asr: heard %u B: %.*s", (unsigned)n,
                 (int)knot_text_whole(text, 60u), text);
    }
    if (g.out.on_text)
        g.out.on_text(text, n, final, g.out.user);
}

const char *knot_asr_last(void)
{
    return g.heard;
}

const char *knot_asr_note(void)
{
    return g.note;
}

knot_fail_t knot_asr_fail(void)
{
    return g.fail;
}

const char *knot_asr_language(void)
{
    return g.lang;
}

/* The failure note a caller reads, with the endpoint's host appended so a
 * reader can tell which of the board's services refused. */
static void asr_note(const char *why)
{
    char host[80];
    knot_url_host(knot_settings_asr_url(), host, sizeof host);
    if (host[0])
        snprintf(g.note, sizeof g.note, "%s (%s)", why, host);
    else
        snprintf(g.note, sizeof g.note, "%s", why);
}

void knot_asr_explain(const char *why)
{
    if (g.open || !why)
        return;
    asr_note(why);
}

const char *knot_asr_take(void)
{
    return g.last_path;
}

uint32_t knot_asr_dropped(void)
{
    return g.pool_lost;
}

bool knot_asr_busy(void)
{
    return g.open;
}

bool knot_asr_capturing(void)
{
    return g.open && g.accept && g.begun;
}

bool knot_asr_ending(void)
{
    return g.open && g.ending;
}

/* Open the read window `back` samples behind the write. The cursor stays in
 * the ring: a caller that means "now" passes none. */
static bool pool_begin(uint32_t back)
{
    bool began = false;

    /* The capability gates the window too, not only the socket: a caller that
     * armed the ear before the switch moved gets the same refusal as one that
     * opens a session now. */
    if (!knot_settings_asr_enabled()) {
        snprintf(g.note, sizeof g.note,
                 "the ASR service is not configured or unavailable");
        return false;
    }

    knot_audio_lock();

    if (g.open && g.accept && !g.begun && !g.ending) {
        uint32_t w = g.pool_write;
        uint32_t oldest = w > KNOT_ASR_POOL_SAMPLES ? w - KNOT_ASR_POOL_SAMPLES : 0;

        if (oldest < g.pool_floor)
            oldest = g.pool_floor;
        uint32_t have = w - oldest;

        if (back > have)
            back = have;
        g.pool_lost = 0;
        g.degraded = false;
        g.pool_read = w - back;
        g.pool_end = w;
        g.pool_active = true;
        g.ending = false;
        g.begun = true;
        g.note[0] = '\0';
        g.fail = KNOT_FAIL_NONE;
        began = true;
    }

    knot_audio_unlock();

    if (began)
        asr_trace(KNOT_LOG_INFO, "asr: begin");
    return began;
}

bool knot_asr_begin(void)
{
    return pool_begin(0);
}

bool knot_asr_begin_preroll(void)
{
    return pool_begin(KNOT_AUDIO_PREROLL * KNOT_AUDIO_FRAME);
}

knot_asr_phase_t knot_asr_phase(void)
{
    if (!g.open)
        return KNOT_ASR_PHASE_IDLE;
    if (g.ws_state == WS_CONNECT)
        return KNOT_ASR_PHASE_CONNECT;
    if (g.ws_state == WS_AUDIO)
        return KNOT_ASR_PHASE_AUDIO;
    return KNOT_ASR_PHASE_WAIT;
}

void knot_asr_interrupt(void)
{
    if (!g.open) {
        /* No session: drop the window and the slice; the timeline stays. */
        knot_audio_lock();
        g.pool_active = false;
        g.pending_n = 0;
        knot_audio_unlock();
        return;
    }
    snprintf(g.note, sizeof g.note, "cancelled");
    asr_trace(KNOT_LOG_INFO, "asr: interrupt");
    finish_session(-1);
}

/* The ear's falling edge: the samples still in the pool belong to a round that
 * is over. The window is discarded and the floor moved to now, so the next
 * session's preroll cannot step back over audio that was already heard. */
void knot_asr_drain_pool(void)
{
    knot_audio_lock();
    g.pool_floor = g.pool_write;
    g.pool_read = g.pool_write;
    g.pool_end = g.pool_write;
    g.pool_active = false;
    g.pending_n = 0;
    knot_audio_unlock();
}

static bool json_str(const char *body, size_t len, const char *key, char *out,
                     size_t cap, bool *cut)
{
    knot_json_t j;

    if (cut)
        *cut = false;
    if (!body || len == 0 || !out || cap < 2u)
        return false;
    out[0] = '\0';
    knot_json_init(&j, body, len);
    if (!knot_json_seek(&j, key) || j.cur != KNOT_JSON_STRING)
        return false;
    size_t n = knot_json_copy_checked(&j, out, cap - 1u, cut);

    out[n] = '\0';
    return true;
}

static bool take_path(const char *take, char *full, size_t cap)
{
    const char *root = knot_voice_root();

    if (root && root[0]) {
        int n = take[0] == '/'
              ? snprintf(full, cap, "%s%s", root, take)
              : snprintf(full, cap, "%s/%s", root, take);

        if (n <= 0 || (size_t)n >= cap) {
            snprintf(g.note, sizeof g.note, "the path is too long");
            return false;
        }
        return true;
    }
    if (!knot_path_abs(take, full, cap)) {
        asr_trace(KNOT_LOG_WARN, "asr: no volume for %s", take);
        snprintf(g.note, sizeof g.note, "no volume for %s", take);
        return false;
    }
    return true;
}

static bool sink_ok(const knot_asr_sink_t *sink)
{
    if (g.open) {
        snprintf(g.note, sizeof g.note, "refused: the wire is busy");
        return false;
    }
    if (!sink || !sink->on_text || !sink->on_end) {
        snprintf(g.note, sizeof g.note, "refused: no sink");
        return false;
    }
    return true;
}

static bool url_ok(const char **url)
{
    *url = knot_settings_asr_url();
    if (!*url || !(*url)[0]) {
        asr_trace(KNOT_LOG_WARN, "asr: no tools.base");
        snprintf(g.note, sizeof g.note, "no tools.base");
        return false;
    }
    return true;
}

static bool is_ws(const char *url)
{
    return strncmp(url, "ws://", 5) == 0 || strncmp(url, "wss://", 6) == 0;
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool wav_begin(const char *full, const char *take)
{
    uint8_t h[12];
    uint32_t data = 0;
    uint32_t data_len = 0;
    uint16_t format = 0, channels = 0, bits = 0, rate = 0;
    bool ok = false;

    knot_lock();
    g.f = fopen(full, "rb");
    if (!g.f) {
        knot_unlock();
        asr_trace(KNOT_LOG_WARN, "asr: cannot read %s", take);
        snprintf(g.note, sizeof g.note, "cannot read %s", take);
        return false;
    }
    if (fread(h, 1, sizeof h, g.f) != sizeof h ||
        memcmp(h, "RIFF", 4) != 0 || memcmp(h + 8, "WAVE", 4) != 0)
        goto out;

    for (int i = 0; i < 16; i++) {
        uint8_t c[8];

        if (fread(c, 1, sizeof c, g.f) != sizeof c)
            goto out;
        uint32_t size = le32(c + 4);

        if (memcmp(c, "fmt ", 4) == 0) {
            uint8_t fmt[16];
            size_t want = size < sizeof fmt ? size : sizeof fmt;

            if (fread(fmt, 1, want, g.f) != want)
                goto out;
            if (want >= 16u) {
                format = le16(fmt);
                channels = le16(fmt + 2);
                rate = (uint16_t)le32(fmt + 4);
                bits = le16(fmt + 14);
            }
            if (size > want)
                fseek(g.f, (long)(size - want + (size & 1u)), SEEK_CUR);
        } else if (memcmp(c, "data", 4) == 0) {
            data = (uint32_t)ftell(g.f);
            if (size == 0 || size == 0xFFFFFFFFu) {
                fseek(g.f, 0, SEEK_END);
                long end = ftell(g.f);
                data_len = end > (long)data ? (uint32_t)(end - (long)data) : 0;
            } else {
                data_len = size;
            }
            break;
        } else if (fseek(g.f, (long)(size + (size & 1u)), SEEK_CUR) != 0) {
            goto out;
        }
    }

    if (data == 0 || data_len == 0 || format != 1 || channels != 1 ||
        bits != 16 || (rate != 16000u && rate != 24000u))
        goto out;
    if (fseek(g.f, (long)data, SEEK_SET) != 0)
        goto out;
    g.wav_rate = rate;
    g.wav_total = data_len;
    g.wav_left = data_len;
    ok = true;

out:
    if (!ok && g.f) {
        fclose(g.f);
        g.f = NULL;
    }
    knot_unlock();
    if (!ok) {
        asr_trace(KNOT_LOG_WARN, "asr: %s is not 16-bit mono PCM at 16 or 24 kHz",
                 take);
        snprintf(g.note, sizeof g.note,
                 "%s is not 16-bit mono PCM at 16 or 24 kHz", take);
    }
    return ok;
}

static size_t wav_chunk(uint8_t *out, size_t cap)
{
    if (!g.f || g.wav_left == 0 || cap < 2u)
        return 0;
    if (g.wav_rate == 24000u) {
        size_t want = cap * 3u / 2u;

        if (want > sizeof g.pcm)
            want = sizeof g.pcm;
        if (want > g.wav_left)
            want = g.wav_left;
        want -= want % 6u;
        if (want == 0) {
            /* The last one or two 24 kHz samples cannot make a 3:2 group.
             * They are under a tenth of a millisecond; say so once rather than
             * failing the session for them. */
            if (g.wav_left > 0)
                asr_trace(KNOT_LOG_DEBUG,
                         "asr: dropping a partial 24 kHz group at the end");
            g.wav_left = 0;
            return 0;
        }
        knot_lock();
        size_t got = fread(g.pcm, 1, want, g.f);
        knot_unlock();
        if (got < want) {
            asr_trace(KNOT_LOG_WARN,
                     "asr: the WAV ended early, %u bytes missing",
                     (unsigned)(want - got));
            g.wav_left = 0;
        } else {
            g.wav_left = got >= g.wav_left ? 0 : g.wav_left - (uint32_t)got;
        }
        size_t groups = got / 6u;

        if (groups * 4u > cap)
            groups = cap / 4u;
        for (size_t j = 0; j < groups; j++) {
            const uint8_t *in = g.pcm + j * 6u;
            int16_t pair[2];

            knot_pcm_24_to_16_group((int16_t)le16(in), (int16_t)le16(in + 2),
                                   (int16_t)le16(in + 4), pair);
            out[j * 4u] = (uint8_t)(pair[0] & 0xff);
            out[j * 4u + 1u] = (uint8_t)((pair[0] >> 8) & 0xff);
            out[j * 4u + 2u] = (uint8_t)(pair[1] & 0xff);
            out[j * 4u + 3u] = (uint8_t)((pair[1] >> 8) & 0xff);
        }
        return groups * 4u;
    }

    size_t want = cap < g.wav_left ? cap : g.wav_left;

    want &= ~1u;
    if (want == 0) {
        if (g.wav_left > 0)
            asr_trace(KNOT_LOG_DEBUG, "asr: dropping an odd byte at the end");
        g.wav_left = 0;
        return 0;
    }
    knot_lock();
    size_t got = fread(out, 1, want, g.f);
    knot_unlock();
    if (got < want) {
        asr_trace(KNOT_LOG_WARN, "asr: the WAV ended early, %u bytes missing",
                 (unsigned)(want - got));
        g.wav_left = 0;
    } else {
        g.wav_left = got >= g.wav_left ? 0 : g.wav_left - (uint32_t)got;
    }
    return got & ~1u;
}

static bool ws_send(const char *text)
{
    return knot_ws_send_text(text, strlen(text));
}

static void ws_fail(knot_fail_t kind, const char *why)
{
    g.fail = kind;
    asr_trace(KNOT_LOG_WARN, "asr: %s", why);
    asr_note(why);
    finish_session(-1);
}

/* Take the next slice into `g.pending`. The audio lock is the seam between
 * the capture writer and this reader. */
static size_t pool_take(size_t cap)
{
    size_t n = 0;

    knot_audio_lock();

    uint32_t w = g.pool_write;
    uint32_t oldest = w > KNOT_ASR_POOL_SAMPLES - 1u
                    ? w - (KNOT_ASR_POOL_SAMPLES - 1u) : 0u;

    if (oldest < g.pool_floor)
        oldest = g.pool_floor;

    if ((int32_t)(g.pool_read - oldest) < 0) {
        uint32_t lost = oldest - g.pool_read;

        g.pool_read = oldest;
        g.pool_lost += (lost + KNOT_AUDIO_FRAME - 1u) / KNOT_AUDIO_FRAME;
        g.degraded = true;
    }

    uint32_t limit = g.ending ? g.pool_end : w;
    int32_t avail = (int32_t)(limit - g.pool_read);

    if (avail <= 0) {
        knot_audio_unlock();
        return 0;
    }
    if ((uint32_t)avail < cap) {
        if (!g.ending) {
            knot_audio_unlock();
            return 0;
        }
        cap = (size_t)avail;
    }
    if (cap == 0) {
        knot_audio_unlock();
        return 0;
    }

    for (n = 0; n < cap; n++)
        g.pending[n] = g.pool[(g.pool_read + n) % KNOT_ASR_POOL_SAMPLES];

    g.pool_read += cap;
    knot_audio_unlock();
    return n;
}

static size_t take_file(size_t cap)
{
    size_t bytes = wav_chunk((uint8_t *)g.pending, cap * sizeof g.pending[0]);

    return bytes / sizeof g.pending[0];
}

static bool audio_exhausted(void)
{
    if (g.from_file)
        return g.wav_left == 0;
    return g.ending && g.pool_read >= g.pool_end;
}

static void pcm_poll(void)
{
    for (unsigned burst = 0; burst < PCM_POLL_MAX && g.open; burst++) {
        if (g.pending_n == 0) {
            if (g.from_file)
                g.pending_n = take_file(WS_PCM_SAMPLES);
            else if (g.begun)
                g.pending_n = pool_take(WS_PCM_SAMPLES);
        }

        /* The reader lost audio: fail and let the caller use the WAV. */
        if (g.degraded && !g.from_file) {
            snprintf(g.note, sizeof g.note, "the live audio lost %u frames",
                     (unsigned)g.pool_lost);
            asr_trace(KNOT_LOG_WARN, "asr: %s", g.note);
            finish_session(-1);
            return;
        }

        if (g.pending_n == 0)
            break;

        /* The socket would not take it; the next poll tries the same slice. */
        if (!knot_ws_send_binary((const uint8_t *)g.pending,
                                 g.pending_n * sizeof g.pending[0])) {
            if (!knot_ws_connected() || knot_ws_failed())
                ws_fail(KNOT_FAIL_OFFLINE, "the audio was refused");
            return;
        }

        uint32_t before = g.audio_sent;

        g.audio_sent += (uint32_t)(g.pending_n * sizeof g.pending[0]);
        if (before / 32000u != g.audio_sent / 32000u)
            asr_trace(KNOT_LOG_INFO, "asr: sent %u B", (unsigned)g.audio_sent);
        g.pending_n = 0;
    }

    if (!audio_exhausted() || g.finish_sent)
        return;
    if (g.audio_sent == 0) {
        snprintf(g.note, sizeof g.note, "nothing was heard");
        finish_session(-1);
        return;
    }
    if (!ws_send("{\"event\":\"finish_audio\"}")) {
        /* The same lock the slices wait on: a refusal is a later poll's try
         * while the connection stands. */
        if (!knot_ws_connected() || knot_ws_failed())
            ws_fail(KNOT_FAIL_OFFLINE, "the finish event was refused");
        return;
    }
    asr_trace(KNOT_LOG_INFO, "asr: send finish_audio, %u B", (unsigned)g.audio_sent);
    g.finish_sent = true;
    g.ws_state = WS_WAIT;
    g.accept = false;
}

static bool ws_read(void)
{
    size_t len = 0;
    bool cut = false;
    char event[32];

    int r = knot_ws_recv(g.body, sizeof g.body - 1u, &len, &cut);

    if (r < 0) {
        if (g.ws_state == WS_CONNECT)
            return false;
        ws_fail(KNOT_FAIL_OFFLINE, "the connection ended");
        return true;
    }
    if (r == 0)
        return false;
    if (cut) {
        ws_fail(KNOT_FAIL_INTERNAL, "the event was cut");
        return true;
    }
    if (!json_str(g.body, len, "event", event, sizeof event, NULL)) {
        asr_trace(KNOT_LOG_DEBUG, "asr: an event without a name: %.*s",
                  (int)knot_text_whole(g.body, 60u), g.body);
        return true;
    }

    if (strcmp(event, "session.created") == 0) {
        if (g.ws_state == WS_CONNECT)
            g.ws_state = WS_AUDIO;
        asr_trace(KNOT_LOG_INFO, "asr: event session.created");
        knot_latency_ts(KNOT_LAT_SESSION_CREATED);
        return true;
    }

    if (strcmp(event, "text") == 0) {
        char text[KNOT_ASR_TEXT_MAX];
        bool tcut = false;

        if (json_str(g.body, len, "text", text, sizeof text, &tcut)) {
            size_t n;

            if (tcut) {
                asr_trace(KNOT_LOG_DEBUG, "asr: a text snapshot was cut");
                return true;
            }
            n = strlen(text);
            if (n == 0) {
                emit_text("", 0, false);
                return true;
            }
            asr_trace(KNOT_LOG_INFO, "asr: text %.*s",
                      (int)knot_text_whole(text, 80u), text);
            g.text_seen = true;
            emit_text(text, n, false);
        }
        return true;
    }

    if (strcmp(event, "finish_text") == 0) {
        char text[KNOT_ASR_TEXT_MAX];
        char lang[LANG_CAP];
        bool tcut = false;

        if (json_str(g.body, len, "text", text, sizeof text, &tcut)) {
            size_t n;

            if (tcut) {
                ws_fail(KNOT_FAIL_INTERNAL, "the words were cut");
                return true;
            }
            asr_trace(KNOT_LOG_INFO, "asr: finish_text %.*s",
                      (int)knot_text_whole(text, 80u), text);
            n = strlen(text);
            if (n > 0) {
                /* The language the service named for this sentence. A
                 * headerless sentence keeps the one before it, because later
                 * sentences in one window are plain text. */
                if (json_str(g.body, len, "language", lang, sizeof lang, NULL))
                    snprintf(g.lang, sizeof g.lang, "%s", lang);
                g.final_seen = true;
                snprintf(g.note, sizeof g.note, "heard %u B", (unsigned)n);
                emit_text(text, n, true);
            }
        }
        return true;
    }

    if (strcmp(event, "finish") == 0) {
        char code[40];

        if (!json_str(g.body, len, "code", code, sizeof code, NULL))
            snprintf(code, sizeof code, "?");
        asr_trace(KNOT_LOG_INFO, "asr: event finish %s", code);
        if (strcmp(code, "success") != 0) {
            char message[NOTE_CAP];

            if (!json_str(g.body, len, "message", message, sizeof message, NULL))
                snprintf(message, sizeof message, "the service refused the session");
            ws_fail(KNOT_FAIL_SERVER, message);
            return true;
        }
        bool words = g.final_seen || (g.fmt == KNOT_ASR_PCM_STREAM && g.text_seen);

        if (!words)
            snprintf(g.note, sizeof g.note, "no words in the answer");
        finish_session(words ? 0 : -1);
        return true;
    }

    if (strcmp(event, "error") == 0) {
        char why[NOTE_CAP];

        if (!json_str(g.body, len, "message", why, sizeof why, NULL))
            snprintf(why, sizeof why, "the service refused the session");
        ws_fail(KNOT_FAIL_SERVER, why);
        return true;
    }
    return true;
}

static bool s_connect_noted;

static void poll_ws(void)
{
    /* The socket retries a lost SYN; log the reason once. */
    if (g.ws_state == WS_CONNECT && knot_ws_failed() && !s_connect_noted) {
        const char *why = knot_ws_fault();

        s_connect_noted = true;
        if (why && why[0])
            asr_trace(KNOT_LOG_WARN, "asr: socket error while connecting: %s", why);
        else
            asr_trace(KNOT_LOG_WARN, "asr: socket error while connecting");
    }
    if (g.ws_state == WS_CONNECT &&
        knot_time_mono_ms() - g.started_ms > WS_CONNECT_MS) {
        const char *why = knot_ws_fault();

        if (why && why[0])
            ws_fail(KNOT_FAIL_UNREACHABLE, why);
        else
            ws_fail(KNOT_FAIL_UNREACHABLE, "timeout connecting to the service");
        return;
    }
    if (g.timed && knot_time_mono_ms() - g.started_ms > KNOT_ASR_DEADLINE_MS) {
        ws_fail(KNOT_FAIL_STALL, "timeout waiting for the service");
        return;
    }
    for (unsigned i = 0; i < 32u && g.open; i++) {
        if (!ws_read())
            break;
    }
    if (!g.open)
        return;
    if (knot_ws_failed() && g.ws_state != WS_CONNECT) {
        ws_fail(KNOT_FAIL_OFFLINE, "the connection failed");
        return;
    }
    if (g.ws_state != WS_AUDIO)
        return;
    if (!g.begun)
        return;
    pcm_poll();
}

static bool start_ws_conn(const char *url)
{
    g.mode = MODE_WS;
    g.ws_state = WS_CONNECT;
    s_connect_noted = false;
    g.audio_sent = 0;
    g.heard[0] = '\0';
    g.lang[0] = '\0';
    g.started_ms = knot_time_mono_ms();
    g.finish_sent = false;
    g.text_seen = false;
    g.final_seen = false;
    g.begun = false;

    /* The pool persists across sessions; reset only the read window. */
    knot_lock();
    g.stop_want = 0;
    g.pending_n = 0;
    if (!g.from_file)
        g.last_path[0] = '\0';
    g.open = true;
    knot_unlock();

    knot_audio_lock();
    g.pool_active = false;
    g.pool_read = g.pool_write;
    g.pool_end = g.pool_write;
    knot_audio_unlock();

    if (knot_ws_connected()) {
        close_file();
        g.open = false;
        g.mode = MODE_NONE;
        asr_trace(KNOT_LOG_WARN, "asr: the socket is already in use");
        snprintf(g.note, sizeof g.note, "the socket is already in use");
        return false;
    }

    const char *auth = knot_settings_asr_auth();

    knot_ws_on_connect(NULL);
    if (!knot_ws_open(url, auth && auth[0] ? auth : NULL)) {
        close_file();
        g.open = false;
        g.mode = MODE_NONE;
        asr_trace(KNOT_LOG_WARN, "asr: the socket would not start");
        snprintf(g.note, sizeof g.note, "the socket would not start");
        return false;
    }
    return true;
}

void knot_asr_poll(void)
{
    /* An async request is applied here, on the task that owns the socket and
     * the sink. An interrupt wins over an end. */
    uint8_t want = __atomic_exchange_n(&g.stop_want, 0u, __ATOMIC_RELAXED);

    if (want) {
        if (want & 1u)
            knot_asr_interrupt();
        else if (want & 2u)
            knot_asr_end();
    }

    if (g.open)
        poll_ws();
}

void knot_asr_interrupt_async(void)
{
    (void)__atomic_fetch_or(&g.stop_want, (uint8_t)1u, __ATOMIC_RELAXED);
}

void knot_asr_end_async(void)
{
    (void)__atomic_fetch_or(&g.stop_want, (uint8_t)2u, __ATOMIC_RELAXED);
}

/* The capture task's side: every frame goes into the pool, open session or
 * not. */
void knot_asr_write(const int16_t *pcm, size_t samples)
{
    if (!pcm || samples == 0)
        return;

    knot_audio_lock();

    uint32_t w = g.pool_write;

    for (size_t i = 0; i < samples; i++) {
        /* Never overwrite the reader's window; without one the writer laps. */
        if (g.pool_active &&
            (uint32_t)(w - g.pool_read) >= KNOT_ASR_POOL_SAMPLES) {
            if (w % KNOT_AUDIO_FRAME == 0)
                g.pool_lost += 1u;
            g.degraded = true;
            break;
        }
        g.pool[w % KNOT_ASR_POOL_SAMPLES] = pcm[i];
        w++;
    }

    g.pool_write = w;
    knot_audio_unlock();
}

void knot_asr_end(void)
{
    if (!g.open || !g.accept)
        return;
    if (!g.begun) {
        g.accept = false;
        snprintf(g.note, sizeof g.note, "nothing was heard");
        asr_trace(KNOT_LOG_INFO, "asr: end before begin");
        finish_session(-1);
        return;
    }
    asr_trace(KNOT_LOG_INFO, "asr: end");
    g.accept = false;
    g.ending = true;

    /* Drain to this moment; later frames are the next take's. */
    knot_audio_lock();
    g.pool_end = g.pool_write;
    knot_audio_unlock();

    if (!g.timed) {
        g.timed = true;
        /* A connecting socket is already under the connect cap. */
        if (g.ws_state != WS_CONNECT)
            g.started_ms = knot_time_mono_ms();
    }
}

bool knot_asr_open(knot_asr_fmt_t fmt, const knot_asr_sink_t *sink)
{
    const char *url;

    if (!knot_settings_asr_enabled()) {
        snprintf(g.note, sizeof g.note,
                 "the ASR service is not configured or unavailable");
        return false;
    }
    if (!sink_ok(sink) || !url_ok(&url))
        return false;
    if (!is_ws(url)) {
        snprintf(g.note, sizeof g.note, "a live session needs a ws url");
        return false;
    }
    g.out = *sink;
    g.fmt = fmt == KNOT_ASR_PCM_STREAM ? KNOT_ASR_PCM_STREAM : KNOT_ASR_PCM16;
    g.accept = true;
    g.begun = false;
    g.ending = false;
    g.from_file = false;
    g.timed = false;
    if (!start_ws_conn(url))
        return false;

    g.note[0] = '\0';
    asr_trace(KNOT_LOG_INFO, "asr: live pcm -> %s", url);
    return true;
}

bool knot_asr_open_file(const char *path, knot_asr_fmt_t fmt,
                        const knot_asr_sink_t *sink)
{
    const char *url;
    char full[160];

    if (!knot_settings_asr_enabled()) {
        snprintf(g.note, sizeof g.note,
                 "the ASR service is not configured or unavailable");
        return false;
    }
    if (!path || !path[0]) {
        snprintf(g.note, sizeof g.note, "refused: no file to transcribe");
        return false;
    }
    if (!sink_ok(sink) || !url_ok(&url))
        return false;
    if (strlen(path) >= KNOT_MIC_FILE_MAX) {
        snprintf(g.note, sizeof g.note, "refused: the path is too long");
        return false;
    }
    if (!is_ws(url)) {
        snprintf(g.note, sizeof g.note,
                 "a transcription needs the realtime socket");
        return false;
    }

    g.out = *sink;
    g.fmt = KNOT_ASR_PCM16;
    (void)fmt;
    g.accept = false;
    g.begun = false;
    g.ending = false;
    if (!take_path(path, full, sizeof full) || !wav_begin(full, path))
        return false;
    g.from_file = true;
    g.timed = true;
    snprintf(g.last_path, sizeof g.last_path, "%s", path);
    if (!start_ws_conn(url))
        return false;
    g.begun = true;
    g.note[0] = '\0';
    asr_trace(KNOT_LOG_INFO, "asr: %s (%u B at %u Hz, pcm) -> %s", path,
             (unsigned)g.wav_total, (unsigned)g.wav_rate, url);
    return true;
}

size_t knot_asr_status(char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;
    out[0] = '\0';
    if (!knot_settings_asr_enabled())
        return (size_t)snprintf(out, cap, "not configured");
    if (g.open && !g.begun && g.ws_state == WS_AUDIO)
        return (size_t)snprintf(out, cap, "listening");
    switch (knot_asr_phase()) {
    case KNOT_ASR_PHASE_CONNECT:
        return (size_t)snprintf(out, cap, "connecting");
    case KNOT_ASR_PHASE_AUDIO:
        if (g.pool_lost > 0)
            return (size_t)snprintf(out, cap,
                                    "sending %u B pcm, %u frames lost",
                                    (unsigned)g.audio_sent,
                                    (unsigned)g.pool_lost);
        return (size_t)snprintf(out, cap, "sending %u B pcm",
                                (unsigned)g.audio_sent);
    case KNOT_ASR_PHASE_WAIT:
        return (size_t)snprintf(out, cap, "waiting for words");
    case KNOT_ASR_PHASE_IDLE:
        break;
    }
    return 0;
}
