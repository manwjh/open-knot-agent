#include "sdkconfig.h"

#include "board_settings.h"

#include "board_gate.h"
#include "board_json.h"

#if CONFIG_KNOT_WEB_DEBUG
#include "agentlog.h"

#include "knot/asr.h"
#include "knot/audio.h"
#include "knot/bootlog.h"
#include "knot/capture.h"
#include "knot/log.h"
#include "knot/tts.h"
#include "knot/ws.h"
#endif

#include "knot/board.h"
#include "knot/board_config.h"
#include "knot/knot.h"
#include "knot/prompt.h"
#include "knot/rtos.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/time.h"
#include "knot/wifi.h"

#include "esp_heap_caps.h"
#include "esp_http_server.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The settings page and its API, once. Two servers hold port 80 at different
 * times - the setup hotspot's while a phone is being configured, the station's
 * after - and the page a person edits is the same page either way. */

extern const char settings_html_start[] asm("_binary_settings_html_start");
extern const char settings_html_end[] asm("_binary_settings_html_end");
extern const char about_html_start[] asm("_binary_about_html_start");
extern const char about_html_end[] asm("_binary_about_html_end");
extern const char persona_html_start[] asm("_binary_persona_html_start");
extern const char persona_html_end[] asm("_binary_persona_html_end");
extern const char sys_html_start[] asm("_binary_sys_html_start");
extern const char sys_html_end[] asm("_binary_sys_html_end");
#if CONFIG_KNOT_WEB_DEBUG
extern const char asr_html_start[] asm("_binary_asr_html_start");
extern const char asr_html_end[] asm("_binary_asr_html_end");
extern const char tts_html_start[] asm("_binary_tts_html_start");
extern const char tts_html_end[] asm("_binary_tts_html_end");
#endif

static struct {
    char body[2048];
    bool pending;
    char error[96];
} s_cfg KNOT_EXT_RAM_BSS;
static char s_cfg_work[2048] KNOT_EXT_RAM_BSS;

/* The persona is served from RAM, never from the flash file, because the
 * store's file-handle table belongs to the loop. The loop refreshes `current`
 * whenever the prompt generation moves - a boot settle, a model edit, or this
 * page's own save - and the HTTP task reads `current` under the lock. One save
 * at a time, same as settings. */
static struct {
    char current[KNOT_PROMPT_SOUL_MAX + 1];   /* what prompt_get answers */
    size_t current_len;
    char pending[KNOT_PROMPT_SOUL_MAX + 1];   /* what the loop will write */
    size_t pending_len;
    bool saving;
    char error[96];
    uint16_t gen;                             /* the generation `current` reflects */
} s_prompt KNOT_EXT_RAM_BSS;

static esp_err_t settings_fail(httpd_req_t *req, const char *status, const char *why)
{
    char body[192];
    int n = snprintf(body, sizeof body, "{\"error\":\"%s\"}", why);

    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, n);
}

static esp_err_t settings_accepted(httpd_req_t *req)
{
    httpd_resp_set_status(req, "202 Accepted");
    return httpd_resp_send(req, NULL, 0);
}

/* ---- settings ------------------------------------------------------------- */

/* The page a person edits without a cable. It is served by the station's own
 * server, so a board that is already on a network can still be re-pointed at
 * another model or another provider - the hotspot page is only for the network
 * the board cannot join yet. */

static esp_err_t settings_page_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    const size_t len = (size_t)(settings_html_end - settings_html_start) - 1u;

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, settings_html_start, (ssize_t)len);
}

/* The person's own page: who the board belongs to. It edits the same `owner.*`
 * rows the settings form no longer draws, through the same /api/config seam. */
static esp_err_t about_page_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    const size_t len = (size_t)(about_html_end - about_html_start) - 1u;

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, about_html_start, (ssize_t)len);
}

/* The persona page: who the board is. It edits `prompt/SOUL.md` through the
 * prompt seam below, the same file the agent reads into every turn, and the
 * `agentmail.*` rows - the mailbox the board speaks as - through /api/config. */
static esp_err_t persona_page_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    const size_t len = (size_t)(persona_html_end - persona_html_start) - 1u;

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, persona_html_start, (ssize_t)len);
}

/* ---- persona -------------------------------------------------------------- */

/* Read `prompt/SOUL.md` into the mirror. Called only from the loop, where the
 * flash and the file-handle table are this task's own. The file is read into a
 * local first, then the mirror is written under the lock the page reads it
 * under, so a page never sees a half-copied persona. */
static void prompt_mirror(void)
{
    char text[KNOT_PROMPT_SOUL_MAX + 1];
    size_t n = 0;

    knot_file_t *f = knot_file_open(KNOT_PROMPT_SOUL_PATH);

    if (f) {
        long size = knot_file_size(f);

        if (size > 0) {
            long take = size < (long)sizeof text - 1 ? size : (long)sizeof text - 1;
            long got = knot_file_read(f, 0, text, (size_t)take);

            if (got > 0)
                n = (size_t)got;
        }
        knot_file_close(f);
    }
    text[n] = '\0';

    knot_lock();
    memcpy(s_prompt.current, text, n + 1u);
    s_prompt.current_len = n;
    s_prompt.gen = knot_prompt_generation();
    knot_unlock();
}

