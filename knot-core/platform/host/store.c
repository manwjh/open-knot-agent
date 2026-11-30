#include "knot/store.h"

#include "host.h"
#include "memory/records.h"


#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define RAM_BYTES  (64u * 1024u)
#define FILE_BYTES (32u * 1024u * 1024u)

#define NAME_MAX_LEN 64u
/* The host volume is a table of leaves, and it has to be wide enough for a
 * folder the board would consider ordinary: a test that needs the band folder
 * ahead of the node count cannot be written in sixteen of them. */
#define FILES_MAX    192u
#define FILE_MAX     (16u * 1024u)

/* Directories are names too, because the session archive is one directory per
 * sealed session and the wipe walks them. The host keeps no hierarchy: a name
 * that ends in `/` is a directory entry, and a file's name is its whole path. */
#define DIRS_MAX     64u

struct knot_store {
    int fd;                 /* -1 when the volume lives in RAM */
    uint8_t *ram;
    uint32_t cap;
    uint32_t tail;
    bool opened;
    bool present;
};

/* A named file, kept the way the journal is kept: in RAM unless an environment
 * variable names a real file for the journal. A suite that stages a card on disk
 * still gets its prompt files from here, which is the point - the files the
 * firmware renders are not the suite's to write. */
typedef struct {
    char name[NAME_MAX_LEN];
    uint32_t len;
    bool used;
    uint8_t bytes[FILE_MAX];
} held_t;

/* Where the flat table's names start. */
static const char *g_root = "/";

static uint8_t g_journal_ram[RAM_BYTES];
static knot_store_t g_journal = { .fd = -1 };
static held_t g_files[FILES_MAX];

/* A directory is a name in its own table. It holds no children here - the
 * children are the leaves whose path starts with its name - so the table is a
 * flat list, and `knot_file_each` is what turns it back into a folder. */
static char g_dirs[DIRS_MAX][NAME_MAX_LEN];
static bool g_dir_used[DIRS_MAX];

/* A handle is the file itself: nothing about a named file changes under a
 * reader, because a write replaces the whole of it. */
struct knot_file {
    const held_t *held;
};

static held_t *find(const char *path)
{
    for (size_t i = 0; i < FILES_MAX; i++) {
        if (g_files[i].used && strcmp(g_files[i].name, path) == 0)
            return &g_files[i];
    }
    return NULL;
}

static held_t *make(const char *path)
{
    held_t *h = find(path);

    if (h)
        return h;

    for (size_t i = 0; i < FILES_MAX; i++) {
        if (!g_files[i].used) {
            memset(&g_files[i], 0, sizeof g_files[i]);
            snprintf(g_files[i].name, sizeof g_files[i].name, "%s", path);
            g_files[i].used = true;
            return &g_files[i];
        }
    }
    return NULL;
}

static bool dir_find(const char *path)
{
    for (size_t i = 0; i < DIRS_MAX; i++) {
        if (g_dir_used[i] && strcmp(g_dirs[i], path) == 0)
            return true;
    }
    return false;
}

static bool dir_make(const char *path)
{
    if (strlen(path) >= NAME_MAX_LEN)
        return false;

    if (dir_find(path))
        return true;

    for (size_t i = 0; i < DIRS_MAX; i++) {
        if (!g_dir_used[i]) {
            snprintf(g_dirs[i], sizeof g_dirs[i], "%s", path);
            g_dir_used[i] = true;
            return true;
        }
    }
    return false;
}

static void dir_drop(const char *path)
{
    for (size_t i = 0; i < DIRS_MAX; i++) {
        if (g_dir_used[i] && strcmp(g_dirs[i], path) == 0) {
            g_dir_used[i] = false;
            g_dirs[i][0] = '\0';
            return;
        }
    }
}

/* Whether `path` sits inside `dir` and what follows the separator. The whole
 * `dir` is compared, so `session` does not answer for `session-old`. */
