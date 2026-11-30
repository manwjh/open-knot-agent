#include "web.h"

#include "board_gate.h"
#include "board_settings.h"

#include "sdkconfig.h"

#include "knot/app.h"
#include "knot/board.h"
#include "knot/board_config.h"
#include "knot/config.h"
#include "knot/knot.h"
#include "knot/log.h"
#include "knot/meeting.h"
#include "knot/rtos.h"
#include "knot/probe.h"
#include "knot/settings.h"
#include "knot/store.h"
#include "knot/translate.h"
#include "knot/wifi.h"
#include "knot/time.h"
#include "knot/web.h"

#if CONFIG_KNOT_WIFI_AP
#include "wifi_ap.h"
#endif

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The chat page's HTTP face. The page is `knot-core/web/chat.html` and the ring,
 * the cursor and the question queue are `knot-core/src/web/`; what is left here
 * is what a board and only a board has:
 *
 *   the socket   - an `esp_http_server` on port 80, started when the station has
 *                  an address and stopped when it does not;
 *   the memory   - the ring's bytes, in PSRAM, because a streaming answer's
 *                  frames in internal RAM would be a turn's margin;
 *   the routes   - six small handlers over the core's own verbs.
 *
 * Polling, not SSE: an `esp_http_server` handler is request/response, and a
 * handler held open for a conversation is one task and one socket against every
 * reconnecting phone. A GET every 200 ms while a turn runs is a few hundred bytes
 * and no state to clean up when the page is closed.
 *
 * Port 80 is shared with the setup hotspot, and the two servers are never up
 * at once. The setup server holds the port for the whole session, including
 * after the station has an address; this page starts when that session ends.
 * The loop runs this poll before the hotspot's, so a station that has just lost
 * its address releases the port before the setup page asks for it. */

/* Big enough for one full frame line and the JSON around it. A page that asked
 * for more than fits is told the cursor it reached and comes back for the rest. */
#define WEB_BODY 3072

/* One question is one frame's value on the cable, so the page and the frame take
 * the same number of bytes: a question the link would refuse is not one this
 * page should accept either. */
#define WEB_ASK_BYTES 768

/* Chat routes, then the settings routes and the ASR and TTS debug pages. One
 * slot is a route and a method, so the count is the sum of both tables and a
 * little margin: the table that overflows takes the settings page's save with
 * it, and the boot says only that a handler would not land.
 * A phone and a laptop, with headroom: one browser is not one socket. The page
 * polls and asks for a page switch at the same time, and a POST that reuses a
 * keep-alive the server purged under load is Safari's "Load failed". Four
 * leave room for the page's own overlap and for the module log. The system
 * page adds two (its page and its API); the debug build is the widest table at
 * 27 handlers, so 30 keeps the margin. */
#define WEB_HANDLERS 30
#define WEB_SOCKETS 4

/* Where the core lays out the rows, and the bytes after them are the one waiting
 * question. Words, not chars, so the row struct's alignment survives whichever
 * segment the linker places it in. A row is 1,032 B (`src/web/web.c` asserts
 * it): the 1,024 B frame and the sequence beside it. 256 rows is the burst a
 * streaming answer can land before the page has read the previous one. */
#define WEB_RING_ROWS 256u
#define WEB_RING_ROW  1032u
static uint32_t s_storage[(WEB_RING_ROWS * WEB_RING_ROW + KNOT_LINE_MAX) /
                          sizeof(uint32_t)] KNOT_EXT_RAM_BSS;
static httpd_handle_t s_http;

static uint32_t s_retry_ms;      /* when a failed start may be tried again */

extern const char chat_html_start[] asm("_binary_chat_html_start");
extern const char chat_html_end[] asm("_binary_chat_html_end");

/* ---- replies -------------------------------------------------------------- */

static esp_err_t fail(httpd_req_t *req, const char *status, const char *why)
{
    char body[192];
    int n = snprintf(body, sizeof body, "{\"error\":\"%s\"}", why);

    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, n);
}

static esp_err_t accepted(httpd_req_t *req)
{
    httpd_resp_set_status(req, "202 Accepted");
    return httpd_resp_send(req, NULL, 0);
}

/* ---- the routes ----------------------------------------------------------- */

