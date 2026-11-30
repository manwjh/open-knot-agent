#ifndef KNOT_ASR_OBSERVE_H
#define KNOT_ASR_OBSERVE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* What the board's debug page reads from the ASR module.
 *
 * The module keeps the lines it writes. A reader passes the sequence it has
 * already shown; the copy is the lines after that. `since == 0` means the
 * lines still in the ring, which is what a page wants when it first opens.
 * `*lost` is set when lines were overwritten before this read. Each line
 * carries the moment it was written, so a page can place it against another
 * module's line. */

#define KNOT_ASR_TRACE_LINE 160u

typedef struct {
    uint32_t seq;
    uint32_t ms;                  /* when it was written, since boot */
    int level;
    char text[KNOT_ASR_TRACE_LINE];
} knot_asr_trace_t;

unsigned knot_asr_trace_read(uint32_t since, knot_asr_trace_t *out, unsigned cap,
                             uint32_t *cursor, bool *lost);

/* A short phrase for the session in progress, or 0 when it is idle. */
size_t knot_asr_status(char *out, size_t cap);

#endif
