#include <stdio.h>
#include <string.h>

/* Just the string macros; these headers are self-contained enough. */
#include "../src/tools/metatool.h"
#include "../src/canvas/screentool.h"
#include "../src/tools/fstool.h"
#include "../src/tools/voicetool.h"
#include "../src/tools/skilltool.h"
#include "../src/tools/remindtool.h"
#include "../include/knot/vision.h"
#include "../src/tools/contactstool.h"
#include "../src/tools/agentmailtool.h"
#include "../src/tools/stationtool.h"

/* The board's own row, from board_tools.c. */
static const char *board_summary =
    "This device: profile, clock, state, storage, card, resources, sensor, "
    "recall, photos, meetings, reload, seal or usb.";
static const char *board_schema =
    "{\"type\":\"object\",\"properties\":{\"op\":{\"type\":\"string\","
    "\"enum\":[\"profile\",\"clock\",\"state\",\"storage\",\"card\","
    "\"resources\",\"sensor\",\"recall\",\"photos\",\"meetings\",\"reload\","
    "\"seal\",\"usb\"]},\"q\":{\"type\":\"string\"},"
    "\"path\":{\"type\":\"string\"}},\"required\":[\"op\"]}";

static size_t total = 0;

static size_t esc_len(const char *s)
{
    size_t n = strlen(s);
    size_t extra = 0;
    for (const char *p = s; *p; p++)
        if (*p == '"' || *p == '\\')
            extra++;
    return n + extra;
}

static void row(const char *name, const char *summary, const char *schema)
{
    size_t bytes = 73u + esc_len(name) + esc_len(summary) + strlen(schema);
    printf("%-10s name=%zu sum=%zu schema=%zu  => row=%zu\n",
           name, esc_len(name), esc_len(summary), strlen(schema), bytes);
    total += bytes;
}

int main(void)
{
    row("board", board_summary, board_schema);
    row("tool", KNOT_META_TOOL_SUMMARY, KNOT_META_TOOL_SCHEMA);
    row("fs", KNOT_FS_TOOL_SUMMARY, KNOT_FS_TOOL_SCHEMA);
    row("voice", KNOT_VOICE_TOOL_SUMMARY, KNOT_VOICE_TOOL_SCHEMA);
    row("remind", KNOT_REMIND_TOOL_SUMMARY, KNOT_REMIND_TOOL_SCHEMA);
    row("skill", KNOT_SKILL_TOOL_SUMMARY, KNOT_SKILL_TOOL_SCHEMA);
    row("look", KNOT_VISION_TOOL_SUMMARY, KNOT_VISION_TOOL_SCHEMA);
    row("contacts", KNOT_CONTACT_TOOL_SUMMARY, KNOT_CONTACT_TOOL_SCHEMA);
    row("agentmail", KNOT_AGENTMAIL_TOOL_SUMMARY, KNOT_AGENTMAIL_TOOL_SCHEMA);
    row("knot", KNOT_STATION_TOOL_SUMMARY, KNOT_STATION_TOOL_SCHEMA);

    size_t agent = total;

    /* The canvas app's own row: offered on the canvas page, never the agent's. */
    row("screen", KNOT_SCREEN_TOOL_SUMMARY, KNOT_SCREEN_TOOL_SCHEMA);

    printf("----\n");
    printf("agent table (10 rows) = %zu + 2 brackets = %zu\n", agent, agent + 2);
    printf("canvas app (1 row)  = %zu\n", total - agent);
    printf("selection threshold KNOT_TOOLS_OFFER_MAX = 10240\n");
    printf("buffer KNOT_TOOLS_MAX = 12288\n");
    return 0;
}
