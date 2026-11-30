#include "knot/store.h"

#include "knot/board.h"

#include "knot/board_config.h"
#include "knot/card.h"
#include "knot/log.h"
#include "knot/rtos.h"
#include "memory/records.h"

#include "esp_littlefs.h"

#include "card/store_route.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* One volume, on internal flash, as one LittleFS filesystem.
 *
 * LittleFS rather than a raw region plus a hand-written commit header, because a
 * filesystem already answers the two questions a raw region has to be taught:
 * whether a write that a power cut interrupted is real, and what is there at all.
 * It is also the medium the prompt files need: they are edited by a person, and a
 * person edits files.
 *
 * The journal is one append-only file, `journal.bin`.
 */

#define KNOT_JOURNAL_NAME "journal.bin"

/* LittleFS caps an open file at 4 KiB by default, which is what a prompt file is
 * read through. */
#define KNOT_FILES_MAX 8

struct knot_store {
    int fd;             /* the log, or -1 before the mount */
    uint32_t cap;
    uint32_t tail;
    bool opened;
    bool present;
};

static knot_store_t g_store = { .fd = -1 };
static uint32_t g_cap;          /* the partition, once it is mounted */

static bool attach(knot_store_t *s, const char *name)
{
    char path[64];

    snprintf(path, sizeof path, "%s/%s", KNOT_BOARD_FLASH_MOUNT, name);

    s->fd = open(path, O_RDWR | O_CREAT, 0644);
    if (s->fd < 0) {
        knot_log(KNOT_LOG_ERROR, "%s: cannot open (%s)", name, strerror(errno));
        return false;
    }

    off_t size = lseek(s->fd, 0, SEEK_END);

    s->tail = size > 0 ? (uint32_t)size : 0;
    s->cap = g_cap;
    s->present = true;
    return true;
}

static uint32_t volume_bytes(void)
{
    size_t total = 0, used = 0;

    if (esp_littlefs_info(KNOT_BOARD_FLASH_PARTITION, &total, &used) != ESP_OK)
        return 0;

    return (uint32_t)total;
}

static bool mount(void)
{
    esp_vfs_littlefs_conf_t conf = {
        .base_path = KNOT_BOARD_FLASH_MOUNT,
        .partition_label = KNOT_BOARD_FLASH_PARTITION,
        .format_if_mount_failed = true,
        .dont_mount = false,
    };

    esp_err_t rc = esp_vfs_littlefs_register(&conf);

    if (rc != ESP_OK) {
        knot_log(KNOT_LOG_ERROR, "flash: LittleFS refused (%s)", esp_err_to_name(rc));
        return false;
    }

    uint32_t bytes = volume_bytes();

    if (bytes == 0) {
        knot_log(KNOT_LOG_ERROR, "flash: LittleFS has no geometry");
        return false;
    }

    /* Offsets are a `long`, so the volume stops at 2 GiB whatever the partition
     * holds: the cap is where writing ends, not how large the flash is. */
    g_cap = bytes > (uint32_t)LONG_MAX ? (uint32_t)LONG_MAX : bytes;
    return true;
}

knot_store_t *knot_store_open(void)
{
    if (g_store.opened)
        return g_store.present ? &g_store : NULL;
    g_store.opened = true;

    if (!mount() || !attach(&g_store, KNOT_JOURNAL_NAME))
        return NULL;

    return &g_store;
}

const char *knot_store_root(void)
{
    return KNOT_BOARD_FLASH_MOUNT;
}

const char *knot_store_journal_name(void)
{
    return KNOT_JOURNAL_NAME;
}

/* LittleFS holds what is written in a 512-byte file cache and commits it when
 * that cache fills or the file closes, and the journal is never closed. A record
 * left in that cache is a record the next reset takes back, so a session short
 * enough to fit in one block would lose everything it wrote. The commit is per
 * record because the record is the unit that carries a checksum. */
static bool commit(knot_store_t *s)
{
    bool ok = fsync(s->fd) == 0;

    knot_board_heap_low("journal commit");
    return ok;
}

long knot_store_append_raw(knot_store_t *s, const char *bytes, size_t len)
{
    if (!s || !s->present || len == 0)
        return -1;
    if (len > s->cap - s->tail)
        return -1;

    if (pwrite(s->fd, bytes, len, (off_t)s->tail) != (ssize_t)len)
        return -1;
    if (!commit(s))
        return -1;

    long off = (long)s->tail;

    s->tail += (uint32_t)len;
    return off;
}

