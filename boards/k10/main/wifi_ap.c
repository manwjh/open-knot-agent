#include "wifi_ap.h"

#include "board_json.h"

#include "board_settings.h"

#include "knot/board.h"
#include "knot/board_config.h"
#include "knot/log.h"
#include "knot/rtos.h"
#include "knot/time.h"
#include "knot/view.h"
#include "knot/wifi.h"

#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The board's Wi-Fi setup, in three parts that fail independently:
 *
 *   the radio   - `knot_board_ap_open`, the chip's own AP/STA switch;
 *   the page    - a DNS answer and an HTTP server, both here because both are
 *                 the board's product rather than the chip's;
 *   the state   - who owns the radio and what the panel says about it.
 *
 * The page is the input device. The K10 has two keys and no touch surface, so a
 * text field on the glass would be a screen nobody could operate; the phone's
 * browser is the keyboard, and the panel is the signpost.
 *
 * The HTTP task's stack lives in PSRAM and the save path never writes flash from
 * it: a person's pair is copied here, and the loop - whose stack is internal and
 * sized for a turn's writes - persists it. That split is what lets the page and
 * the flash operation coexist on a board with 8 MB of PSRAM and a few kilobytes
 * of internal RAM to spare. */

/* How long a board without an address is given before the hotspot may take the
 * radio: long when it has a network to try, short when it has never been told
 * one, so the hotspot is not raised under the driver's own start. */
#define AP_GRACE_PROVISIONED_MS 20000u
#define AP_GRACE_EMPTY_MS       3000u
/* How much longer a live claim may keep the beacon dark past the grace: one
 * DHCP wait, so a link that associated a moment before the grace ran out is
 * not cut in the middle of the exchange it started. The wait is the station's
 * own fifteen seconds (`DHCP_GRACE_MS`, chip backend); if that number moves,
 * this one has to move with it or the extension covers less than the exchange.
 * It is a bound as well as a courtesy - an AP that associates without leasing,
 * or a driver that stops reporting, cannot keep the beacon dark for good. */
#define AP_HOLD_MS              15000u
#define AP_IDLE_TIMEOUT_MS      300000u
#define AP_SAVE_DELAY_MS        1500u
#define AP_JOIN_TIMEOUT_MS      25000u
/* A start the driver refused is a radio that may not be ready to be asked
 * again at once. The idle close is different: the driver has just been
 * stopped cleanly, and a phone that still has the name on screen should see
 * it again as soon as the stop has settled. */
#define AP_RETRY_MS             10000u
#define AP_REOPEN_MS            2000u
#define AP_POLL_MS              200u
/* The manage window: the person who just joined a network is one tap from the
 * model settings, and the page they are on is the only address they need. */
#define AP_MANAGE_MS            600000u

#define AP_SCAN_MAX             12
#define AP_DNS_STACK            3072

/* No passphrase. The hotspot exists for one setup session and carries a page,
 * not a network anybody lives on. An open one is joined by a tap, and a client
 * that a scan or a join drops comes back without a secret it no longer has.
 * The panel says "open network". Done, or ten minutes, closes it. */
#define AP_PASSWORD             ""

extern const char wifi_setup_html_start[] asm("_binary_wifi_setup_html_start");
extern const char wifi_setup_html_end[] asm("_binary_wifi_setup_html_end");

typedef enum {
    AP_OFF = 0,     /* the station owns the radio and the retry policy */
    AP_WAIT,        /* the hotspot and the page are up, waiting for a person */
    AP_SAVING,      /* the page took a pair; the delay before the hotspot goes */
    AP_JOINING,     /* the hotspot is up and the station is trying the pair */
    AP_MANAGE,      /* joined: the hotspot stays so the page can configure more */
} phase_t;

static phase_t g_phase;
static volatile bool g_close_asked;
static uint32_t g_tick_at;
static uint32_t g_down_since;
static uint32_t g_next_start;
static uint32_t g_ap_since;
static uint32_t g_save_at;
static uint32_t g_join_at;

static char g_state[80];
static char g_code[16];         /* why the last join failed, as a word */
static bool g_failed;

/* The pair the page accepted, copied under a lock so the HTTP task and the loop
 * never share a half-written string. The loop is the one that writes settings. */
static SemaphoreHandle_t g_lock;
static StaticSemaphore_t g_lock_buf;
static bool g_save_pending;
static char g_save_ssid[33];
static char g_save_pass[65];

static httpd_handle_t g_http;

static volatile bool g_dns_run;
static volatile bool g_dns_done = true;   /* no task yet */
static StaticTask_t g_dns_tcb;
static StackType_t g_dns_stack[AP_DNS_STACK / sizeof(StackType_t)] KNOT_EXT_RAM_BSS;

/* The networks the last attempt heard, and the attempt's own clock.
 *
 * The list belongs to the hotspot that showed it: it is cleared when the hotspot
 * closes, so every session starts from a scan of the world as it is now.
 *
 * A page's Scan is a request, not a call. Scanning moves the radio's channel and
 * drops the client that asked, so the answer cannot be the response to that
 * request. The loop performs the scan on its next pass. `pending` stays set
 * until that attempt has published, which is what the page waits on.
 *
 * The radio fills the bank the page is not reading. The publish flips which
 * bank that is, together with the count, the seq and `pending`, under the lock
 * the page holds while it copies them. */
