/* The QR-code builder for the provisioning image, over Nayuki's qrcodegen
 * (C flavour). It is compiled only into the provisioning image (see the board
 * CMake), so the agent image links no QR code at all.
 *
 * Its one job is to turn the provisioning payload - device name, proof of
 * possession, transport - into the flat module matrix the pairing face scales
 * onto the glass. */

#include "qr_prov.h"

#include "qrcodegen/qrcodegen.h"

/* Four modules of quiet zone on each side: the white border a scanner needs to
 * separate the symbol from whatever surrounds it on the glass. */
#define QR_QUIET 4

/* The largest version the payload may occupy. Version 10 holds a few hundred
 * bytes, far more than the fixed provisioning JSON, and keeps the two working
 * buffers small instead of the version-40 maximum of 4 KiB each. */
#define QR_MAX_VERSION 10

int k10_qr_build(const char *payload, uint8_t *matrix, int cap)
{
    if (payload == NULL || payload[0] == '\0' || matrix == NULL || cap <= 0)
        return 0;

    uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION)];
    uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION)];

    if (!qrcodegen_encodeText(payload, temp, qr, qrcodegen_Ecc_MEDIUM,
                              qrcodegen_VERSION_MIN, QR_MAX_VERSION,
                              qrcodegen_Mask_AUTO, true)) {
        return 0;
    }

    const int mods = qrcodegen_getSize(qr);
    const int side = mods + QR_QUIET * 2;

    if (side * side > cap)
        return 0;

    for (int y = 0; y < side; y++) {
        for (int x = 0; x < side; x++) {
            bool dark = false;

            if (x >= QR_QUIET && x < QR_QUIET + mods &&
                y >= QR_QUIET && y < QR_QUIET + mods) {
                dark = qrcodegen_getModule(qr, x - QR_QUIET, y - QR_QUIET);
            }

            matrix[y * side + x] = dark ? 1 : 0;
        }
    }

    return side;
}
