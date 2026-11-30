/* BLE provisioning: the provisioning image's one boot, served by Espressif's
 * official `wifi_provisioning` component over BLE (protocomm + GATT). The
 * manager speaks the stock protocomm endpoints every Espressif device speaks,
 * so the official ESP BLE Prov app provisions the board out of the box, and
 * Security 1 (X25519 + AES-CTR + proof of possession) protects the session.
 *
 * The one board-specific piece is the credential bridge: the manager stores the
 * pair in the IDF Wi-Fi NVS namespace, but the agent image reads its own
 * `wifi.ap.*` / `wifi.ssid` keys (WIFI_STORAGE_RAM). On WIFI_PROV_CRED_RECV the
 * pair is also written through `knot_wifi_save`, so the agent boots back with a
 * network it can join.
 *
 * The boot also puts the provisioning QR code on the pairing face: the device
 * name, the per-board proof of possession and the transport, so the app scans
 * the glass instead of a person typing the PoP. */

#include "ble_prov.h"
#include "boot_switch.h"
#include "qr_prov.h"

#include "knot/board.h"
#include "knot/cred.h"
#include "knot/display.h"
#include "knot/log.h"
#include "knot/rtos.h"
#include "knot/settings.h"
#include "knot/view.h"
#include "knot/wifi.h"

#include "wifi_provisioning/manager.h"
#include "wifi_provisioning/scheme_ble.h"

#include "esp_event.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <string.h>

/* The advertised name: the phone's BLE list shows this beside the board. The
 * same word the pairing face prints. */
#define BLE_DEVICE_NAME "knot-k10"

/* Security 1's proof of possession: the password the app proves to open a
 * session, so a stranger standing nearby cannot provision the board. Derived
 * per board from the factory-programmed base MAC, so two boards never share a
 * PoP and the value never lives in the source. It rides in the QR code, so a
 * person never has to read or type it. */
#define POP_CAP 16
static char g_pop[POP_CAP];

/* Derive the board's PoP from its base MAC: twelve hex digits, stable across
 * boots and unique per chip. The MAC is factory-programmed in eFuse, so the
 * same PoP comes back after a wipe or a re-flash. Falls back to a fixed word
 * only if the eFuse read fails, which on a healthy chip it does not. */
