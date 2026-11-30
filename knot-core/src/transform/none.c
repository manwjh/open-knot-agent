#include "knot/transform.h"

#include "knot/log.h"

/* A build that turned the speech path off. A transformation is the same
 * transport as a turn with the identity left out, and a board without the DRAM
 * for the take buffers leaves this path out. What is left when it is gone is
 * the turn, which is the ordinary way to ask. */

static const char WHY[] = "this build has no speech path";

bool knot_transform_ask(const char *messages, size_t len)
{
    (void)messages;
    (void)len;
    knot_log(KNOT_LOG_WARN, "transform: %s", WHY);
    return false;
}

void knot_transform_poll(void)
{
}

bool knot_transform_busy(void)
{
    return false;
}

int knot_transform_take(char *out, size_t cap, size_t *used)
{
    (void)out;
    (void)cap;

    if (used)
        *used = 0;
    return -1;
}

void knot_transform_cancel(void)
{
}

const char *knot_transform_note(void)
{
    return WHY;
}
