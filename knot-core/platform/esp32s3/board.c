#include "knot/board.h"

#include "knot/bootlog.h"
#include "netlink.h"

#include "knot/board_config.h"
#include "knot/card.h"
#include "knot/knot.h"
#include "knot/log.h"
#include "knot/net.h"
#include "knot/prompt.h"
#include "knot/rtos.h"
#include "knot/settings.h"
#include "knot/skill.h"
#include "knot/store.h"
#include "knot/time.h"

#include "clock.h"
#include "knot/cred.h"

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ping/ping_sock.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include <stdio.h>
#include <string.h>

/* One name is one point of failure. A server that stops answering leaves the
 * clock unfixed, and an unfixed clock refuses every certificate - so the fix has
 * to survive a server, not just a lost packet. All three speak NTPv4 over UDP
 * 123, so the same client serves them, and lwIP spends one receive timeout on a
 * silent server before moving to the next instead of waiting on it forever.
 * Aliyun first for reachability; the pool last, the name that was here alone. */
static const char *const NTP_SERVERS[] = {
    "ntp.aliyun.com",
    "time.cloudflare.com",
    "pool.ntp.org",
};

#define NTP_COUNT (sizeof NTP_SERVERS / sizeof NTP_SERVERS[0])

_Static_assert(NTP_COUNT <= CONFIG_LWIP_SNTP_MAX_SERVERS,
               "raise CONFIG_LWIP_SNTP_MAX_SERVERS to the number named here");

static bool g_netif_up;
static bool g_assoc;               /* between STA_CONNECTED and DISCONNECTED */
static bool g_trying;              /* an association is under way, no event yet */
static bool g_started;             /* the driver has been started */
static bool g_radio_up;            /* the station has reported itself started */
static bool g_time_armed;
static bool g_clock_fixed;
static int64_t g_clock_before_ask;
static volatile bool g_clock_wanted;
static uint32_t g_clock_ask_servers;
static uint32_t g_clock_retry_ms;
static uint32_t g_clock_next_ask_at;   /* mono ms, the gate on asking */
static bool g_clock_due;               /* the gate is open, awaiting its turn */
static uint32_t g_clock_persisted_at;  /* mono ms of the last write */

/* Whether the station should be up at all. Without an SSID, a disconnect is
 * expected and reconnecting would be a busy loop on a board that has nothing
 * to join. */
static volatile bool g_wanted;
static volatile bool g_up;
static volatile int g_reason;      /* why the last association attempt ended */
static uint32_t g_retry_at;        /* mono ms, when the next attempt is due */
static uint32_t g_backoff_ms;
static char g_ip[16];

#if CONFIG_KNOT_WIFI_AP
/* The setup network's own address. It must not be 192.168.4.1: that is the
 * default of a great many home gateways, and an AP sharing a subnet with the
 * router a person already has is an AP whose page the phone routes to the
 * gateway instead. 192.168.44.0/24 is this board's alone. */
#define AP_IP_ADDR  "192.168.44.1"
#define AP_NETMASK  "255.255.255.0"

/* The setup access point: the same radio pointed the other way after the
 * station could not find a network. The netif is created once and kept; the
 * strings are the facts the panel and the page draw. */
static bool g_ap_up;
static esp_netif_t *g_ap_netif;
static char g_ap_ssid[KNOT_CRED_SSID];
static char g_ap_pass[KNOT_CRED_PASS];
static char g_ap_ip[16];
#endif

/* How many names one sweep of the credential list tries, and how many failures
 * have been counted since the last address. The second is the index the next
 * attempt takes - the list only changes when a network answers or a person adds
 * one, and both start the sweep again - so a sweep that came all the way round is
 * `g_attempt % g_candidates == 0`. A whole sweep that found nothing is what
 * waits; one absent access point is not the network failing.
 *
 * `g_untried` is that same pass counted down: one real failure, one name, and
 * the setup hotspot is what reads it. An auth frame the radio refuses while it
 * is still settling does not count — that retry is the same name. */
static uint8_t g_candidates;
static unsigned g_attempt;
static volatile uint8_t g_untried;

/* The candidate the last attempt was announced for. The same index twice in a
 * row is a retry of the same name; a sweep that moved on, or one that started
 * again after a join, says the full line. */
static size_t g_announced = (size_t)-1;

/* A station that has just come up refuses the association that follows within
 * the next second - auth expired, or refused outright - and answers the one
 * after. That refusal is the radio settling, not the network's verdict, so it is
 * spent on retrying the same name instead of walking to the next one and waiting
 * out a name that may not even be in range. The password is not what is being
 * guessed at here: a wrong one fails later, in the handshake. Cleared by an
 * address, so a router that reboots months into a session gets the same mercy. */
static bool g_retried;

/* The name the attempt in flight is for. The sweep writes it before starting an
 * attempt and the handler reads it once that attempt has ended, so nothing is
 * writing it at the moment it is read - and a failure can say which network it
 * was without stopping the radio's task to ask the driver for its copy. */
static char g_cand_ssid[KNOT_CRED_SSID];

/* Set when an address arrives, cleared when the loop has written the credential
 * that earned it. The medium is not written from the event task: an NVS commit
 * stalls both cores' cache for tens of milliseconds, and that task is delivering
 * every event in the system. */
static volatile bool g_record_wanted;

/* A disconnect this file asked for, so the handler does not read it as a
 * candidate that failed. One event answers the flag - the driver refuses a
 * second association while one is under way, so two leaves cannot both be
 * outstanding - and the next join clears it, so a leave whose event never
 * arrives cannot make the *following* failure look deliberate. */
static bool g_leave_expected;

/* A second at first, then doubling: an association the access point simply did
 * not answer costs one timeout, not one timeout plus a wait long enough to be
 * mistaken for a broken board - while an AP that is off is not worth a try every
 * second, and a radio that never rests cannot be scanned at all. */
#define RETRY_MIN_MS 1000u
#define RETRY_MAX_MS 60000u

/* A connect the driver refuses before it starts is tried again quickly: nothing
 * occupied the radio, so there is no attempt to space the next one from. */
#define RETRY_REFUSED_MS 500u

/* How long a station that has just reported itself started is left alone before
 * the first attempt. The start is asynchronous and the radio is not settled when
 * the event arrives: a connect issued then is refused, which costs a whole sweep
 * of the credential list - and a sweep walks to a network that may not even be
 * in range before it comes back. Measured here as a second of boot, because it
 * is the same second the retries get. */
#define SETTLE_MS 1000u

/* How long an association is given to produce an address before the sweep treats
 * it as a candidate that failed. A router normally answers DHCP in well under a
 * second; one that does not is a name to move past, not a link to sit on - the
 * board has no other way to say "this network is up but useless". */
#define DHCP_GRACE_MS 15000u

/* How long a cold clock is left alone before the network is asked again. The
 * client retries on its own, so this only covers the case where it is asking a
 * socket that died with an association. Doubling from here, because a network
 * with no route to port 123 would otherwise be asked every half minute for as
 * long as the board stays on. */
#define CLOCK_RETRY_MIN_MS 30000u
#define CLOCK_RETRY_MAX_MS 600000u
/* How often an hour that is already right is checked against a server, counted
 * from the last correction rather than from this boot. The slow clock is an RC
 * oscillator, so it wanders by minutes a month, and a dated turn that is an hour
 * off is a turn a model believes for the wrong reason. A day is what a public
 * server expects of a client and what keeps the error inside the day a turn was
 * said. */
#define CLOCK_CORRECT_S 86400u

/* How often the moment is written down. This is the whole margin a reset costs,
 * and it is deliberately shorter than the hour it protects: a board that resets
 * faster than this interval would otherwise never advance its own hour, and a
 * clock that stops moving is a clock nothing can correct. Thirty seconds is
 * nothing to a date and about five sector erases a day to the flash. */
#define CLOCK_PERSIST_S 30u

/* The few reasons that mean something to a person, in the words the person would
 * use. Everything else keeps its number: an unknown name would be a guess, and a
 * guess sends someone to fix the wrong thing. */