static void k10_ble_prov_pop(void)
{
    uint8_t mac[6];

    if (esp_efuse_mac_get_default(mac) != ESP_OK) {
        knot_log(KNOT_LOG_WARN, "prov: base MAC unreadable; fixed PoP");
        snprintf(g_pop, sizeof g_pop, "xknot");
        return;
    }

    snprintf(g_pop, sizeof g_pop, "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    knot_log(KNOT_LOG_INFO, "prov: PoP %s (from base MAC)", g_pop);
}

/* How long the whole boot may sit before it gives up and returns to the agent:
 * a board left advertising with nobody coming back should not stay a board the
 * person cannot reach. */
#define BLE_BOOT_TIMEOUT_MS 600000
#define BLE_POLL_MS         200

/* Set when the provisioning service has stopped after a successful join; the
 * serve loop acts on it. Written by the event handler and read here, so it is
 * a volatile. */
static volatile bool g_done;

/* The QR code the pairing face draws: the payload the official provisioning
 * app scans, and the matrix `k10_qr_build` turns it into. The matrix is static
 * so the face can keep reading it for the whole boot. */
#define QR_MATRIX_MAX (64 * 64)
static uint8_t g_qr_matrix[QR_MATRIX_MAX];

/* Hand the provisioning QR code to the pairing face. The payload is the one
 * JSON the official app reads: the device name, the proof of possession and
 * the transport, so scanning fills the app's fields without a person typing
 * the PoP. */
static void k10_ble_prov_qr(void)
{
    char payload[96];

    snprintf(payload, sizeof payload,
             "{\"ver\":\"v1\",\"name\":\"%s\",\"pop\":\"%s\",\"transport\":\"ble\"}",
             BLE_DEVICE_NAME, g_pop);

    const int side = k10_qr_build(payload, g_qr_matrix, sizeof g_qr_matrix);

    if (side > 0)
        knot_log(KNOT_LOG_INFO, "prov: QR code ready (%dx%d modules)",
                 side, side);
    else
        knot_log(KNOT_LOG_WARN, "prov: QR code would not build");

    knot_view_pairing_qr(side > 0 ? g_qr_matrix : NULL, side);
}

static void prov_event_handler(void *arg, esp_event_base_t base, int32_t id,
                               void *data)
{
    (void)arg;

    if (base != WIFI_PROV_EVENT)
        return;

    switch (id) {
    case WIFI_PROV_START:
        knot_log(KNOT_LOG_INFO, "prov: BLE service up, advertising");
        break;

    case WIFI_PROV_CRED_RECV: {
        /* Bridge the manager's copy into the agent's own store. The manager
         * wrote the IDF Wi-Fi NVS namespace; the agent image reads
         * `wifi.ssid`/`wifi.ap.*`, so without this the board restarts into a
         * network it does not know. */
        const wifi_sta_config_t *sta = (const wifi_sta_config_t *)data;

        if (knot_wifi_save((const char *)sta->ssid,
                           (const char *)sta->password) != 0) {
            knot_log(KNOT_LOG_WARN, "prov: credentials for \"%s\" would not "
                     "bridge", (const char *)sta->ssid);
        } else {
            knot_log(KNOT_LOG_INFO, "prov: credentials for \"%s\" bridged",
                     (const char *)sta->ssid);
        }
        break;
    }

    case WIFI_PROV_CRED_FAIL: {
        const wifi_prov_sta_fail_reason_t *reason =
            (const wifi_prov_sta_fail_reason_t *)data;

        knot_log(KNOT_LOG_WARN, "prov: join failed (%s)",
                 reason && *reason == WIFI_PROV_STA_AUTH_ERROR
                     ? "auth error" : "AP not found");
        break;
    }

    case WIFI_PROV_CRED_SUCCESS:
        /* Do not reset here. The manager auto-stops the service once the
         * credentials join, keeping the session up just long enough for the app
         * to query "Wi-Fi state connected" and finish its handshake. The stop
         * is the clean end; WIFI_PROV_END is the moment to go back. Resetting
         * on SUCCESS would cut the app off mid-handshake and leave a ghost
         * device in its list - the tail this whole dance avoids. */
        knot_log(KNOT_LOG_INFO, "prov: joined");
        break;

    case WIFI_PROV_END:
        /* The service is fully stopped - the manager's own auto-stop after a
         * join. The app has been handed its "connected" answer and the GATT
         * session is closed cleanly, so this is the safe point to return to
         * the agent. */
        knot_log(KNOT_LOG_INFO, "prov: service stopped");
        g_done = true;
        break;

    default:
        break;
    }
}

int k10_ble_prov_open(char *why, size_t cap)
{
    if (why && cap)
        why[0] = '\0';

    /* NVS is the medium the settings and credential stores read, and the Wi-Fi
     * driver's own namespace too. A corrupt volume is erased - a provisioning
     * boot has nothing stored it cannot re-take from the phone. */
    esp_err_t nvs_rc = nvs_flash_init();
    if (nvs_rc == ESP_ERR_NVS_NO_FREE_PAGES ||
        nvs_rc == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_rc = nvs_flash_init();
    }
    if (nvs_rc != ESP_OK && nvs_rc != ESP_ERR_INVALID_STATE) {
        if (why && cap)
            snprintf(why, cap, "ble: nvs would not start: %s",
                     esp_err_to_name(nvs_rc));
        return -1;
    }

    if (knot_settings_open(knot_board_kv()) != 0) {
        if (why && cap)
            snprintf(why, cap, "ble: settings would not open");
        return -1;
    }

    knot_cred_open(knot_board_kv());

    if (esp_netif_init() != ESP_OK) {
        if (why && cap)
            snprintf(why, cap, "ble: netif init failed");
        return -1;
    }

    if (esp_event_loop_create_default() != ESP_OK) {
        if (why && cap)
            snprintf(why, cap, "ble: event loop failed");
        return -1;
    }

    /* The manager drives both interfaces: STA to scan and join, and AP so the
     * driver has a dual-mode netif to hand it. */
    esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_wifi_init(&cfg) != ESP_OK) {
        if (why && cap)
            snprintf(why, cap, "ble: the Wi-Fi radio would not start");
        return -1;
    }

    if (esp_event_handler_register(WIFI_PROV_EVENT, ESP_EVENT_ANY_ID,
                                   prov_event_handler, NULL) != ESP_OK) {
        if (why && cap)
            snprintf(why, cap, "ble: the provision handler would not register");
        return -1;
    }

    wifi_prov_mgr_config_t config = {
        .scheme = wifi_prov_scheme_ble,
        .scheme_event_handler = WIFI_PROV_EVENT_HANDLER_NONE,
    };

    if (wifi_prov_mgr_init(config) != ESP_OK) {
        if (why && cap)
            snprintf(why, cap, "ble: the provisioning manager would not init");
        return -1;
    }

    /* The PoP must exist before either the manager or the QR code reads it. */
    k10_ble_prov_pop();

    esp_err_t rc = wifi_prov_mgr_start_provisioning(
        WIFI_PROV_SECURITY_1, g_pop, BLE_DEVICE_NAME, NULL);

    if (rc != ESP_OK) {
        if (why && cap)
            snprintf(why, cap, "ble: provisioning would not start: %s",
                     esp_err_to_name(rc));
        return -1;
    }

    /* The service is advertising; put the QR code on the glass before the view
     * starts, so the pairing face finds the matrix when it enters. */
    k10_ble_prov_qr();

    return 0;
}

void k10_ble_prov_serve(void)
{
    const int64_t boot_at = esp_timer_get_time();
    const char *how = "timed out";
    bool armed = false;

    while (!g_done &&
           (esp_timer_get_time() - boot_at) / 1000 < BLE_BOOT_TIMEOUT_MS) {
        knot_delay_ms(BLE_POLL_MS);

        /* A or B leaves pairing for the agent. `knot_display_new_press` is the
         * shared rhythm: the keys come up first, so the press that asked for
         * this boot is not read as a fresh ask, and the next press after that
         * is the person's and ends the boot. */
        if (knot_display_new_press(&armed)) {
            how = "a key was pressed";
            break;
        }
    }

    char why[80];

    knot_log(KNOT_LOG_INFO, "prov: %s; restarting into the agent",
             g_done ? "done" : how);

    if (k10_boot_to_agent(why, sizeof why) != 0)
        knot_log(KNOT_LOG_ERROR, "prov: %s", why);

    /* A reset is the only sure way out of a boot whose state is no longer
     * wanted. `k10_system_reset` is `esp_restart`, which resets the radio on
     * the way out so the agent's Wi-Fi comes up clean. */
    k10_system_reset();
}
