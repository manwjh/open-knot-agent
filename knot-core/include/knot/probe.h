#ifndef KNOT_PROBE_H
#define KNOT_PROBE_H

#include <stdbool.h>

/* One minimal request to the configured endpoint, run between turns: the
 * answer a settings page needs to tell a person whether the key they pasted
 * works, without spending a conversation on it. */

void knot_probe_request(void);
void knot_probe_cancel(void);
void knot_probe_poll(void);

typedef struct {
    bool running;
    bool done;
    bool ok;
    int status;
    char note[64];
} knot_probe_view_t;

void knot_probe_view(knot_probe_view_t *out);

#endif