static const char *why_text(int reason, char *buf, size_t cap)
{
    static const struct { int code; const char *words; } NAMES[] = {
        { 2,   "auth expired" },
        { 3,   "the AP left" },
        { 15,  "wrong password" },
        { 200, "beacon lost" },
        { 201, "no such AP" },
        { 202, "auth refused" },
        { 203, "association refused" },
        { 204, "handshake timeout" },
        { 205, "connection failed" },
    };

    if (reason == 0)
        return "no attempt yet";

    for (size_t i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++) {
        if (NAMES[i].code == reason)
            return NAMES[i].words;
    }

    snprintf(buf, cap, "reason %d", reason);
    return buf;
}

/* Asking a server, when it is worth asking at all.
 *
 * A cold clock has nothing and needs the redundancy: three names, because a
 * server that does not answer would otherwise leave every certificate judged
 * against 1970. A clock that inherited its hour already knows it, so the ask is a
 * correction and one name is enough - the others only cost packets on a network
 * that is working. The arming happens once, which is what fixes the count. */
static void ask_clock(void)
{
    g_clock_before_ask = 0;
    bool cold = !knot_time_epoch(&g_clock_before_ask);

    if (g_time_armed) {
        esp_netif_sntp_start();
    } else {
        esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG(NTP_SERVERS[0]);

        /* The macro already names the first server; the rest are the redundancy
         * a zero hour needs, and only then. */
        cfg.num_of_servers = cold ? NTP_COUNT : 1;
        for (size_t i = 1; i < cfg.num_of_servers; i++)
            cfg.servers[i] = NTP_SERVERS[i];

        if (esp_netif_sntp_init(&cfg) != ESP_OK) {
            knot_log(KNOT_LOG_WARN, "tls: no clock: certificates will not be trusted");
            return;
        }
        g_time_armed = true;
        g_clock_ask_servers = cfg.num_of_servers;
        g_clock_retry_ms = CLOCK_RETRY_MIN_MS;
    }

    g_clock_fixed = false;
    knot_log(KNOT_LOG_INFO, "clock: asking %u server%s, %s",
             (unsigned)g_clock_ask_servers,
             g_clock_ask_servers == 1 ? "" : "s",
             cold ? "this boot has no hour" : "for a correction");
}

/* ---- the names one sweep tries ---------------------------------------- */

/* The order is decided in the credential list, which is the part a suite can
 * run without a radio; this only supplies what a person provisioned. */
static bool candidate_at(size_t n, knot_cred_t *out)
{
    return knot_cred_pick(n, knot_settings_value("wifi.ssid"),
                          knot_settings_value("wifi.pass"), out);
}

static size_t candidate_count(void)
{
    return knot_cred_plan(knot_settings_value("wifi.ssid"),
                          knot_settings_value("wifi.pass"));
}

static bool apply_credential(const knot_cred_t *cred)
{
    wifi_config_t cfg;

    memset(&cfg, 0, sizeof cfg);
    strncpy((char *)cfg.sta.ssid, cred->ssid, sizeof cfg.sta.ssid - 1);
    if (cred->pass[0])
        strncpy((char *)cfg.sta.password, cred->pass, sizeof cfg.sta.password - 1);
    cfg.sta.threshold.authmode = cred->pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;

    return esp_wifi_set_config(WIFI_IF_STA, &cfg) == ESP_OK;
}

/* Where this pair sits in the sweep, by value rather than by a remembered
 * index: saving it moves it to the front, and every entry behind it with it. */
static size_t index_of(const knot_cred_t *cred)
{
    knot_cred_t one;

    for (size_t i = 0; i < KNOT_CRED_SLOTS + 1u; i++) {
        if (!candidate_at(i, &one))
            break;
        if (strcmp(one.ssid, cred->ssid) == 0 && strcmp(one.pass, cred->pass) == 0)
            return i;
    }

    return 0;
}

/* Put the credential at `index` in the radio, and remember which name that was
 * so a failure can say what it was about. False when there is no such candidate,
 * or the driver refused the configuration - which starts no attempt at all, so
 * the caller waits the short refusal interval rather than the attempt interval.
 *
 * The list is read here rather than carried: it changes only when a network
 * answers or a person writes one, so a sweep that picks up a name saved a second
 * ago is a sweep that does not need restarting. */
static bool apply_candidate(size_t index)
{
    knot_cred_t cred;

    if (!candidate_at(index, &cred) || !apply_credential(&cred))
        return false;

    snprintf(g_cand_ssid, sizeof g_cand_ssid, "%s", cred.ssid);
    return true;
}

/* One attempt of the sweep: the credential in the radio, and the line that says
 * which network is being tried. The words belong to the attempt and not to the
 * join that merely stages the first credential for the driver to read at start,
 * or one network would be announced twice on every boot.
 *
 * The same name twice in a row is said as such: the radio's first refusal is
 * retried on the same candidate, and a line that repeated "1 of 2" would read as
 * the board printing itself twice rather than as a second try. */
static bool use_candidate(size_t index)
{
    if (!apply_candidate(index))
        return false;

    if (index == g_announced)
        knot_log(KNOT_LOG_INFO, "wifi: trying \"%s\" again", g_cand_ssid);
    else
        knot_log(KNOT_LOG_INFO, "wifi: trying \"%s\" (%u of %u)", g_cand_ssid,
                 (unsigned)index + 1u, (unsigned)g_candidates);

    g_announced = index;
    return true;
}

/* Ask the radio to associate with whatever `use_candidate` put in it.
 *
 * An association already up is left rather than connected over: the driver
 * refuses a second one, and a link that has been associated this long without an
 * address has had its chance. Leaving it raises the event that resumes the
 * sweep, which is why the attempt counts as started.
 *
 * False when the driver refused to start one, which is again a wait and not an
 * attempt. */
static bool begin_attempt(void)
{
    if (g_assoc) {
        g_leave_expected = true;
        esp_wifi_disconnect();
        g_trying = true;
        return true;
    }

    if (esp_wifi_connect() != ESP_OK)
        return false;

    g_trying = true;
    return true;
}

/* What just answered goes to the front of the list, so the next boot tries it
 * before a name nobody has seen in months. Read back from the driver rather than
 * carried from the attempt: that is the copy the association actually used, and
 * it needs no lock to be the truth.
 *
 * The sweep restarts at index 0 afterwards, which is this network: the save is
 * what put it there. */
static void remember_joined(void)
{
    wifi_config_t cfg;

    if (esp_wifi_get_config(WIFI_IF_STA, &cfg) != ESP_OK)
        return;

    knot_cred_t cred;

    memset(&cred, 0, sizeof cred);
    snprintf(cred.ssid, sizeof cred.ssid, "%s", (const char *)cfg.sta.ssid);
    snprintf(cred.pass, sizeof cred.pass, "%s", (const char *)cfg.sta.password);

    knot_cred_remember(cred.ssid, cred.pass);
    g_attempt = 0;
    g_candidates = (uint8_t)candidate_count();
    g_untried = g_candidates;
}

