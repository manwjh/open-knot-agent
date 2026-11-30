#include "demo_tools.h"

#include "knot/knot.h"
#include "knot/rtos.h"
#include "knot/settings.h"
#include "knot/tool.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The demo's medium lives in RAM and nowhere else. A key written to a file the
 * person pointed `KNOT_FILE` at would be a credential this board invented, kept
 * on their disk; these three answer from a constant and forget every write.
 *
 * The one value it holds is a placeholder credential for a transport that is a
 * fixture, so it is never sent anywhere - but it has to be there, because the
 * loop refuses a turn while `llm.key` is empty, and that refusal is the first
 * thing a real board says after a factory reset. */
static int demo_get(const char *key, char *buf, size_t cap)
{
    static const char PLACEHOLDER[] = "demo";
    const size_t n = sizeof PLACEHOLDER - 1u;

    if (strcmp(key, "llm.key") != 0 || n + 1u > cap)
        return 0;

    memcpy(buf, PLACEHOLDER, n + 1u);
    return (int)n;
}

static int demo_set(const char *key, const char *value)
{
    (void)key;
    (void)value;
    return 0;
}

static int demo_erase(const char *key)
{
    (void)key;
    return 0;
}

static const knot_kv_t DEMO_KV = { demo_get, demo_set, demo_erase };

int main(void)
{
    size_t count;
    const knot_tool_t *tools = knot_demo_tools(&count);
    knot_tools_register(tools, count);
    knot_tools_register_shared();

    /* Settings before the core, the order every board uses: the turn is refused
     * before its prompt is built when the board knows it cannot send it. */
    if (knot_settings_open(&DEMO_KV) != 0) {
        fprintf(stderr, "settings failed\n");
        return 1;
    }

    knot_cfg_t cfg;
    knot_settings_cfg(&cfg);
    cfg.url = "http://fixture.invalid/v1/chat/completions";
    cfg.model = "fixture";

    if (knot_init(&cfg) != 0) {
        fprintf(stderr, "knot_init failed\n");
        return 1;
    }

    const char *limit = getenv("KNOT_STEPS");
    unsigned long left = limit ? strtoul(limit, NULL, 10) : 0;

    while (left == 0 || knot_step_count() < left) {
        knot_step();
        knot_delay_ms(10);
    }
    return 0;
}