/* The mirror, plus the verdict of the last save. The HTTP task copies the text
 * out under the lock and serializes it after, so it never touches the flash or
 * the file-handle table. The widest one byte can take in JSON is `\u00xx`
 * (6 bytes), so the buffer is the cap times six. */
static esp_err_t prompt_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    static char body[KNOT_PROMPT_SOUL_MAX * 6 + 1024] KNOT_EXT_RAM_BSS;
    char text[KNOT_PROMPT_SOUL_MAX + 1];
    char error[96];
    bool pending;
    size_t n;

    knot_lock();
    n = s_prompt.current_len;
    memcpy(text, s_prompt.current, n + 1u);
    pending = s_prompt.saving;
    snprintf(error, sizeof error, "%s", s_prompt.error);
    s_prompt.error[0] = '\0';
    knot_unlock();

    size_t at = (size_t)snprintf(body, sizeof body, "{\"text\":");
    at = k10_json_at(body, sizeof body, at, text);
    at += (size_t)snprintf(body + at, sizeof body - at, ",\"cap\":%u",
                           (unsigned)KNOT_PROMPT_SOUL_MAX);
    at += (size_t)snprintf(body + at, sizeof body - at, ",\"pending\":%s",
                           pending ? "true" : "false");
    at += (size_t)snprintf(body + at, sizeof body - at, ",\"error\":");
    at = k10_json_at(body, sizeof body, at, error);
    at += (size_t)snprintf(body + at, sizeof body - at, "}");

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, (ssize_t)at);
}

/* The persona page posts the file as a raw body, the page's textarea is the
 * whole policy. The board holds the cap here so a too-long persona is refused
 * before it is copied; the write itself is the loop's, deferred the same way a
 * settings save is, because a flash write belongs on the internal stack. */
static esp_err_t prompt_post(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    const int total = req->content_len;
    char body[KNOT_PROMPT_SOUL_MAX + 1];

    if (total < 0)
        return settings_fail(req, "400 Bad Request", "the persona has no length");
    if ((size_t)total > KNOT_PROMPT_SOUL_MAX)
        return settings_fail(req, "413 Payload Too Large", "the persona is too long");

    int got = 0;

    while (got < total) {
        int n = httpd_req_recv(req, body + got, total - got);

        if (n == HTTPD_SOCK_ERR_TIMEOUT)
            continue;
        if (n <= 0)
            return settings_fail(req, "400 Bad Request", "the persona did not arrive");
        got += n;
    }

    knot_lock();

    bool busy = s_prompt.saving;

    if (!busy) {
        memcpy(s_prompt.pending, body, (size_t)got);
        s_prompt.pending_len = (size_t)got;
        s_prompt.pending[s_prompt.pending_len] = '\0';
        s_prompt.error[0] = '\0';
        s_prompt.saving = true;
    }

    knot_unlock();

    if (busy)
        return settings_fail(req, "409 Conflict", "a save is already waiting");

    return settings_accepted(req);
}

#if CONFIG_KNOT_WEB_DEBUG
/* The ASR debug page. Same flash embed as settings, so the station and the
 * setup hotspot both serve it. The page only reads the module's own lines. */
static esp_err_t asr_page_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    const size_t len = (size_t)(asr_html_end - asr_html_start) - 1u;

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, asr_html_start, (ssize_t)len);
}

static const char *asr_level(int level)
{
    switch (level) {
    case KNOT_LOG_ERROR: return "error";
    case KNOT_LOG_WARN:  return "warn";
    case KNOT_LOG_INFO:  return "info";
    default:             return "debug";
    }
}

static const char *mic_word(uint8_t state)
{
    switch (state) {
    case KNOT_MIC_LISTENING: return "listening";
    case KNOT_MIC_RECORDING: return "recording";
    default:                 return "off";
    }
}

/* The steady signals the log strip shows: microphone and the VAD. Numbers
 * only, so the strip stays one line. */
static size_t meters_json(char *body, size_t cap, size_t at)
{
    knot_capture_status_t capst;
    knot_mic_view_t mic;
    bool have = knot_mic_view(&mic);
    knot_capture_status(&capst);
    if (at + 200 >= cap)
        return at;

    return at + (size_t)snprintf(
        body + at, cap - at,
        ",\"meters\":{\"live\":%s,\"mic\":\"%s\",\"vad\":\"%s\","
        "\"level\":%d,\"floor\":%d,\"thr0\":%d,\"thr1\":%d,"
        "\"t0\":%u,\"t1\":%u}",
        capst.active ? "true" : "false",
        have ? mic_word(mic.state) : "off",
        capst.vad == KNOT_CAPTURE_SPEECH ? "speech" : "quiet",
        (int)capst.level_db, (int)capst.floor_db,
        (int)capst.thr0_db, (int)capst.thr1_db,
        (unsigned)capst.t0_ms, (unsigned)capst.t1_ms);
}

