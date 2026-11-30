#ifndef BOARD_JSON_H
#define BOARD_JSON_H

#include <stddef.h>

/* A JSON string, escaped once, for the two pages this board serves.
 *
 * Two of the board's files write JSON by hand - the settings page's table and
 * the setup hotspot's status - and each grew its own escaper with its own
 * truncation rule. The rules are not interesting enough to have two: a quote in
 * a network name is enough to make a reply unparseable, and a page that cannot
 * parse its own table is a blank form.
 *
 * Nothing here allocates and nothing here knows what HTTP is. */

/* The bytes `s` takes in JSON, quotes included: what a caller reserves before it
 * begins a field it cannot take back. */
size_t k10_json_len(const char *s);

/* Write `s` as a JSON string at `out + at`, quotes included, and return the
 * offset after it. Returns `cap` when the escaped text does not fit, so the
 * caller writes nothing further - the same answer a `snprintf` gives. The caller
 * owns the terminator, because it is usually writing what follows. */
size_t k10_json_at(char *out, size_t cap, size_t at, const char *s);

/* The same at offset 0, NUL-terminated: one field in a buffer of its own, for a
 * caller that interpolates it into a larger format. Returns the length written,
 * not counting the terminator. */
size_t k10_json_field(char *out, size_t cap, const char *s);

#endif