static wifi_ap_record_t g_scan_banks[2][AP_SCAN_MAX] KNOT_EXT_RAM_BSS;
static uint8_t g_scan_pub;      /* the bank the page reads */
static uint16_t g_scan_count;
static bool g_scan_ok;          /* the last attempt answered */
static uint32_t g_scan_at;      /* when the last attempt was made */
static uint32_t g_scan_seq;     /* advanced by every finished attempt */
static uint16_t g_scan_heard;   /* every network the radio heard, not only the kept */
static volatile bool g_scan_wanted;  /* the page asked; the loop has not taken it */
static bool g_scan_busy;        /* the loop is inside an attempt */

/* ---- small text helpers -------------------------------------------------- */

static size_t url_decode(const char *src, size_t len, char *out, size_t cap)
{
    size_t o = 0;

    for (size_t i = 0; i < len && o + 1 < cap; i++) {
        char c = src[i];

        if (c == '+') {
            out[o++] = ' ';
        } else if (c == '%' && i + 2 < len &&
                   isxdigit((unsigned char)src[i + 1]) &&
                   isxdigit((unsigned char)src[i + 2])) {
            char hex[3] = { src[i + 1], src[i + 2], '\0' };

            out[o++] = (char)strtoul(hex, NULL, 16);
            i += 2;
        } else {
            out[o++] = c;
        }
    }

    out[o] = '\0';
    return o;
}

/* One field out of `a=b&c=d`, decoded. The names the page sends are two, and
 * both are short enough that a scan for the one being asked for is cheaper than
 * a parser. */
static bool form_field(const char *body, const char *name, char *out, size_t cap)
{
    size_t nlen = strlen(name);
    const char *p = body;

    out[0] = '\0';

    while (p && *p) {
        const char *eq = strchr(p, '=');
        const char *amp;
        const char *val;
        size_t vlen;

        if (!eq)
            return false;

        amp = strchr(eq + 1, '&');
        val = eq + 1;
        vlen = amp ? (size_t)(amp - val) : strlen(val);

        if ((size_t)(eq - p) == nlen && strncmp(p, name, nlen) == 0) {
            url_decode(val, vlen, out, cap);
            return true;
        }

        p = amp ? amp + 1 : NULL;
    }

    return false;
}

/* The page copies these under the same lock. The panel reads them without it:
 * that callback runs while the view lock is held, and taking this one there
 * would deadlock the loop against the paint task. A torn word on the glass is
 * the cheaper of the two. */
static void set_state(const char *text, bool failed)
{
    xSemaphoreTake(g_lock, portMAX_DELAY);
    snprintf(g_state, sizeof g_state, "%s", text ? text : "");
    g_failed = failed;
    xSemaphoreGive(g_lock);
}

static void set_code(const char *code)
{
    xSemaphoreTake(g_lock, portMAX_DELAY);
    snprintf(g_code, sizeof g_code, "%s", code ? code : "");
    xSemaphoreGive(g_lock);
}

static void phase_set(phase_t phase)
{
    xSemaphoreTake(g_lock, portMAX_DELAY);
    g_phase = phase;
    xSemaphoreGive(g_lock);
}

/* ---- the panel ----------------------------------------------------------- */

/* The card's facts, as the board sees them. This is both the function the
 * AP state machine hands to `knot_view_provision_open` and the callback the
 * view calls when a person switches to the `setup` face from the key ring or
 * the cable: the face is a status card, so it must be able to answer without a
 * hotspot being open. */
static void wifi_status_fill(knot_view_provision_t *out)
{
    memset(out, 0, sizeof *out);

    /* RAM only: the paint task calls this while it holds the view lock. The
     * policy module reads the association the radio already reported. */
    knot_wifi_status_t wifi;

    knot_wifi_status(&wifi);
    snprintf(out->station, sizeof out->station, "%s", wifi.station);
    snprintf(out->address, sizeof out->address, "%s", wifi.address);

    if (knot_board_ap_active())
        (void)knot_board_ap_info(out->ssid, sizeof out->ssid,
                                 out->pass, sizeof out->pass,
                                 out->url, sizeof out->url);

    if (knot_board_net_up())
        snprintf(out->state, sizeof out->state, "Connected");
    else if (g_phase == AP_WAIT || g_phase == AP_SAVING || g_phase == AP_JOINING)
        snprintf(out->state, sizeof out->state, "%s",
                 g_state[0] ? g_state : "Waiting for a network");
    else
        snprintf(out->state, sizeof out->state, "Waiting for a network");

    out->failed = g_failed && g_phase != AP_OFF;
}

static void view_show(void)
{
    knot_view_provision_t info;

    wifi_status_fill(&info);
    (void)knot_view_provision_open(&info);
}

static void view_update(void)
{
    knot_view_provision_t info;

    wifi_status_fill(&info);
    knot_view_provision_update(&info);
}

/* ---- scanning ------------------------------------------------------------ */

/* A scan leaves the AP's channel for every channel it visits, so the one the
 * page can ask for is bounded: active, 30-60 ms a channel, no hidden names.
 * It is not started while a client is associated — that client is the phone
 * the beacon has to stay on channel 1 for. The throttle below keeps a person
 * from doing it in a loop once the client has left. */
#define AP_SCAN_DWELL_MIN 30
#define AP_SCAN_DWELL_MAX 60
#define AP_SCAN_GAP_MS    5000u
#define AP_SCAN_RETRY_MS  1200u

/* A network weaker than this is one a board this size would not hold anyway: it
 * is listed and then fails to join, and the page is a list of things that do not
 * work. -80 dBm is the floor at which a 2.4 GHz link still carries a handshake. */
#define AP_SCAN_RSSI_MIN  (-80)

/* The page's view of one finished attempt: the list, or the previous list when
 * the radio refused, and the seq that tells a waiter this attempt is over.
 * One lock covers the whole publish, so a reader never sees a new seq on the
 * old list or a bank the radio is still filling. */
