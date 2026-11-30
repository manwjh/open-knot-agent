#ifndef KNOT_RECORDS_H
#define KNOT_RECORDS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/store.h"

/* A volume frames every record the same way: type, payload length, CRC of the
 * payload. The frame belongs to the media, not to any one backend, so it sits
 * here and both the file volume and the flash partition use it. */
#define KNOT_REC_HDR 12u

/* The CRC the header carries, accumulated over the payload in order. It is the
 * frame's only arithmetic, so it is declared here rather than beside the core's
 * state: a backend that appends a record is the other caller. */
uint32_t knot_crc32_update(uint32_t crc, const void *data, size_t len);

void knot_rec_pack(uint8_t hdr[KNOT_REC_HDR], uint32_t type, uint32_t len,
                   uint32_t crc);
void knot_rec_unpack(const uint8_t hdr[KNOT_REC_HDR], uint32_t *type,
                     uint32_t *len, uint32_t *crc);

/* How a backend hands its bytes to the walk. `cap` is what the medium can
 * return at `off`, which for a device is its capacity rather than the tail. */
typedef size_t (*knot_rec_read_t)(void *ctx, long off, void *out, size_t cap);

/* Visit every whole record from the start, oldest first, checking each against
 * its checksum. Returns the offset of the first record that does not read
 * whole or does not add up, or -1 when the medium ends on a record boundary. */
long knot_rec_scan(void *ctx, knot_rec_read_t read_at, long cap,
                   knot_store_visit_t visit, void *user);

#endif