long knot_store_write(knot_store_t *s, long off, const char *bytes, size_t len)
{
    if (!s || !s->present || off < 0 || len == 0)
        return -1;
    if ((uint32_t)off > s->tail || len > s->cap - (uint32_t)off)
        return -1;

    /* No commit per record: a release rewrites the kept nodes in place and then
     * truncates to the new end, and the truncation is the one commit that makes
     * the whole compacted journal real. A commit per frame would pay the flash
     * for every node and gain nothing - a cut before the truncation leaves the
     * old journal (or a tail the boot's checksum walk cuts away). */
    if (pwrite(s->fd, bytes, len, (off_t)off) != (ssize_t)len)
        return -1;

    if ((uint32_t)off + (uint32_t)len > s->tail)
        s->tail = (uint32_t)off + (uint32_t)len;
    return (long)len;
}

long knot_store_append(knot_store_t *s, uint32_t type, const char *bytes,
                       size_t len)
{
    uint8_t hdr[KNOT_REC_HDR];

    if (!s || len + KNOT_REC_HDR > s->cap - s->tail)
        return -1;

    knot_rec_pack(hdr, type, (uint32_t)len, knot_crc32_update(0, bytes, len));

    long payload = (long)s->tail + (long)KNOT_REC_HDR;

    if (pwrite(s->fd, hdr, sizeof hdr, (off_t)s->tail) != (ssize_t)sizeof hdr)
        return -1;

    if (len > 0 &&
        pwrite(s->fd, bytes, len, (off_t)payload) != (ssize_t)len)
        return -1;
    if (!commit(s))
        return -1;

    s->tail += KNOT_REC_HDR + (uint32_t)len;
    return payload;
}

long knot_store_read(knot_store_t *s, long off, char *out, size_t cap)
{
    if (!s || !s->present || off < 0 || (uint32_t)off >= s->tail || cap == 0)
        return -1;

    size_t room = s->tail - (uint32_t)off;

    if (cap > room)
        cap = room;

    ssize_t got = pread(s->fd, out, cap, (off_t)off);

    return got > 0 ? (long)got : -1;
}

long knot_store_record(knot_store_t *s, long off, uint32_t *type, char *out,
                       size_t cap)
{
    uint8_t hdr[KNOT_REC_HDR];
    uint32_t t = 0, len = 0, crc = 0;

    if (!s || !s->present || off < (long)KNOT_REC_HDR)
        return -1;

    if (pread(s->fd, hdr, sizeof hdr, (off_t)(off - (long)KNOT_REC_HDR)) !=
        (ssize_t)sizeof hdr)
        return -1;

    knot_rec_unpack(hdr, &t, &len, &crc);

    if (type)
        *type = t;
    if (out && cap > 0) {
        size_t want = cap < len ? cap : len;

        if (pread(s->fd, out, want, (off_t)off) != (ssize_t)want)
            return -1;
    }
    return (long)len;
}

long knot_store_tail(knot_store_t *s)
{
    return s && s->present ? (long)s->tail : -1;
}

int knot_store_truncate(knot_store_t *s, long off)
{
    if (!s || !s->present || off < 0 || (uint32_t)off > s->tail)
        return -1;

    if (ftruncate(s->fd, (off_t)off) != 0)
        return -1;

    /* A cut that stays in the cache is a cut the reset forgets, and the log
     * would come back longer than the records it was cut down to. */
    if (!commit(s))
        return -1;

    s->tail = (uint32_t)off;
    return 0;
}

static size_t read_at(void *ctx, long off, void *out, size_t cap)
{
    knot_store_t *s = ctx;
    long got = knot_store_read(s, off, out, cap);

    return got > 0 ? (size_t)got : 0;
}

long knot_store_scan(knot_store_t *s, knot_store_visit_t visit, void *user)
{
    if (!s || !s->present)
        return -1;

    return knot_rec_scan(s, read_at, (long)s->tail, visit, user);
}

int knot_store_stats(knot_store_t *s, uint32_t *used, uint32_t *total)
{
    if (!s || !s->present)
        return -1;
    if (used)
        *used = s->tail;
    if (total)
        *total = s->cap;
    return 0;
}

/* A named file is read through the VFS, one buffer at a time. The handle holds a
 * descriptor and the length it was opened at: a file is replaced whole, so
 * nothing changes under a reader that already has it. */
struct knot_file {
    FILE *fp;
    long size;
    uint8_t slot;       /* which of the handles this is, so closing returns it */
    bool card;          /* the file lives on the TF card, not on internal flash */
};

static knot_file_t g_handles[KNOT_FILES_MAX];
static uint8_t g_taken;

