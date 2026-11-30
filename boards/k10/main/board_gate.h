#ifndef K10_BOARD_GATE_H
#define K10_BOARD_GATE_H

#include <stdbool.h>

#include "esp_http_server.h"

/* The station's access gate: a web client is allowed on the panel once per
 * visit, and the grant lapses after an idle minute so closing the browser ends
 * the visit.
 *
 * `init` registers the panel's allow/deny callbacks once; `arm` turns the gate
 * on when the station server is up and off when the setup hotspot owns port 80
 * (provisioning must not be gated); `poll` runs on the loop and shows, drops or
 * times out the card; `pass` is the one line every HTTP handler calls first -
 * true to proceed, false when a "waiting" page has already been sent and the
 * handler must return ESP_OK. */
void k10_gate_init(void);
void k10_gate_arm(bool on);
void k10_gate_poll(void);
bool k10_gate_pass(httpd_req_t *req);

#endif