static void on_net(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;

    /* The start is asynchronous: `esp_wifi_start` only asks for it. An
     * association requested before the station reports itself ready is refused -
     * "auth expired" or "association refused" - which costs a whole extra sweep
     * on every boot, and the reason never appears anywhere unless it is written
     * down. So this event is what unlocks the first attempt.
     *
     * It unlocks it after the same second the retries get, because the report is
     * not the same thing as a settled radio: a first auth frame sent the instant
     * the station is up is refused as reliably as one sent before it. */
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        g_radio_up = true;
        g_retry_at = knot_time_mono_ms() + SETTLE_MS;
        return;
    }

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        /* The link is up at layer two; the address that makes it usable is the
         * separate, later event this file waits for.
         *
         * The sweep is held off for the wait: an association that has not
         * answered DHCP yet is not a candidate that failed, and connecting again
         * every second would keep interrupting the very exchange it is waiting
         * for. Once the grace is over, the next attempt leaves this link
         * deliberately and moves on. */
        g_assoc = true;
        g_trying = false;
        g_retry_at = knot_time_mono_ms() + DHCP_GRACE_MS;
        return;
    }

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event = data;

        /* Whether this was a network that was working or one that was just
         * being tried. A router that reboots is the first case: the name that
         * answered a minute ago is the one to try again, not the next in the
         * list. A disconnect this file asked for is neither - provisioning
         * leaves the old network and the new one has not been tried yet. */
        const bool was_up = g_up;
        const bool deliberate = g_leave_expected;

        g_leave_expected = false;
        g_up = false;
        g_assoc = false;
        g_trying = false;
        g_ip[0] = '\0';

        /* Why, and not just that: "connecting" for ten minutes is the same word
         * for a wrong password, an AP that is not there and an AP that refuses
         * the card. The reason is kept rather than logged, because a retry every
         * second would fill a forty-column window with the same line. */
        g_reason = event ? event->reason : 0;

        /* The retry is not here. This handler runs on the radio's own task, and
         * an association started from it holds the radio for its whole attempt -
         * leaving no window in which a scan could say what the radio can hear.
         *
         * Only a whole sweep waits: a name that did not answer is one name, and
         * the next is tried on the fast interval. A sweep that came all the way
         * round is the network being gone, and that wait doubles as it did when
         * there was one name to try. */
        if (!was_up && !deliberate) {
            /* The refusal a station that has just come up produces. It says
             * nothing about the candidate, so the same name is tried again on
             * the fast interval - once per address, which is once per boot for
             * a board that has not joined yet. */
            if (!g_retried
                && (g_reason == WIFI_REASON_AUTH_EXPIRE
                    || g_reason == WIFI_REASON_ASSOC_FAIL)) {
                g_retried = true;
                g_retry_at = knot_time_mono_ms() + RETRY_MIN_MS;
                return;
            }

            g_attempt++;
            if (g_untried > 0)
                g_untried--;
        }

        /* One line per attempt that really ended, never per retry: the count
         * moves only here, so a network that is simply not there cannot fill the
         * window. The reason is the one thing that says whether to fix a
         * password, move closer to the router, or wait - and a boot that needed
         * two sweeps is otherwise a boot with no explanation in its account. */
        if (!was_up && !deliberate && g_reason) {
            char why[24];

            knot_log(KNOT_LOG_INFO, "wifi: \"%s\": %s", g_cand_ssid,
                     why_text(g_reason, why, sizeof why));
        }

        if (g_candidates > 1 && (g_attempt % g_candidates) != 0) {
            g_retry_at = knot_time_mono_ms() + RETRY_MIN_MS;
            return;
        }

        g_retry_at = knot_time_mono_ms() + g_backoff_ms;
        g_backoff_ms = g_backoff_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS
                                                       : g_backoff_ms * 2;
        return;
    }

    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = data;

        snprintf(g_ip, sizeof g_ip, IPSTR, IP2STR(&event->ip_info.ip));
        g_up = true;
        g_backoff_ms = RETRY_MIN_MS;
        g_retried = false;
        g_announced = (size_t)-1;
        g_record_wanted = true;
        knot_log(KNOT_LOG_INFO, "wifi: joined, %s", g_ip);

        /* Starting SNTP is not done here. This handler runs on the system event
         * task, whose stack is sized for delivering events; `esp_netif_sntp_init`
         * creates a task of its own and allocates a config, and the last time it
         * ran from here the board panicked on the stack guard. The flag moves
         * that work to the loop, which has a turn's worth of stack. */
        g_clock_wanted = true;
    }
}

/* The station's own advance, without the rest of the loop: the credential that
 * just earned an address is remembered, and an association that failed once is
 * retried when its backoff is due. `knot_board_poll` runs this; so does the BLE
 * provisioning boot, which has no loop and no turn but still has to join. */
void knot_board_station_poll(void)
{
    uint32_t now = knot_time_mono_ms();

    /* The credential that just earned an address is written here rather than in
     * the event handler: an NVS commit stalls both cores' cache, and the event
     * task is delivering everything else in the system at that moment. */
    if (g_record_wanted && g_up) {
        g_record_wanted = false;
        remember_joined();
    }

    if (!g_wanted || g_up || !g_netif_up || !g_radio_up || g_trying)
        return;

    if ((int32_t)(now - g_retry_at) < 0)
        return;

    /* Read here, at the pick, so the handler that counts failures compares
     * against the list this attempt came from rather than walking the medium on
     * the radio's own task. */
    const size_t total = candidate_count();

    g_candidates = (uint8_t)total;

    if (total == 0)
        return;

    /* A refused call starts no attempt at all, so it must not spend the backoff:
     * the wait is there to space out tries, and a try that never happened would
     * only add a delay to a link that has not been given its chance yet. */
    if (!use_candidate(g_attempt % total) || !begin_attempt()) {
        g_retry_at = now + RETRY_REFUSED_MS;
        return;
    }

    /* The driver refuses a second attempt while one is under way, and says so at
     * error level. The notice is only worth having if it means something, so the
     * attempt in flight is remembered and the next one waits for its event. */
    g_retry_at = now + g_backoff_ms;
}

void knot_board_poll(void)
{
    int64_t epoch;

    /* First, because it is the one part of this poll a person is waiting on: a
     * socket read and a socket write are microseconds, and the bootlog flush
     * below is a flash write. */
    knot_netlink_poll();

    /* The boot's account reaches the card here rather than where it is written:
     * this is the task that can afford the milliseconds a write costs. */
    knot_bootlog_poll();

    /* The clock first: it is needed by every request, so it is corrected at the
     * first moment there is an address, not at the next association failure.
     *
     * An inherited hour is asked about even though it reads plausibly. The value
     * a reset carries can only be the moment of the last write, so everything
     * between that write and this boot is missing from it - there is no way for
     * the board to know how long it was off. A plausible hour is therefore a
     * placeholder, and correcting it is what makes it a fact. */
    if (g_clock_wanted) {
        g_clock_wanted = false;

        if (!g_clock_fixed || !knot_time_epoch(&epoch))
            g_clock_due = true;
    }

    /* A fix that arrived silently is the one stage of the boot with nothing to
     * show for it, and every later line - a certificate judged, a place named -
     * depends on it. The status is read rather than the clock compared: an
     * inherited hour is already plausible before any server has spoken, so only
     * the client's own verdict can tell a correction from a guess. */
    if (g_time_armed && !g_clock_fixed
        && esp_sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
        g_clock_fixed = true;
        knot_clock_keep();

        /* The drift is zero again, so the next check is a day of running away. */
        g_clock_retry_ms = CLOCK_RETRY_MIN_MS;
        g_clock_next_ask_at = knot_time_mono_ms() + CLOCK_CORRECT_S * 1000u;
        int64_t corrected;
        if (g_clock_before_ask && knot_time_epoch(&corrected)) {
            knot_log(KNOT_LOG_INFO,
                     "clock: corrected from a server, %lld -> %lld (%+lld s), mono %u ms",
                     (long long)g_clock_before_ask, (long long)corrected,
                     (long long)(corrected - g_clock_before_ask),
                     (unsigned)knot_time_mono_ms());
        } else {
            knot_log(KNOT_LOG_INFO, "clock: corrected from a server, mono %u ms",
                     (unsigned)knot_time_mono_ms());
        }
    }

    /* Two reasons to ask: no hour at all, or an hour that has run long enough for
     * the oscillator's drift to matter. Both go through one gate, because an ask
     * that is not gated is an ask per poll - a server that is slow to answer would
     * otherwise be asked hundreds of times a second, which is the behaviour this
     * whole mechanism exists to stop. A failed ask doubles the wait, so a network
     * with no route to port 123 costs a request every ten minutes. */
    uint32_t now = knot_time_mono_ms();

    if (g_up && !g_clock_due)
        g_clock_due = knot_time_epoch(&epoch) && knot_clock_ran_s() >= CLOCK_CORRECT_S;

    if (g_up && g_clock_due) {
        if ((int32_t)(now - g_clock_next_ask_at) >= 0) {
            g_clock_due = false;
            g_clock_next_ask_at = now + g_clock_retry_ms;

            if (g_clock_retry_ms < CLOCK_RETRY_MAX_MS)
                g_clock_retry_ms *= 2u;

            ask_clock();
        }
    }

    /* The moment is written down on its own interval, so a reset costs this
     * interval rather than the whole hour since the last correction. */
    if ((int32_t)(now - g_clock_persisted_at) >= (int32_t)(CLOCK_PERSIST_S * 1000u)) {
        g_clock_persisted_at = now;
        knot_clock_persist();
    }

    /* The station's retry is a policy of its own, split out so a boot that runs
     * no agent loop - the BLE provisioning boot - can still drive a join. */
    knot_board_station_poll();
}