static bool resolve(const char *name, char *out, size_t cap)
{
    while (name && *name == '/')
        name++;

    return knot_path_abs(name, out, cap);
}

/* The card and the panel share one SPI bus, and the panel's driver hands that
 * bus back with a band still shifting. Every VFS call that lands on the card is
 * therefore taken under the lock a band is presented under. Internal flash is a
 * different bus and pays nothing.
 *
 * The lock is recursive, so a call made from a holder - the formatter creating
 * the tree, the filesystem tool writing a page - nests rather than waits. */
static bool on_card(const char *full)
{
    const char *root = knot_sd_root();
    size_t n = root ? strlen(root) : 0;

    return n > 0 && strncmp(full, root, n) == 0 &&
           (full[n] == '\0' || full[n] == '/');
}

static bool enter_card(const char *full)
{
    const bool card = on_card(full);

    if (card)
        knot_lock();
    return card;
}

static void leave_card(bool card)
{
    if (card)
        knot_unlock();
}

knot_file_t *knot_file_open(const char *path)
{
    char full[96];

    if (!path)
        return NULL;

    if (!resolve(path, full, sizeof full))
        return NULL;

    const bool card = enter_card(full);

    path = full;

    for (uint8_t i = 0; i < KNOT_FILES_MAX; i++) {
        if (g_taken & (1u << i))
            continue;

        FILE *fp = fopen(path, "rb");

        if (!fp)
            break;

        if (fseek(fp, 0, SEEK_END) != 0) {
            fclose(fp);
            break;
        }

        long size = ftell(fp);

        if (size < 0 || fseek(fp, 0, SEEK_SET) != 0) {
            fclose(fp);
            break;
        }

        g_handles[i].fp = fp;
        g_handles[i].size = size;
        g_handles[i].slot = i;
        g_handles[i].card = card;
        g_taken |= (uint8_t)(1u << i);
        leave_card(card);
        return &g_handles[i];
    }

    /* More files open than the assembler has windows; the call leaves the table
     * out rather than closing one under a reader. No board reaches it. */
    leave_card(card);
    return NULL;
}

long knot_file_size(knot_file_t *f)
{
    return f ? f->size : -1;
}

long knot_file_read(knot_file_t *f, long off, void *out, size_t cap)
{
    if (!f || off < 0 || off > f->size || cap == 0)
        return -1;

    if (!f->fp)
        return -1;

    size_t room = (size_t)(f->size - off);

    if (cap > room)
        cap = room;
    if (cap == 0)
        return 0;

    if (f->card)
        knot_lock();

    if (fseek(f->fp, off, SEEK_SET) != 0) {
        leave_card(f->card);
        return -1;
    }

    size_t got = fread(out, 1, cap, f->fp);

    leave_card(f->card);
    return (long)got;
}

void knot_file_close(knot_file_t *f)
{
    if (!f)
        return;

    if (f->card)
        knot_lock();

    if (f->fp)
        fclose(f->fp);

    leave_card(f->card);

    g_taken &= (uint8_t)~(1u << f->slot);
    f->fp = NULL;
    f->size = 0;
    f->card = false;
}

long knot_file_write(const char *path, const void *bytes, size_t len)
{
    char full[96];

    if (!path)
        return -1;

    while (*path == '/')
        path++;

    if (!resolve(path, full, sizeof full))
        return -1;

    const bool card = enter_card(full);

    FILE *fp = fopen(full, "wb");

    if (!fp) {
        leave_card(card);
        return -1;
    }

    size_t wrote = len > 0 ? fwrite(bytes, 1, len, fp) : 0;

    if (fflush(fp) != 0)
        wrote = 0;

    if (fclose(fp) != 0)
        wrote = 0;

    leave_card(card);

    /* A file write is the other phase that digs: LittleFS holds a cache per open
     * file and the flash layer buffers an erase, and none of it is the turn's own
     * bytes. Named so the reading says which of the two was deepest. */
    knot_board_heap_low("file write");

    return (long)wrote;
}

long knot_file_append(const char *path, const void *bytes, size_t len)
{
    char full[96];

    if (!path || (!bytes && len))
        return -1;

    while (*path == '/')
        path++;

    if (!resolve(path, full, sizeof full))
        return -1;

    /* Opened for append rather than read and rewritten: the caller is a stream
     * that arrives in pieces, and holding the file to find its end would be a
     * copy of it in RAM. */
    const bool card = enter_card(full);

    FILE *fp = fopen(full, "ab");

    if (!fp) {
        leave_card(card);
        return -1;
    }

    size_t wrote = len ? fwrite(bytes, 1, len, fp) : 0;

    if (fflush(fp) != 0)
        wrote = 0;
    if (fclose(fp) != 0)
        wrote = 0;

    leave_card(card);
    knot_board_heap_low("file append");

    return (long)wrote;
}

