#ifndef KNOT_SDCARD_INTERNAL_H
#define KNOT_SDCARD_INTERNAL_H

#include "sdmmc_cmd.h"

/* The card's handle, for a platform backend that has to hand the medium to
 * somebody else.
 *
 * This is not part of `knot/card.h`: the port speaks in sectors and knows no
 * IDF type, because a second chip's backend must be able to implement it without
 * one. USB mass storage is the exception - its driver wants the `sdmmc_card_t`
 * itself, and there is no sector-shaped way to give it one. So the chip backends
 * share this private header instead, and the contract above stays clean.
 *
 * NULL unless the card is held. */
sdmmc_card_t *knot_sd_card(void);

#endif
