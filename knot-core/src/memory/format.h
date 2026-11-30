#ifndef KNOT_FORMAT_H
#define KNOT_FORMAT_H

#include <stddef.h>
#include <stdint.h>

#include "knot_internal.h"

/* The journal's own numbers, little-endian and unsigned, and the shape of the
 * index records the writer and the walker have to agree on. Both live here
 * because a record written by one side and read by the other is one format, not
 * two: a field that moves on one side alone is a lookup that silently stops
 * finding anything. */

static inline uint16_t get16(const char *p)
{
    return (uint16_t)((uint8_t)p[0] | ((uint8_t)p[1] << 8));
}

static inline uint32_t get32(const char *p)
{
    return (uint32_t)(uint8_t)p[0] | ((uint32_t)(uint8_t)p[1] << 8)
         | ((uint32_t)(uint8_t)p[2] << 16) | ((uint32_t)(uint8_t)p[3] << 24);
}

static inline void put16(char *p, uint16_t v)
{
    p[0] = (char)(v & 0xFF);
    p[1] = (char)(v >> 8);
}

static inline void put32(char *p, uint32_t v)
{
    put16(p, (uint16_t)(v & 0xFFFF));
    put16(p + 2, (uint16_t)(v >> 16));
}

/* An index record covers the turns since the last one, so a lookup steps over
 * six turns' worth of index in about one sector of card instead of seeking to a
 * record per turn. Each entry names the turn it came from, and the record names
 * the record before it, which is what lets a lookup walk backwards without
 * knowing where the chain started.
 *
 * It starts with the previous record, then how many turns follow; each turn is
 * its offset, its length and its token count; each token is a hash and how many
 * bytes it covers, which is what a match is checked against. */
#define KNOT_INDEX_HEADER 5u
#define KNOT_INDEX_TURN   7u
#define KNOT_INDEX_ENTRY  6u
#define KNOT_INDEX_BATCH  6u

#define KNOT_INDEX_TURN_MAX (KNOT_INDEX_TURN + KNOT_TOKENS_MAX * KNOT_INDEX_ENTRY)
#define KNOT_INDEX_PAYLOAD  (KNOT_INDEX_HEADER + KNOT_INDEX_BATCH * KNOT_INDEX_TURN_MAX)

#endif