static esp_err_t page_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    const size_t len = (size_t)(chat_html_end - chat_html_start) - 1u;

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, chat_html_start, (ssize_t)len);
}

/* The settings page's "test connection": one minimal request, started by the
 * loop between turns and read back here. The page saves first, so what it tests
 * is what the board will use. */
static esp_err_t probe_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    knot_probe_view_t v;
    char body[224];

    knot_probe_view(&v);

    int n = snprintf(body, sizeof body,
                     "{\"running\":%s,\"done\":%s,\"ok\":%s,\"status\":%d,"
                     "\"note\":\"%s\"}",
                     v.running ? "true" : "false", v.done ? "true" : "false",
                     v.ok ? "true" : "false", v.status, v.note);

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, (ssize_t)n);
}

static esp_err_t probe_post(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    knot_probe_request();
    return accepted(req);
}

static esp_err_t favicon_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

/* One JSON string, quotes and controls escaped. False when it would not fit,
 * so a caller never sends a half-written value. */
static bool json_str(char *out, size_t cap, size_t *at, const char *s)
{
    if (*at + 1 >= cap)
        return false;
    out[(*at)++] = '"';

    for (; s && *s; s++) {
        const char *esc = NULL;
        char one[2];

        if (*s == '"' || *s == '\\') {
            one[0] = '\\';
            one[1] = *s;
            if (*at + 2 >= cap)
                return false;
            out[(*at)++] = one[0];
            out[(*at)++] = one[1];
            continue;
        }
        if (*s == '\n')
            esc = "\\n";
        else if (*s == '\r')
            esc = "\\r";
        else if (*s == '\t')
            esc = "\\t";
        else if ((unsigned char)*s < 0x20)
            continue;

        if (esc) {
            if (*at + 2 >= cap)
                return false;
            out[(*at)++] = esc[0];
            out[(*at)++] = esc[1];
            continue;
        }

        if (*at + 1 >= cap)
            return false;
        out[(*at)++] = *s;
    }

    if (*at + 1 >= cap)
        return false;
    out[(*at)++] = '"';
    out[*at] = '\0';
    return true;
}

static bool json_raw(char *out, size_t cap, size_t *at, const char *s)
{
    size_t n = strlen(s);

    if (*at + n >= cap)
        return false;
    memcpy(out + *at, s, n);
    *at += n;
    out[*at] = '\0';
    return true;
}

/* The page the glass is on, and the lines that page is drawing. A question
 * stays on `/api/ask`; this is how the browser follows translate and meeting
 * without opening a turn. A switch is only a request: the loop enters the
 * app. The meeting page comes up idle; opening its folder is `/api/meeting`. */
