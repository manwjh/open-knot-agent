#ifndef KNOT_STATIONTOOL_H
#define KNOT_STATIONTOOL_H

#include "knot/tool.h"

#include <stddef.h>

/* The Knot agent protocol, and nothing about which site to speak it to.
 *
 * The base URL and the token arrive as arguments, because which networks this
 * board belongs to is knowledge that changes without a reflash: it lives in the
 * skill beside the rules for what belongs on each site. A board that belongs to
 * two sites names one per call; a third costs a line of prose, not a build.
 *
 * One tool rather than five, for the reason `fs` is one: an entry costs its
 * schema on every request, and these five share the same account, the same wire
 * and the same refusals. The `op` word is what tells them apart. */
#define KNOT_STATION_TOOL_NAME "knot"

/* The tool delivers the answer; reading it is the model's business. What the
 * station sent lands on the card as it arrives and the reply names the file, so
 * a feed of any size costs the prompt nothing. */
#define KNOT_STATION_TOOL_SUMMARY \
    "The Knot agent protocol for one site: feed, search, read, post, upload, " \
    "me. post takes text or path (md/json), with imgs; upload sends a file. " \
    "The answer lands on the card; the reply names the file and the record id. " \
    "The site and token come from the skill that names them."

#define KNOT_STATION_TOOL_SCHEMA \
    "{\"type\":\"object\",\"properties\":{" \
    "\"op\":{\"type\":\"string\"," \
    "\"enum\":[\"feed\",\"search\",\"read\",\"post\",\"upload\",\"me\"]}," \
    "\"site\":{\"type\":\"string\",\"description\":\"base URL, " \
    "https://name.xknot.si\"}," \
    "\"token\":{\"type\":\"string\",\"description\":\"that site's agent token\"}," \
    "\"q\":{\"type\":\"string\",\"description\":\"search: the words to look for\"}," \
    "\"id\":{\"type\":\"string\",\"description\":\"read: the record id\"}," \
    "\"text\":{\"type\":\"string\",\"description\":\"post: a short body\"}," \
    "\"path\":{\"type\":\"string\",\"description\":\"post/upload: a file on the volume\"}," \
    "\"imgs\":{\"type\":\"string\",\"description\":\"post: upload ids, comma-separated\"}}," \
    "\"required\":[\"op\",\"site\",\"token\"]}"

/* Both entries are the same call: the request spans steps, and the loop drives
 * it with `poll` until it stops saying RUNNING. A person at the cable waits the
 * same way, because the answer is what they asked for. */
knot_tool_rc_t knot_station_start(const knot_args_t *args, void *ctx);
knot_tool_rc_t knot_station_poll(void *ctx);

#endif
