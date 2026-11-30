#ifndef K10_BOARD_SETTINGS_H
#define K10_BOARD_SETTINGS_H

#include <stdint.h>

#include "esp_err.h"
#include "esp_http_server.h"

/* The settings page and its API, registered on whichever server holds port 80:
 * the setup hotspot's while it is up, the station's afterwards. */
esp_err_t k10_settings_register(httpd_handle_t server);

/* The loop's half: write a queued form and leave the verdict for the page. */
void k10_settings_poll(void);

/* The loop's half of the persona save: write `prompt/SOUL.md` and re-audit. */
void k10_prompt_poll(void);

/* The loop task's stack, in bytes, owned by main.c where the task is built.
 * Free is the high-water mark of the deepest turn; total is the size the loop
 * is created with. */
uint32_t k10_loop_stack_free(void);
uint32_t k10_loop_stack_total(void);

#endif
