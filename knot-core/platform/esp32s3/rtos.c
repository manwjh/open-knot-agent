#include "knot/board_config.h"
#include "knot/rtos.h"
#include "knot/log.h"

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <string.h>

static SemaphoreHandle_t g_lock;
static SemaphoreHandle_t g_audio_lock;
static SemaphoreHandle_t g_mutex;

/* The player reads the card with the cache off, so its stack cannot sit in
 * external RAM. A heap block of this size is what disappeared after the
 * socket task reserved its own internal bytes: the task was refused, the
 * ring still filled, and the speaker never opened. The block is reserved
 * with the image. The player asks for the same number; if it asks for more
 * than this static block, `knot_task_start` falls back to a heap stack - which
 * on this board may be PSRAM, where flash work cannot run. */
#define PLAY_STACK 4096u
static StackType_t s_play_stack[PLAY_STACK / sizeof(StackType_t)];
static StaticTask_t s_play_tcb;

#define TTS_STACK 4096u
static StackType_t s_tts_stack[TTS_STACK / sizeof(StackType_t)];
static StaticTask_t s_tts_tcb;

/* Capture only reads the microphone. It never writes flash, so its stack can
 * sit in PSRAM. The sample buffer the DMA fills stays internal. */
#define CAPTURE_TASK_STACK 4096u
static StackType_t s_capture_stack[CAPTURE_TASK_STACK / sizeof(StackType_t)] KNOT_EXT_RAM_BSS;
static StaticTask_t s_capture_tcb;

int knot_task_start(const char *name, void (*fn)(void *), void *arg, size_t stack,
                    knot_task_rank_t rank)
{
    UBaseType_t priority = tskIDLE_PRIORITY + (rank == KNOT_TASK_ABOVE_CORE ? 3 : 2);

    if (name && strcmp(name, "play") == 0 && stack <= PLAY_STACK) {
        if (!xTaskCreateStaticPinnedToCore(fn, name, stack, arg, priority,
                                           s_play_stack, &s_play_tcb,
                                           tskNO_AFFINITY))
            return -1;
        return 0;
    }

    if (name && strcmp(name, "capture") == 0 && stack <= CAPTURE_TASK_STACK) {
        if (!xTaskCreateStaticPinnedToCore(fn, name, stack, arg, priority,
                                           s_capture_stack, &s_capture_tcb,
                                           tskNO_AFFINITY))
            return -1;
        return 0;
    }

    /* The TTS drain must run above the loop and keep its stack off PSRAM: it
     * logs, and a flash write runs with the cache off. */
    if (name && strcmp(name, "tts") == 0 && stack <= TTS_STACK) {
        if (!xTaskCreateStaticPinnedToCore(fn, name, stack, arg, priority,
                                           s_tts_stack, &s_tts_tcb,
                                           tskNO_AFFINITY))
            return -1;
        return 0;
    }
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
