#include "knot/io.h"

#include "knot/board.h"
#include "knot/board_config.h"
#include "knot/log.h"

#include "netlink.h"

#include "driver/uart.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_rom_uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* One cable, one writer.
 *
 * The link and the logs share UART0, so a field test needs no second port - but
 * that puts two producers on one wire, and the log path is not ours: the Wi-Fi
 * driver, the SD stack and the core all log. A line landing inside a frame turns
 * a readable stream into a corrupt one, so every byte bound for the cable goes
 * through the writer below, under one lock, and esp_log is routed here instead of
 * writing to the console behind our back. */
#define LOG_LINE 320

/* A log line is not always one call: the Wi-Fi driver ships prebuilt and sends
 * its prefix, its body and its newline as three. Waiting a little for the rest
 * of a line keeps the frame out of it; waiting forever would hand a stuck line
 * the whole cable - which is exactly what happened when a task took the lock for
 * a line and never came back for its newline. Every wait here is bounded, and a
 * writer that runs out of patience writes anyway: a spliced line is a nuisance,
 * a frozen port is a dead board. */
#define LINE_HOLD_MS 50
#define CABLE_WAIT_MS 200

static SemaphoreHandle_t s_lock;
static TaskHandle_t s_line_owner;

/* The UART driver, once installed, owns the port. Until then the ROM console's
 * writer does: it is a busy-wait per character, but it needs no memory, and the
 * panel claims a contiguous block at boot that the driver's 4 KB ring would take
 * from it - which is why the log hook is installed early and the driver is not. */
static bool s_driver;

/* A boot may hand the USB peripheral - or the UART, on a board that has no USB -
 * to another face. From that moment nothing here may write to it: a log line
 * landing in hardware that has changed hands is the one thing that can upset the
 * new owner. The hook and the lock stay, so the panel and the recorder keep
 * receiving every line; only the wire goes silent. */
static bool s_muted;

static int deliver(const char *fmt, va_list ap);
static long cable_write(const char *buf, size_t len);

/* A panic runs with the scheduler stopped: a lock held by a task that will never
 * run again would swallow the very message that explains the crash. */
static bool can_block(void)
{
    return xTaskGetSchedulerState() == taskSCHEDULER_RUNNING;
}

/* The driver is installed when a frame needs the port, which is after the panel
 * has taken its block. Returns whether the port is the driver's. */
static bool uart_up(void)
{
    static bool tried;

    /* A muted wire is one somebody else owns this boot: installing the driver
     * here would reset the peripheral out from under them. */
    if (s_muted)
        return false;

    if (tried)
        return s_driver;
    tried = true;

    /* Installing the driver resets the peripheral, and anything the ROM console
     * left in the FIFO goes with it: a boot line that was half written when the
     * driver arrived would lose its tail. Waiting for the line in flight costs
     * the microseconds its last byte needs. */
    esp_rom_output_tx_wait_idle(KNOT_BOARD_CONSOLE_UART);

    esp_err_t rc = uart_driver_install(KNOT_BOARD_CONSOLE_UART, 4096, 0, 0, NULL, 0);

    /* ESP_ERR_INVALID_STATE: the console got there first, which is fine. */
    if (rc != ESP_OK && rc != ESP_ERR_INVALID_STATE)
        return false;

    uart_config_t cfg = {
        .baud_rate = KNOT_BOARD_CONSOLE_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    s_driver = uart_param_config(KNOT_BOARD_CONSOLE_UART, &cfg) == ESP_OK;

    return s_driver;
}

/* "W (1800) phy_init: saving new calibration" is what a driver writes: forty
 * columns have no room for the level letter, the millisecond and the tag, so the
 * tag and the words stay and the rest is only worth reading on the cable. A
 * driver's info line is asked for rather than shown - a boot of this board
 * spends seventy of them before the first answer, and they would push the three
 * lines that matter off the window - so it arrives at debug, the level where
 * everything is wanted. Its warnings and its errors are news at any level. */
static void offer(const char *line, size_t len)
{
    int level = KNOT_LOG_INFO;
    const char *body = line;

    if (len > 3 && line[1] == ' ' && line[2] == '(') {
        switch (line[0]) {
        case 'E': level = KNOT_LOG_ERROR; break;
        case 'W': level = KNOT_LOG_WARN;  break;
        case 'D': level = KNOT_LOG_DEBUG; break;
        case 'I': level = KNOT_LOG_INFO;  break;
        default:  return;                 /* verbose, or a shape this does not know */
        }

        const char *close = memchr(line, ')', len);

        if (!close)
            return;

        body = close + 1;
        while (body < line + len && (*body == ' ' || *body == ':'))
            body++;
        len -= (size_t)(body - line);
    }

    while (len && (body[len - 1] == '\n' || body[len - 1] == '\r'))
        len--;

    if (len == 0)
        return;

    if (level == KNOT_LOG_INFO)
        level = KNOT_LOG_DEBUG;

    knot_log_feed(level, body, len);
}

/* Every esp_log line arrives here, as one call or as several, and reaches the
 * cable only between newlines: the first piece takes the lock, the piece that
 * ends the line releases it, and the owner check lets that same task keep
 * writing its own line. The timeout is the escape hatch - a line whose tail
 * never comes loses its exclusivity rather than taking the port down with it. */
static int deliver(const char *fmt, va_list ap)
{
    char line[LOG_LINE];

    int n = vsnprintf(line, sizeof line - 1, fmt, ap);

    if (n <= 0)
        return 0;

    size_t len = (size_t)n < sizeof line ? (size_t)n : sizeof line - 1;

    bool ends_line = line[len - 1] == '\n';
    TaskHandle_t me = xTaskGetCurrentTaskHandle();

    if (!can_block() || s_lock == NULL)
        return cable_write(line, len) == (long)len ? n : 0;

    bool whole = s_line_owner != me;

    if (whole) {
        if (xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(LINE_HOLD_MS)) != pdTRUE)
            return cable_write(line, len) == (long)len ? n : 0;
        s_line_owner = me;
    }

    /* The lock is already held here, and `knot_io_write_all` would take it again
     * to install a driver a log line has no business installing: the write itself
     * is what this needs. */
    long wrote = cable_write(line, len);

    if (ends_line) {
        s_line_owner = NULL;
        xSemaphoreGiveRecursive(s_lock);
    }

    if (ends_line && whole)
        offer(line, len);

    return wrote == (long)len ? n : 0;
}

