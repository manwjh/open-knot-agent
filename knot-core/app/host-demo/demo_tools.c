#include "demo_tools.h"

#include "knot/knot.h"
#include "knot/store.h"
#include "knot/tool.h"

#include <stdio.h>
#include <string.h>

/* A synchronous tool: it answers inside start(). */
static knot_tool_rc_t clock_start(const knot_args_t *args, void *ctx)
{
    char text[48];

    (void)args;
    (void)ctx;

    snprintf(text, sizeof text, "uptime %u ms\n", (unsigned)knot_step_count());
    knot_tool_emit(text, strlen(text));
    return KNOT_TOOL_DONE;
}

/* An asynchronous tool: RUNNING for a few steps, then the answer. */
static int g_lookup_steps;

static knot_tool_rc_t lookup_start(const knot_args_t *args, void *ctx)
{
    (void)args;
    (void)ctx;

    g_lookup_steps = 0;
    return KNOT_TOOL_RUNNING;
}

static knot_tool_rc_t lookup_poll(void *ctx)
{
    (void)ctx;

    if (++g_lookup_steps < 4)
        return KNOT_TOOL_RUNNING;

    /* A fresh board has no facts, and saying so is the one answer that can
     * never go stale. */
    const char *answer = "no facts stored yet\n";
    knot_tool_emit(answer, strlen(answer));
    return KNOT_TOOL_DONE;
}

/* The volume a `fs` call writes into, and how much of it is taken. */
static knot_tool_rc_t card_start(const knot_args_t *args, void *ctx)
{
    knot_store_t *card = knot_store_open();
    uint32_t used = 0, total = 0;
    char text[64];

    (void)args;
    (void)ctx;

    if (!card || knot_store_stats(card, &used, &total) != 0)
        return KNOT_TOOL_FAILED;

    snprintf(text, sizeof text, "volume %u/%u bytes\n", (unsigned)used, (unsigned)total);
    knot_tool_emit(text, strlen(text));
    return KNOT_TOOL_DONE;
}

static const knot_tool_t TOOLS[] = {
    {
        .name = "clock",
        .summary = "Current uptime of the board, in milliseconds.",
        .schema = "{\"type\":\"object\",\"properties\":{}}",
        .caps = 0,
        .start = clock_start,
        .poll = NULL,
    },
    {
        .name = "lookup",
        .summary = "Look a topic up in the local fact set.",
        .schema = "{\"type\":\"object\",\"properties\":{\"q\":{\"type\":\"string\"}},"
                  "\"required\":[\"q\"]}",
        .caps = 0,
        .start = lookup_start,
        .poll = lookup_poll,
    },
    {
        .name = "card",
        .summary = "Report how full the volume is.",
        .schema = "{\"type\":\"object\",\"properties\":{}}",
        .caps = KNOT_CAP_CARD,
        .start = card_start,
        .poll = NULL,
    },
};

const knot_tool_t *knot_demo_tools(size_t *count)
{
    if (count)
        *count = sizeof TOOLS / sizeof TOOLS[0];
    return TOOLS;
}