/* The lines the ASR module has written since the page's cursor. The page is a
 * reader of that module, not a second client of the speech service. */
static esp_err_t asr_log_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    uint32_t since = 0;
    bool meta = false;
    char query[48];

    if (httpd_req_get_url_query_len(req) > 0 &&
        httpd_req_get_url_query_str(req, query, sizeof query) == ESP_OK) {
        char val[16];

        if (httpd_query_key_value(query, "since", val, sizeof val) == ESP_OK)
            since = (uint32_t)strtoul(val, NULL, 10);
        if (httpd_query_key_value(query, "meta", val, sizeof val) == ESP_OK)
            meta = true;
    }

    knot_asr_trace_t lines[12];
    uint32_t cursor = since;
    bool lost = false;
    /* A reader that only wants the phase and the meters is not a reader of the
     * ring: asking for the lines would send twelve rows the page would throw
     * away on every poll. */
    unsigned n = meta ? 0 : knot_asr_trace_read(since, lines, 12, &cursor, &lost);
    char phase[96];

    if (knot_asr_status(phase, sizeof phase) == 0)
        snprintf(phase, sizeof phase, "idle");

    static char body[8192] KNOT_EXT_RAM_BSS;
    size_t at = (size_t)snprintf(body, sizeof body,
                                 "{\"cursor\":%u,\"lost\":%s,\"phase\":",
                                 (unsigned)cursor, lost ? "true" : "false");

    at = k10_json_at(body, sizeof body, at, phase);
    at = meters_json(body, sizeof body, at);
    if (at + 16 < sizeof body)
        at += (size_t)snprintf(body + at, sizeof body - at, ",\"lines\":[");

    for (unsigned i = 0; i < n && at + 48 < sizeof body; i++) {
        size_t mark = at;

        if (i)
            body[at++] = ',';
        at += (size_t)snprintf(body + at, sizeof body - at, "{\"t\":%u,\"lv\":",
                               (unsigned)lines[i].ms);
        at = k10_json_at(body, sizeof body, at, asr_level(lines[i].level));
        if (at + 10 >= sizeof body) {
            at = mark;
            break;
        }
        at += (size_t)snprintf(body + at, sizeof body - at, ",\"text\":");
        at = k10_json_at(body, sizeof body, at, lines[i].text);
        if (at + 2 >= sizeof body) {
            at = mark;
            break;
        }
        body[at++] = '}';
    }

    if (at + 3 >= sizeof body)
        return settings_fail(req, "500 Internal Server Error", "the log did not fit");

    body[at++] = ']';
    body[at++] = '}';
    body[at] = '\0';

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, (ssize_t)at);
}


/* The lines the core and the drivers have written since the page's cursor. The
 * panel is the conversation now, so the web's module log is the reader of the
 * process: every line the sink keeps, one stream in the order it was written.
 * The row carries its clock; without it a line from the socket cannot be placed
 * against a line from the speaker. */
static esp_err_t agent_log_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    uint32_t since = 0;
    char query[48];

    if (httpd_req_get_url_query_len(req) > 0 &&
        httpd_req_get_url_query_str(req, query, sizeof query) == ESP_OK) {
        char val[16];

        if (httpd_query_key_value(query, "since", val, sizeof val) == ESP_OK)
            since = (uint32_t)strtoul(val, NULL, 10);
    }

    /* External RAM, because twenty full lines no longer fit the HTTP task's
     * stack and the body beside them is already there. */
    static knot_agentlog_t lines[20] KNOT_EXT_RAM_BSS;
    uint32_t cursor = 0;
    bool lost = false;
    unsigned n = k10_agentlog_read(since, lines, 20, &cursor, &lost);

    static char body[12288] KNOT_EXT_RAM_BSS;
    size_t at = (size_t)snprintf(body, sizeof body, "{\"lines\":[");

    /* The cursor begins where the ring put it: a read from before the oldest
     * line, or from past the newest one, was already moved to a line this boot
     * wrote. The body moves it further only for the lines it actually carries,
     * so a full body leaves the rest for the next read instead of reporting
     * them delivered and losing them. */
    uint32_t last = cursor;

    for (unsigned i = 0; i < n && at + 64 < sizeof body; i++) {
        size_t mark = at;

        if (i)
            body[at++] = ',';
        at += (size_t)snprintf(body + at, sizeof body - at,
                               "{\"t\":%u,\"w\":%u,\"lv\":",
                               (unsigned)lines[i].ms, (unsigned)lines[i].epoch);
        at = k10_json_at(body, sizeof body, at, asr_level(lines[i].level));
        if (at + 10 >= sizeof body) {
            at = mark;
            break;
        }
        at += (size_t)snprintf(body + at, sizeof body - at, ",\"tag\":");
        at = k10_json_at(body, sizeof body, at, lines[i].tag);
        if (at + 10 >= sizeof body) {
            at = mark;
            break;
        }
        at += (size_t)snprintf(body + at, sizeof body - at, ",\"text\":");
        at = k10_json_at(body, sizeof body, at, lines[i].text);
        if (at + 2 >= sizeof body) {
            at = mark;
            break;
        }
        body[at++] = '}';
        last = lines[i].seq;
    }

    if (at + 64 >= sizeof body)
        return settings_fail(req, "500 Internal Server Error", "the log did not fit");

    at += (size_t)snprintf(body + at, sizeof body - at,
                           "],\"cursor\":%u,\"lost\":%s}", (unsigned)last,
                           lost ? "true" : "false");
    body[at] = '\0';

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, (ssize_t)at);
}

