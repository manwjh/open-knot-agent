#include "knot/rtos.h"

#include <time.h>

/* The host runs one thread, so the lock the board needs to share the screen
 * between tasks has nothing to arbitrate. */

int knot_task_start(const char *name, void (*fn)(void *), void *arg, size_t stack,
                    knot_task_rank_t rank)
{
    /* Nothing runs: a task here is a loop that never returns, and the host has
     * one thread - the caller's. A suite drives the body itself, one step at a
     * time, which is also why a screen can be read back between frames. */
    (void)name;
    (void)fn;
    (void)arg;
    (void)stack;
    (void)rank;

    return 0;
}

void knot_delay_ms(uint32_t ms)
{
    struct timespec ts = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };

    nanosleep(&ts, NULL);
}

void knot_lock_init(void)
{
}

void knot_lock(void)
{
}

void knot_unlock(void)
{
}

void knot_mutex_lock(void)
{
}

void knot_mutex_unlock(void)
{
}

/* The host's audio lock has one thread to arbitrate, like the core one. */
void knot_audio_lock_init(void)
{
}

void knot_audio_lock(void)
{
}

void knot_audio_unlock(void)
{
}
