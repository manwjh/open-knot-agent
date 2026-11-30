#include "knot/board_config.h"

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#include <string.h>

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

/* The socket task.
 *
 * `esp_websocket_client_start` creates it with `xTaskCreatePinnedToCore`.
 * It is the one WebSocket the ASR and the TTS share - they run half-duplex -
 * so the port names it `ws`, not after either of them.
 *
 * The task's control block and stack are both reserved here in internal
 * `.bss`, not in the heap and not in PSRAM: the loop writes flash with the
 * cache off, where a PSRAM stack is unaddressable, and a socket task caught
 * inside a scheduler critical section at that moment would stall with
 * interrupts held past the interrupt watchdog. Static, so nothing is taken
 * from or returned to the internal heap at connect or close, and no 4 KB
 * hole is left to fragment it. A second, internal-stack task reaps the socket
 * task when it deletes itself. */

#define REAPER_STACK 2048u
#define SOCKET_STACK 4096u

extern BaseType_t __real_xTaskCreatePinnedToCore(TaskFunction_t pxTaskCode,
                                                 const char * const pcName,
                                                 const configSTACK_DEPTH_TYPE usStackDepth,
                                                 void * const pvParameters,
                                                 UBaseType_t uxPriority,
                                                 TaskHandle_t * const pvCreatedTask,
                                                 const BaseType_t xCoreID);

extern void __real_vTaskDelete(TaskHandle_t xTaskToDelete);

BaseType_t __wrap_xTaskCreatePinnedToCore(TaskFunction_t pxTaskCode,
                                          const char * const pcName,
                                          const configSTACK_DEPTH_TYPE usStackDepth,
                                          void * const pvParameters,
                                          UBaseType_t uxPriority,
                                          TaskHandle_t * const pvCreatedTask,
                                          const BaseType_t xCoreID);

void __wrap_vTaskDelete(TaskHandle_t xTaskToDelete);

static StaticTask_t s_reaper_tcb;
static StackType_t s_reaper_stack[REAPER_STACK / sizeof(StackType_t)];
static TaskHandle_t s_reaper;
static StaticTask_t s_socket_tcb;
static StackType_t s_socket_stack[SOCKET_STACK / sizeof(StackType_t)];
static volatile TaskHandle_t s_socket;
static TaskHandle_t s_victim;

static bool is_socket_task(const char *name)
{
    return name && strcmp(name, "ws") == 0;
}

static void reaper(void *arg)
{
    (void)arg;

    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        TaskHandle_t victim = s_victim;

        if (!victim)
            continue;

        if (eTaskGetState(victim) == eRunning)
            vTaskSuspend(victim);

        while (eTaskGetState(victim) == eRunning)
            vTaskDelay(1);

        __real_vTaskDelete(victim);

        s_victim = NULL;
        s_socket = NULL;
    }
}

static void ensure_reaper(UBaseType_t above, BaseType_t core)
{
    if (s_reaper)
        return;

    s_reaper = xTaskCreateStaticPinnedToCore(reaper, "ws-reaper", REAPER_STACK,
                                             NULL, above, s_reaper_stack,
                                             &s_reaper_tcb, core);
}

BaseType_t __wrap_xTaskCreatePinnedToCore(TaskFunction_t pxTaskCode,
                                          const char * const pcName,
                                          const configSTACK_DEPTH_TYPE usStackDepth,
                                          void * const pvParameters,
                                          UBaseType_t uxPriority,
                                          TaskHandle_t * const pvCreatedTask,
                                          const BaseType_t xCoreID)
{
    TaskHandle_t created;

    if (!is_socket_task(pcName))
        return __real_xTaskCreatePinnedToCore(pxTaskCode, pcName, usStackDepth,
                                              pvParameters, uxPriority,
                                              pvCreatedTask, xCoreID);

    if (usStackDepth > SOCKET_STACK)
        return pdFAIL;

    ensure_reaper(uxPriority + 1u, xCoreID);

    while (s_socket != NULL)
        vTaskDelay(1);

    created = xTaskCreateStaticPinnedToCore(pxTaskCode, pcName, usStackDepth,
                                            pvParameters, uxPriority,
                                            s_socket_stack, &s_socket_tcb,
                                            xCoreID);
    if (!created)
        return pdFAIL;

    s_socket = created;

    if (pvCreatedTask)
        *pvCreatedTask = created;

    return pdPASS;
}

void __wrap_vTaskDelete(TaskHandle_t xTaskToDelete)
{
    const char *name;
    bool self;

    self = xTaskToDelete == NULL || xTaskToDelete == xTaskGetCurrentTaskHandle();
    name = self ? pcTaskGetName(NULL) : pcTaskGetName(xTaskToDelete);

    if (!is_socket_task(name) || !s_reaper) {
        __real_vTaskDelete(xTaskToDelete);
        return;
    }

    s_victim = self ? xTaskGetCurrentTaskHandle() : xTaskToDelete;
    xTaskNotifyGive(s_reaper);

    if (self) {
        vTaskSuspend(NULL);
        return;
    }

    while (s_socket != NULL)
        vTaskDelay(1);
}