static bool under(const char *path, const char *dir, const char **rest)
{
    size_t n = strlen(dir);

    if (strncmp(path, dir, n) != 0 || path[n] != '/')
        return false;

    *rest = path + n + 1;
    return true;
}

/* A name one level below `dir`: no further separator in what follows. */
static bool child_of(const char *path, const char *dir, const char **child)
{
    const char *rest;

    return under(path, dir, &rest) && strchr(rest, '/') == NULL &&
           (*child = rest) != NULL;
}

static bool put(knot_store_t *s, uint32_t off, const void *bytes, size_t len)
{
    if (off + len > s->cap)
        return false;

    if (s->fd >= 0)
        return pwrite(s->fd, bytes, len, (off_t)off) == (ssize_t)len;

    memcpy(s->ram + off, bytes, len);
    return true;
}

static size_t get(knot_store_t *s, uint32_t off, void *out, size_t cap)
{
    if (off >= s->tail)
        return 0;

    size_t available = s->tail - off;
    size_t n = cap < available ? cap : available;

    if (s->fd >= 0) {
        ssize_t got = pread(s->fd, out, n, (off_t)off);
        return got > 0 ? (size_t)got : 0;
    }

    memcpy(out, s->ram + off, n);
    return n;
}

/* A file volume is a build artefact of the host: it starts empty every run, so
 * a test never reads a record the previous run left behind. KNOT_PERSIST keeps
 * it instead, which is how a suite stages the other half of a power cut. */
static bool attach(knot_store_t *s)
{
    const char *path = getenv("KNOT_FLASH_FILE");
    const char *keep = getenv("KNOT_PERSIST");
    bool persist = keep && keep[0] != '0';

    if (path && path[0]) {
        int flags = O_RDWR | O_CREAT | (persist ? 0 : O_TRUNC);

        s->fd = open(path, flags, 0600);
        if (s->fd < 0) {
            s->present = false;
            return false;
        }
        s->cap = FILE_BYTES;

        /* What the file holds is the truth: a volume that survived a cut may
         * end in a half-written record, and the scan decides what is real. */
        off_t size = lseek(s->fd, 0, SEEK_END);
        s->tail = size > 0 ? (uint32_t)size : 0;
        return s->present = true;
    }

    s->ram = g_journal_ram;
    s->cap = RAM_BYTES;
    s->tail = 0;
    return s->present = true;
}

knot_store_t *knot_store_open(void)
{
    if (g_journal.opened)
        return g_journal.present ? &g_journal : NULL;

    g_journal.opened = true;
    return attach(&g_journal) ? &g_journal : NULL;
}

const char *knot_store_root(void)
{
    /* The host's files are one flat table addressed by the path a caller would
     * have used, so the root is the prefix those names carry rather than a
     * directory. A suite picks the prefix so one run's files cannot be read back
     * by the next; "/" is the answer when nothing picked. */
    return g_root;
}

void knot_host_set_root(const char *root)
{
    g_root = (root && root[0]) ? root : "/";
}

const char *knot_store_journal_name(void)
{
    return "journal.bin";
}

void knot_host_files_erase(void)
{
    memset(g_files, 0, sizeof g_files);
    memset(g_dirs, 0, sizeof g_dirs);
    memset(g_dir_used, 0, sizeof g_dir_used);
}

long knot_store_append_raw(knot_store_t *s, const char *bytes, size_t len)
{
    if (!s || !put(s, s->tail, bytes, len))
        return -1;

    long off = (long)s->tail;
    s->tail += (uint32_t)len;
    return off;
}

long knot_store_write(knot_store_t *s, long off, const char *bytes, size_t len)
{
    if (!s || !s->present || off < 0 || len == 0)
        return -1;
    if ((uint32_t)off > s->cap || len > s->cap - (uint32_t)off)
        return -1;
    if (!put(s, (uint32_t)off, bytes, len))
        return -1;

    if ((uint32_t)off + (uint32_t)len > s->tail)
        s->tail = (uint32_t)off + (uint32_t)len;
    return (long)len;
}

