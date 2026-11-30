#include "knot/bootlog.h"

#include "knot/board.h"

#include "knot/board_config.h"
#include "knot/log.h"
#include "knot/rtos.h"
#include "knot/store.h"
#include "knot/time.h"

#include "esp_app_desc.h"
#include "esp_cpu.h"
#include "esp_memory_utils.h"
#include "esp_system.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* Two files of this size hold a dozen boots in 64 KB of the flash volume: the
 * point is the last few boots, not a history. */
#define FILE_MAX (32u * 1024u)
#define PREV     "boot.prev.log"
#define CURRENT  "boot.log"

/* Lines are copied here by whichever task logs and written by the loop: a flash
 * write can take milliseconds, and the radio's own task must not spend them.
 *
 * Two halves, swapped under the lock: the loop writes one while the loggers fill
 * the other, so a write to the flash never happens with the lock held. The size is
 * what the panel and the volumes produce before the volume is mounted - a boot
 * that filled it would lose the start of its own account, which is the part a
 * person reads first. Static, so it costs memory but never fragments the block the
 * panel claims. */
#define RING_MAX 2048u

/* The page's window onto the boot: this boot's reset header and the end of the
 * boot before it. Six kilobytes is a screenful and a half; it is copied once,
 * when the file is opened, so the reader never opens a file the writer owns. */
#define TAIL_MAX 6144u

/* The ring is drained at most once a second: a boot produces a few dozen lines,
 * and waiting for a batch costs nothing a reader can notice. The sync inside the
 * drain is further throttled (see `commit`). */
#define FLUSH_MS 1000u

static char g_ring[2][RING_MAX];
static size_t g_len[2];
static int g_live;

static char g_tail[TAIL_MAX] KNOT_EXT_RAM_BSS;
static size_t g_tail_len;

static unsigned g_dropped;
static FILE *g_file;
static uint32_t g_flushed_at;
static bool g_stamped;
static bool g_tried;

/* The ring's own guard, and the one that keeps a line whole.
 *
 * The display lock cannot serve here. Its wait is bounded by what the panel can
 * tolerate, while a drain holds it for a whole flash write: a logger that lost
 * that race took the lock anyway, appended behind the line whose bytes were still
 * going out, and the file came back with the two interlaced - `low 1: archived
 * 1215 B to session/...` is half of each, and nothing reading that file can tell
 * which line it lost.
 *
 * A critical section rather than a mutex, because a hold is one memcpy: there is
 * nothing to initialise, so the first line of a boot is safe before any task has
 * run, and there is no allocation in a logger. */
static portMUX_TYPE g_ring_guard = portMUX_INITIALIZER_UNLOCKED;

static const char INK[] = "EWID";

static void commit(void);
static void drain(void);

/* One line into the live half, and whether it fitted. The half is read under the
 * guard, never before: a drain turns to the other half, so a pointer taken
 * earlier would name the one just written. */
static bool put_line(int ink, const char *text, size_t len, uint32_t ms)
{
    bool placed = false;

    taskENTER_CRITICAL(&g_ring_guard);

    if (RING_MAX - g_len[g_live] >= len + 16) {
        char *ring = g_ring[g_live];
        size_t at = g_len[g_live];

        ring[at++] = INK[ink];
        ring[at++] = ' ';
        int n = snprintf(ring + at, RING_MAX - at, "%u ", (unsigned)ms);

        if (n > 0)
            at += (size_t)n;
        memcpy(ring + at, text, len);
        at += len;
        ring[at++] = '\n';
        g_len[g_live] = at;
        placed = true;
    }

    taskEXIT_CRITICAL(&g_ring_guard);
    return placed;
}

static void note_dropped(void)
{
    taskENTER_CRITICAL(&g_ring_guard);
    g_dropped++;
    taskEXIT_CRITICAL(&g_ring_guard);
}

/* `text` is one line with or without its newline: the two callers disagree, and
 * a file with a blank line between every entry is the one place that shows it. */
static size_t bare(const char *text, size_t len)
{
    while (len && (text[len - 1] == '\n' || text[len - 1] == '\r'))
        len--;
    return len;
}

static bool path_of(const char *name, char *out, size_t cap)
{
    int n = snprintf(out, cap, "%s/%s", knot_store_root(), name);

    return n > 0 && (size_t)n < cap;
}

/* A volume that filled up would otherwise grow a file until a write fails: the
 * oldest boot is dropped whole, so what is kept is a run of complete boots
 * ending with this one. */
static void rotate(const char *path)
{
    char prev[64];

    if (!path_of(PREV, prev, sizeof prev))
        return;

    remove(prev);
    rename(path, prev);
}

/* The tail of the file as it stands before this boot writes its own header.
 * Called before the append handle exists, so there is no second opener on a
 * file the loop is writing - the one shape a reader on the HTTP task must not
 * make while it can also hold the core lock. */
static void snapshot(const char *path)
{
    struct stat st;

    g_tail_len = 0;

    if (stat(path, &st) != 0 || st.st_size <= 0)
        return;

    long from = (long)st.st_size > (long)TAIL_MAX ? (long)st.st_size - (long)TAIL_MAX : 0;
    FILE *file = fopen(path, "r");

    if (!file)
        return;
    if (from > 0 && fseek(file, from, SEEK_SET) != 0) {
        fclose(file);
        return;
    }

    size_t got = fread(g_tail, 1, sizeof g_tail, file);

    fclose(file);

    /* The window may begin in the middle of a line; the page wants whole ones. */
    if (from > 0 && got) {
        const char *nl = memchr(g_tail, '\n', got);

        if (!nl)
            return;
        size_t skip = (size_t)(nl - g_tail) + 1u;

        memmove(g_tail, g_tail + skip, got - skip);
        got -= skip;
    }

    g_tail_len = got;
}