long knot_file_write_stream(const char *path, knot_file_fill_t fill, void *user)
{
    static char stage[512];
    char full[96];

    if (!path || !fill)
        return -1;

    if (!resolve(path, full, sizeof full))
        return -1;

    const bool card = enter_card(full);

    FILE *fp = fopen(full, "wb");

    if (!fp) {
        leave_card(card);
        return -1;
    }

    /* The open needed the bus; the chunks do not hold it. A recording that held
     * the lock across the whole file would freeze the panel for its duration, so
     * each chunk takes the bus again and gives it back before the next fill. The
     * release here is what makes that true: without it the lock taken for the
     * open stays held by this task for the life of the board, and every other
     * task that shares the bus waits for ever. */
    leave_card(card);

    long total = 0;

    for (;;) {
        size_t n = fill(user, stage, sizeof stage);

        if (n > sizeof stage) {
            total = -1;
            break;
        }
        if (n == 0)
            break;

        /* One chunk at a time: a recording is minutes long, and a frame waiting
         * behind the whole of it would leave the screen still while a person is
         * talking to the board. */
        if (card)
            knot_lock();

        const bool landed = fwrite(stage, 1, n, fp) == n;

        leave_card(card);

        if (!landed) {
            total = -1;
            break;
        }
        total += (long)n;
    }

    if (card)
        knot_lock();

    const bool closed = fclose(fp) == 0;

    leave_card(card);

    if (!closed)
        return -1;

    knot_board_heap_low("file write");
    return total;
}

bool knot_file_mkdir(const char *name)
{
    char full[96];

    if (!name || !resolve(name, full, sizeof full))
        return false;

    const bool card = enter_card(full);

    const bool made = mkdir(full, 0755) == 0 || errno == EEXIST;

    leave_card(card);
    return made;
}

bool knot_file_exists(const char *name)
{
    char full[96];
    struct stat st;

    if (!name)
        return false;

    while (*name == '/')
        name++;

    if (!resolve(name, full, sizeof full))
        return false;

    const bool card = enter_card(full);

    const bool there = stat(full, &st) == 0;

    leave_card(card);
    return there;
}

long knot_file_committed(const char *name)
{
    char full[96];
    struct stat st;

    if (!name)
        return -1;

    while (*name == '/')
        name++;

    if (!resolve(name, full, sizeof full))
        return -1;

    const bool card = enter_card(full);

    const bool there = stat(full, &st) == 0;

    leave_card(card);

    return there ? (long)st.st_size : -1;
}

/* The three calls a caller needs to move, drop and walk a name. They are
 * here rather than in the caller because a board's two filesystems disagree
 * about what a name is, and only the port knows which one answered. */

int knot_file_rename(const char *from, const char *to)
{
    char a[96], b[96];

    if (!from || !to)
        return -1;

    while (*from == '/')
        from++;
    while (*to == '/')
        to++;

    if (!resolve(from, a, sizeof a) || !resolve(to, b, sizeof b))
        return -1;

    const bool card = on_card(a) || on_card(b);

    if (card)
        knot_lock();

    const int rc = rename(a, b);

    if (card)
        knot_unlock();

    return rc;
}

bool knot_file_remove(const char *name)
{
    char full[96];
    struct stat st;

    if (!name)
        return false;

    while (*name == '/')
        name++;

    if (!resolve(name, full, sizeof full))
        return false;

    const bool card = enter_card(full);
    bool gone;

    if (stat(full, &st) != 0)
        gone = errno == ENOENT;
    else if (S_ISDIR(st.st_mode))
        gone = rmdir(full) == 0;
    else
        gone = unlink(full) == 0;

    leave_card(card);
    return gone;
}

int knot_file_each(const char *dir, knot_file_visit_t visit, void *user)
{
    char full[96];

    if (!dir || !visit)
        return -1;

    while (*dir == '/')
        dir++;

    if (!resolve(dir, full, sizeof full))
        return -1;

    const bool card = enter_card(full);
    DIR *d = opendir(full);

    if (!d) {
        leave_card(card);
        return -1;
    }

    int seen = 0;

    for (struct dirent *e = readdir(d); e; e = readdir(d)) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;

        seen++;
        if (!visit(e->d_name, user))
            break;
    }

    closedir(d);
    leave_card(card);
    return seen;
}
