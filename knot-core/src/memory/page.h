#ifndef KNOT_PAGE_H
#define KNOT_PAGE_H

#include <stdbool.h>
#include <stdint.h>

#include "knot/config.h"
#include "knot/store.h"

void knot_page_reset(void);

/* Content of the page holding `off`, from `off` onwards. NULL past the tail. */
const char *knot_page_fetch(knot_store_t *s, long off, uint16_t *avail);

/* Drop every page at or beyond `off`, after an append extended the volume. */
void knot_page_invalidate(knot_store_t *s, long off);

#endif