static void header(void)
{
    char line[192];
    int n = snprintf(line, sizeof line, "\n=== %s, %s, heap %u KB ===\n",
                     esp_app_get_description()->version,
                     knot_board_reset_text(),
                     (unsigned)(esp_get_free_heap_size() / 1024u));

    if (n <= 0)
        return;

    fprintf(g_file, "%s", line);

    if ((size_t)n >= sizeof line)
        return;

    /* The page's copy begins with the reason this boot happened, then the end
     * of the boot before it. The oldest of those lines goes first when the two
     * do not fit one window. */
    size_t room = TAIL_MAX - (size_t)n;
    size_t keep = g_tail_len < room ? g_tail_len : room;

    if (keep)
        memmove(g_tail + n, g_tail + (g_tail_len - keep), keep);
    memcpy(g_tail, line, (size_t)n);
    g_tail_len = (size_t)n + keep;
}

void knot_bootlog_open(void)
{
    char path[64];

    if (g_file || g_tried)
        return;
    g_tried = true;

    /* The mount's own refusal was already reported; a second line about it would
     * only say the same thing twice. */
    if (!knot_store_open() || !path_of(CURRENT, path, sizeof path))
        return;

    struct stat st;

    snapshot(path);

    if (stat(path, &st) == 0 && (uint32_t)st.st_size > FILE_MAX)
        rotate(path);

    g_file = fopen(path, "a");

    if (!g_file)
        return;

    /* One write per flush, made from the loop after the lock is released. */
    setvbuf(g_file, NULL, _IONBF, 0);
    header();
    commit();
}

size_t knot_bootlog_tail(const char **out)
{
    if (out)
        *out = g_tail;
    return g_tail_len;
}

void knot_bootlog_feed(int level, const char *text, size_t len)
{
    if (!text)
        return;

    len = bare(text, len);
    if (!len)
        return;

    int ink = (level >= KNOT_LOG_ERROR && level <= KNOT_LOG_DEBUG) ? level : KNOT_LOG_INFO;
    const uint32_t ms = knot_time_mono_ms();

    if (put_line(ink, text, len, ms))
        return;

    /* Flash disables caches during the write. A task whose own stack is in PSRAM
     * cannot reach it: leave the line for the loop's poll rather than calling
     * drain here. Internal-stack tasks can still empty a full ring immediately. */
    if (!esp_stack_ptr_in_dram((uint32_t)esp_cpu_get_sp())) {
        note_dropped();
        return;
    }
    drain();

    if (!put_line(ink, text, len, ms))
        note_dropped();
}

/* The file is stamped with UTC as soon as one is known, so a boot can be placed
 * in the world even though it began before the time arrived. */
static bool stamp(void)
{
    int64_t epoch;

    if (g_stamped || !knot_time_epoch(&epoch))
        return false;

    g_stamped = true;

    time_t at = (time_t)epoch;
    struct tm utc;

    gmtime_r(&at, &utc);
    fprintf(g_file, "I clock %04d-%02d-%02dT%02d:%02d:%02dZ\n",
            utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday,
            utc.tm_hour, utc.tm_min, utc.tm_sec);
    return true;
}

/* A sync is the erase+program the loop runs with the cache off and interrupts
 * held; doing it every drain (once a second) is what pushed a slow one toward
 * the 300 ms interrupt watchdog. The stdio flush is cheap and stays every drain;
 * the flash sync is throttled, so a boot log only pays for an erase a few times
 * a minute. A crash may lose the last few unsynced seconds, which is the cost of
 * a log that cannot itself trip the watchdog. */
#define SYNC_MS 5000u

static bool g_synced;
static uint32_t g_synced_at;

static void commit(void)
{
    uint32_t now = knot_time_mono_ms();

    fflush(g_file);
    if (!g_synced || (int32_t)(now - g_synced_at) >= (int32_t)SYNC_MS) {
        fsync(fileno(g_file));
        g_synced = true;
        g_synced_at = now;
    }
}

/* The live half, written out and given back empty.
 *
 * Two answers, two locks. The core lock serialises this flash write against the
 * board's other bus work; the ring guard is the line's, and it is held only for
 * the swap - after it, the half being written is no longer the live one, so a
 * logger filling the other half during the write is exactly what the two halves
 * are for. */
static void drain(void)
{
    if (!g_file)
        return;

    knot_lock();

    size_t len;
    unsigned dropped;
    const char *half;

    taskENTER_CRITICAL(&g_ring_guard);

    len = g_len[g_live];
    dropped = g_dropped;
    g_len[g_live] = 0;
    g_live ^= 1;
    g_dropped = 0;
    half = g_ring[g_live ^ 1];

    taskEXIT_CRITICAL(&g_ring_guard);

    if (len)
        fwrite(half, 1, len, g_file);
    if (dropped)
        fprintf(g_file, "W %u lines dropped: the ring was full\n", dropped);

    bool stamped = stamp();

    if (len || dropped || stamped)
        commit();

    knot_unlock();
}

void knot_bootlog_poll(void)
{
    if (!g_file)
        return;

    uint32_t now = knot_time_mono_ms();

    if ((int32_t)(now - g_flushed_at) < (int32_t)FLUSH_MS)
        return;
    g_flushed_at = now;
    drain();
}
