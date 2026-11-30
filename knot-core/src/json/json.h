#ifndef KNOT_JSON_H
#define KNOT_JSON_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    KNOT_JSON_END,
    KNOT_JSON_OBJECT_BEGIN,
    KNOT_JSON_OBJECT_END,
    KNOT_JSON_ARRAY_BEGIN,
    KNOT_JSON_ARRAY_END,
    KNOT_JSON_KEY,
    KNOT_JSON_STRING,
    KNOT_JSON_NUMBER,
    KNOT_JSON_TRUE,
    KNOT_JSON_FALSE,
    KNOT_JSON_NULL
} knot_json_tok_t;

typedef struct {
    const char *p;
    const char *end;
    const char *tok;
    size_t len;
    knot_json_tok_t cur;
} knot_json_t;

void knot_json_init(knot_json_t *j, const char *buf, size_t len);

knot_json_tok_t knot_json_next(knot_json_t *j);

/* Unescape the current string token. Returns bytes written, truncated at cap. */
size_t knot_json_copy(const knot_json_t *j, char *out, size_t cap);

/* The same, starting `skip` bytes into the decoded text: a string too long for
 * one buffer is unescaped in pieces, and a piece never ends inside a character.
 * Call again with skip + written until it returns 0. */
size_t knot_json_copy_from(const knot_json_t *j, size_t skip, char *out, size_t cap);

/* The same as knot_json_copy, and `cut` says the token did not fit: what was
 * written is a prefix, and a prefix of a JSON object still parses. */
size_t knot_json_copy_checked(const knot_json_t *j, char *out, size_t cap, bool *cut);

bool knot_json_equals(const knot_json_t *j, const char *text);

/* Advance to the value of `key` wherever it appears in the graph. */
bool knot_json_seek(knot_json_t *j, const char *key);

/* Skip the value the cursor points at, including a whole object or array. */
void knot_json_skip(knot_json_t *j);

/* Whether `text` is one complete JSON object and nothing but whitespace after
 * it. A tool call's arguments are an object the model streamed: a connection
 * that died mid-argument leaves a prefix that the lenient reader above would
 * still hand to a tool as if it were the whole request, and running half an
 * object is running a different call. This answers completeness, not schema. */
bool knot_json_object_whole(const char *text, size_t len);

/* The same question about an array, and the same answer: one whole array with
 * whitespace around it and nothing after. A message list a caller built is one
 * array or it is not a request. */
bool knot_json_array_whole(const char *text, size_t len);

#endif