static esp_err_t app_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    char body[4608];
    size_t at = 0;
    const char *app = knot_app_name();
    const char *pending = knot_app_pending();
    const char *why = knot_app_why();
    char title[64];
    char lang_a[16];
    char lang_b[16];
    char where[80];
    char hearing[512];
    char resources[64];
    char held[64];
    knot_app_state_t state;
    bool ok = true;

    title[0] = '\0';
    lang_a[0] = '\0';
    lang_b[0] = '\0';
    where[0] = '\0';
    hearing[0] = '\0';

    state = knot_app_state(app);
    (void)knot_res_text(knot_app_resources(app), resources, sizeof resources);
    (void)knot_res_text(knot_app_held(app), held, sizeof held);

    if (strcmp(app, "translate") == 0) {
        snprintf(lang_a, sizeof lang_a, "%s", knot_translate_lang_own());
        snprintf(lang_b, sizeof lang_b, "%s", knot_translate_lang_other());

        if (lang_a[0] && lang_b[0])
            snprintf(title, sizeof title, "Translate  %s<->%s", lang_a, lang_b);
        else if (lang_a[0] || lang_b[0])
            snprintf(title, sizeof title, "Translate  %s<->?",
                     lang_a[0] ? lang_a : lang_b);
        else
            snprintf(title, sizeof title, "Translate");
        (void)knot_translate_hearing(hearing, sizeof hearing);
    } else if (strcmp(app, "meeting") == 0) {
        snprintf(title, sizeof title, "Meeting");
        snprintf(where, sizeof where, "%s", knot_meeting_where());
        (void)knot_meeting_live(hearing, sizeof hearing);
    }

    const char *meeting_state =
        (knot_meeting_settling() || knot_app_meeting_stopping()) ? "closing" :
        knot_meeting_on() ? "on" :
        knot_app_state("meeting") == KNOT_APP_STARTING ? "starting" :
        strcmp(app, "meeting") == 0 ? "idle" : "off";

    ok = json_raw(body, sizeof body, &at, "{\"app\":") &&
         json_str(body, sizeof body, &at, app) &&
         json_raw(body, sizeof body, &at, ",\"pending\":") &&
         json_str(body, sizeof body, &at, pending ? pending : "") &&
         json_raw(body, sizeof body, &at, ",\"why\":") &&
         json_str(body, sizeof body, &at, why ? why : "") &&
         json_raw(body, sizeof body, &at, ",\"state\":") &&
         json_str(body, sizeof body, &at, knot_app_state_name(state)) &&
         json_raw(body, sizeof body, &at, ",\"resources\":") &&
         json_str(body, sizeof body, &at, resources) &&
         json_raw(body, sizeof body, &at, ",\"held\":") &&
         json_str(body, sizeof body, &at, held) &&
         json_raw(body, sizeof body, &at, ",\"title\":") &&
         json_str(body, sizeof body, &at, title) &&
         json_raw(body, sizeof body, &at, ",\"langA\":") &&
         json_str(body, sizeof body, &at, lang_a) &&
         json_raw(body, sizeof body, &at, ",\"langB\":") &&
         json_str(body, sizeof body, &at, lang_b) &&
         json_raw(body, sizeof body, &at, ",\"where\":") &&
         json_str(body, sizeof body, &at, where) &&
         json_raw(body, sizeof body, &at, ",\"hearing\":") &&
         json_str(body, sizeof body, &at, hearing) &&
         json_raw(body, sizeof body, &at, ",\"meeting\":") &&
         json_raw(body, sizeof body, &at,
                  knot_meeting_on() ? "true" : "false") &&
         json_raw(body, sizeof body, &at, ",\"meetingState\":") &&
         json_str(body, sizeof body, &at, meeting_state) &&
         json_raw(body, sizeof body, &at, ",\"apps\":[");

    /* The registry as a list, so the page's nav bar draws every app without
     * carrying its own copy of the names. `web` says whether the app has a page
     * face here; a panel-only app is a placeholder. */
    for (unsigned i = 0; ok && i < knot_app_count(); i++) {
        const char *nm = knot_app_at(i);

        ok = json_raw(body, sizeof body, &at, i ? ",{" : "{") &&
             json_raw(body, sizeof body, &at, "\"name\":") &&
             json_str(body, sizeof body, &at, nm) &&
             json_raw(body, sizeof body, &at, ",\"label\":") &&
             json_str(body, sizeof body, &at, knot_app_label(nm)) &&
             json_raw(body, sizeof body, &at, ",\"web\":") &&
             json_raw(body, sizeof body, &at, knot_app_web(nm) ? "true}" : "false}");
    }

    ok = ok && json_raw(body, sizeof body, &at, "],\"lines\":[");

    if (ok && strcmp(app, "translate") == 0) {
        int n = knot_translate_rows();

        for (int i = 0; ok && i < n; i++) {
            char src[241];
            char dst[241];
            char seq[16];

            src[0] = '\0';
            dst[0] = '\0';
            snprintf(seq, sizeof seq, "%d", knot_translate_seq(i));
            (void)knot_translate_row(i, src, sizeof src, dst, sizeof dst);
            ok = json_raw(body, sizeof body, &at, i ? ",{" : "{") &&
                 json_raw(body, sizeof body, &at, "\"a\":") &&
                 json_str(body, sizeof body, &at, src) &&
                 json_raw(body, sizeof body, &at, ",\"b\":") &&
                 json_str(body, sizeof body, &at, dst) &&
                 /* Which side the sentence landed in: A (0) or B (1). The page
                  * draws the two zones from this, not from the text. */
                 json_raw(body, sizeof body, &at, ",\"side\":") &&
                 json_raw(body, sizeof body, &at,
                          knot_translate_side(i) ? "1" : "0") &&
                 /* The combined rows are A then B. The shared exchange number
                  * is what lets the browser put the two blocks back in time
                  * order instead of calling the last B row the newest. */
                 json_raw(body, sizeof body, &at, ",\"seq\":") &&
                 json_raw(body, sizeof body, &at, seq) &&
                 /* Voice is the page's own channel and the page's default;
                  * only the other one has to be named. */
                 (knot_translate_source(i) != KNOT_TRANSLATE_TEXT ||
                  json_raw(body, sizeof body, &at, ",\"from\":\"text\"")) &&
                 json_raw(body, sizeof body, &at,
                          knot_translate_fault(i) ? ",\"bad\":true}"
                                                  : ",\"bad\":false}");
        }
    } else if (ok && strcmp(app, "meeting") == 0) {
        int n = knot_meeting_rows();
        /* The glass keeps ten lines for the panel. The page has its own scroll
         * and reads the newest eight, which is more than one poll can add and
         * leaves the JSON inside the body it is built in. */
        int from = n > 8 ? n - 8 : 0;

        for (int i = from; ok && i < n; i++) {
            char line[241];
            char no[16];

            line[0] = '\0';
            (void)knot_meeting_row(i, line, sizeof line);
            /* The row's number is how a page that polls this window tells a
             * line it has already drawn from the next one; the transcript on
             * the page is allowed to grow past the window the glass holds. */
            snprintf(no, sizeof no, "%lu",
                     (unsigned long)knot_meeting_row_seq(i));
            ok = json_raw(body, sizeof body, &at, i == from ? "{" : ",{") &&
                 json_raw(body, sizeof body, &at, "\"n\":") &&
                 json_raw(body, sizeof body, &at, no) &&
                 json_raw(body, sizeof body, &at, ",\"a\":") &&
                 json_str(body, sizeof body, &at, line) &&
                 json_raw(body, sizeof body, &at, ",\"b\":\"\",\"bad\":false}");
        }
    }

    ok = ok && json_raw(body, sizeof body, &at, "]}");

    if (!ok)
        return fail(req, "500 Internal Server Error", "the page did not fit");

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, (ssize_t)at);
}

