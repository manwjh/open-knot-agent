#ifndef KNOT_RTOS_H
#define KNOT_RTOS_H

#include <stddef.h>
#include <stdint.h>

/* Where a task sits relative to the core's own work.
 *
 * The two ranks exist for one reason, and it is a correctness one: the panel's
 * driver hands the shared SPI bus back as soon as a band is queued, with the
 * transfer still shifting, so the drain that follows has to run before the card
 * can be scheduled. A card transaction that starts inside that gap sets up a
 * command while the band is still on the wire and the SPI driver asserts. Rank
 * `ABOVE` is what makes the gap shorter: a woken lower task does not preempt a
 * higher one, whatever the tick does.
 *
 * It does not close the gap on its own, and priority cannot: the paint task
 * *blocks* inside the drain, waiting on the transfer-done interrupt, and a
 * blocked task yields the CPU whatever its rank. The card therefore cannot be
 * kept out by rank; it is kept out by the lock the band transfer holds, which
 * makes a card step wait instead of starting. Raising the rank of the tasks that
 * touch the filesystem would not help and would hurt, since a card step that
 * preempted a band before its drain is the exact shape that reboots the board.
 *
 * Both ranks stay below the network stack, which the loop waits on. */
typedef enum {
    KNOT_TASK_CORE,
    KNOT_TASK_ABOVE_CORE,
} knot_task_rank_t;

/* A task at `rank`, or -1 when the port could not start one.
 *
 * `stack` is in BYTES: the unit the ESP-IDF kernel uses and the unit every call
 * site states. FreeRTOS's vanilla API counts words, so a port built on that
 * kernel multiplies; the ESP32 backends pass it through.
 *
 * A core task other than the panel may write the volume, and a flash operation
 * runs with the cache off: a port should keep those stacks in memory a
 * cache-disabled write can address (internal RAM, not PSRAM). The panel rank is
 * the one exception, and it is the port's call. */
int knot_task_start(const char *name, void (*fn)(void *), void *arg, size_t stack,
                    knot_task_rank_t rank);

void knot_delay_ms(uint32_t ms);

/* One lock for state a task and the ports share - the screen is written by
 * whichever task logs and read by the one that draws. Recursive, because a
 * holder may log while it holds it.
 *
 * `knot_lock_init` runs once, before any task that could contend exists; until
 * then every call is a no-op, so a port can be built without one.
 *
 * A take waits until it owns the lock: every caller is about to touch the bus,
 * and a step that gave up after a while and went ahead anyway is the collision
 * the lock exists to prevent. `knot_unlock` gives back only what this task
 * holds, so it stays safe on a path that never took it. */
void knot_lock_init(void);
void knot_lock(void);
void knot_unlock(void);

/* A recursive mutex for one module's state, separate from the core lock: the
 * speech drain holds it across a websocket frame but never across the card or
 * the panel. It has the same one-thread no-op on the host. */
void knot_mutex_lock(void);
void knot_mutex_unlock(void);

/* The audio path's own lock: the capture ring and its view, and the uplink
 * pool behind the speech socket. It is never
 * held across a card, panel or network operation, and no storage or display
 * path takes it. That is what keeps the microphone's next DMA buffer from
 * waiting behind a FAT write or a band transfer: the audio lock is short by
 * construction, while the core lock above is allowed to be long.
 *
 * Recursive for the same reason as the core lock, and initialised next to it
 * before the capture task starts. A port that has one thread makes it a no-op. */
void knot_audio_lock_init(void);
void knot_audio_lock(void);
void knot_audio_unlock(void);

#endif