static void scan_publish(bool ok, uint8_t bank, uint16_t kept, uint16_t heard)
{
    xSemaphoreTake(g_lock, portMAX_DELAY);

    if (ok) {
        g_scan_pub = bank;
        g_scan_count = kept;
        g_scan_heard = heard;
    }

    g_scan_ok = ok;
    g_scan_busy = false;
    g_scan_seq++;
    xSemaphoreGive(g_lock);
}

/* One scan attempt. False when the radio refused it, with the reason in the log:
 * the driver rejects a scan while an interface is mid-join. A refused attempt
 * leaves the previous list in place - the page says the list is old rather than
 * emptying itself over a radio that was busy.
 *
 * Two retries cover the gap between the station's join attempts. The records
 * land in the bank the page is not reading; a failure returns before that bank
 * is published, so a half-read from the driver cannot replace the list. */
static bool scan_store(void)
{
    wifi_scan_config_t cfg = {
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
        .scan_time.active.min = AP_SCAN_DWELL_MIN,
        .scan_time.active.max = AP_SCAN_DWELL_MAX,
    };
    const uint8_t bank = (uint8_t)(g_scan_pub ^ 1u);

    g_scan_at = knot_time_mono_ms();

    esp_err_t rc = ESP_FAIL;

    for (int try = 0; try < 3; try++) {
        rc = esp_wifi_scan_start(&cfg, true);

        if (rc == ESP_OK)
            break;
        if (try < 2)
            vTaskDelay(pdMS_TO_TICKS(60));
    }

    if (rc != ESP_OK) {
        knot_log(KNOT_LOG_WARN, "setup: scan refused (%s)", esp_err_to_name(rc));
        scan_publish(false, 0, 0, 0);
        return false;
    }

    uint16_t n = AP_SCAN_MAX;

    if (esp_wifi_scan_get_ap_records(&n, g_scan_banks[bank]) != ESP_OK) {
        knot_log(KNOT_LOG_WARN, "setup: the scan's records were lost");
        scan_publish(false, 0, 0, 0);
        return false;
    }

    /* The total on the air, not the number that fitted in the bank. Asked after
     * the records are copied: a driver that has already forgotten the total
     * leaves the copied count, which is still a floor. */
    uint16_t heard = n;

    if (esp_wifi_scan_get_ap_num(&heard) != ESP_OK || heard < n)
        heard = n;

    /* Hidden networks have no name to show, and a page that lists blanks is a
     * page that looks broken. The list is strongest first, as the driver gives
     * it. This bank is unpublished, so the page cannot be reading it. */
    uint16_t kept = 0;

    for (uint16_t i = 0; i < n; i++) {
        if (!g_scan_banks[bank][i].ssid[0])
            continue;
        if (g_scan_banks[bank][i].rssi < AP_SCAN_RSSI_MIN)
            continue;
        if (kept != i)
            g_scan_banks[bank][kept] = g_scan_banks[bank][i];
        kept++;
    }

    /* What the radio heard and what survived the floor. A page that says "no
     * networks" and a log that says "heard 9, kept 0" are two different
     * problems - a quiet room and a threshold set too high - and only one of
     * them is fixable by moving the board. */
    knot_log(KNOT_LOG_INFO, "setup: scan heard %u, kept %u",
             (unsigned)heard, (unsigned)kept);

    scan_publish(true, bank, kept, heard);
    return true;
}

/* How long before another attempt. A list that answered is worth keeping for a
 * moment; a refusal is worth retrying as soon as the page asks again, because
 * the page is polling and the radio may be free by the next request. */
static bool scan_cooled(void)
{
    const uint32_t gap = g_scan_ok ? AP_SCAN_GAP_MS : AP_SCAN_RETRY_MS;

    return knot_time_mono_ms() - g_scan_at > gap;
}

/* A request the loop should run now. One that is still inside the gap stays
 * wanted, and the page keeps waiting: the answer is the attempt, not a copy of
 * the list it already has. */
static bool scan_due(void)
{
    bool wanted;

    xSemaphoreTake(g_lock, portMAX_DELAY);
    wanted = g_scan_wanted && !g_scan_busy;
    xSemaphoreGive(g_lock);

    return wanted && scan_cooled();
}

/* A phone already on the hotspot. A scan would take the beacon off channel 1
 * under that phone, which is the join that fails with the name still listed. */
static bool ap_client(void)
{
    wifi_sta_list_t clients;

    return esp_wifi_ap_get_sta_list(&clients) == ESP_OK && clients.num > 0;
}

/* Answer a Scan with the list already held. The page stops waiting; the
 * radio does not move. One sequence bump is the "this attempt is over" the
 * page polls for, and the published bank is the one it already has. */
static void scan_keep(void)
{
    xSemaphoreTake(g_lock, portMAX_DELAY);
    g_scan_wanted = false;
    g_scan_busy = false;
    g_scan_seq++;
    xSemaphoreGive(g_lock);
}

/* ---- the captive DNS ----------------------------------------------------- */

/* Every A query is answered with this board's address, which is what makes the
 * page appear by itself on a phone that joins the hotspot. Other types answer
 * with no record: a phone that asks AAAA first retries A, and inventing an AAAA
 * answer would be a lie about a network that only speaks IPv4. */