/* The boot the ring has forgotten.
 *
 * `boot.log` is the same account the panel shows, written to the firmware's
 * volume as it happens; it survives the reset that takes the ring. A boot
 * spends about seventy driver lines before the page can be opened, so the
 * start of the account is gone from RAM by the time a person looks, and the
 * lines before a reset go with the RAM entirely.
 *
 * The platform copies that window when it opens the file: this boot's reset
 * header, then the end of the boot before it. The page reads memory, not the
 * file - an HTTP task that opened `boot.log` while the loop held its append
 * handle was a board that stopped answering. */
#define BOOT_BODY 16384u
#define BOOT_LINE 320u

static const char *boot_level(char ink)
{
    switch (ink) {
    case 'E': return "error";
    case 'W': return "warn";
    case 'D': return "debug";
    case 'I': return "info";
    default:  return "";
    }
}

static esp_err_t boot_log_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    static char body[BOOT_BODY] KNOT_EXT_RAM_BSS;
    const char *raw = NULL;
    size_t got = knot_bootlog_tail(&raw);
    char why[80] = "";

    if (!got)
        snprintf(why, sizeof why, "no boot log on this volume");

    size_t at = (size_t)snprintf(body, sizeof body,
                                 "{\"size\":%u,\"from\":0,\"why\":",
                                 (unsigned)got);
    at = k10_json_at(body, sizeof body, at, why);

    if (at + 16 >= sizeof body)
        return settings_fail(req, "500 Internal Server Error", "the boot log did not fit");

    at += (size_t)snprintf(body + at, sizeof body - at, ",\"lines\":[");

    bool first = true;
    size_t i = 0;

    while (i < got) {
        size_t end = i;

        while (end < got && raw[end] != '\n')
            end++;

        size_t len = end - i;

        while (len && raw[i + len - 1u] == '\r')
            len--;

        if (len) {
            char line[BOOT_LINE];
            size_t take = len < sizeof line - 1u ? len : sizeof line - 1u;

            memcpy(line, raw + i, take);
            line[take] = '\0';

            const char *lv = "";
            const char *text = line;
            unsigned ms = 0;

            if (take > 2 && line[1] == ' ') {
                const char *ink = boot_level(line[0]);
                const char *p = line + 2;

                if (ink[0]) {
                    unsigned v = 0;
                    bool digits = false;

                    while (*p >= '0' && *p <= '9') {
                        v = v * 10u + (unsigned)(*p - '0');
                        p++;
                        digits = true;
                    }
                    if (digits && *p == ' ') {
                        ms = v;
                        p++;
                    }
                    lv = ink;
                    text = p;
                }
            }

            char tag[KNOT_AGENTLOG_TAG];
            (void)k10_log_tag(text, strlen(text), tag, sizeof tag);
            size_t mark = at;

            if (!first)
                body[at++] = ',';
            at += (size_t)snprintf(body + at, sizeof body - at,
                                   "{\"t\":%u,\"lv\":", ms);
            at = k10_json_at(body, sizeof body, at, lv);
            if (at + 10 >= sizeof body) {
                at = mark;
                break;
            }
            at += (size_t)snprintf(body + at, sizeof body - at, ",\"tag\":");
            at = k10_json_at(body, sizeof body, at, tag);
            if (at + 10 >= sizeof body) {
                at = mark;
                break;
            }
            at += (size_t)snprintf(body + at, sizeof body - at, ",\"text\":");
            at = k10_json_at(body, sizeof body, at, text);
            if (at + 2 >= sizeof body) {
                at = mark;
                break;
            }
            body[at++] = '}';
            first = false;
        }

        i = end + 1u;
    }

    if (at + 16 >= sizeof body)
        return settings_fail(req, "500 Internal Server Error", "the boot log did not fit");

    at += (size_t)snprintf(body + at, sizeof body - at, "]}");
    body[at] = '\0';

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, (ssize_t)at);
}
#endif

/* The system page: what the board has left. The numbers are read at the moment
 * the reply is assembled, so the page watches a board that exists, not one that
 * did. Heap is the default pool (PSRAM and internal); internal is the scarce
 * one, where the TLS handshake, the Wi-Fi driver and the loop stack live. */
static esp_err_t sys_page_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    const size_t len = (size_t)(sys_html_end - sys_html_start) - 1u;

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, sys_html_start, (ssize_t)len);
}

static size_t sys_json_add(char *out, size_t cap, size_t at, const char *fmt, ...)
{
    if (at >= cap)
        return cap;

    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + at, cap - at, fmt, ap);
    va_end(ap);

    if (n < 0 || (size_t)n >= cap - at)
        return cap;
    return at + (size_t)n;
}

