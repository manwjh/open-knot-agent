#ifndef K10_QR_PROV_H
#define K10_QR_PROV_H

#include <stdint.h>

/* The QR-code builder for the provisioning image, over Nayuki's qrcodegen
 * (the C flavour, in `qrcodegen/`). The entry `ble_prov.c` compiles against
 * this header; the implementation lives in `qr_prov.c`.
 *
 * `k10_qr_build` encodes `payload` as a QR code at ECC MEDIUM and writes the
 * module matrix into `matrix`: a flat `side * side` array, row-major, each
 * byte 0 (light) or 1 (dark), with a four-module quiet zone already folded in
 * around the symbol. It returns `side` (the matrix's width), or 0 when the
 * payload is empty, would not fit, or `cap` cannot hold the matrix. */

int k10_qr_build(const char *payload, uint8_t *matrix, int cap);

#endif