static void dns_task(void *arg)
{
    (void)arg;

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

    if (sock < 0) {
        g_dns_done = true;
        vTaskDelete(NULL);
        return;
    }

    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(53),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };

    if (bind(sock, (struct sockaddr *)&addr, sizeof addr) < 0) {
        close(sock);
        g_dns_done = true;
        vTaskDelete(NULL);
        return;
    }

    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };

    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    /* Network order, which is what the A record carries. The fallback is the
     * setup network's own address, used only if the board's own string did not
     * parse. */
    char ip[16] = "";

    (void)knot_board_ap_info(NULL, 0, NULL, 0, ip, sizeof ip);

    uint32_t board_ip = esp_ip4addr_aton(ip);

    if (!board_ip)
        board_ip = htonl(0xC0A82C01u);

    while (g_dns_run) {
        uint8_t buf[512];
        struct sockaddr_in from;
        socklen_t from_len = sizeof from;
        int len = recvfrom(sock, buf, sizeof buf, 0,
                           (struct sockaddr *)&from, &from_len);

        if (len < 12)
            continue;

        size_t at = 12;

        while (at < (size_t)len && buf[at])
            at += (size_t)buf[at] + 1;

        if (at + 5 > (size_t)len)
            continue;

        size_t q_end = at + 5;
        size_t q_len = q_end - 12;
        uint16_t qtype = (uint16_t)((buf[at + 1] << 8) | buf[at + 2]);

        if (12 + q_len + 16 > sizeof buf)
            continue;

        uint8_t resp[512];

        memcpy(resp, buf, 12);
        resp[2] = 0x81;             /* QR=1, RD=1 */
        resp[3] = 0x80;             /* RA=1 */
        resp[4] = 0x00;
        resp[5] = 0x01;             /* QDCOUNT */
        resp[6] = 0x00;
        resp[7] = qtype == 1 ? 0x01 : 0x00;
        resp[8] = resp[9] = resp[10] = resp[11] = 0x00;

        memcpy(resp + 12, buf + 12, q_len);

        size_t r = 12 + q_len;

        if (qtype == 1) {
            resp[r++] = 0xC0;       /* the question's own name */
            resp[r++] = 0x0C;
            resp[r++] = 0x00;       /* A */
            resp[r++] = 0x01;
            resp[r++] = 0x00;       /* IN */
            resp[r++] = 0x01;
            resp[r++] = 0x00;       /* TTL 60 */
            resp[r++] = 0x00;
            resp[r++] = 0x00;
            resp[r++] = 0x3C;
            resp[r++] = 0x00;       /* RDLENGTH 4 */
            resp[r++] = 0x04;
            memcpy(resp + r, &board_ip, 4);
            r += 4;
        }

        sendto(sock, resp, r, 0, (struct sockaddr *)&from, from_len);
    }

    close(sock);
    g_dns_done = true;
    vTaskDelete(NULL);
}

static int dns_start(void)
{
    g_dns_done = false;
    g_dns_run = true;

    if (!xTaskCreateStaticPinnedToCore(dns_task, "dns",
                                       sizeof g_dns_stack / sizeof(StackType_t), NULL,
                                       tskIDLE_PRIORITY + 3, g_dns_stack,
                                       &g_dns_tcb, 0)) {
        g_dns_run = false;
        g_dns_done = true;
        return -1;
    }

    return 0;
}

static void dns_stop(void)
{
    if (!g_dns_run && g_dns_done)
        return;

    g_dns_run = false;

    for (int i = 0; i < 200 && !g_dns_done; i++)
        knot_delay_ms(10);
}

/* ---- the page ------------------------------------------------------------ */

/* One line per request. A page whose fetches fail cannot say whether the
 * request never left the client or the server never answered, and the cable is
 * the only place that can. */
static void note_request(const httpd_req_t *req)
{
    const char *verb = req->method == HTTP_GET ? "GET"
                     : req->method == HTTP_POST ? "POST" : "other";

    knot_log(KNOT_LOG_INFO, "setup: %s %s", verb, req->uri);
}

static esp_err_t root_get(httpd_req_t *req)
{
    note_request(req);
    const size_t len = (size_t)(wifi_setup_html_end - wifi_setup_html_start) - 1u;

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, wifi_setup_html_start, (ssize_t)len);
}

/* What the page's Scan asks for, and what any page reads at any time. `fresh=1`
 * files the request and returns immediately: the scan itself runs on the loop,
 * which owns the radio, and the page polls this route while `pending` is set.
 * An attempt already running is the answer to this request too; queueing a
 * second one would only move the channel again. */
static esp_err_t scan_get(httpd_req_t *req)
{
    note_request(req);

    /* Twelve names, each escaped to 160 bytes; the buffer is PSRAM because 2 KB
     * of internal RAM is a turn's margin on this board and the HTTP task's stack
     * is already there. The server task runs one handler at a time, so the
     * buffer outlives the send below. */
    static char json[2048] KNOT_EXT_RAM_BSS;
    size_t at = 0;
    const bool fresh = strstr(req->uri, "fresh=1") != NULL;

    xSemaphoreTake(g_lock, portMAX_DELAY);

    if (fresh && !g_scan_busy)
        g_scan_wanted = true;

    const bool pending = g_scan_wanted || g_scan_busy;
    const wifi_ap_record_t *list = g_scan_banks[g_scan_pub];

    at += (size_t)snprintf(json, sizeof json,
                           "{\"seq\":%u,\"ok\":%s,\"pending\":%s,\"heard\":%u,\"list\":[",
                           (unsigned)g_scan_seq, g_scan_ok ? "true" : "false",
                           pending ? "true" : "false", (unsigned)g_scan_heard);

    for (uint16_t i = 0; i < g_scan_count && at + 96 < sizeof json; i++) {
        char name[96];
        char esc[160];

        snprintf(name, sizeof name, "%s", (const char *)list[i].ssid);
        /* `k10_json_field` already writes the quotes. A second pair makes
         * `"ssid":""name""`, which the page cannot parse, so the list it was
         * given never appears. */
        k10_json_field(esc, sizeof esc, name);
        at += (size_t)snprintf(json + at, sizeof json - at,
                               "%s{\"ssid\":%s,\"rssi\":%d,\"secure\":%s}",
                               i ? "," : "", esc, (int)list[i].rssi,
                               list[i].authmode == WIFI_AUTH_OPEN ? "false" : "true");
    }

    if (at + 4 > sizeof json)
        at = sizeof json - 4;

    snprintf(json + at, sizeof json - at, "]}");

    xSemaphoreGive(g_lock);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json);
}