/* NVS holds the network and the key, so an unusable one cannot be discarded
 * quietly: the board comes back unprovisioned and only a boot line says why.
 * The two errors that force a wipe are logged before the wipe happens. */
static esp_err_t nvs_start(void)
{
    esp_err_t rc = nvs_flash_init();

    /* Already up. The USB branch asks for the namespace before this boot has
     * decided what it is, and a namespace somebody else mounted is not a fault:
     * the alternative is a normal boot that fails because a drive mode did not
     * happen. */
    if (rc == ESP_ERR_INVALID_STATE)
        return ESP_OK;

    if (rc != ESP_ERR_NVS_NO_FREE_PAGES && rc != ESP_ERR_NVS_NEW_VERSION_FOUND)
        return rc;

    knot_log(KNOT_LOG_ERROR, "nvs: unusable (%s): erasing, all settings are lost, provision again",
             esp_err_to_name(rc));
    nvs_flash_erase();
    return nvs_flash_init();
}

/* This boot's heap, one line per stage. One number after `knot_init` says how
 * much is left but not who took it, so a question about the missing bytes gets
 * answered only by these staged lines on the board. Both
 * numbers are stated because they fail differently: free bytes fall when a stage
 * spends, and the largest run falls when a stage cuts the heap into pieces — and
 * it is the second that a TLS handshake needs.
 *
 * `MALLOC_CAP_8BIT` is the heap the transport names when it reports `no room`.
 * On this chip that cap includes PSRAM. */
static struct {
    unsigned free_bytes;
    unsigned largest_block;
} g_heap_stage;

/* Where this boot's floor was reached, and the figure it was seen at. Both stay
 * in `.bss`: a phase that runs when the heap is short must not need the heap. */
static struct {
    unsigned seen;
    const char *phase;
} g_heap_low = { ~0u, "boot" };

void knot_board_heap_low(const char *phase)
{
    unsigned floor = (unsigned)esp_get_minimum_free_heap_size();

    if (floor >= g_heap_low.seen)
        return;                 /* the floor has not moved since the last look */

    g_heap_low.seen = floor;
    g_heap_low.phase = phase;
}

void knot_board_heap_stage(const char *stage)
{
    multi_heap_info_t info;

    heap_caps_get_info(&info, MALLOC_CAP_8BIT);

    unsigned free_now = (unsigned)info.total_free_bytes;
    unsigned largest_now = (unsigned)info.largest_free_block;

    if (g_heap_stage.free_bytes == 0) {
        knot_log(KNOT_LOG_INFO, "heap: %s: %u B free, %u B largest",
                 stage, free_now, largest_now);
    } else {
        knot_log(KNOT_LOG_INFO, "heap: %s: %u B free (%+d), %u B largest (%+d)",
                 stage, free_now, (int)(free_now - g_heap_stage.free_bytes),
                 largest_now, (int)(largest_now - g_heap_stage.largest_block));
    }

    g_heap_stage.free_bytes = free_now;
    g_heap_stage.largest_block = largest_now;
    knot_board_heap_low(stage);
}

int knot_board_init(void)
{
    /* First, and before any volume is mounted: the TLS session takes the largest
     * contiguous runs this board asks for, and this is the last moment in the
     * boot when the heap is still one piece. Everything below takes bytes;
     * nothing below gives them back. A board without these buffers cannot make
     * a single request, so the failure is stated rather than left to the first
     * turn. */
    if (knot_net_init() != 0)
        knot_log(KNOT_LOG_ERROR, "tls: no tls buffers: requests will not start");

    knot_board_heap_stage("tls");

    if (nvs_start() != ESP_OK)
        return -1;

    /* After the store and before the radio, because it decides what the rest of
     * the boot may assume: a board that inherited its hour answers a request,
     * judges a certificate and dates a turn from its first step, and one that did
     * not has to wait for a server. See clock.h for why the hour can be carried
     * across a reset but the reset itself cannot say how long the board was off. */
    if (knot_clock_boot()) {
        int64_t now;

        knot_time_epoch(&now);
        knot_log(KNOT_LOG_INFO, "clock: %lld inherited, %u s of running since a server agreed",
                 (long long)now, (unsigned)knot_clock_ran_s());
    } else {
        knot_log(KNOT_LOG_INFO, "clock: nothing stored, 1970 until a server answers");
    }

    g_clock_persisted_at = knot_time_mono_ms();

    /* Both are needed before an address can exist, and a failure here is silent
     * later on: the station would connect, no event would ever arrive, and the
     * board would say "connecting" forever. */
    if (esp_netif_init() != ESP_OK)
        return -1;

    if (esp_event_loop_create_default() != ESP_OK)
        return -1;

    /* The volume is mounted here rather than on first use: a board whose own
     * flash will not mount cannot run a turn, and finding that out at boot is
     * cheaper than finding it out mid-request. */
    if (!knot_store_open())
        return -1;

    knot_delay_ms(KNOT_BOARD_SD_SETTLE_MS);

    if (!knot_sd_mount()) {
        /* The card carries voice, the inbox, the session scratch and the archive a
         * sealed session writes its turns into. The journal, the prompt and the
         * skills are on the board's own flash, and a turn is built from those - so
         * a board with no card is one with less to offer, not one that cannot
         * answer. It says which, because a silent panel reads as a dead board. */
        knot_log(KNOT_LOG_WARN,
                 "sd: no card; voice, inbox and the band archive are off, turns still run");
    }

    knot_board_heap_stage("volume");

    /* Last, and deliberately: everything above this line was logged before there
     * was a file to put it in, and the recorder's opening flush is what turns
     * that ring into the start of the boot's account. */
    knot_bootlog_open();

    knot_board_heap_stage("bootlog");

    return 0;
}

/* A station that could not be started has to say so: nothing later in the boot
 * reports it, and "why is there no Wi-Fi" is otherwise a question answered by
 * reading the code. */
static int no_station(void)
{
    knot_log(KNOT_LOG_ERROR, "wifi: the station did not start");
    return -1;
}