/* The figures behind the system page. Bytes stay bytes until the page formats
 * them: the internal low-water is decided in the last kilobyte. Agent strings
 * come from settings or an endpoint failure, so they use the shared JSON
 * escaper rather than being trusted as literal words. */
static esp_err_t sys_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    /* One HTTP task serves these handlers, and the setup and station servers
     * never coexist. The reply and its snapshot stay off the 8 KB task stack. */
    static char body[2560] KNOT_EXT_RAM_BSS;
    static knot_agent_status_t agent KNOT_EXT_RAM_BSS;
    multi_heap_info_t internal;

    heap_caps_get_info(&internal, MALLOC_CAP_INTERNAL);
    knot_agent_status(&agent);
    const knot_memory_state_t journal = agent.journal;

    uint32_t now = knot_time_mono_ms();
    uint32_t last_age = agent.last.ended_at ? now - agent.last.ended_at : 0;
    uint32_t prompt_bytes = agent.busy && agent.prompt_bytes
                                ? agent.prompt_bytes : agent.last.prompt_bytes;

    size_t at = sys_json_add(body, sizeof body, 0,
        "{\"heapFree\":%u,\"heapTotal\":%u,\"heapLargest\":%u,\"heapLow\":%u,"
        "\"internalFree\":%u,\"internalTotal\":%u,\"internalLargest\":%u,"
        "\"internalAllocs\":%u,\"stack\":%u,\"stackTotal\":%u,"
        "\"uptime\":%u,\"boot\":",
        (unsigned)esp_get_free_heap_size(),
        (unsigned)heap_caps_get_total_size(MALLOC_CAP_DEFAULT),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DEFAULT),
        (unsigned)esp_get_minimum_free_heap_size(),
        (unsigned)internal.total_free_bytes,
        (unsigned)heap_caps_get_total_size(MALLOC_CAP_INTERNAL),
        (unsigned)internal.largest_free_block,
        (unsigned)internal.allocated_blocks,
        (unsigned)k10_loop_stack_free(),
        (unsigned)k10_loop_stack_total(),
        (unsigned)(now / 1000u));
    at = k10_json_at(body, sizeof body, at, knot_board_reset_text());

    at = sys_json_add(body, sizeof body, at,
        ",\"agent\":{\"busy\":%s,\"state\":", agent.busy ? "true" : "false");
    at = k10_json_at(body, sizeof body, at, agent.state);
    at = sys_json_add(body, sizeof body, at, ",\"phase\":");
    at = k10_json_at(body, sizeof body, at, agent.phase);
    at = sys_json_add(body, sizeof body, at, ",\"mode\":");
    at = k10_json_at(body, sizeof body, at, agent.mode);
    at = sys_json_add(body, sizeof body, at, ",\"model\":");
    at = k10_json_at(body, sizeof body, at, agent.model);
    at = sys_json_add(body, sizeof body, at, ",\"tool\":");
    at = k10_json_at(body, sizeof body, at, agent.tool);
    at = sys_json_add(body, sizeof body, at,
        ",\"elapsedMs\":%u,\"retryInMs\":%u,\"requests\":%u,"
        "\"rounds\":%u,\"tools\":%u,\"attempts\":%u,\"errorCode\":",
        (unsigned)agent.elapsed_ms, (unsigned)agent.retry_in_ms,
        (unsigned)agent.requests, (unsigned)agent.rounds,
        (unsigned)agent.tools, (unsigned)agent.attempts);
    at = k10_json_at(body, sizeof body, at, agent.error_code);
    at = sys_json_add(body, sizeof body, at, ",\"error\":");
    at = k10_json_at(body, sizeof body, at, agent.error);

    at = sys_json_add(body, sizeof body, at, "},\"lastTurn\":{\"result\":");
    at = k10_json_at(body, sizeof body, at, agent.last.result);
    at = sys_json_add(body, sizeof body, at,
        ",\"ageMs\":%u,\"totalMs\":%u,\"firstByteMs\":%u,"
        "\"promptBytes\":%u,\"requests\":%u,\"rounds\":%u,\"tools\":%u,"
        "\"errorCode\":",
        (unsigned)last_age, (unsigned)agent.last.total_ms,
        (unsigned)agent.last.first_byte_ms, (unsigned)agent.last.prompt_bytes,
        (unsigned)agent.last.requests, (unsigned)agent.last.rounds,
        (unsigned)agent.last.tools);
    at = k10_json_at(body, sizeof body, at, agent.last.error_code);
    at = sys_json_add(body, sizeof body, at, ",\"error\":");
    at = k10_json_at(body, sizeof body, at, agent.last.error);

    at = sys_json_add(body, sizeof body, at,
        "},\"context\":{\"turns\":%u,\"covered\":%u,\"budgetBytes\":%u,"
        "\"promptBytes\":%u,\"promptActive\":%s},"
        "\"journal\":{\"available\":%s,\"used\":%u,\"total\":%u,"
        "\"refused\":%s,\"bands\":%u,\"nodes\":%u}}",
        (unsigned)knot_window_turns(), (unsigned)knot_window_covered(),
        (unsigned)knot_prompt_budget(), (unsigned)prompt_bytes,
        agent.busy && agent.prompt_bytes ? "true" : "false",
        journal.journaled ? "true" : "false", (unsigned)journal.used,
        (unsigned)journal.total, journal.refused ? "true" : "false",
        (unsigned)journal.bands, (unsigned)journal.nodes);

    if (at >= sizeof body)
        return settings_fail(req, "500 Internal Server Error", "the system status did not fit");

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, (ssize_t)at);
}