/* The board's own words, reduced to the three a page can act on: a wrong
 * password, a network that is not there, and everything else. The mapping lives
 * with the phrase it reads, because the platform owns the phrasing and this is
 * the only consumer that has to branch on it. */
static const char *reason_code(const char *why)
{
    if (strstr(why, "reason 15") || strstr(why, "handshake") ||
        strstr(why, "auth") || strstr(why, "password"))
        return "auth";

    if (strstr(why, "no such") || strstr(why, "not found"))
        return "not_found";

    return "timeout";
}

static const char *phase_word(phase_t phase, bool failed)
{
    switch (phase) {
    case AP_MANAGE:  return "connected";
    case AP_JOINING: return "joining";
    case AP_SAVING:  return "saving";
    case AP_WAIT:    return failed ? "failed" : "wait";
    default:         return "off";
    }
}

/* The page's Done: the model is configured, the hotspot has no more work. The
 * flag is for the loop's poll, which is the task that owns the server it is
 * about to stop. */
static esp_err_t done_post(httpd_req_t *req)
{
    note_request(req);
    g_close_asked = true;
    httpd_resp_set_status(req, "202 Accepted");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t status_get(httpd_req_t *req)
{
    note_request(req);
    /* A page that is open is a person using the hotspot: reading the status is
     * the page's heartbeat, so the five-minute close does not fire while
     * somebody is halfway through typing a password. */
    g_ap_since = knot_time_mono_ms();

    phase_t phase;
    bool failed;
    char state[sizeof g_state];
    char code[sizeof g_code];
    char target[sizeof g_save_ssid];

    xSemaphoreTake(g_lock, portMAX_DELAY);
    phase = g_phase;
    failed = g_failed;
    snprintf(state, sizeof state, "%s", g_state);
    snprintf(code, sizeof code, "%s", g_code);
    snprintf(target, sizeof target, "%s", g_save_ssid);
    xSemaphoreGive(g_lock);

    char ap[33] = "";
    char pass[65] = "";
    char ip[16] = "";
    char esc_ap[96];
    char esc_pass[160];
    char esc_ip[32];
    char esc_target[96];
    char esc_state[192];
    char esc_station[96];
    char esc_address[32];
    char json[960];

    (void)knot_board_ap_info(ap, sizeof ap, pass, sizeof pass, ip, sizeof ip);
    /* The escaped fields already include their quotes. The format must not add
     * another pair, or the page throws the reply away and stays on the words it
     * had before any request landed. */
    k10_json_field(esc_ap, sizeof esc_ap, ap);
    k10_json_field(esc_pass, sizeof esc_pass, pass);
    k10_json_field(esc_ip, sizeof esc_ip, ip);
    k10_json_field(esc_target, sizeof esc_target, target);
    k10_json_field(esc_state, sizeof esc_state, state);

    /* Where the station landed. This page is still the hotspot's page; the
     * address is the one to open after the phone is back on that network. */
    knot_wifi_status_t wifi;

    knot_wifi_status(&wifi);
    k10_json_field(esc_station, sizeof esc_station, wifi.station);
    k10_json_field(esc_address, sizeof esc_address, wifi.address);

    snprintf(json, sizeof json,
             "{\"state\":\"%s\",\"ap\":%s,\"pass\":%s,\"ip\":%s,"
             "\"target\":%s,\"reason\":%s,\"code\":\"%s\","
             "\"failed\":%s,\"station\":%s,\"address\":%s}",
             phase_word(phase, failed), esc_ap, esc_pass, esc_ip, esc_target,
             esc_state, code, failed ? "true" : "false", esc_station, esc_address);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, json);
}

/* The page speaks JSON on success, so it has to speak JSON on refusal too: a
 * browser that receives an HTML error page cannot show the one sentence that
 * says what to fix. */
static esp_err_t bad_request(httpd_req_t *req, const char *why)
{
    char json[160];

    snprintf(json, sizeof json, "{\"ok\":false,\"error\":\"%s\"}", why);
    httpd_resp_set_status(req, "400 Bad Request");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, json);
}

/* The page's save. It validates and copies; it does not touch flash, because
 * this task's stack is PSRAM and a flash write runs with the cache off. The
 * loop's poll is what persists the pair and takes the radio back. */