/* Taken before anything writes: every ESP-IDF log line, from the Wi-Fi driver to
 * the SD stack, is then written by the lock the frames use. It installs the hook
 * and the lock and nothing else - the driver, which costs a contiguous block,
 * waits until a frame needs the port. */
void knot_io_own_console(void)
{
    if (s_lock == NULL)
        s_lock = xSemaphoreCreateRecursiveMutex();

    if (s_lock != NULL)
        esp_log_set_vprintf(deliver);
}

/* One boot, one owner. A muted field assignment is safe from any task, and a
 * board that mutes and then fails to raise the drive unmutes before it explains
 * itself - so there is no state to unwind here. */
void knot_io_mute_cable(void)
{
    s_muted = true;
}

void knot_io_unmute_cable(void)
{
    s_muted = false;
}

/* Never blocks: the loop asks once per step and takes what is waiting. */
long knot_io_read(char *buf, size_t cap)
{
    if (!uart_up())
        return -1;

    int n = uart_read_bytes(KNOT_BOARD_CONSOLE_UART, buf, cap, 0);
    return n > 0 ? (long)n : 0;
}

/* Only the loop task reads, and it reads both faces in turn, so no lock here:
 * a read has one caller and nothing to interleave with. */
long knot_io_read_net(char *buf, size_t cap)
{
    return knot_netlink_recv(buf, cap);
}

/* The driver writes in bulk; the ROM console writes one character at a time and
 * is all there is before the driver. A panic can find either in place, so this
 * is the version with no lock in it. */
static long cable_write(const char *buf, size_t len)
{
    /* Report the bytes as gone rather than as an error: a muted boot and an
     * unmuted one account for the same line the same way. */
    if (s_muted)
        return (long)len;

    if (!s_driver) {
        for (size_t i = 0; i < len; i++)
            esp_rom_output_tx_one_char((uint8_t)buf[i]);
        return (long)len;
    }

    int n = uart_write_bytes(KNOT_BOARD_CONSOLE_UART, buf, len);
    return n > 0 ? (long)n : -1;
}

long knot_io_write_all(const char *buf, size_t len)
{
    if (!uart_up())
        return -1;

    if (!can_block())
        return cable_write(buf, len);

    if (xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(CABLE_WAIT_MS)) != pdTRUE)
        return cable_write(buf, len);

    long n = cable_write(buf, len);

    /* The frame goes out on both faces before the lock is given back. Two
     * producers emit - the loop and the console's own task - and a frame whose
     * bytes interleaved with another's is a line neither reader can parse, so
     * the second face shares this lock instead of having one of its own. */
    knot_io_write_net(buf, len);

    xSemaphoreGiveRecursive(s_lock);

    return n;
}

/* The socket alone, under the same lock as the cable: a caller that wants one
 * face - the greeting a peer gets when it attaches - says so here rather than
 * writing a frame the cable has already carried. */
long knot_io_write_net(const char *buf, size_t len)
{
    /* A panic runs with the scheduler stopped: taking a lock a task will never
     * give back would swallow the message that explains the crash, and a socket
     * is not worth the cable's life. */
    if (s_lock == NULL || !can_block())
        return knot_netlink_send(buf, len);

    /* Recursive, so the frame path above reaches this without a second mutex and
     * without releasing the one it holds. */
    if (xSemaphoreTakeRecursive(s_lock, pdMS_TO_TICKS(CABLE_WAIT_MS)) != pdTRUE)
        return knot_netlink_send(buf, len);

    long n = knot_netlink_send(buf, len);

    xSemaphoreGiveRecursive(s_lock);

    return n;
}