int knot_board_join(const char *ssid, const char *pass)
{
    if (!g_netif_up) {
        if (esp_netif_create_default_wifi_sta() == NULL)
            return no_station();

        wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();

        if (esp_wifi_init(&init) != ESP_OK)
            return no_station();

        /* One copy of the credentials, and it is ours. Left at the default, the
         * driver keeps a second copy in its own NVS namespace that no setting
         * reads and no reset clears: two answers to "which network is this
         * board on", and the older one wins after a rollback. */
        esp_wifi_set_storage(WIFI_STORAGE_RAM);

        if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK)
            return no_station();
        if (esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_net, NULL) != ESP_OK)
            return no_station();
        if (esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_net, NULL) != ESP_OK)
            return no_station();

        g_netif_up = true;
    }

    /* The poll runs every ten milliseconds on the loop task, so the station is
     * published only once it can be connected to: a `g_wanted` set before
     * `esp_wifi_start` lets the loop call `connect` on a stopped driver. */
    g_up = false;
    g_reason = 0;
    g_backoff_ms = RETRY_MIN_MS;

    /* A leave left over from the previous call is not this call's: whatever the
     * old station was asked to do, the sweep below starts a fresh pass. */
    g_leave_expected = false;

    g_candidates = (uint8_t)candidate_count();
    g_untried = g_candidates;

    /* Nothing provisioned and nothing remembered: there is no network to join,
     * which is news at boot and not news when a person has just cleared both. */
    if (g_candidates == 0) {
        g_wanted = false;
        return -1;
    }

    /* The sweep starts at the front of the list, which is the network that
     * answered last - the one most likely to answer again. A pair a person has
     * just written is the exception, because it says which network is wanted
     * now: it is taken out of its place at the end of the list and tried here. */
    g_attempt = 0;

    if (ssid && ssid[0]) {
        knot_cred_t typed;

        memset(&typed, 0, sizeof typed);
        snprintf(typed.ssid, sizeof typed.ssid, "%s", ssid);
        snprintf(typed.pass, sizeof typed.pass, "%s", pass ? pass : "");

        g_attempt = (unsigned)index_of(&typed);
    }

    /* The credential goes in before the start, because the driver reads it then:
     * a start on an empty config is an attempt with no network name. */
    if (!apply_candidate(g_attempt))
        return no_station();

    /* Started once, and only after the credentials are in: the driver reads the
     * config when it starts, so a start on an empty one is an attempt with no
     * network name. A credential written while the board runs comes back through
     * here with the driver already up, and a second start is an error the driver
     * reports although the station is running.
     *
     * Whether the start is this call's decides what may follow it: a start
     * taken here has not reported itself yet, and the event that arrives on
     * the other task can land before the line below - which is how a connect
     * used to go out before the radio had settled. */
    bool started_here = false;

    if (!g_started) {
        if (esp_wifi_start() != ESP_OK)
            return no_station();
        g_started = true;
        started_here = true;
    }

    g_wanted = true;

    /* The first attempt goes out from the poll, once the radio has reported
     * itself started. `esp_wifi_start` above only asked for the start, and a
     * connect issued before the station is up is refused by the access point;
     * a station that was already running needs nothing to be ready, so its
     * attempt is taken here.
     *
     * A station that already holds an association leaves first, and the leave is
     * asynchronous: `esp_wifi_disconnect` returns before the radio is off the
     * AP, so a connect issued right after it races the leave and is undone by
     * it - the driver reaches "assoc -> run" and is then torn down by the older
     * request. `begin_attempt` marks the attempt as in flight instead, and the
     * DISCONNECTED that the leave raises is the only place a new attempt may
     * start from. */
    g_retry_at = knot_time_mono_ms() + g_backoff_ms;

    if (!started_here && g_radio_up && !begin_attempt())
        g_retry_at = knot_time_mono_ms() + RETRY_REFUSED_MS;

    return 0;
}

void knot_board_leave(void)
{
    g_wanted = false;
    g_up = false;
    g_ip[0] = '\0';

    /* Asked for, so the disconnect it raises is not counted as a candidate that
     * failed - and only raised when there is something to disconnect: the driver
     * sends no event for a station that is already down, and a flag nobody
     * answers would make the next real failure look deliberate. */
    if (g_netif_up && (g_assoc || g_up)) {
        g_leave_expected = true;
        esp_wifi_disconnect();
    }
}

bool knot_board_net_up(void)
{
    return g_up;
}

bool knot_board_station_holding(void)
{
    /* An address, a link waiting for DHCP, or a connect the driver has not
     * answered yet: the radio is in the middle of something a beacon would
     * interrupt. */
    if (g_up || g_assoc || g_trying)
        return true;

    /* Left, or never started. There is no sweep to wait out. */
    if (!g_wanted)
        return false;

    /* The first attempt has not reported. A beacon that is merely slow is
     * still this pass's to hear. */
    if (g_reason == 0)
        return true;

    return g_untried > 0;
}

int knot_board_sta_prepare(void)
{
    /* The same bring-up a join does, and then a start, without an
     * association. A scan needs the driver running; it does not need a
     * network name, and a name handed to it here would move the channel
     * under the access point this call exists to precede. */
    if (!g_netif_up) {
        if (esp_netif_create_default_wifi_sta() == NULL)
            return -1;

        wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();

        if (esp_wifi_init(&init) != ESP_OK)
            return -1;

        esp_wifi_set_storage(WIFI_STORAGE_RAM);

        if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK)
            return -1;
        if (esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_net, NULL) != ESP_OK)
            return -1;
        if (esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_net, NULL) != ESP_OK)
            return -1;

        g_netif_up = true;
    }

    if (!g_started) {
        if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK)
            return -1;
        if (esp_wifi_start() != ESP_OK)
            return -1;
        g_started = true;
    }

    /* `esp_wifi_start` returns when the start is asked for. A scan issued
     * before STA_START is refused, so this waits the event out — the same
     * second a join already spends before its first auth frame. */
    for (int i = 0; i < 20 && !g_radio_up; i++)
        knot_delay_ms(50);

    return g_radio_up ? 0 : -1;
}

bool knot_board_station_info(char *ssid, size_t ssid_cap,
                             char *ip, size_t ip_cap)
{
    if (!g_up)
        return false;

    if (ssid && ssid_cap)
        snprintf(ssid, ssid_cap, "%s", g_cand_ssid);
    if (ip && ip_cap)
        snprintf(ip, ip_cap, "%s", g_ip);

    return true;
}

#if CONFIG_KNOT_WIFI_AP
/* What a phone will actually join, asked once the access point is started.
 * Bandwidth and protocol are taken then. A 40 MHz beacon on channel 1, or a
 * beacon that only speaks 802.11n, is a name some phones list and then
 * refuse. Modem sleep does the same by delivering the beacon late: the
 * hotspot stays awake for the session, and the station that follows keeps
 * that, because a sleeping radio is also a radio that misses a page. */
static void ap_air(void)
{
    esp_err_t err;

    err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (err != ESP_OK)
        knot_log(KNOT_LOG_WARN, "setup: power save stayed on (%s)",
                 esp_err_to_name(err));

    err = esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW_HT20);
    if (err != ESP_OK)
        knot_log(KNOT_LOG_WARN, "setup: 20 MHz refused (%s)", esp_err_to_name(err));

    err = esp_wifi_set_protocol(WIFI_IF_AP,
                                WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G |
                                WIFI_PROTOCOL_11N);
    if (err != ESP_OK)
        knot_log(KNOT_LOG_WARN, "setup: 802.11b/g/n refused (%s)",
                 esp_err_to_name(err));
}