static esp_err_t save_post(httpd_req_t *req)
{
    note_request(req);
    char body[256];
    char ssid[33];
    char pass[65];
    size_t len = req->content_len;

    if (len == 0 || len >= sizeof body)
        return bad_request(req, "body too long");

    size_t got = 0;

    while (got < len) {
        int n = httpd_req_recv(req, body + got, len - got);

        if (n <= 0) {
            if (n == HTTPD_SOCK_ERR_TIMEOUT)
                continue;
            return bad_request(req, "body lost");
        }
        got += (size_t)n;
    }

    body[len] = '\0';

    if (!form_field(body, "ssid", ssid, sizeof ssid) || !ssid[0])
        return bad_request(req, "no ssid");

    if (!form_field(body, "pass", pass, sizeof pass))
        pass[0] = '\0';

    const size_t slen = strlen(ssid);
    const size_t plen = strlen(pass);

    if (slen == 0 || slen > 32)
        return bad_request(req, "ssid must be 1-32 bytes");
    if (plen > 0 && plen != 64 && (plen < 8 || plen > 63))
        return bad_request(req, "password must be 8-63 characters, or empty");

    xSemaphoreTake(g_lock, portMAX_DELAY);

    if (g_phase != AP_WAIT) {
        xSemaphoreGive(g_lock);
        return bad_request(req, "setup is busy");
    }

    snprintf(g_save_ssid, sizeof g_save_ssid, "%s", ssid);
    snprintf(g_save_pass, sizeof g_save_pass, "%s", pass);
    g_save_pending = true;
    xSemaphoreGive(g_lock);

    knot_log(KNOT_LOG_INFO, "setup: \"%s\" saved from the page", ssid);

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

/* Everything a captive-portal probe asks for lands here: the page is the only
 * thing this hotspot serves, and a 302 is how a phone learns that. */
static esp_err_t redirect_err(httpd_req_t *req, httpd_err_code_t err)
{
    char url[48];
    char ip[16] = "";

    (void)err;
    (void)knot_board_ap_info(NULL, 0, NULL, 0, ip, sizeof ip);
    if (!ip[0])
        snprintf(ip, sizeof ip, "192.168.44.1");
    snprintf(url, sizeof url, "http://%s/", ip);
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", url);
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t redirect_get(httpd_req_t *req)
{
    return redirect_err(req, HTTPD_404_NOT_FOUND);
}

static int http_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();

    /* This server's own nine routes plus the settings pages `k10_settings_register`
     * adds (settings, sys, config and the debug pages). The system page brought
     * the settings table to eleven in a debug build, so 22 keeps the room that
     * was there before. */
    cfg.max_uri_handlers = 22;
    cfg.max_open_sockets = 4;
    /* The handlers keep their JSON bodies on this stack; a live scan and a
     * status reply are the deepest pair, and 5 KB leaves the library room on
     * top of them. It is PSRAM, so the size is cheap. */
    cfg.stack_size = 5120;
    /* No flash write happens on this task; the save path is a memcpy to the
     * loop. That is what makes a PSRAM stack safe here and saves the internal
     * RAM the panel and the loop need. */
    cfg.task_caps = MALLOC_CAP_SPIRAM;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 5;
    cfg.send_wait_timeout = 5;

    esp_err_t rc = httpd_start(&g_http, &cfg);

    if (rc != ESP_OK) {
        cfg.task_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        rc = httpd_start(&g_http, &cfg);
    }

    if (rc != ESP_OK) {
        g_http = NULL;
        return -1;
    }

    static const httpd_uri_t uris[] = {
        { .uri = "/",                    .method = HTTP_GET,  .handler = root_get },
        { .uri = "/api/scan",            .method = HTTP_GET,  .handler = scan_get },
        { .uri = "/api/status",          .method = HTTP_GET,  .handler = status_get },
        { .uri = "/api/save",            .method = HTTP_POST, .handler = save_post },
        { .uri = "/api/done",            .method = HTTP_POST, .handler = done_post },
        { .uri = "/generate_204",        .method = HTTP_GET,  .handler = redirect_get },
        { .uri = "/hotspot-detect.html", .method = HTTP_GET,  .handler = redirect_get },
        { .uri = "/connecttest.txt",     .method = HTTP_GET,  .handler = redirect_get },
        { .uri = "/ncsi.txt",            .method = HTTP_GET,  .handler = redirect_get },
    };

    for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) {
        if (httpd_register_uri_handler(g_http, &uris[i]) != ESP_OK) {
            httpd_stop(g_http);
            g_http = NULL;
            return -1;
        }
    }

    /* The settings page rides on this server too: while the hotspot is up it is
     * the only server holding port 80, and the person configuring models is
     * already on this network. */
    if (k10_settings_register(g_http) != ESP_OK)
        knot_log(KNOT_LOG_WARN, "setup: the settings routes did not land");

    (void)httpd_register_err_handler(g_http, HTTPD_404_NOT_FOUND, redirect_err);
    return 0;
}

static void http_stop(void)
{
    if (!g_http)
        return;

    httpd_stop(g_http);
    g_http = NULL;
}

/* ---- the state machine --------------------------------------------------- */

static void ap_name(char *ssid, size_t ssid_cap, char *pass, size_t pass_cap)
{
    uint8_t mac[6];

    if (esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP) != ESP_OK)
        memset(mac, 0, sizeof mac);

    snprintf(ssid, ssid_cap, "knot-%02X%02X", mac[4], mac[5]);
    snprintf(pass, pass_cap, "%s", AP_PASSWORD);
}