long knot_store_append(knot_store_t *s, uint32_t type, const char *bytes,
                       size_t len)
{
    uint8_t hdr[KNOT_REC_HDR];

    if (!s || (uint32_t)len + KNOT_REC_HDR > s->cap - s->tail)
        return -1;

    knot_rec_pack(hdr, type, (uint32_t)len, knot_crc32_update(0, bytes, len));

    long payload = (long)s->tail + (long)KNOT_REC_HDR;

    if (!put(s, s->tail, hdr, sizeof hdr) ||
        !put(s, (uint32_t)payload, bytes, len))
        return -1;

    s->tail += KNOT_REC_HDR + (uint32_t)len;
    return payload;
}

static size_t read_at(void *ctx, long off, void *out, size_t cap)
{
    knot_store_t *s = ctx;

    return off < 0 ? 0 : get(s, (uint32_t)off, out, cap);
}

long knot_store_scan(knot_store_t *s, knot_store_visit_t visit, void *user)
{
    if (!s)
        return -1;

    return knot_rec_scan(s, read_at, (long)s->tail, visit, user);
}

long knot_store_read(knot_store_t *s, long off, char *out, size_t cap)
{
    if (!s || off < 0)
        return -1;

    size_t n = get(s, (uint32_t)off, out, cap);
    return n > 0 ? (long)n : -1;
}

long knot_store_record(knot_store_t *s, long off, uint32_t *type, char *out,
                       size_t cap)
{
    uint8_t hdr[KNOT_REC_HDR];
    uint32_t t = 0, len = 0, crc = 0;

    if (!s || off < (long)KNOT_REC_HDR)
        return -1;
    if (get(s, (uint32_t)(off - (long)KNOT_REC_HDR), hdr, sizeof hdr) != sizeof hdr)
        return -1;
    knot_rec_unpack(hdr, &t, &len, &crc);

    if (type)
        *type = t;
    if (out && cap > 0) {
        size_t want = cap < len ? cap : len;

        if (get(s, (uint32_t)off, out, want) != want)
            return -1;
    }
    return (long)len;
}

long knot_store_tail(knot_store_t *s)
{
    return s ? (long)s->tail : -1;
}

int knot_store_truncate(knot_store_t *s, long off)
{
    if (!s || off < 0 || (uint32_t)off > s->tail)
        return -1;

    if (s->fd >= 0 && ftruncate(s->fd, (off_t)off) != 0)
        return -1;

    s->tail = (uint32_t)off;
    return 0;
}

int knot_store_stats(knot_store_t *s, uint32_t *used, uint32_t *total)
{
    if (!s)
        return -1;
    if (used)
        *used = s->tail;
    if (total)
        *total = s->cap;
    return 0;
}

knot_file_t *knot_file_open(const char *path)
{
    static knot_file_t handle;

    if (!path)
        return NULL;

    while (*path == '/')
        path++;

    const held_t *held = find(path);

    if (!held)
        return NULL;

    handle.held = held;
    return &handle;
}

long knot_file_size(knot_file_t *f)
{
    return f && f->held ? (long)f->held->len : -1;
}

long knot_file_read(knot_file_t *f, long off, void *out, size_t cap)
{
    if (!f || !f->held || off < 0 || (uint32_t)off > f->held->len)
        return -1;

    size_t room = f->held->len - (uint32_t)off;
    size_t n = cap < room ? cap : room;

    memcpy(out, f->held->bytes + off, n);
    return (long)n;
}

void knot_file_close(knot_file_t *f)
{
    (void)f;        /* the handle is the file; nothing was taken to read it */
}

long knot_file_write(const char *path, const void *bytes, size_t len)
{
    if (!path || len > FILE_MAX)
        return -1;

    while (*path == '/')
        path++;

    held_t *h = make(path);

    if (!h)
        return -1;

    memcpy(h->bytes, bytes, len);
    h->len = (uint32_t)len;
    return (long)len;
}

