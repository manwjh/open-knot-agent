#include "knot/rtos.h"
#include "knot/log.h"

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static SemaphoreHandle_t g_lock;
static SemaphoreHandle_t g_audio_lock;
static SemaphoreHandle_t g_mutex;

int knot_task_start(const char *name, void (*fn)(void *), void *arg, size_t stack,
                    knot_task_rank_t rank)
{
    /* The core's tasks sit just above idle: the loop is not real-time, and a
     * task above the network stack would starve the handshake it waits on. The
     * rank above it exists for the panel - see `knot_task_rank_t`. */
    UBaseType_t priority = tskIDLE_PRIORITY + (rank == KNOT_TASK_ABOVE_CORE ? 3 : 2);
    /* ESP-IDF's stack depth is bytes, not words as vanilla FreeRTOS has it;
     * dividing by the word size gave every task a quarter of what it asked for.
     * The capability matters as much as the size: `MALLOC_CAP_DEFAULT` may take
     * a stack from PSRAM, and a task that writes flash runs with the cache off,
     * where a PSRAM stack is not addressable. The loop drains the boot log into
     * LittleFS, so its stack has to be internal, and so does every task that
     * may reach the volume. */
    /* The panel task draws and never reaches the volume, so its stack may come
     * from the default heap (PSRAM on a board that has it). Every other core
     * task may write flash, and a flash operation runs with the cache off,
     * where a PSRAM stack is not addressable: those get internal RAM. */
    UBaseType_t caps = rank == KNOT_TASK_ABOVE_CORE
                           ? MALLOC_CAP_DEFAULT
                           : (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    BaseType_t rc = xTaskCreatePinnedToCoreWithCaps(
        fn, name, stack, arg, priority, NULL, tskNO_AFFINITY, caps);

    if (rc == pdPASS)
        return 0;

    multi_heap_info_t info;

    heap_caps_get_info(&info, MALLOC_CAP_INTERNAL);
    knot_log(KNOT_LOG_ERROR, "rtos: task %s: no stack (%u B free, %u B largest)",
             name ? name : "?",
             (unsigned)info.total_free_bytes,
             (unsigned)info.largest_free_block);
    return -1;
}

void knot_delay_ms(uint32_t ms)
{
    TickType_t ticks = pdMS_TO_TICKS(ms);

    vTaskDelay(ticks > 0 ? ticks : 1);
}

/* Recursive, because the holder may log - and taken without a deadline, because
 * every caller is about to touch the bus. A take that gave up after a while and
 * went ahead anyway is the collision this lock exists to prevent: a band or a
 * card sector starting beside a transfer already on the wire asserts in the SPI
 * HAL. Waiting is the answer; the holds are short (one frame, one card step)
 * except for a format, where a frozen picture is the lesser cost.
 *
 * The give checks ownership, so a task that never took the lock never hands it
 * back - which would otherwise take it away from the holder. */
void knot_lock_init(void)
{
    if (!g_lock)
        g_lock = xSemaphoreCreateRecursiveMutex();
    if (!g_mutex)
        g_mutex = xSemaphoreCreateRecursiveMutex();
}

void knot_lock(void)
{
    if (g_lock)
        xSemaphoreTakeRecursive(g_lock, portMAX_DELAY);
}

void knot_unlock(void)
{
    if (!g_lock)
        return;

    if (xSemaphoreGetMutexHolder(g_lock) != xTaskGetCurrentTaskHandle())
        return;                 /* never took it: giving it back would take it away */

    xSemaphoreGiveRecursive(g_lock);
}

void knot_mutex_lock(void)
{
    if (g_mutex)
        xSemaphoreTakeRecursive(g_mutex, portMAX_DELAY);
}

void knot_mutex_unlock(void)
{
    if (g_mutex)
        xSemaphoreGiveRecursive(g_mutex);
}

void knot_audio_lock_init(void)
{
    if (!g_audio_lock)
        g_audio_lock = xSemaphoreCreateRecursiveMutex();
}

void knot_audio_lock(void)
{
    if (g_audio_lock)
        xSemaphoreTakeRecursive(g_audio_lock, portMAX_DELAY);
}

void knot_audio_unlock(void)
{
    if (!g_audio_lock)
        return;

    if (xSemaphoreGetMutexHolder(g_audio_lock) != xTaskGetCurrentTaskHandle())
        return;

    xSemaphoreGiveRecursive(g_audio_lock);
}