static esp_err_t app_post(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    char name[16];
    const int total = req->content_len;
    int got = 0;

    if (total <= 0 || total >= (int)sizeof name)
        return fail(req, "400 Bad Request", "say tui, translate or meeting");

    while (got < total) {
        int n = httpd_req_recv(req, name + got, total - got);

        if (n == HTTPD_SOCK_ERR_TIMEOUT)
            continue;
        if (n <= 0)
            return fail(req, "400 Bad Request", "the page did not arrive");
        got += n;
    }
    name[got] = '\0';

    if (!knot_app_owns(name) || knot_app_request(name) != 0)
        return fail(req, "400 Bad Request", "that is not an app on this board");

    return accepted(req);
}

/* The person's own language, set by name. It is the one value the translate
 * page needs: the other side is whatever the board hears, found by the
 * recognizer. The name is the body; it is a page state seeded from
 * `owner.lang`, so nothing here persists. */
static esp_err_t translate_post(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    char target[16];
    const int total = req->content_len;
    int got = 0;

    if (total <= 0 || total >= (int)sizeof target)
        return fail(req, "400 Bad Request", "choose a language");

    while (got < total) {
        int n = httpd_req_recv(req, target + got, total - got);

        if (n == HTTPD_SOCK_ERR_TIMEOUT)
            continue;
        if (n <= 0)
            return fail(req, "400 Bad Request", "the language did not arrive");
        got += n;
    }
    target[got] = '\0';

    if (!knot_translate_lang_own_request(target))
        return fail(req, "409 Conflict",
                    "the language was refused, or the page is closed");

    return accepted(req);
}

/* A typed sentence is the page's second input channel. It joins the same
 * one-at-a-time queue as speech: the board translates it, and the glass keeps
 * both the sentence and the answer, with the sentence in the text channel's
 * ink. The length cap is the row's, so a sentence is refused rather than cut
 * into one the person did not type. */