static int ap_start(void)
{
    char why[80];

    char ssid[33];
    char pass[65];

    ap_name(ssid, sizeof ssid, pass, sizeof pass);

    /* The list is taken before the access point beacons. A scan moves the
     * radio's channel, and a beacon that leaves channel 1 is the name a phone
     * sees and then cannot join. A driver that has never been started refuses
     * the scan; it is started here, still as a station, and the list is taken
     * again before any beacon goes out. */
    bool taken = scan_store();

    if (!taken && knot_board_sta_prepare() == 0)
        taken = scan_store();

    if (!taken)
        knot_log(KNOT_LOG_WARN, "setup: no scan before the hotspot; the page starts empty");

    /* The scan blocks for about a second. An address that arrived in that
     * second is the network the board was waiting on; raising the hotspot
     * now would take it down. */
    if (knot_board_net_up())
        return 0;

    if (knot_board_ap_open(ssid, pass, why, sizeof why) != 0) {
        set_state(why, true);
        knot_log(KNOT_LOG_ERROR, "setup: %s", why);
        return -1;
    }

    /* The radio's own answer, not the request's: a client that cannot join is
     * checked against what the driver actually broadcasts, not what was asked
     * for. One line, at the moment the access point exists. */
    {
        uint8_t channel = 0;
        wifi_second_chan_t second;
        wifi_bandwidth_t bw = WIFI_BW_HT20;
        uint8_t proto = 0;
        wifi_config_t got;

        (void)esp_wifi_get_bandwidth(WIFI_IF_AP, &bw);
        (void)esp_wifi_get_protocol(WIFI_IF_AP, &proto);

        if (esp_wifi_get_channel(&channel, &second) == ESP_OK &&
            esp_wifi_get_config(WIFI_IF_AP, &got) == ESP_OK)
            knot_log(KNOT_LOG_INFO,
                     "setup: ap ch %u bw %u proto 0x%02x authmode %d ssid %u bytes pass %u bytes",
                     (unsigned)channel, (unsigned)bw, (unsigned)proto,
                     (int)got.ap.authmode,
                     (unsigned)got.ap.ssid_len,
                     (unsigned)strlen((const char *)got.ap.password));
    }

    char ip[16] = "";

    (void)knot_board_ap_info(NULL, 0, NULL, 0, ip, sizeof ip);

    /* A page that cannot start is not a reason to take the hotspot down: the
     * hotspot's first job is to be joinable, and a phone that cannot join sees
     * only "cannot join" - the reason on the card never reaches it. The card
     * names the failure and the cable remains. */
    const char *page_failure = NULL;

    if (http_start() != 0) {
        page_failure = "the page could not start; the hotspot is up";
        knot_log(KNOT_LOG_ERROR,
                 "setup: the page would not start; the hotspot stays up");
    } else if (dns_start() != 0) {
        http_stop();
        page_failure = "the captive DNS could not start; open the page by address";
        knot_log(KNOT_LOG_ERROR,
                 "setup: the DNS would not start; the page is by address");
    }

    phase_set(AP_WAIT);
    g_ap_since = knot_time_mono_ms();
    set_code("");
    set_state(page_failure ? page_failure : "Waiting for a Wi-Fi network",
              page_failure != NULL);
    view_show();

    knot_log(KNOT_LOG_INFO, "setup: hotspot \"%s\" up, page at http://%s",
             ssid, ip);

    return 0;
}

static void ap_stop(void)
{
    http_stop();
    dns_stop();
    knot_board_ap_close();

    /* The next hotspot scans its own world: a list carried across sessions is a
     * page that describes a building somebody left hours ago. */
    xSemaphoreTake(g_lock, portMAX_DELAY);
    g_scan_count = 0;
    g_scan_heard = 0;
    g_scan_ok = false;
    g_scan_at = 0;
    g_scan_wanted = false;
    g_scan_busy = false;
    g_phase = AP_OFF;
    xSemaphoreGive(g_lock);
}

static bool take_save(char *ssid, size_t scap, char *pass, size_t pcap)
{
    bool taken = false;

    xSemaphoreTake(g_lock, portMAX_DELAY);

    if (g_save_pending) {
        snprintf(ssid, scap, "%s", g_save_ssid);
        snprintf(pass, pcap, "%s", g_save_pass);
        g_save_pending = false;
        taken = true;
    }

    xSemaphoreGive(g_lock);
    return taken;
}

void k10_wifi_ap_init(void)
{
    /* The face is useful even when the setup page is not: it can say what the
     * station is on. Register before the lock check for that reason. */
    knot_view_wifi_sense(wifi_status_fill);

    g_lock = xSemaphoreCreateMutexStatic(&g_lock_buf);

    if (!g_lock) {
        knot_log(KNOT_LOG_ERROR, "setup: no lock, the page is off");
        return;
    }

    g_phase = AP_OFF;
    g_down_since = knot_time_mono_ms();
}

