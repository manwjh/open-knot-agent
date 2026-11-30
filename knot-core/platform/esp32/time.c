#include "knot/time.h"

#include "esp_timer.h"

#include <time.h>

/* SNTP writes the system clock once it has a fix; before that the clock reads
 * 1970 and every certificate is judged invalid, so the epoch is withheld. */
#define PLAUSIBLE_EPOCH 1577836800LL   /* 2020-01-01, older than any real answer */

uint32_t knot_time_mono_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

bool knot_time_epoch(int64_t *out)
{
    time_t now = time(NULL);

    if ((int64_t)now < PLAUSIBLE_EPOCH)
        return false;

    if (out)
        *out = (int64_t)now;
    return true;
}