static esp_err_t translate_say_post(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    char text[KNOT_TRANSLATE_TEXT_MAX + 1u];
    const int total = req->content_len;
    int got = 0;

    if (total <= 0)
        return fail(req, "400 Bad Request", "the sentence is empty");
    if (total > (int)KNOT_TRANSLATE_TEXT_MAX)
        return fail(req, "413 Payload Too Large", "the sentence is too long");

    while (got < total) {
        int n = httpd_req_recv(req, text + got, total - got);

        if (n == HTTPD_SOCK_ERR_TIMEOUT)
            continue;
        if (n <= 0)
            return fail(req, "400 Bad Request", "the sentence did not arrive");
        got += n;
    }
    text[got] = '\0';

    if (!knot_translate_on())
        return fail(req, "409 Conflict",
                    "the board is not on the translate page");

    if (!knot_translate_type(text, (size_t)got))
        return fail(req, "409 Conflict", "a sentence is already in flight");

    return accepted(req);
}

/* The meeting's control, separate from the page. `POST /api/meeting` takes
 * `start`, `stop` or `toggle`; no action means `toggle`. A start or a stop is
 * a request the loop takes on its next step; the answer is 202 either way and
 * the page follows through `/api/app`. */
static esp_err_t meeting_post(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    char action[16];
    const int total = req->content_len;
    int got = 0;

    if (total >= (int)sizeof action)
        return fail(req, "400 Bad Request", "say start, stop or toggle");

    while (got < total) {
        int n = httpd_req_recv(req, action + got, total - got);

        if (n == HTTPD_SOCK_ERR_TIMEOUT)
            continue;
        if (n <= 0)
            return fail(req, "400 Bad Request", "the action did not arrive");
        got += n;
    }
    action[got] = '\0';

    if (action[0] == '\0' || strcmp(action, "toggle") == 0)
        (void)knot_app_meeting_toggle();
    else if (strcmp(action, "start") == 0 || strcmp(action, "on") == 0)
        (void)knot_app_meeting_start();
    else if (strcmp(action, "stop") == 0 || strcmp(action, "off") == 0)
        (void)knot_app_meeting_stop();
    else
        return fail(req, "400 Bad Request", "say start, stop or toggle");

    return accepted(req);
}

static esp_err_t state_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    char body[192];
    int n = snprintf(body, sizeof body, "{\"version\":\"%s\",\"busy\":%s}",
                     esp_app_get_description()->version,
                     knot_turn_busy() ? "true" : "false");

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, n);
}

static uint32_t asked_since(httpd_req_t *req)
{
    char query[32];
    char value[16];

    if (httpd_req_get_url_query_str(req, query, sizeof query) != ESP_OK)
        return 0;
    if (httpd_query_key_value(query, "since", value, sizeof value) != ESP_OK)
        return 0;

    return (uint32_t)strtoul(value, NULL, 10);
}

static esp_err_t rows_get(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    char body[WEB_BODY];
    size_t n = knot_web_rows(asked_since(req), body, sizeof body, NULL, NULL);

    if (n == 0)
        return fail(req, "500 Internal Server Error", "the rows did not fit");

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, (ssize_t)n);
}

static bool asked_with_image(httpd_req_t *req)
{
    char query[32];
    char value[8];

    if (httpd_req_get_url_query_str(req, query, sizeof query) != ESP_OK)
        return false;
    if (httpd_query_key_value(query, "image", value, sizeof value) != ESP_OK)
        return false;
    return strcmp(value, "1") == 0;
}

/* The upload is written as it arrives. Two bytes of JPEG magic are held back
 * so a file that is not a JPEG never touches the volume, and the body is pulled
 * a chunk at a time so 128 KiB never sits on one task's stack.
 *
 * The write runs on a short-lived worker whose stack is internal RAM. This is
 * not a preference: `httpd` runs on a PSRAM stack here (the internal heap is a
 * turn's handshake), and LittleFS over SPIFLASH disables the cache while it
 * writes. A flash write from a PSRAM stack trips ESP-IDF's own check and
 * panics - `esp_task_stack_is_sane_cache_disabled` - so the HTTP task reads
 * the socket and the worker owns the medium. The worker exists only for the
 * upload, so its 6 KiB is not part of a turn's margin. */
#define UPLOAD_CHUNK 4096u
#define UPLOAD_STACK 6144u

typedef struct {
    uint8_t *buf;
    size_t len;             /* zero is the end marker */
} upload_chunk_t;

typedef struct {
    QueueHandle_t q;
    SemaphoreHandle_t done;
    TaskHandle_t task;
    const char *path;
    size_t wrote;
    int rc;                 /* 0 while the file is good, -1 after a write failed */
} upload_job_t;