#if CONFIG_KNOT_WEB_DEBUG
/* The TTS debug page. Same flash embed as the ASR page. The page only reads
 * the module's own lines. */
static esp_err_t tts_page_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    const size_t len = (size_t)(tts_html_end - tts_html_start) - 1u;

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, tts_html_start, (ssize_t)len);
}

/* The lines the TTS module has written since the page's cursor. The page is a
 * reader of that module, not a second client of the speech service. */
static esp_err_t tts_log_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    uint32_t since = 0;
    bool meta = false;
    char query[48];

    if (httpd_req_get_url_query_len(req) > 0 &&
        httpd_req_get_url_query_str(req, query, sizeof query) == ESP_OK) {
        char val[16];

        if (httpd_query_key_value(query, "since", val, sizeof val) == ESP_OK)
            since = (uint32_t)strtoul(val, NULL, 10);
        if (httpd_query_key_value(query, "meta", val, sizeof val) == ESP_OK)
            meta = true;
    }

    knot_tts_trace_t lines[12];
    uint32_t cursor = since;
    bool lost = false;
    /* The rhythm and the phase are what a reader beside the module log wants;
     * the lines themselves are already in that stream. */
    unsigned n = meta ? 0 : knot_tts_trace_read(since, lines, 12, &cursor, &lost);
    char phase[96];

    if (knot_tts_status(phase, sizeof phase) == 0)
        snprintf(phase, sizeof phase, "idle");

    static char body[8192] KNOT_EXT_RAM_BSS;
    size_t at = (size_t)snprintf(body, sizeof body,
                                 "{\"cursor\":%u,\"lost\":%s,\"phase\":",
                                 (unsigned)cursor, lost ? "true" : "false");

    at = k10_json_at(body, sizeof body, at, phase);

    /* The rhythm, not just the words: how far behind the speaker the ring is,
     * what the loop lost at the socket, what the player passed over, and the
     * budget all of it is measured against. A page that can see these three
     * tells a slow service from a slow loop without a cable. */
    if (at + 128 < sizeof body)
        at += (size_t)snprintf(body + at, sizeof body - at,
                               ",\"meter\":{\"ring_ms\":%u,\"underruns\":%u,"
                               "\"skipped\":%u,\"dropped\":%u,\"jump\":%u,"
                               "\"played_ms\":%u,\"wall_ms\":%u,"
                               "\"budget_ms\":%u}",
                               (unsigned)(knot_play_stream_queued() * 1000u /
                                          KNOT_SPEECH_RATE),
                               (unsigned)knot_play_stream_underruns(),
                               (unsigned)knot_play_stream_skipped(),
                               (unsigned)knot_ws_dropped(),
                               (unsigned)knot_play_stream_max_delta(),
                               (unsigned)knot_play_stream_played_ms(),
                               (unsigned)knot_play_stream_wall_ms(),
                               (unsigned)KNOT_SPEECH_BUFFER_MS);

    if (at + 16 < sizeof body)
        at += (size_t)snprintf(body + at, sizeof body - at, ",\"lines\":[");

    for (unsigned i = 0; i < n && at + 48 < sizeof body; i++) {
        size_t mark = at;

        if (i)
            body[at++] = ',';
        at += (size_t)snprintf(body + at, sizeof body - at, "{\"t\":%u,\"lv\":",
                               (unsigned)lines[i].ms);
        at = k10_json_at(body, sizeof body, at, asr_level(lines[i].level));
        if (at + 10 >= sizeof body) {
            at = mark;
            break;
        }
        at += (size_t)snprintf(body + at, sizeof body - at, ",\"text\":");
        at = k10_json_at(body, sizeof body, at, lines[i].text);
        if (at + 2 >= sizeof body) {
            at = mark;
            break;
        }
        body[at++] = '}';
    }

    if (at + 3 >= sizeof body)
        return settings_fail(req, "500 Internal Server Error", "the log did not fit");

    body[at++] = ']';
    body[at++] = '}';
    body[at] = '\0';

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, (ssize_t)at);
}
#endif

struct config_json {
    char *out;
    size_t cap;
    size_t at;
    bool first;
};

static bool config_row(const char *key, const char *value, bool secret, void *user)
{
    struct config_json *j = user;
    /* A row is only begun when the escaped text fits: a row cut in half is a
     * page bound to the wrong fields. */
    size_t need = 48u + k10_json_len(key) + k10_json_len(value);

    if (j->at + need >= j->cap)
        return false;

    if (!j->first)
        j->out[j->at++] = ',';
    j->first = false;

    j->at += (size_t)snprintf(j->out + j->at, j->cap - j->at, "{\"k\":");
    j->at = k10_json_at(j->out, j->cap, j->at, key);
    j->at += (size_t)snprintf(j->out + j->at, j->cap - j->at, ",\"v\":");
    j->at = k10_json_at(j->out, j->cap, j->at, value);
    j->at += (size_t)snprintf(j->out + j->at, j->cap - j->at, ",\"s\":%s}",
                              secret ? "true" : "false");
    return true;
}