void k10_wifi_ap_poll(void)
{
    if (!g_lock)
        return;

    uint32_t now = knot_time_mono_ms();

    if (now - g_tick_at < AP_POLL_MS)
        return;
    g_tick_at = now;

    const bool up = knot_board_net_up();

    switch (g_phase) {
    case AP_OFF:
        if (up) {
            g_down_since = 0;
            g_next_start = 0;
            return;
        }

        if (!g_down_since)
            g_down_since = now;

        if (g_next_start && (int32_t)(now - g_next_start) < 0)
            return;

        /* The grace is a floor on the clock, not a count of attempts.
         *
         * A boot's first pass can end in about a second - the driver is
         * settling, the router is coming up after the same power cut - and
         * opening the hotspot on that pass stopped the station for the whole
         * idle timeout. The board then stayed off a network that answered a
         * moment later, until the hotspot was done with the radio. The long
         * grace is what lets the first pass become a second one. An empty
         * board waits the short grace, so the hotspot is not raised under the
         * driver's own start. */
        uint32_t grace = knot_wifi_configured() ? AP_GRACE_PROVISIONED_MS
                                                : AP_GRACE_EMPTY_MS;

        /* A live claim - an association waiting on DHCP, an attempt in flight -
         * is not cut at the grace's edge: one more wait covers the exchange it
         * has already started. That is an extension, not an exemption; see
         * AP_HOLD_MS for why it has to be bounded. */
        if (knot_board_station_holding())
            grace += AP_HOLD_MS;

        if (now - g_down_since < grace)
            return;

        if (ap_start() != 0) {
            knot_view_note("Wi-Fi setup: the hotspot could not start; the cable still works");
            g_next_start = now + AP_RETRY_MS;
            g_down_since = now;
            /* The failed start may have left the station stopped; the saved
             * list is still the thing the board should be trying. */
            (void)knot_wifi_start();
        }
        break;

    case AP_WAIT: {
        if (up) {
            ap_stop();
            knot_view_provision_close();
            knot_view_note("Wi-Fi: joined a network; setup closed");
            g_down_since = 0;
            g_next_start = 0;
            break;
        }

        /* The page's Scan, served on the task that owns the radio. It blocks
         * this pass for a second or two and moves the channel; the page is
         * polling `pending` and recovers by itself. `busy` is set before the
         * radio moves, in the same lock the page reads, so the wait cannot
         * observe a finished attempt that has not started.
         *
         * A client already associated is the reason not to move. The request
         * is answered with the list taken before the beacon, and the phone
         * stays on channel 1. */
        if (ap_client()) {
            bool wanted;

            xSemaphoreTake(g_lock, portMAX_DELAY);
            wanted = g_scan_wanted && !g_scan_busy;
            xSemaphoreGive(g_lock);

            if (wanted) {
                scan_keep();
                knot_log(KNOT_LOG_INFO,
                         "setup: scan held; a client is on the hotspot");
            }
        } else if (scan_due()) {
            xSemaphoreTake(g_lock, portMAX_DELAY);
            g_scan_wanted = false;
            g_scan_busy = true;
            xSemaphoreGive(g_lock);
            (void)scan_store();
        }

        char ssid[33];
        char pass[65];

        if (take_save(ssid, sizeof ssid, pass, sizeof pass)) {
            if (knot_wifi_save(ssid, pass) != 0) {
                set_code("store");
                set_state("the board could not store those settings", true);
                view_update();
                knot_log(KNOT_LOG_ERROR, "setup: settings refused");
                break;
            }

            phase_set(AP_SAVING);
            g_save_at = now + AP_SAVE_DELAY_MS;
            set_code("");

            char line[80];

            snprintf(line, sizeof line, "Saved %s; connecting...", ssid);
            set_state(line, false);
            view_update();
            break;
        }

        /* A phone that is associated is a person using the hotspot even when no
         * page is open - the captive sheet is not a request, and a page left on
         * the password field only polls every five seconds. Closing under a
         * connected client is the "cannot join" that has nothing to join. */
        wifi_sta_list_t clients;

        if (esp_wifi_ap_get_sta_list(&clients) == ESP_OK && clients.num > 0)
            g_ap_since = now;

        if (now - g_ap_since > AP_IDLE_TIMEOUT_MS) {
            ap_stop();
            knot_view_provision_close();
            knot_view_note("Wi-Fi: setup timed out after five minutes");
            g_next_start = now + AP_REOPEN_MS;
            g_down_since = now;
            (void)knot_wifi_start();
        }
        break;
    }

    case AP_SAVING:
        if ((int32_t)(now - g_save_at) < 0)
            break;

        /* The hotspot stays up while the station tries: a join that fails with
         * the phone holding a dead AP is the "cannot join" this page exists to
         * avoid. The station's scan moves the channel for a moment and the phone
         * may drop and come back; it keeps its page and its password field, and
         * it reads the failure from /api/status instead of the panel. */
        {
            char line[80];

            snprintf(line, sizeof line, "Connecting to %s...", g_save_ssid);
            set_state(line, false);
            view_update();
        }

        if (knot_wifi_apply() != 0)
            knot_log(KNOT_LOG_WARN, "setup: the station would not start");

        phase_set(AP_JOINING);
        g_join_at = now;
        break;

    case AP_JOINING:
        if (up) {
            /* The station has an address, and the hotspot stays for a while: the
             * person who just typed a Wi-Fi password is one tap from the model
             * they came to configure, and this page is the address. The chat
             * page waits for the window to close. */
            set_state("Connected. Configure the model below.", false);
            knot_view_note("Wi-Fi: joined; setup stays for configuration");
            phase_set(AP_MANAGE);
            g_ap_since = now;
            g_close_asked = false;
            view_update();
            break;
        }

        if (now - g_join_at > AP_JOIN_TIMEOUT_MS) {
            char why[64] = "no address";
            char line[128];

            (void)knot_board_status("wifi.status", why, sizeof why);
            snprintf(line, sizeof line, "Could not join %s: %s", g_save_ssid, why);
            set_code(reason_code(why));

            /* The hotspot never left, so the page is still there to be told; the
             * station is stopped so its retries do not keep moving the channel
             * under the phone that is reading this. */
            knot_board_leave();

            set_state(line, true);
            phase_set(AP_WAIT);
            g_ap_since = now;
            view_show();
        }
        break;
    case AP_MANAGE: {
        if (!up) {
            /* The network went away under the page: back to waiting, with this
             * hotspot still the way to fix it. */
            set_code("");
            set_state("The network dropped; the hotspot is still here", true);
            phase_set(AP_WAIT);
            g_ap_since = now;
            view_update();
            break;
        }

        if (g_close_asked || now - g_ap_since > AP_MANAGE_MS) {
            ap_stop();
            knot_view_provision_close();
            knot_view_note("Wi-Fi: setup closed");
            g_close_asked = false;
            g_down_since = 0;
            g_next_start = 0;
        }
        break;
    }
    }
}

bool k10_wifi_ap_active(void)
{
    /* AP_JOINING is included: the hotspot is still up, and the station may hold
     * the address for a poll before the transition is taken. The chat page must
     * not claim port 80 while the setup page is serving it. */
    return g_phase == AP_WAIT || g_phase == AP_SAVING ||
           g_phase == AP_JOINING || g_phase == AP_MANAGE;
}