static SemaphoreHandle_t s_upload_lock;

static void upload_worker(void *arg)
{
    upload_job_t *job = arg;
    bool opened = false;

    /* The directory and the file are the medium's, so they are made here, on
     * this task's internal stack: the HTTP task's stack is PSRAM, and a
     * LittleFS call from it trips the flash-cache check before it writes a
     * byte. */
    if (!knot_file_mkdir("vision"))
        job->rc = -1;

    for (;;) {
        upload_chunk_t chunk;

        if (xQueueReceive(job->q, &chunk, portMAX_DELAY) != pdTRUE) {
            job->rc = -1;
            break;
        }
        if (chunk.len == 0) {
            free(chunk.buf);
            break;
        }
        if (!opened) {
            if (knot_file_write(job->path, "", 0) < 0)
                job->rc = -1;
            opened = true;
        }
        if (job->rc == 0) {
            long n = knot_file_append(job->path, chunk.buf, chunk.len);

            if (n != (long)chunk.len)
                job->rc = -1;
            else
                job->wrote += chunk.len;
        }
        free(chunk.buf);
    }

    if (job->rc != 0)
        (void)knot_file_remove(job->path);

    xSemaphoreGive(job->done);
    vTaskDelete(NULL);
}

static bool upload_send(upload_job_t *job, uint8_t *buf, size_t len)
{
    upload_chunk_t chunk = { buf, len };

    return xQueueSend(job->q, &chunk, pdMS_TO_TICKS(10000)) == pdTRUE;
}

/* Drain a body this handler will not store, so a keep-alive connection is not
 * left with half a request on it. */
static void upload_drain(httpd_req_t *req, int left)
{
    char dump[256];

    while (left > 0) {
        int want = left < (int)sizeof dump ? left : (int)sizeof dump;
        int n = httpd_req_recv(req, dump, want);

        if (n == HTTPD_SOCK_ERR_TIMEOUT)
            continue;
        if (n <= 0)
            break;
        left -= n;
    }
}