static esp_err_t config_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    /* PSRAM, not the HTTP task's stack and not the internal heap: the whole
     * table at its widest is a few kilobytes, and neither of those has it. */
    static char body[8192] KNOT_EXT_RAM_BSS;
    struct config_json j = { body, sizeof body, 0, true };

    j.at = (size_t)snprintf(body, sizeof body, "{\"rows\":[");

    knot_settings_visit(config_row, &j);

    if (j.at + 3 < sizeof body)
        body[j.at++] = ']';

    /* The verdict of the last write, and whether one is still waiting for the
     * loop: the page waits on `pending` rather than on a guessed delay.
     *
     * The verdict carries the key that was refused, and that key came off the
     * wire: it is escaped like every other string here, because a quote in a
     * name is enough to make the whole table unparseable and the page a blank
     * form. */
    knot_lock();

    if (j.at + 128u + k10_json_len(s_cfg.error) < sizeof body) {
        j.at += (size_t)snprintf(body + j.at, sizeof body - j.at, ",\"error\":");
        j.at = k10_json_at(body, sizeof body, j.at, s_cfg.error);
        j.at += (size_t)snprintf(body + j.at, sizeof body - j.at,
                                 ",\"pending\":%s}", s_cfg.pending ? "true" : "false");
        /* A verdict is for the reader that asked for it. Left standing, the
         * next page load - a day later - shows a refusal that has nothing to do
         * with what the person is looking at. */
        s_cfg.error[0] = '\0';
    }

    knot_unlock();

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, (ssize_t)j.at);
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* `%XX` and `+`, in place. The page posts a form, and a URL or a key may carry
 * either, so the board decodes exactly what a browser would. */
static void url_decode(char *s)
{
    char *read = s;
    char *write = s;

    while (*read) {
        if (*read == '+') {
            *write++ = ' ';
            read++;
        } else if (*read == '%' && hex_digit(read[1]) >= 0 && hex_digit(read[2]) >= 0) {
            *write++ = (char)(hex_digit(read[1]) * 16 + hex_digit(read[2]));
            read += 3;
        } else {
            *write++ = *read++;
        }
    }

    *write = '\0';
}

static esp_err_t config_post(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    const int total = req->content_len;
    char body[2048];

    if (total <= 0)
        return settings_fail(req, "400 Bad Request", "the settings are empty");
    if (total >= (int)sizeof body)
        return settings_fail(req, "413 Payload Too Large", "the settings are too long");

    int got = 0;

    while (got < total) {
        int n = httpd_req_recv(req, body + got, total - got);

        if (n == HTTPD_SOCK_ERR_TIMEOUT)
            continue;
        if (n <= 0)
            return settings_fail(req, "400 Bad Request", "the settings did not arrive");
        got += n;
    }

    body[got] = '\0';

    /* The form is copied, not applied: this handler runs on the HTTP task's
     * PSRAM stack, and an NVS commit disables the cache that stack lives in.
     * The loop - internal stack, one place that owns flash - writes it at the
     * next idle, and the page reads the verdict with its next /api/config. */
    knot_lock();

    bool busy = s_cfg.pending;

    if (!busy) {
        memcpy(s_cfg.body, body, (size_t)got + 1u);
        s_cfg.pending = true;
        s_cfg.error[0] = '\0';
    }

    knot_unlock();

    if (busy)
        return settings_fail(req, "409 Conflict", "a save is already waiting");

    return settings_accepted(req);
}

/* Why a value was not taken, in the words the page shows under the field. The
 * code says what kind of refusal it was; "refused" alone leaves a person with a
 * form that will not save and nothing to change. */
static const char *refusal(int rc)
{
    switch (rc) {
    case KNOT_SET_UNKNOWN:  return "there is no such setting";
    case KNOT_SET_READONLY: return "the board answers that one";
    case KNOT_SET_INVALID:  return "that value would not work";
    case KNOT_SET_STORAGE:  return "the board could not write it";
    case KNOT_SET_FOREIGN:  return "the settings are from a newer firmware";
    default:                return "it was not accepted";
    }
}

/* One form, at most two passes: the first refuses the whole thing before the
 * first value lands, the second writes it. A half-saved page is worse than a
 * refused one. The parse is destructive, so the first pass runs on a copy. */
