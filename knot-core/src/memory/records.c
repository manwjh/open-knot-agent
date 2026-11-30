#include "memory/records.h"

/* The scan's whole working set, whatever the medium and however long the
 * journal: it never holds a record, only a slice of one. */
#define SLICE 256u

void knot_rec_pack(uint8_t hdr[KNOT_REC_HDR], uint32_t type, uint32_t len,
                   uint32_t crc)
{
    uint32_t word[3] = { type, len, crc };

    for (size_t i = 0; i < 3; i++)
        for (size_t b = 0; b < 4; b++)
            hdr[i * 4 + b] = (uint8_t)(word[i] >> (8 * b));
}

void knot_rec_unpack(const uint8_t hdr[KNOT_REC_HDR], uint32_t *type,
                     uint32_t *len, uint32_t *crc)
{
    uint32_t word[3];

    for (size_t i = 0; i < 3; i++) {
        word[i] = (uint32_t)hdr[i * 4] | ((uint32_t)hdr[i * 4 + 1] << 8) |
                  ((uint32_t)hdr[i * 4 + 2] << 16) |
                  ((uint32_t)hdr[i * 4 + 3] << 24);
    }

    *type = word[0];
    *len = word[1];
    *crc = word[2];
}

long knot_rec_scan(void *ctx, knot_rec_read_t read_at, long cap,
                   knot_store_visit_t visit, void *user)
{
    uint8_t slice[SLICE];
    uint8_t hdr[KNOT_REC_HDR];
    long off = 0;

    while (off < cap) {
        uint32_t type, len, want, crc = 0;

        if (off + (long)KNOT_REC_HDR > cap)
            return off;
        if (read_at(ctx, off, hdr, sizeof hdr) != sizeof hdr)
            return off;

        knot_rec_unpack(hdr, &type, &len, &want);

        if (len > (uint32_t)cap || off + (long)KNOT_REC_HDR + (long)len > cap)
            return off;

        for (uint32_t done = 0; done < len; ) {
            size_t step = len - done < sizeof slice ? len - done
                                                    : (size_t)sizeof slice;
            if (read_at(ctx, off + (long)KNOT_REC_HDR + (long)done, slice,
                        step) != step)
                return off;

            crc = knot_crc32_update(crc, slice, step);
            done += (uint32_t)step;
        }

        if (crc != want)
            return off;

        if (!visit(off + (long)KNOT_REC_HDR, type, len, user))
            return -1;

        off += (long)KNOT_REC_HDR + (long)len;
    }
    return -1;
}