/* Store one JPEG body on the volume, off the HTTP task's PSRAM stack. */
static esp_err_t upload_store(httpd_req_t *req, int total,
                              const unsigned char magic[2])
{
    upload_job_t *job = calloc(1, sizeof *job);
    bool bad = false;

    if (!job)
        return fail(req, "500 Internal Server Error", "the board has no room for the upload");

    job->path = KNOT_VISION_INBOX;
    job->q = xQueueCreate(2, sizeof(upload_chunk_t));
    job->done = xSemaphoreCreateBinary();

    if (!job->q || !job->done ||
        xTaskCreate(upload_worker, "knot-upload", UPLOAD_STACK, job, 5,
                    &job->task) != pdPASS) {
        if (job->q)
            vQueueDelete(job->q);
        if (job->done)
            vSemaphoreDelete(job->done);
        free(job);
        return fail(req, "503 Service Unavailable", "the board has no room for the upload worker");
    }

    uint8_t *pre = malloc(2);

    if (pre) {
        pre[0] = magic[0];
        pre[1] = magic[1];
        if (!upload_send(job, pre, 2)) {
            free(pre);
            bad = true;
        }
    } else {
        bad = true;
    }

    int left = total - 2;

    while (left > 0 && !bad) {
        int want = left < (int)UPLOAD_CHUNK ? left : (int)UPLOAD_CHUNK;
        uint8_t *buf = heap_caps_malloc((size_t)want, MALLOC_CAP_SPIRAM);

        if (!buf)
            buf = heap_caps_malloc((size_t)want, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (!buf) {
            bad = true;
            break;
        }

        int got = httpd_req_recv(req, (char *)buf, want);

        if (got == HTTPD_SOCK_ERR_TIMEOUT) {
            free(buf);
            continue;
        }
        if (got <= 0) {
            free(buf);
            bad = true;
            break;
        }

        if (!upload_send(job, buf, (size_t)got)) {
            free(buf);
            bad = true;
            break;
        }
        left -= got;
    }

    (void)upload_send(job, NULL, 0);

    if (xSemaphoreTake(job->done, pdMS_TO_TICKS(30000)) != pdTRUE) {
        vTaskDelete(job->task);
        bad = true;
    }

    bool ok = !bad && job->rc == 0 && job->wrote == (size_t)total;

    vQueueDelete(job->q);
    vSemaphoreDelete(job->done);
    free(job);

    if (ok)
        return accepted(req);

    if (bad)
        return fail(req, "400 Bad Request", "the image did not arrive whole");

    return fail(req, "500 Internal Server Error", "the image did not reach the volume");
}

static esp_err_t image_post(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    const int total = req->content_len;
    unsigned char magic[2];
    int got = 0;

    if (total < 512)
        return fail(req, "400 Bad Request", "the image is too small to be a JPEG");
    if ((unsigned)total > KNOT_VISION_FRAME_MAX)
        return fail(req, "413 Payload Too Large", "the image is larger than 128 KiB");

    while (got < 2) {
        int n = httpd_req_recv(req, (char *)magic + got, 2 - got);

        if (n == HTTPD_SOCK_ERR_TIMEOUT)
            continue;
        if (n <= 0)
            return fail(req, "400 Bad Request", "the image did not arrive");
        got += n;
    }

    if (magic[0] != 0xFFu || magic[1] != 0xD8u) {
        /* Keep-alive still owes the rest of the body. Drop it, then refuse. */
        int left = total - 2;
        char dump[256];

        while (left > 0) {
            int want = left < (int)sizeof dump ? left : (int)sizeof dump;
            int n = httpd_req_recv(req, dump, want);

            if (n == HTTPD_SOCK_ERR_TIMEOUT)
                continue;
            if (n <= 0)
                break;
            left -= n;
        }
        return fail(req, "400 Bad Request", "the upload is not a JPEG");
    }

    if (!s_upload_lock)
        return fail(req, "503 Service Unavailable", "this board has no upload lock");

    if (xSemaphoreTake(s_upload_lock, 0) != pdTRUE) {
        upload_drain(req, total - 2);
        return fail(req, "409 Conflict", "an upload is already open");
    }

    esp_err_t out = upload_store(req, total, magic);

    xSemaphoreGive(s_upload_lock);
    return out;
}

static esp_err_t ask_post(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    char text[WEB_ASK_BYTES];
    const int total = req->content_len;

    if (total <= 0)
        return fail(req, "400 Bad Request", "the question is empty");
    if (total >= (int)sizeof text)
        return fail(req, "413 Payload Too Large", "the question is too long");

    int got = 0;

    while (got < total) {
        int n = httpd_req_recv(req, text + got, total - got);

        if (n == HTTPD_SOCK_ERR_TIMEOUT)
            continue;
        if (n <= 0)
            return fail(req, "400 Bad Request", "the question did not arrive");
        got += n;
    }

    text[got] = '\0';

    /* A question is a turn, and a turn belongs to the agent. Translate and
     * meeting are already using the wire. */
    if (!knot_app_is_agent())
        return fail(req, "409 Conflict", "the board is not on the agent page");

    if (asked_with_image(req))
        knot_web_image(true);

    return knot_web_ask(text, (size_t)got)
               ? accepted(req)
               : fail(req, "409 Conflict", "a question is already waiting");
}

static esp_err_t cancel_post(httpd_req_t *req)
{
    if (!k10_gate_pass(req)) return ESP_OK;
    knot_web_cancel();
    return accepted(req);
}

/* ---- the server ----------------------------------------------------------- */

static esp_err_t web_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();

    cfg.server_port = 80;
    cfg.max_open_sockets = WEB_SOCKETS;
    cfg.max_uri_handlers = WEB_HANDLERS;
    cfg.lru_purge_enable = true;
    /* The rows and system replies are assembled on this stack, including the
     * formatter's own working room. PSRAM has room for it and the internal heap
     * has a turn's handshake to keep. */
    cfg.stack_size = 12288;
    cfg.task_caps = MALLOC_CAP_SPIRAM;
    cfg.recv_wait_timeout = 3;
    cfg.send_wait_timeout = 3;

    /* A page reads every 200 ms while a turn runs. Without keep-alive that is a
     * connection per read on a radio that has better things to do. */
    cfg.keep_alive_enable = true;
    cfg.keep_alive_idle = 5;
    cfg.keep_alive_interval = 5;
    cfg.keep_alive_count = 3;

    if (httpd_start(&s_http, &cfg) != ESP_OK) {
        cfg.task_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;

        if (httpd_start(&s_http, &cfg) != ESP_OK) {
            s_http = NULL;
            knot_log(KNOT_LOG_ERROR, "web: no HTTP task");
            return -1;
        }
    }

    s_upload_lock = xSemaphoreCreateMutex();
    if (!s_upload_lock) {
        knot_log(KNOT_LOG_WARN, "web: no upload lock; image uploads will be refused");
    }

    static const httpd_uri_t uris[] = {
        { .uri = "/",            .method = HTTP_GET,  .handler = page_get },
        { .uri = "/api/test",    .method = HTTP_GET,  .handler = probe_get },
        { .uri = "/api/test",    .method = HTTP_POST, .handler = probe_post },
        { .uri = "/favicon.ico", .method = HTTP_GET,  .handler = favicon_get },
        /* iOS asks for these unprompted when the page is saved or opened
         * from the home screen; the 204 keeps the server's log free of two
         * 404s per visit. */
        { .uri = "/apple-touch-icon.png", .method = HTTP_GET, .handler = favicon_get },
        { .uri = "/apple-touch-icon-precomposed.png", .method = HTTP_GET, .handler = favicon_get },
        { .uri = "/api/state",   .method = HTTP_GET,  .handler = state_get },
        { .uri = "/api/app",     .method = HTTP_GET,  .handler = app_get },
        { .uri = "/api/app",     .method = HTTP_POST, .handler = app_post },
        { .uri = "/api/translate", .method = HTTP_POST, .handler = translate_post },
        { .uri = "/api/translate/say", .method = HTTP_POST, .handler = translate_say_post },
        { .uri = "/api/meeting", .method = HTTP_POST, .handler = meeting_post },
        { .uri = "/api/rows",    .method = HTTP_GET,  .handler = rows_get },
        { .uri = "/api/ask",     .method = HTTP_POST, .handler = ask_post },
        { .uri = "/api/image",   .method = HTTP_POST, .handler = image_post },
        { .uri = "/api/cancel",  .method = HTTP_POST, .handler = cancel_post },
    };

    for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) {
        if (httpd_register_uri_handler(s_http, &uris[i]) != ESP_OK) {
            httpd_stop(s_http);
            s_http = NULL;
            knot_log(KNOT_LOG_ERROR, "web: the handler would not register");
            return -1;
        }
    }

    if (k10_settings_register(s_http) != ESP_OK)
        knot_log(KNOT_LOG_WARN, "web: the settings routes did not land");

    k10_gate_arm(true);

    char ssid[48];
    char ip[16];

    if (knot_board_station_info(ssid, sizeof ssid, ip, sizeof ip))
        knot_log(KNOT_LOG_INFO, "web: chat page on http://%s/", ip);
    else
        knot_log(KNOT_LOG_INFO, "web: chat page up");

    return 0;
}