int knot_board_ap_open(const char *ssid, const char *pass, char *why, size_t cap)
{
    if (g_ap_up)
        return 0;

    if (!ssid || !ssid[0]) {
        snprintf(why, cap, "no name for the access point");
        return -1;
    }

    /* The station's own bring-up is the same one a join does. A board with no
     * credentials has never started the driver, and the access point needs it
     * too; the call is allowed to fail after the init (there is nothing to
     * join), because what matters here is the netif and the handlers. */
    if (!g_netif_up) {
        (void)knot_board_join(NULL, NULL);

        if (!g_netif_up) {
            snprintf(why, cap, "the radio would not initialise");
            return -1;
        }
    }

    g_wanted = false;
    g_up = false;
    g_ip[0] = '\0';

    /* The station is taken down, not merely paused. A station sweeping a
     * network that is not there moves the AP's channel and drops the person
     * configuring it; the AP is the only interface this session has. */
    if (g_started) {
        esp_wifi_stop();
        g_started = false;
    }

    g_radio_up = false;
    g_assoc = false;
    g_trying = false;
    g_leave_expected = false;

    if (!g_ap_netif) {
        g_ap_netif = esp_netif_create_default_wifi_ap();

        if (!g_ap_netif) {
            snprintf(why, cap, "no netif for the access point");
            return -1;
        }
    }

    /* Move the AP off the default 192.168.4.0/24 before the DHCP server starts
     * on AP_START, which derives its pool from this address. The DNS handed to
     * the phone must be this board too, or the captive page is looked up on the
     * gateway. */
    {
        esp_netif_ip_info_t ap_ip = {0};

        ap_ip.ip.addr = esp_ip4addr_aton(AP_IP_ADDR);
        ap_ip.gw = ap_ip.ip;
        ap_ip.netmask.addr = esp_ip4addr_aton(AP_NETMASK);

        /* The DHCP server owns the address while it runs; a netif with a
         * running server refuses a new IP. Stop it, move the netif, set the
         * DNS the phone will be handed, and let the AP_START path start the
         * server on the new subnet. */
        (void)esp_netif_dhcps_stop(g_ap_netif);

        if (esp_netif_set_ip_info(g_ap_netif, &ap_ip) != ESP_OK) {
            snprintf(why, cap, "the access point's address was refused");
            return -1;
        }

        esp_netif_dns_info_t dns = {0};

        dns.ip.type = ESP_IPADDR_TYPE_V4;
        dns.ip.u_addr.ip4.addr = ap_ip.ip.addr;
        (void)esp_netif_set_dns_info(g_ap_netif, ESP_NETIF_DNS_MAIN, &dns);

        /* Before the AP is up this may answer "not started"; the AP_START
         * handler then starts the server from the netif's new ip_info. */
        (void)esp_netif_dhcps_start(g_ap_netif);
    }

    /* APSTA, so a scan and the page's join have a station interface. The
     * station is stopped here and `g_wanted` is false, so nothing associates
     * until the setup loop asks. That join runs in this mode: it moves the
     * channel, and the phone may drop and come back. A retry that was not asked
     * for would do the same under a phone that is only trying to stay on the
     * hotspot, which is the interference the stop above is here to prevent. */
    if (esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK) {
        snprintf(why, cap, "the radio refused AP mode");
        return -1;
    }

    wifi_config_t cfg;

    memset(&cfg, 0, sizeof cfg);
    snprintf((char *)cfg.ap.ssid, sizeof cfg.ap.ssid, "%s", ssid);
    cfg.ap.ssid_len = (uint8_t)strlen((const char *)cfg.ap.ssid);
    cfg.ap.channel = 1;
    cfg.ap.max_connection = 4;
    cfg.ap.beacon_interval = 100;
    cfg.ap.authmode = WIFI_AUTH_OPEN;
    if (pass && pass[0]) {
        snprintf((char *)cfg.ap.password, sizeof cfg.ap.password, "%s", pass);
        cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    }

    if (esp_wifi_set_config(WIFI_IF_AP, &cfg) != ESP_OK) {
        snprintf(why, cap, "the radio refused the access point's config");
        esp_wifi_set_mode(WIFI_MODE_STA);
        return -1;
    }

    if (esp_wifi_start() != ESP_OK) {
        snprintf(why, cap, "the access point would not start");
        esp_wifi_set_mode(WIFI_MODE_STA);
        return -1;
    }

    ap_air();

    g_started = true;

    snprintf(g_ap_ssid, sizeof g_ap_ssid, "%s", ssid);
    snprintf(g_ap_pass, sizeof g_ap_pass, "%s", pass ? pass : "");
    snprintf(g_ap_ip, sizeof g_ap_ip, "%s", AP_IP_ADDR);

    /* The address set above; reading it back makes the page's address a
     * measurement rather than a hope. A start that has not assigned it yet
     * keeps that address, which is what the DHCP server will hand out. */
    esp_netif_ip_info_t ip;

    if (esp_netif_get_ip_info(g_ap_netif, &ip) == ESP_OK && ip.ip.addr)
        snprintf(g_ap_ip, sizeof g_ap_ip, IPSTR, IP2STR(&ip.ip));

    g_ap_up = true;
    return 0;
}

void knot_board_ap_close(void)
{
    if (!g_ap_up)
        return;

    g_ap_up = false;

    /* A station that already has an address is not taken down with the AP: the
     * mode change drops the soft-AP and leaves the station interface, which is
     * the link the board needs. A station that is not up is stopped outright;
     * the caller's next `knot_board_join` starts it again. */
    const bool station_up = g_up;

    if (g_started) {
        if (station_up) {
            esp_wifi_set_mode(WIFI_MODE_STA);
        } else {
            esp_wifi_stop();
            g_started = false;
            g_radio_up = false;
            g_assoc = false;
            g_trying = false;
            esp_wifi_set_mode(WIFI_MODE_STA);
        }
    }

    if (!station_up) {
        g_wanted = false;
        g_up = false;
        g_ip[0] = '\0';
    }
}

bool knot_board_ap_active(void)
{
    return g_ap_up;
}

bool knot_board_ap_info(char *ssid, size_t ssid_cap,
                        char *pass, size_t pass_cap,
                        char *ip, size_t ip_cap)
{
    if (!g_ap_up)
        return false;

    if (ssid && ssid_cap)
        snprintf(ssid, ssid_cap, "%s", g_ap_ssid);
    if (pass && pass_cap)
        snprintf(pass, pass_cap, "%s", g_ap_pass);
    if (ip && ip_cap)
        snprintf(ip, ip_cap, "%s", g_ap_ip);

    return true;
}
#endif /* CONFIG_KNOT_WIFI_AP */

/* What the radio can hear, asked for by hand: "no such AP" names a symptom, and
 * this is the measurement behind it. A blocking scan costs a couple of seconds
 * and drops the station while it runs, which is why it is a question and not a
 * number the screen reads every frame.
 *
 * The driver answers strongest first, so a list shorter than the air holds is
 * a list with the weakest networks cut off - and the one being asked about is
 * often the one that is far away. Thirty-two is the driver's own ceiling; the
 * buffer is static because two kilobytes of records on the loop's stack would
 * be two kilobytes it does not have. */
#define SCAN_MAX 32

/* What a scan found, and how much of it fitted. */
typedef struct {
    wifi_ap_record_t aps[SCAN_MAX];
    uint16_t listed;      /* records in `aps`, strongest first */
    uint16_t air_total;   /* every network the radio heard, listed or not */
} scan_result_t;

static scan_result_t g_scan;

static const char *auth_text(wifi_auth_mode_t mode)
{
    switch (mode) {
    case WIFI_AUTH_OPEN:           return "open";
    case WIFI_AUTH_WEP:            return "wep";
    case WIFI_AUTH_WPA_PSK:        return "wpa";
    case WIFI_AUTH_WPA2_PSK:       return "wpa2";
    case WIFI_AUTH_WPA_WPA2_PSK:   return "wpa/wpa2";
    case WIFI_AUTH_WPA3_PSK:       return "wpa3";
    case WIFI_AUTH_WPA2_WPA3_PSK:  return "wpa2/3";
    default:                       return "other";
    }
}

static void scan_text(char *out, size_t cap)
{
    size_t at = 0;

    /* A scan is the one status that costs seconds, so it refuses while a turn
     * owns the radio rather than stalling one. */
    if (knot_state() != KNOT_STATE_IDLE) {
        snprintf(out, cap, "busy: a turn is open");
        return;
    }

    /* A scan needs the radio: an attempt in flight is refused, so the retry is
     * pushed out of the way and the station dropped for the duration. It rejoins
     * on the next poll, because a disconnect is already the event the retry
     * policy is built on. */
    bool was_trying = g_wanted && !g_up;

    g_retry_at = knot_time_mono_ms() + RETRY_MAX_MS;
    if (g_wanted)
        esp_wifi_disconnect();

    /* Hidden networks included: a board told to join a name that is not
     * broadcast has to be able to see it, or the only answer it can give is
     * "no such AP" about a network that is right there. */
    wifi_scan_config_t cfg = { .show_hidden = true };
    esp_err_t rc = esp_wifi_scan_start(&cfg, true);

    if (rc != ESP_OK) {
        snprintf(out, cap, "scan refused: %s", esp_err_to_name(rc));
        if (was_trying)
            g_retry_at = knot_time_mono_ms();
        return;
    }

    uint16_t listed = SCAN_MAX;
    rc = esp_wifi_scan_get_ap_records(&listed, g_scan.aps);

    if (was_trying)
        g_retry_at = knot_time_mono_ms();

    if (rc != ESP_OK) {
        snprintf(out, cap, "scan unreadable: %s", esp_err_to_name(rc));
        return;
    }

    /* The total the radio heard, not the number that fitted: a list that stops
     * at the buffer and does not say so reads as a complete list. */
    g_scan.listed = listed;
    g_scan.air_total = listed;
    esp_wifi_scan_get_ap_num(&g_scan.air_total);

    if (listed == 0) {
        snprintf(out, cap, "nothing in range");
        return;
    }

    uint16_t printed = 0;

    for (; printed < listed && at + 40 < cap; printed++) {
        at += (size_t)snprintf(out + at, cap - at, "%sch %u %d %s %s",
                               printed ? "\n" : "",
                               (unsigned)g_scan.aps[printed].primary,
                               (int)g_scan.aps[printed].rssi,
                               auth_text(g_scan.aps[printed].authmode),
                               (const char *)g_scan.aps[printed].ssid);
    }

    /* Whatever did not fit, for either reason: the driver's ceiling or the
     * length of the answer. A short list that does not admit to being short
     * reads as "this network is not there". */
    if (g_scan.air_total > printed && at + 40 < cap)
        snprintf(out + at, cap - at, "\nand %u more, unlisted",
                 (unsigned)(g_scan.air_total - printed));
}

