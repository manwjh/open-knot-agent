#ifndef KNOT_CONTACTSTOOL_H
#define KNOT_CONTACTSTOOL_H

#include "knot/tool.h"

/* The board's address book, as one tool rather than five for the reason `fs` is
 * one: an entry costs its schema on every request, and these share one file and
 * one set of refusals. A contact is a name, a type and an address, kept as one
 * JSON object per line in `contacts/contacts.jsonl` on the card. The type is
 * what decides how mail to that person is written - the contacts skill carries
 * the rules for each one. */
#define KNOT_CONTACT_TOOL_NAME "contacts"
#define KNOT_CONTACT_TOOL_SUMMARY \
    "The board's address book on the card: op=add puts a person in, get reads " \
    "one back by name or address, find searches a part of a name or address, " \
    "list names them (optionally one type), rm removes one. A contact has a " \
    "name, a type (owner/friend/colleague/customer/other) and an email; the " \
    "type decides how mail to them is written."

#define KNOT_CONTACT_TOOL_SCHEMA \
    "{\"type\":\"object\",\"properties\":{" \
    "\"op\":{\"type\":\"string\",\"enum\":[\"add\",\"get\",\"find\",\"list\",\"rm\"]}," \
    "\"name\":{\"type\":\"string\",\"description\":\"add/get/rm: the person's name\"}," \
    "\"type\":{\"type\":\"string\",\"enum\":[\"owner\",\"friend\",\"colleague\"," \
    "\"customer\",\"other\"],\"description\":\"add: who they are; empty means other\"}," \
    "\"email\":{\"type\":\"string\",\"description\":\"add/get/rm: their address\"}," \
    "\"phone\":{\"type\":\"string\",\"description\":\"add: optional\"}," \
    "\"company\":{\"type\":\"string\",\"description\":\"add: optional\"}," \
    "\"notes\":{\"type\":\"string\",\"description\":\"add: optional\"}," \
    "\"q\":{\"type\":\"string\",\"description\":\"find: part of a name or address; " \
    "list: a type to keep only that type\"}," \
    "\"skip\":{\"type\":\"integer\",\"description\":\"get/find/list: matches to " \
    "pass over; a full page names the next skip\"}}," \
    "\"required\":[\"op\"]}"

/* Answer one request into `out`. Split from the tool entry point so a suite can
 * read the answer without a cable to read it from. */
knot_tool_rc_t knot_contact_run(const char *args, size_t len, char *out,
                                size_t cap, size_t *used);

knot_tool_rc_t knot_contact_start(const knot_args_t *args, void *ctx);

#endif