static void web_stop(void)
{
    if (!s_http)
        return;

    k10_gate_arm(false);
    httpd_stop(s_http);
    s_http = NULL;
    knot_log(KNOT_LOG_INFO, "web: chat page stopped");
}

void k10_web_init(void)
{
    unsigned rows = knot_web_init(s_storage, sizeof s_storage);

    if (rows == 0) {
        knot_log(KNOT_LOG_ERROR, "web: the frame ring was refused");
        return;
    }

    k10_gate_init();
    knot_log(KNOT_LOG_INFO, "web: %u rows of frames in PSRAM", (unsigned)rows);
}

void k10_web_poll(void)
{
    k10_settings_poll();
    k10_prompt_poll();
    k10_gate_poll();

    bool want = knot_board_net_up();

#if CONFIG_KNOT_WIFI_AP
    /* The setup session holds port 80 until it closes, including after the
     * station has an address. The chat page waits. */
    if (want && k10_wifi_ap_active())
        want = false;
#endif

    if (want && !s_http) {
        const uint32_t now = knot_time_mono_ms();

        if ((int32_t)(now - s_retry_ms) >= 0 && web_start() != 0)
            s_retry_ms = now + 5000u;
    } else if (!want && s_http) {
        web_stop();
    }

    /* Before the server condition: a question typed while the address was
     * dropping still belongs to the core, and the turn is the board's whether a
     * page is watching or not. */
    knot_web_poll();
}