long knot_file_append(const char *path, const void *bytes, size_t len)
{
    if (!path || (!bytes && len))
        return -1;

    while (*path == '/')
        path++;

    held_t *h = make(path);

    if (!h)
        return -1;

    if (len > FILE_MAX - h->len)
        return -1;

    if (len) {
        memcpy(h->bytes + h->len, bytes, len);
        h->len += (uint32_t)len;
    }

    return (long)len;
}

long knot_file_write_stream(const char *path, knot_file_fill_t fill, void *user)
{
    static char stage[512];
    static char whole[FILE_MAX];
    size_t total = 0;

    if (!path || !fill)
        return -1;

    for (;;) {
        size_t n = fill(user, stage, sizeof stage);

        if (n > sizeof stage || total + n > FILE_MAX)
            return -1;
        if (n == 0)
            break;

        memcpy(whole + total, stage, n);
        total += n;
    }

    return knot_file_write(path, whole, total);
}

bool knot_file_mkdir(const char *name)
{
    if (!name)
        return false;

    while (*name == '/')
        name++;

    /* A table of leaves has no hierarchy, but it does keep the names: the
     * archive asks whether a session directory is taken before it writes one. */
    return dir_make(name);
}

bool knot_file_exists(const char *name)
{
    if (!name)
        return false;

    while (*name == '/')
        name++;

    /* A name is a leaf or a directory; both are names this volume holds, and
     * the archive asks for the directory before it writes into it. */
    return find(name) != NULL || dir_find(name);
}

long knot_file_committed(const char *name)
{
    const held_t *leaf;

    if (!name)
        return -1;

    while (*name == '/')
        name++;

    /* The host holds bytes in RAM and has no cache to fall behind, so what a
     * reader sees and what the medium would keep are one figure. */
    leaf = find(name);

    return leaf ? (long)leaf->len : -1;
}

int knot_file_rename(const char *from, const char *to)
{
    if (!from || !to)
        return -1;

    while (*from == '/')
        from++;
    while (*to == '/')
        to++;

    held_t *h = find(from);

    if (!h || strlen(to) >= sizeof h->name)
        return -1;

    /* A destination that already exists is the caller's mistake: the archive
     * only ever renames a fresh `.tmp` name onto a name nothing holds. */
    if (find(to) || dir_find(to))
        return -1;

    snprintf(h->name, sizeof h->name, "%s", to);
    return 0;
}

bool knot_file_remove(const char *name)
{
    if (!name)
        return false;

    while (*name == '/')
        name++;

    held_t *h = find(name);

    if (h) {
        h->used = false;
        h->name[0] = '\0';
        h->len = 0;
        return true;
    }

    if (!dir_find(name))
        return true;        /* already gone, which is the promise */

    /* A directory goes only when nothing is under it, so a half-deleted tree
     * says so instead of vanishing with its children. */
    for (size_t i = 0; i < FILES_MAX; i++) {
        const char *rest;

        if (g_files[i].used && under(g_files[i].name, name, &rest))
            return false;
    }
    for (size_t i = 0; i < DIRS_MAX; i++) {
        const char *rest;

        if (g_dir_used[i] && strcmp(g_dirs[i], name) != 0 &&
            under(g_dirs[i], name, &rest))
            return false;
    }

    dir_drop(name);
    return true;
}

int knot_file_each(const char *dir, knot_file_visit_t visit, void *user)
{
    int seen = 0;

    if (!dir || !visit)
        return -1;

    while (*dir == '/')
        dir++;

    if (!dir_find(dir))
        return -1;

    for (size_t i = 0; i < FILES_MAX; i++) {
        const char *child;

        if (!g_files[i].used || !child_of(g_files[i].name, dir, &child))
            continue;

        seen++;
        if (!visit(child, user))
            return seen;
    }

    for (size_t i = 0; i < DIRS_MAX; i++) {
        const char *child;

        if (!g_dir_used[i] || !child_of(g_dirs[i], dir, &child))
            continue;

        seen++;
        if (!visit(child, user))
            return seen;
    }

    return seen;
}