void k10_settings_poll(void)
{
    bool wifi_touched = false;
    bool log_touched = false;
    char refused[sizeof s_cfg.error] = "";
    int rc = KNOT_SET_OK;

    if (!s_cfg.pending || knot_state() != KNOT_STATE_IDLE)
        return;

    memcpy(s_cfg_work, s_cfg.body, sizeof s_cfg_work);

    for (int pass = 0; pass < 2 && rc == KNOT_SET_OK; pass++) {
        char *text = pass == 0 ? s_cfg_work : s_cfg.body;

        for (char *pair = text; pair && *pair; ) {
            char *amp = strchr(pair, '&');
            char *eq;

            if (amp)
                *amp = '\0';

            eq = strchr(pair, '=');

            if (eq) {
                *eq = '\0';
                url_decode(pair);
                url_decode(eq + 1);

                rc = pass == 0 ? knot_settings_check(pair, eq + 1)
                               : knot_settings_set(pair, eq + 1);

                if (rc == KNOT_SET_OK && pass == 1) {
                    if (strncmp(pair, "wifi.", 5) == 0)
                        wifi_touched = true;
                    if (strcmp(pair, "log.level") == 0)
                        log_touched = true;
                }

                if (rc != KNOT_SET_OK) {
                    /* Both halves are bounded so the sentence fits the verdict
                     * slot the page reads: a truncated verdict is still a
                     * sentence, an overflowed one is a lost setting. */
                    snprintf(refused, sizeof refused, "%.52s: %.36s", pair, refusal(rc));
                    break;
                }
            }

            pair = amp ? amp + 1 : NULL;
        }
    }

    if (rc == KNOT_SET_OK) {
        /* A written setting governs the next turn, not the next boot. The
         * network is the one that cannot be fully applied here: it may take the
         * page with it. */
        knot_cfg_reload();

        if (log_touched)
            knot_board_set_log_level(knot_settings_log_level());
        if (wifi_touched)
            (void)knot_wifi_apply();
    }

    /* Held until the write is done, so the page cannot overwrite the form the
     * loop is reading and a second save is refused rather than queued twice. */
    knot_lock();
    snprintf(s_cfg.error, sizeof s_cfg.error, "%s",
             rc == KNOT_SET_OK ? "" : refused);
    s_cfg.pending = false;
    knot_unlock();
}

/* The persona's other half, on the loop that owns the flash. A queued save is
 * written here, then re-audited; the audit re-measures the policy, refuses what
 * it cannot read whole and bumps the generation the cached system message is
 * checked against, so the next turn carries the new words. When no save is
 * queued, a moved generation - a model edit, a boot settle - means the mirror
 * the page reads is stale, and it is read again. */
void k10_prompt_poll(void)
{
    if (knot_state() != KNOT_STATE_IDLE)
        return;

    if (s_prompt.saving) {
        char error[96] = "";

        if (knot_file_write(KNOT_PROMPT_SOUL_PATH, s_prompt.pending,
                            s_prompt.pending_len) < 0) {
            snprintf(error, sizeof error, "the board could not write it");
        } else {
            knot_prompt_audit();
        }

        /* The mirror and the verdict change together, under the lock the page
         * reads them under. */
        knot_lock();
        if (error[0] == '\0') {
            memcpy(s_prompt.current, s_prompt.pending, s_prompt.pending_len);
            s_prompt.current[s_prompt.pending_len] = '\0';
            s_prompt.current_len = s_prompt.pending_len;
            s_prompt.gen = knot_prompt_generation();
        }
        snprintf(s_prompt.error, sizeof s_prompt.error, "%s", error);
        s_prompt.saving = false;
        knot_unlock();
        return;
    }

    if (s_prompt.gen != knot_prompt_generation())
        prompt_mirror();
}


esp_err_t k10_settings_register(httpd_handle_t server)
{
    if (!server)
        return ESP_ERR_INVALID_ARG;

    static const httpd_uri_t uris[] = {
        { .uri = "/settings",   .method = HTTP_GET,  .handler = settings_page_get },
        { .uri = "/about",      .method = HTTP_GET,  .handler = about_page_get },
        { .uri = "/persona",    .method = HTTP_GET,  .handler = persona_page_get },
        { .uri = "/sys",        .method = HTTP_GET,  .handler = sys_page_get },
        { .uri = "/api/prompt", .method = HTTP_GET,  .handler = prompt_get },
        { .uri = "/api/prompt", .method = HTTP_POST, .handler = prompt_post },
        { .uri = "/api/sys",    .method = HTTP_GET,  .handler = sys_get },
        { .uri = "/api/config", .method = HTTP_GET,  .handler = config_get },
        { .uri = "/api/config", .method = HTTP_POST, .handler = config_post },
#if CONFIG_KNOT_WEB_DEBUG
        { .uri = "/asr",        .method = HTTP_GET,  .handler = asr_page_get },
        { .uri = "/api/asr",    .method = HTTP_GET,  .handler = asr_log_get },
        { .uri = "/tts",        .method = HTTP_GET,  .handler = tts_page_get },
        { .uri = "/api/tts",    .method = HTTP_GET,  .handler = tts_log_get },
        { .uri = "/api/log",    .method = HTTP_GET,  .handler = agent_log_get },
        { .uri = "/api/boot",   .method = HTTP_GET,  .handler = boot_log_get },
#endif
    };

    for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) {
        if (httpd_register_uri_handler(server, &uris[i]) != ESP_OK)
            return ESP_FAIL;
    }

    return ESP_OK;
}
