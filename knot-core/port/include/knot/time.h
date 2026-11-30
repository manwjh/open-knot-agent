#ifndef KNOT_TIME_H
#define KNOT_TIME_H

#include <stdbool.h>
#include <stdint.h>

uint32_t knot_time_mono_ms(void);

/* Wall epoch seconds. False when there is no fix - which is the whole answer a
 * caller asking "is the clock ready?" needs, so `out` may be NULL. */
bool knot_time_epoch(int64_t *out);

#endif
