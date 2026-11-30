#ifndef KNOT_FSTOOL_H
#define KNOT_FSTOOL_H

#include "knot/tool.h"

#include <stdbool.h>
#include <stddef.h>

/* The volume's files, as one tool rather than six. A tool costs its schema on
 * every request, and these six share a path argument and a set of refusals; the
 * `op` word is what tells them apart, and it is a word a model already knows. */
#define KNOT_FS_TOOL_NAME    "fs"
#define KNOT_FS_TOOL_SUMMARY \
    "Files on the volume: ls lists a directory, find walks it, read returns a page " \
    "of a file, write replaces one, append adds to it, rm deletes a file or a tree."

#define KNOT_FS_TOOL_SCHEMA \
    "{\"type\":\"object\",\"properties\":{" \
    "\"op\":{\"type\":\"string\"," \
    "\"enum\":[\"ls\",\"find\",\"read\",\"write\",\"append\",\"rm\"]}," \
    "\"path\":{\"type\":\"string\"}," \
    "\"q\":{\"type\":\"string\",\"description\":\"find: part of a name\"}," \
    "\"text\":{\"type\":\"string\",\"description\":\"write/append: the bytes; one " \
    "call carries about 500 and the refusal names the page\"}," \
    "\"from\":{\"type\":\"integer\",\"description\":\"read: byte to start at\"}," \
    "\"skip\":{\"type\":\"integer\",\"description\":\"ls/find: entries to pass " \
    "over; a full page names its next skip\"}}," \
    "\"required\":[\"op\",\"path\"]}"

/* Room for one answer, terminator included. The core's per-call cap is the same
 * number: a page arrives in one call and is not cut by the layer above it. */
#define KNOT_FS_TEXT_MAX 1024u

/* Answer one request into `out`. Split from the tool entry point so a suite can
 * read the answer without a cable to read it from. */
knot_tool_rc_t knot_fs_run(const char *args, size_t len, char *out, size_t cap,
                           size_t *used);

/* Make every directory a path inside `root` needs. `full` is rewritten in place
 * while the walk runs and left whole on return. False when one could not be
 * made. */
bool knot_fs_make_dirs(const char *root, char *full);

knot_tool_rc_t knot_fs_start(const knot_args_t *args, void *ctx);

#endif