/* Three echoes, each allowed a second. The gap is shorter than the timeout:
 * a reply already took its own time, and another quiet second between them
 * would only keep the loop out of a turn. */
#define PING_COUNT       3u
#define PING_TIMEOUT_MS  1000u
#define PING_INTERVAL_MS 200u

/* The session's task frees itself after `on_ping_end`. These are the only
 * numbers that outlive that, and the ping task is the only writer. */
static struct {
    SemaphoreHandle_t done;
    volatile uint32_t replies;
    volatile uint32_t sum_ms;
} g_ping;

static void ping_reply(esp_ping_handle_t hdl, void *args)
{
    uint32_t elapsed = 0;

    (void)args;
    if (esp_ping_get_profile(hdl, ESP_PING_PROF_TIMEGAP, &elapsed, sizeof elapsed) == ESP_OK)
        g_ping.sum_ms += elapsed;
    g_ping.replies++;
}

static void ping_finished(esp_ping_handle_t hdl, void *args)
{
    (void)args;
    /* Clearing the flag is what lets the task free the session. Doing it
     * again from the waiter would write a struct that task is about to free. */
    esp_ping_delete_session(hdl);
    xSemaphoreGive(g_ping.done);
}

/* The station's gateway, not a name the caller chose. A reading has no
 * argument, and the address that says whether packets leave is the one the
 * association just installed. */
static bool gateway(esp_ip4_addr_t *gw)
{
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;

    if (!netif || esp_netif_get_ip_info(netif, &info) != ESP_OK || info.gw.addr == 0)
        return false;
    *gw = info.gw;
    return true;
}

static void ping_text(char *out, size_t cap)
{
    esp_ip4_addr_t gw;
    char host[16];
    ip_addr_t target;
    esp_ping_config_t cfg;
    esp_ping_callbacks_t cbs;
    esp_ping_handle_t hdl = NULL;
    esp_err_t rc;
    uint32_t replies;
    uint32_t mean;
    TickType_t wait;

    /* Same refusal as a scan: both stall the loop for seconds, and a turn
     * that is open is the thing a person is waiting on. */
    if (knot_state() != KNOT_STATE_IDLE) {
        snprintf(out, cap, "busy: a turn is open");
        return;
    }
    if (!g_up) {
        snprintf(out, cap, "no address");
        return;
    }
    if (!gateway(&gw)) {
        snprintf(out, cap, "no gateway");
        return;
    }

    esp_ip4addr_ntoa(&gw, host, sizeof host);

    if (!g_ping.done)
        g_ping.done = xSemaphoreCreateBinary();
    if (!g_ping.done) {
        snprintf(out, cap, "ping refused: no room");
        return;
    }
    xSemaphoreTake(g_ping.done, 0);
    g_ping.replies = 0;
    g_ping.sum_ms = 0;

    memset(&target, 0, sizeof target);
    ip_addr_set_ip4_u32_val(target, gw.addr);

    cfg = (esp_ping_config_t)ESP_PING_DEFAULT_CONFIG();
    cfg.count = PING_COUNT;
    cfg.interval_ms = PING_INTERVAL_MS;
    cfg.timeout_ms = PING_TIMEOUT_MS;
    cfg.target_addr = target;
    /* Under the loop, so a reply cannot preempt the task that is waiting
     * for the session to finish. */
    cfg.task_prio = 1;

    memset(&cbs, 0, sizeof cbs);
    cbs.on_ping_success = ping_reply;
    cbs.on_ping_end = ping_finished;

    rc = esp_ping_new_session(&cfg, &cbs, &hdl);
    if (rc == ESP_OK)
        rc = esp_ping_start(hdl);
    if (rc != ESP_OK) {
        if (hdl)
            esp_ping_delete_session(hdl);
        snprintf(out, cap, "ping refused: %s", esp_err_to_name(rc));
        return;
    }

    /* Longer than three timed-out echoes. A session that has not ended by
     * then is stuck, and stopping it is what lets its task free itself. */
    wait = pdMS_TO_TICKS(PING_COUNT * PING_TIMEOUT_MS + 1000u);
    if (xSemaphoreTake(g_ping.done, wait) != pdTRUE) {
        esp_ping_stop(hdl);
        esp_ping_delete_session(hdl);
    }

    replies = g_ping.replies;
    if (replies == 0) {
        snprintf(out, cap, "%s: 0/%u, no reply", host, (unsigned)PING_COUNT);
        return;
    }

    mean = (g_ping.sum_ms + replies / 2u) / replies;
    snprintf(out, cap, "%s: %u/%u, %u ms", host, (unsigned)replies,
             (unsigned)PING_COUNT, (unsigned)mean);
}

/* The console's `log.level` is a knot level; the mapping to the platform's own
 * levels belongs here, where the platform's names exist, not in the app. */
void knot_board_set_log_level(int level)
{
    esp_log_level_t mapped = ESP_LOG_DEBUG;

    switch (level) {
    case KNOT_LOG_ERROR: mapped = ESP_LOG_ERROR; break;
    case KNOT_LOG_WARN:  mapped = ESP_LOG_WARN;  break;
    case KNOT_LOG_INFO:  mapped = ESP_LOG_INFO;  break;
    default:             break;
    }

    esp_log_level_set("knot", mapped);
}

/* Why the chip last started. A board with no shell that restarts on its own
 * leaves one question behind, and this is the only place it can be answered:
 * a brownout, a panic and a watchdog all look like the same reboot from the
 * outside, and each one has a different cause to look for. Reliable for exactly
 * those: they keep the RTC domain, while an EN-pin reset - the flasher - clears
 * it and reads back as a power-on, which is not a fact to build a policy on. */
static const char *reset_text(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON:  return "power-on";
    case ESP_RST_EXT:      return "reset pin";
    case ESP_RST_SW:       return "software";
    case ESP_RST_PANIC:    return "panic";
    case ESP_RST_INT_WDT:  return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT:      return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO:     return "sdio";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    case ESP_RST_USB:      return "usb";
    default:               return "unknown";
    }
}

const char *knot_board_reset_text(void)
{
    return reset_text(esp_reset_reason());
}

/* One function per reading. They are separate rather than one chain because a
 * reading is not a value on a stack: the radio and the heap answer at the moment
 * they are asked, and two of these rows (a scan, a card walk) cost real time.
 * Adding a reading is one function and one line in the table below. */
static bool row_clock_status(char *out, size_t cap)
{
    /* Whether the clock can judge a certificate - not what it reads. The hour is
     * the prompt's business, and a second copy of the date arithmetic here would
     * be a second place to get it wrong. A kept hour is distinguished from a
     * corrected one because they answer different questions: a board that has
     * been up for weeks without a server agreeing is a board whose drift is
     * unknown, and that is worth seeing before a certificate fails. */
    int64_t epoch;

    if (!knot_time_epoch(&epoch))
        snprintf(out, cap, "no fix");
    else
        snprintf(out, cap, "%s, %u s of running",
                 g_clock_fixed ? "fixed" : "kept", (unsigned)knot_clock_ran_s());

    return true;
}

static bool row_window(char *out, size_t cap)
{
    /* The window as the next prompt sees it. Two counts, because one cannot tell
     * a budget that is spent from an index that is full: a spent budget holds
     * few turns and has folded many, which is the same shape a window cut short
     * would have. */
    snprintf(out, cap, "%u turns, %u folded, %u B budget",
             (unsigned)knot_window_turns(),
             (unsigned)knot_window_covered(),
             (unsigned)knot_prompt_budget());
    return true;
}

/* Why the walk stopped, in a word, because "found nothing" is three facts and
 * they call for three different fixes. */
static const char *stop_word(uint8_t stop)
{
    switch (stop) {
    case KNOT_MEM_STOP_SCAN:
        return "scan";
    case KNOT_MEM_STOP_TIME:
        return "time";
    default:
        return "end";
    }
}

static bool row_memory_seen(char *out, size_t cap)
{
    /* What the last lookup cost. A question that matched nothing and a scan
     * stopped short of the range are different failures, and neither is visible
     * in the prompt that came out of them. Time is here because the walk runs
     * inside assembly: it is the number a `memory.scan` is chosen against. */
    knot_mem_cost_t c = { 0 };

    knot_memory_seen(&c);
    snprintf(out, cap,
             "%u of %u spliced over %u turns, %u entries in %u records, %u B, "
             "%u ms (%u in the volume), budget %u ms, stopped on %s",
             (unsigned)c.spliced, (unsigned)c.hits, (unsigned)c.turns,
             (unsigned)c.walked, (unsigned)c.records, (unsigned)c.read,
             (unsigned)c.ms, (unsigned)c.vol_ms, (unsigned)c.budget_ms,
             stop_word(c.stop));
    return true;
}

/* What the volume itself says the journal holds. The journal's counter reports
 * what it wrote; this reports what a reset would find, and it is read from the
 * directory entry rather than from an open handle because a handle answers from
 * the same cache the writer filled - it would agree with the counter no matter
 * what the medium had been told. */
static long journal_on_volume(void)
{
    return knot_file_committed(knot_store_journal_name());
}

static bool row_memory_journal(char *out, size_t cap)
{
    /* The journal's own fill, which the filesystem's free-space figure cannot
     * express: a board that is refusing records still has megabytes free in a
     * volume it is not managing to write to. */
    uint32_t used = 0, total = 0;
    bool refused = false;
    long volume;

    if (!knot_memory_journal(&used, &total, &refused)) {
        snprintf(out, cap, "no journal");
        return true;
    }

    if (refused) {
        snprintf(out, cap, "%u of %u bytes, refusing: turns are answered and "
                 "not kept", (unsigned)used, (unsigned)total);
        return true;
    }

    volume = journal_on_volume();

    if (volume < 0)
        snprintf(out, cap, "%u of %u bytes, keeping, unreadable on the volume",
                 (unsigned)used, (unsigned)total);
    else if ((uint32_t)volume == used)
        snprintf(out, cap, "%u of %u bytes, keeping, all on the volume",
                 (unsigned)used, (unsigned)total);
    else
        snprintf(out, cap, "%u of %u bytes, keeping, only %ld B on the volume: "
                 "a reset takes the rest",
                 (unsigned)used, (unsigned)total, volume);
    return true;
}

static bool row_memory_seed(char *out, size_t cap)
{
    /* The memory as the next prompt sees it: how many bands have been written
     * down, how many of them fit, and whether the newest one is at its cap. A
     * node at its cap is the signal that the band wants to end - the board has
     * as much room for this band as it is going to get, and the way to buy more
     * is a boundary, not a longer summary. */
    knot_seed_state_t m = { 0 };

    knot_memory_seed(&m);

    if (m.nodes == 0) {
        snprintf(out, cap, "nothing written down");
        return true;
    }

    snprintf(out, cap, "%u nodes, %u in view, newest %u B%s, band %lu..%lu",
             (unsigned)m.nodes, (unsigned)m.in_view, (unsigned)m.bytes,
             m.dropped ? " at cap, cut" : " (fits)",
             (unsigned long)m.from, (unsigned long)m.to);
    return true;
}

static bool row_memory_cycle(char *out, size_t cap)
{
    /* The whole loop in the order it runs, so a break in any link is read in the
     * place it broke rather than inferred from three readings that each look
     * fine. */
    knot_memory_cycle(out, cap);
    return true;
}

static bool row_skill_rescan(char *out, size_t cap)
{
    /* A skill directory made while the board runs is invisible until something
     * walks the volume. */
    uint8_t live = knot_skills_rescan();

    snprintf(out, cap, "%u of %u skills", (unsigned)live, (unsigned)KNOT_SKILLS_MAX);
    return true;
}

/* The tree on the volume, completed again on demand: a directory deleted by a
 * tool is restored without a reboot. */
static bool row_card_init(char *out, size_t cap)
{
    if (!knot_store_open()) {
        snprintf(out, cap, "no volume");
        return true;
    }

    knot_card_verdict_t v;
    char text[64];

    knot_card_init(knot_store_root(), &v);
    knot_card_verdict_text(&v, text, sizeof text);
    snprintf(out, cap, "%s", text);
    return true;
}

static bool row_prompt_rescan(char *out, size_t cap){
    /* The derived parts are written when what they should say changes, so a skill
     * added since the boot is not in the next request until something settles the
     * parts again. The three files a person writes are read per request and need
     * no rescan at all. */
    knot_parts_settle();
    (void)knot_prompt_audit();

    knot_prompt_status_format(out, cap);
    return true;
}

static bool row_ram(char *out, size_t cap)
{
    /* The same numbers the resources tool reports, reachable without spending a
     * conversation turn on them. Every one of them is a fact about this boot, so
     * why it started belongs in the same line.
     *
     * Neither the free figure nor the low-water is in KB: this board runs with
     * about 23 KB free and a TLS handshake takes most of it, so the whole
     * question is decided in the last kilobyte - and `0 KB` is what a floor of
     * 61 B and a floor of 1023 B both print as. The stack stays in bytes for the
     * same reason. */
    snprintf(out, cap,
             "heap %u B, low %u B at %s, stack %u B left, up %u s, boot %s",
             (unsigned)esp_get_free_heap_size(),
             (unsigned)esp_get_minimum_free_heap_size(),
             g_heap_low.phase,
             (unsigned)(uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t)),
             (unsigned)(xTaskGetTickCount() * portTICK_PERIOD_MS / 1000u),
             knot_board_reset_text());
    return true;
}

static bool row_wifi_scan(char *out, size_t cap)
{
    scan_text(out, cap);
    return true;
}

static bool row_wifi_ping(char *out, size_t cap)
{
    ping_text(out, cap);
    return true;
}

static bool row_wifi_status(char *out, size_t cap)
{
    if (g_up)
        snprintf(out, cap, "connected:%s", g_ip);
    else if (!g_wanted)
        /* Nothing to try at all is unprovisioned; a board that holds names and
         * is between sweeps is disconnected. The setting alone cannot tell them
         * apart, because a saved network is a provision too. */
        snprintf(out, cap, "%s", candidate_count() == 0 ? "unprovisioned"
                                                       : "disconnected");
    else {
        char why[24];

        snprintf(out, cap, "connecting:%s", why_text(g_reason, why, sizeof why));
    }
    return true;
}

/* The networks the station will try, in the order it will try them, one per
 * line.
 *
 * No password: this is the one place the list is rendered, and a secret that
 * can be read out is not one. */
static bool row_wifi_saved(char *out, size_t cap)
{
    if (knot_cred_text(out, cap) == 0)
        snprintf(out, cap, "(none)");
    return true;
}

/* How to answer each reading. The names themselves live with the settings table,
 * which is what the console consults first: a name listed there and missing here
 * is answered "not available", which is exactly true of this port. */
static const struct {
    const char *key;
    bool (*read)(char *out, size_t cap);
} ROWS[] = {
    { "wifi.status",  row_wifi_status },
    { "wifi.saved",   row_wifi_saved },
    { "wifi.scan",    row_wifi_scan },
    { "wifi.ping",    row_wifi_ping },
    { "clock.status", row_clock_status },
    { "ram.status",   row_ram },
    { "agent.window", row_window },
    { "memory.seen",  row_memory_seen },
    { "memory.seed",  row_memory_seed },
    { "memory.journal", row_memory_journal },
    { "memory.cycle", row_memory_cycle },
    { "skill.rescan", row_skill_rescan },
    { "prompt.rescan", row_prompt_rescan },
    { "card.init", row_card_init },
};

bool knot_board_status(const char *key, char *out, size_t cap)
{
    for (size_t i = 0; i < sizeof ROWS / sizeof ROWS[0]; i++) {
        if (strcmp(key, ROWS[i].key) == 0)
            return ROWS[i].read(out, cap);
    }
    return false;
}
