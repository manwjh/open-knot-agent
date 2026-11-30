#include "tools/fstool.h"

#include "knot/args.h"
#include "knot/card.h"
#include "knot/prompt.h"
#include "knot/log.h"
#include "knot/rtos.h"
#include "knot/store.h"
#include "card/store_route.h"
#include "text/text.h"

#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* A mount point plus the longest name FAT allows. A path that cannot hold its
 * own name would name a different file, so the length is checked, not clipped. */
#define PATH_LEN   320u
#define Q_LEN      64u
/* The core caps a call's arguments, so text never arrives larger than that. */
#define TEXT_LEN   512u

/* A walk stops rather than runs: the answer is one page either way, and a card
 * of ten thousand files must not hold the loop for that long. What it may look
 * at is a budget of time, not of answer size - the answer is bounded by its own
 * bytes. Sixty-four was a budget the board's own storage exceeded: `memory/`
 * holds a hundred and fifty bands, so a `find` from the volume root spent
 * everything it had there, never reached `notes/`, and answered "nothing
 * matches" about a file three folders later. */
#define WALK_SEEN  400u
#define WALK_DEPTH 3u

/* Bytes held back from every answer so the line saying what was left out always
 * fits: a cut nobody can see is a file the model describes wrongly. */
#define NOTE_LEN   96u


/* Where the next write goes, and what it has not reached the card with yet.
 *
 * The card does not charge for bytes. An append of twenty and one of two
 * kilobytes take the same time here, because the cost is the close: FATFS then
 * writes the data sector, the FAT and the directory entry, and the card
 * programs each of those in milliseconds. So the handle stays open and the
 * lines gather here, going out as one sector when the turn ends.
 *
 * What that buys and what it costs: the bytes of a turn land together at the
 * end of it, so a note written and read back inside the same turn is consistent,
 * and a board that loses power mid-turn loses that turn's notes. The journal is
 * the memory that survives a cut; this is a file on a card. */
#define SETTLE_BYTES 2048u

static struct {
    FILE *f;
    char path[PATH_LEN];
    char bytes[SETTLE_BYTES];
    size_t n;
} g_pending;

static void pending_forget(void)
{
    g_pending.f = NULL;
    g_pending.path[0] = '\0';
    g_pending.n = 0;
}

/* The bytes reach the card and the handle stays open. */
static bool pending_drain(void)
{
    if (!g_pending.f)
        return true;

    if (g_pending.n && fwrite(g_pending.bytes, 1, g_pending.n, g_pending.f) != g_pending.n)
        return false;

    if (fflush(g_pending.f) != 0)
        return false;

    g_pending.n = 0;
    return true;
}

static bool prompt_file(const char *full)
{
    const char *rel = full;

    (void)knot_path_mount(full, &rel);
    return strncmp(rel, "prompt/", 7u) == 0;
}

/* The bytes reach the card and the length in the directory becomes the length
 * that was written. */
static bool settle_card(bool *prompt)
{
    *prompt = false;

    if (!g_pending.f)
        return true;

    bool changed = prompt_file(g_pending.path);
    bool drained = pending_drain();
    bool closed = fclose(g_pending.f) == 0;

    if (!drained || !closed)
        knot_log(KNOT_LOG_WARN, "fs: %s did not land: the card is full or gone",
                 g_pending.path);

    pending_forget();
    *prompt = changed;
    return drained && closed;
}

/* The card and the panel share one SPI bus, and the panel's driver hands the bus
 * back with a band still shifting. Every card access therefore happens under the
 * lock a frame is presented under: a FAT sector must not go out while the panel
 * is on the wire, or the SPI HAL finds a busy peripheral and asserts. */
bool knot_card_settle(void)
{
    bool prompt;

    knot_lock();
    bool ok = settle_card(&prompt);
    knot_unlock();

    /* Settle is when the medium has taken all it will take, success or failure.
     * Reopen a truncating write too: a failed close can still leave new bytes.
     * The audit also re-evaluates which policy files the next prompt may load. */
    if (prompt)
        knot_prompt_audit();
    return ok;
}

/* One answer accumulating in a buffer. `hold` is the part of the capacity no
 * answer text may take, because the closing note has first claim on it. */
typedef struct {
    char *text;
    size_t cap;
    size_t n;
    size_t hold;
    bool full;
} out_t;

/* One byte of every answer is its terminator, so it is never counted as room. */
static size_t room(const out_t *o)
{
    size_t used = o->n + o->hold + 1u;

    return used < o->cap ? o->cap - used : 0;
}

/* Nothing is written past the room left: a partial line is not a line. */
static void put_n(out_t *o, const char *bytes, size_t len)
{
    if (len > room(o)) {
        o->full = true;
        return;
    }

    memcpy(o->text + o->n, bytes, len);
    o->n += len;
    o->text[o->n] = '\0';
}

static void put(out_t *o, const char *text)
{
    put_n(o, text, strlen(text));
}

static bool putf_v(out_t *o, const char *fmt, va_list ap)
{
    size_t r = room(o);
    int n;

    n = vsnprintf(o->text + o->n, r, fmt, ap);

    /* A formatter that does not fit is a full page, not a shortened line: the
     * half it wrote is dropped by leaving the length where it was. */
    if (n < 0 || (size_t)n >= r) {
        o->full = true;
        o->text[o->n] = '\0';
        return false;
    }

    o->n += (size_t)n;
    return true;
}

static bool putf(out_t *o, const char *fmt, ...)
{
    va_list ap;
    bool fit;

    va_start(ap, fmt);
    fit = putf_v(o, fmt, ap);
    va_end(ap);

    return fit;
}

typedef enum {
    JOIN_OK,
    JOIN_ESCAPE,     /* a component climbs above the mount point */
    JOIN_LONG        /* the result does not fit in the caller's buffer */
} join_t;

/* Resolve `in` under the mount point. A path is refused rather than rewritten:
 * a rewritten path is one the model believes it used. */
static join_t join(const char *in, char *out, size_t cap)
{
    char rel[PATH_LEN];
    size_t n = 0;

    if (!in)
        return JOIN_ESCAPE;

    while (*in == '/')
        in++;

    while (*in) {
        const char *slash = strchr(in, '/');
        size_t len = slash ? (size_t)(slash - in) : strlen(in);

        if (len == 0) {
            in += 1;
            continue;
        }
        if (len == 1 && in[0] == '.') {
            in = slash ? slash + 1 : in + len;
            continue;
        }
        if (len == 2 && in[0] == '.' && in[1] == '.')
            return JOIN_ESCAPE;

        if (n > 0) {
            if (n + 1 >= sizeof rel)
                return JOIN_LONG;
            rel[n++] = '/';
        }

        if (n + len >= sizeof rel)
            return JOIN_LONG;

        memcpy(rel + n, in, len);
        n += len;
        in = slash ? slash + 1 : in + len;
    }

    rel[n] = '\0';

    if (!knot_path_abs(rel, out, cap))
        return JOIN_LONG;

    return JOIN_OK;
}

/* `prompt/env.md`, `prompt/skills.md` and `prompt/tools.md` are rewritten from
 * the firmware at boot and on reload. A write that landed would read as kept
 * and then disappear. */
static bool settled_prompt(const char *full, const char **shown)
{
    const char *rel = full;

    (void)knot_path_mount(full, &rel);
    if (shown)
        *shown = rel;

    return strcmp(rel, "prompt/env.md") == 0
        || strcmp(rel, "prompt/skills.md") == 0
        || strcmp(rel, "prompt/tools.md") == 0;
}

/* The journal is a file like any other, and a model asked to tidy up would erase
 * the agent's memory with it. Only the one at the volume's root is the live
 * file; a note of that name in a subdirectory is the person's. */
static bool is_journal(const char *full)
{
    const char *name = knot_store_journal_name();
    const char *rel;

    const char *root = knot_store_root();

    if (!name || !root)
        return false;

    rel = full + strlen(root);

    if (*rel == '/')
        rel++;

    return strchr(rel, '/') == NULL && strcmp(rel, name) == 0;
}

/* Four directories are not `fs`'s to write, and the guard is the shape of the
 * path rather than a list of names: `memory/` is what the board remembers,
 * `skills/` is authored through the skill tool, which checks the frontmatter and
 * stamps an origin, `voice/` is both what the microphone heard and what the
 * speaker is asked to say, and `session/` is the archive the memory writes when
 * a session seals. A model that writes any of them erases evidence or forges a
 * record; `wipe memory` is the one verb that takes the archive away, and it says
 * so.
 *
 * `prompt/` is writable on purpose: the three policy files are the board's own
 * text, and a model asked to change how it works has to be able to. They are
 * held to the caps the prompt audit applies, and a write that would overflow one
 * is refused here - a part the audit skips is a part that vanished. */
static const struct {
    const char *name;
    const char *owner;      /* who the refusal names, in the message */
} RESERVED[] = {
    { "memory", "the person" },
    { "skills", "the skill tool" },
    { "voice", "the microphone and the speaker" },
    { "session", "the memory" },
    { "photos", "the camera" },
};

static const char *reserved_dir(const char *full, const char **owner)
{
    const char *rel = full;

    (void)knot_path_mount(full, &rel);

    for (size_t i = 0; i < sizeof RESERVED / sizeof RESERVED[0]; i++) {
        size_t len = strlen(RESERVED[i].name);

        if (strncmp(rel, RESERVED[i].name, len) != 0)
            continue;
        if (rel[len] == '/' || rel[len] == '\0') {
            if (owner)
                *owner = RESERVED[i].owner;
            return RESERVED[i].name;
        }
    }

    return NULL;
}

/* Entries accumulate here, and `seen` counts what was looked at rather than what
 * was printed, so a filter that matches nothing still ends the walk. */
typedef struct {
    out_t *out;
    const char *q;          /* NULL lists every name */
    unsigned seen;
    unsigned skip;          /* matching entries still to pass over */
    unsigned limit;         /* entries to look at before stopping */
    unsigned printed;       /* entries this page actually carried */
    bool opened;            /* the requested directory could be opened */
    bool capped;            /* the entry limit stopped the walk */
} walk_t;

static void walk(walk_t *w, const char *dir, unsigned depth)
{
    DIR *d = opendir(dir);

    if (!d)
        return;

    w->opened = true;

    for (struct dirent *e = readdir(d); e; e = readdir(d)) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        if (w->out->full)
            break;
        if (w->seen >= w->limit) {
            w->capped = true;
            break;
        }

        w->seen++;

        char full[PATH_LEN];
        struct stat st;

        if (snprintf(full, sizeof full, "%s/%s", dir, e->d_name) >= (int)sizeof full)
            continue;
        /* The directory entry and the size are the same question asked of the
         * filesystem, so one call answers both what to print and what to open. */
        if (stat(full, &st) != 0)
            continue;

        bool is_dir = S_ISDIR(st.st_mode);
        /* A name that does not match is not printed but is still descended: the
         * file being looked for is usually inside a folder that does not match. */
        bool wanted = !w->q || !w->q[0] || strstr(e->d_name, w->q) != NULL;

        /* A page starts where the last one said it would: the entries before it
         * are passed over whole, so a subtree is never listed in halves. */
        if (wanted) {
            if (w->skip > 0) {
                w->skip--;
                continue;
            }

            /* Sizes are whole bytes, because a file has bytes and "3 KB" leaves
             * the reader to guess which of the two kinds of kilobyte it is. */
            bool fit = is_dir
                           ? putf(w->out, "%s/\n", e->d_name)
                           : putf(w->out, "%-32s %llu B\n", e->d_name,
                                  (unsigned long long)st.st_size);

            if (fit)
                w->printed++;
        }

        if (is_dir && depth > 1)
            walk(w, full, depth - 1);
    }

    closedir(d);
}

static knot_tool_rc_t list(const char *dir, const char *q, unsigned depth,
                           unsigned skip, out_t *o)
{
    walk_t w = { .out = o, .q = q, .skip = skip, .limit = skip + WALK_SEEN };

    walk(&w, dir, depth);
    o->hold = 0;

    if (!w.opened) {
        putf(o, "no directory at %s\n", dir);
        return KNOT_TOOL_FAILED;
    }

    /* An empty answer reads as a failure unless it says what it found. A walk
     * that ran out of entries found nothing because it stopped looking, and
     * "nothing matches" about the rest of the tree is a statement the board
     * cannot make: the reader is told to narrow the path instead. */
    if (o->n == 0 && !o->full) {
        if (q && w.capped)
            putf(o, "[the search stopped after %u entries without a match; "
                    "narrow the path]\n", w.seen);
        else if (q)
            putf(o, "[nothing matches \"%s\"]\n", q);
        else
            put(o, "[empty]\n");
    }

    /* One limit, one sentence, and it names where the next page starts: a reader
     * that ran out of room is told how to continue rather than how to narrow a
     * path that may have nothing narrower to offer. */
    if ((w.capped || o->full) && w.printed > 0)
        putf(o, "[page full; next skip=%u]\n", skip + w.printed);

    return KNOT_TOOL_DONE;
}

/* An empty file, a file shorter than one page and a page past the end all read
 * the same way: the line says how many bytes came back, from where, and how
 * large the file is, so no case needs its own wording. */
static knot_tool_rc_t read_page(const char *full, long from, out_t *o)
{
    char buf[128];
    long total;
    long got = 0;

    FILE *f = fopen(full, "rb");

    if (!f) {
        putf(o, "no file at %s\n", full);
        return KNOT_TOOL_FAILED;
    }

    if (fseek(f, 0, SEEK_END) != 0 || (total = ftell(f)) < 0) {
        fclose(f);
        putf(o, "cannot measure %s\n", full);
        return KNOT_TOOL_FAILED;
    }

    if (from < 0)
        from = 0;
    if (from > total)
        from = total;

    if (fseek(f, from, SEEK_SET) != 0) {
        fclose(f);
        putf(o, "cannot seek %s\n", full);
        return KNOT_TOOL_FAILED;
    }

    while (room(o) > 0) {
        size_t want = room(o) < sizeof buf ? room(o) : sizeof buf;

        want -= want % TEXT_UNIT;

        if (want == 0)
            break;

        size_t n = fread(buf, 1, want, f);

        if (n == 0)
            break;

        if (n == want) {
            size_t whole = knot_text_whole(buf, n);

            if (whole == 0)
                break;

            if (whole < n) {
                fseek(f, from + got + (long)whole, SEEK_SET);
                n = whole;
            }
        }

        put_n(o, buf, n);
        got += (long)n;
    }

    fclose(f);
    o->hold = 0;

    putf(o, "\n[%ld bytes from %ld, file is %ld, next from=%ld]\n",
         got, from, total, from + got);
    return KNOT_TOOL_DONE;
}

/* Make every directory the path needs. A write into a folder that does not exist
 * yet is the ordinary way to start a folder, so it must not need a second op.
 * Shared with the recorder, which names a file by the hour and so needs a
 * folder that no earlier write made. */
bool knot_fs_make_dirs(const char *root, char *full)
{
    if (!root || !full)
        return false;

    char *p = full + strlen(root);

    while (*p == '/')
        p++;

    for (;;) {
        char *slash = strchr(p, '/');

        if (!slash)
            return true;

        *slash = '\0';

        bool ok = mkdir(full, 0777) == 0 || errno == EEXIST;

        *slash = '/';

        if (!ok)
            return false;

        p = slash + 1;
    }
}

/* The handle this write needs, opened only when the one in hand is the wrong
 * one: a different name, or the same name being replaced rather than added to,
 * closes what is buffered for it first. */
static bool pending_use(const char *full, bool append)
{
    if (g_pending.f && append && strcmp(g_pending.path, full) == 0)
        return true;

    if (!knot_card_settle())
        return false;

    FILE *f = fopen(full, append ? "ab" : "wb");

    if (!f)
        return false;

    g_pending.f = f;
    g_pending.n = 0;
    snprintf(g_pending.path, sizeof g_pending.path, "%s", full);
    return true;
}

/* The cap the prompt audit holds a policy file to, or 0 for a file it does not
 * read as policy. One number, owned by the audit; this is the copy that can
 * refuse a write before the file is unreadable. */
static size_t policy_cap(const char *rel)
{
    if (strcmp(rel, KNOT_PROMPT_SOUL_PATH) == 0)
        return KNOT_PROMPT_SOUL_MAX;
    if (strcmp(rel, KNOT_PROMPT_AGENTS_PATH) == 0)
        return KNOT_PROMPT_AGENTS_MAX;
    if (strcmp(rel, KNOT_PROMPT_USER_PATH) == 0)
        return KNOT_PROMPT_USER_MAX;

    return 0;
}

static size_t policy_bytes(const char *rel)
{
    knot_file_t *f = rel ? knot_file_open(rel) : NULL;

    if (!f)
        return 0;

    long size = knot_file_size(f);

    knot_file_close(f);

    return size > 0 ? (size_t)size : 0u;
}

/* What the other two policy files already weigh: the audit budgets the three
 * together as well, and a set that does not fit loses its last part. */
static size_t policy_siblings(const char *skip)
{
    static const char *const FILES[] = {
        KNOT_PROMPT_SOUL_PATH, KNOT_PROMPT_AGENTS_PATH, KNOT_PROMPT_USER_PATH,
    };
    size_t total = 0;

    for (size_t i = 0; i < sizeof FILES / sizeof FILES[0]; i++) {
        if (strcmp(FILES[i], skip) != 0)
            total += policy_bytes(FILES[i]);
    }

    return total;
}

static knot_tool_rc_t store_text(char *full, const char *text, bool append,
                                 out_t *o)
{
    const char *owner = NULL;
    const char *reserved = reserved_dir(full, &owner);

    if (reserved) {
        putf(o, "refused: %s/ belongs to %s; read it, do not write it\n",
             reserved, owner);
        return KNOT_TOOL_FAILED;
    }

    if (is_journal(full)) {
        putf(o, "refused: %s is the journal this board keeps its memory in\n", full);
        return KNOT_TOOL_FAILED;
    }

    const char *settled = NULL;

    if (settled_prompt(full, &settled)) {
        putf(o, "refused: %s is settled by the firmware\n", settled);
        return KNOT_TOOL_FAILED;
    }

    /* A policy file is read whole by the next prompt, under a cap. A write past
     * it is refused here rather than making the part vanish from the prompt. */
    const char *rel = full;

    (void)knot_path_mount(full, &rel);

    size_t cap = policy_cap(rel);

    if (cap > 0) {
        size_t base = 0;

        if (append) {
            base = policy_bytes(rel);

            /* Bytes of this same file still in the write buffer are part of it
             * even though the medium has not seen them yet. */
            if (g_pending.f && strcmp(g_pending.path, full) == 0)
                base += g_pending.n;
        }

        /* Two ceilings, one number the caller has to work with: this file's own
         * cap, and what the other two leave of the shared budget. */
        size_t siblings = policy_siblings(rel);
        size_t room = cap;

        if (siblings >= KNOT_PROMPT_TOTAL_MAX)
            room = 0;
        else if (room > KNOT_PROMPT_TOTAL_MAX - siblings)
            room = KNOT_PROMPT_TOTAL_MAX - siblings;

        size_t want = base + strlen(text);

        if (want > room) {
            putf(o, "refused: %s has %u bytes left (its cap is %u; the three "
                    "policy files share %u); this write would make %u\n",
                 full, (unsigned)(room > base ? room - base : 0u), (unsigned)cap,
                 (unsigned)KNOT_PROMPT_TOTAL_MAX, (unsigned)want);
            return KNOT_TOOL_FAILED;
        }
    }

    if (!knot_fs_make_dirs(knot_path_mount(full, NULL), full)) {
        putf(o, "cannot create a folder for %s\n", full);
        return KNOT_TOOL_FAILED;
    }

    if (!pending_use(full, append)) {
        putf(o, "cannot open %s for writing\n", full);
        return KNOT_TOOL_FAILED;
    }

    /* One call carries less text than the buffer holds, so a line that does not
     * fit means earlier ones are already in it: they go out now and this one
     * follows, still without closing. */
    size_t len = strlen(text);

    if (g_pending.n + len > sizeof g_pending.bytes && !pending_drain()) {
        putf(o, "write to %s stopped short: the card is full or gone\n", full);
        /* A handle over a card that refused the bytes is not worth keeping. */
        (void)knot_card_settle();
        return KNOT_TOOL_FAILED;
    }

    memcpy(g_pending.bytes + g_pending.n, text, len);
    g_pending.n += len;

    putf(o, "%s %u bytes to %s\n", append ? "appended" : "wrote", (unsigned)len,
         full);
    return KNOT_TOOL_DONE;
}

/* A name removed is a sector the card rewrites, and the panel presents frames
 * from the same wires while that happens: `run_card` already holds the bus lock
 * for the whole call, so these removals stand on it too. The walk is bounded
 * twice - in names and in depth - because it runs on the loop's stack, and the
 * loop has a turn's worth of room rather than a tree's. What the bounds leave
 * behind is said in the reply: a delete that reads as finished while files
 * remain is the one answer worse than a refusal. */
#define RM_MAX   128u
#define RM_DEPTH 3u

typedef struct {
    unsigned gone;      /* names removed, the named directory included */
    bool capped;        /* the name bound stopped the walk */
    bool stuck;         /* a name the filesystem would not remove */
    bool deep;          /* `stuck` because a folder was below the depth bound */
} rm_t;

static void remove_tree(rm_t *r, const char *path, bool is_dir, unsigned depth)
{
    if (!is_dir) {
        if (unlink(path) == 0)
            r->gone++;
        else
            r->stuck = true;
        return;
    }

    DIR *d = opendir(path);

    if (!d) {
        r->stuck = true;
        return;
    }

    for (struct dirent *e = readdir(d); e; e = readdir(d)) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        if (r->gone >= RM_MAX) {
            r->capped = true;
            break;
        }

        char child[PATH_LEN];
        struct stat st;

        if (snprintf(child, sizeof child, "%s/%s", path, e->d_name) >= (int)sizeof child
            || stat(child, &st) != 0) {
            r->stuck = true;
            continue;
        }

        bool child_dir = S_ISDIR(st.st_mode);

        /* A tree deeper than the bound is left standing rather than reported as
         * gone: the model can name the level it wants and call again. */
        if (child_dir && depth <= 1) {
            r->stuck = true;
            r->deep = true;
            continue;
        }

        remove_tree(r, child, child_dir, depth - 1);
    }

    closedir(d);

    /* FATFS refuses a directory that still holds names, so this runs last and
     * says so when it fails instead of leaving the parent's contents unlisted. */
    if (r->capped)
        return;

    if (rmdir(path) == 0)
        r->gone++;
    else
        r->stuck = true;
}

static knot_tool_rc_t remove_path(const char *full, out_t *o)
{
    const char *owner = NULL;
    const char *reserved = reserved_dir(full, &owner);

    if (reserved) {
        putf(o, "refused: %s/ belongs to %s; remove it there\n", reserved, owner);
        return KNOT_TOOL_FAILED;
    }

    if (is_journal(full)) {
        putf(o, "refused: %s is the journal this board keeps its memory in\n", full);
        return KNOT_TOOL_FAILED;
    }

    const char *settled = NULL;

    if (settled_prompt(full, &settled)) {
        putf(o, "refused: %s is settled by the firmware\n", settled);
        return KNOT_TOOL_FAILED;
    }

    const char *root = knot_store_root();

    if (root && strcmp(full, root) == 0) {
        putf(o, "refused: %s is the card itself; name what to delete\n", full);
        return KNOT_TOOL_FAILED;
    }

    struct stat st;

    if (stat(full, &st) != 0) {
        putf(o, "no file or folder at %s\n", full);
        return KNOT_TOOL_FAILED;
    }

    bool is_dir = S_ISDIR(st.st_mode);
    rm_t r;

    memset(&r, 0, sizeof r);
    remove_tree(&r, full, is_dir, RM_DEPTH);

    /* The head of the answer says what went; the notes below say what did not
     * and which call would reach it, because those lead to different next
     * calls - a second `rm` here, or a name further in. */
    if (r.gone == 0) {
        putf(o, "removed nothing at %s\n", full);
    } else {
        /* One name is a file, or a folder that was already empty; anything more
         * is a tree, and the count says how much went with it. */
        putf(o, "removed %s\n", full);

        if (r.gone > 1)
            putf(o, "  %u names in all, the folder included\n", r.gone);
    }

    if (r.capped)
        putf(o, "[stopped at %u names; call rm again for the rest]\n", RM_MAX);
    if (r.stuck && r.deep)
        putf(o, "[a folder inside is deeper than one call walks; name it]\n");
    if (r.stuck && !r.deep)
        putf(o, "[some names would not go: the card refused]\n");

    /* A partial tree removal still changed what the next prompt would read. */
    if (r.gone > 0 && prompt_file(full))
        knot_prompt_audit();

    return r.gone > 0 ? KNOT_TOOL_DONE : KNOT_TOOL_FAILED;
}

/* A refusal is one line: the reason the call could not be done, in the words the
 * model will read. */
static knot_tool_rc_t refuse(out_t *o, size_t *used, const char *fmt, ...)
{
    va_list ap;

    o->hold = 0;
    va_start(ap, fmt);
    putf_v(o, fmt, ap);
    va_end(ap);
    put(o, "\n");

    *used = o->n;
    return KNOT_TOOL_FAILED;
}

static knot_tool_rc_t run_card(const char *args, size_t len, char *out, size_t cap,
                               size_t *used)
{
    char op[8] = "";
    char path[PATH_LEN] = "";
    char q[Q_LEN] = "";
    char text[TEXT_LEN] = "";
    char full[PATH_LEN] = "";
    long from = 0;
    long skip = 0;

    out_t o = { out, cap, 0, NOTE_LEN, false };

    *used = 0;
    out[0] = '\0';

    if (!knot_store_root())
        return refuse(&o, used, "no volume: files are not available");

    if (knot_arg_text(args, len, "op", op, sizeof op) != KNOT_ARG_OK)
        return refuse(&o, used, "no op: say ls, find, read, write, append or rm");

    if (knot_arg_text(args, len, "path", path, sizeof path) != KNOT_ARG_OK)
        return refuse(&o, used, "no path, or one too long to name a file");

    switch (join(path, full, sizeof full)) {
    case JOIN_ESCAPE:
        return refuse(&o, used, "refused: that path leaves the card");
    case JOIN_LONG:
        return refuse(&o, used, "path is too long for this volume");
    case JOIN_OK:
        break;
    }

    bool writing = strcmp(op, "write") == 0 || strcmp(op, "append") == 0;

    /* One call carries one page of text, and a page is what a refusal names, so a
     * long file is written in parts instead of arriving cut. */
    if (writing) {
        switch (knot_arg_text(args, len, "text", text, sizeof text)) {
        case KNOT_ARG_OK:
            break;
        case KNOT_ARG_LONG:
            return refuse(&o, used, "text is over %u bytes: send it in parts "
                                    "with append", (unsigned)sizeof text - 1u);
        default:
            return refuse(&o, used, "write and append need text");
        }
    }

    knot_arg_text(args, len, "q", q, sizeof q);
    (void)knot_arg_int(args, len, "from", &from);
    (void)knot_arg_int(args, len, "skip", &skip);

    if (skip < 0)
        skip = 0;

    knot_tool_rc_t rc;

    /* A reader sees the card, not the buffer: `read` on the file just written,
     * `ls` on the folder that holds it, `find` over the whole tree. A delete is
     * the same kind of reader: bytes owed to a file have to land before the name
     * they belong to goes, or the flush would write them back into nothing. */
    if (!writing && !knot_card_settle())
        return refuse(&o, used, "the card did not take the last write");

    if (strcmp(op, "ls") == 0)
        rc = list(full, NULL, 1, (unsigned)skip, &o);
    else if (strcmp(op, "find") == 0) {
        if (!q[0])
            return refuse(&o, used, "find needs q: part of a name to look for");
        rc = list(full, q, WALK_DEPTH, (unsigned)skip, &o);
    } else if (strcmp(op, "read") == 0)
        rc = read_page(full, from, &o);
    else if (strcmp(op, "write") == 0)
        rc = store_text(full, text, false, &o);
    else if (strcmp(op, "append") == 0)
        rc = store_text(full, text, true, &o);
    else if (strcmp(op, "rm") == 0)
        rc = remove_path(full, &o);
    else
        return refuse(&o, used, "unknown op: say ls, find, read, write, append or rm");

    o.hold = 0;

    *used = o.n;
    return rc;
}

knot_tool_rc_t knot_fs_run(const char *args, size_t len, char *out, size_t cap,
                           size_t *used)
{
    knot_lock();
    knot_tool_rc_t rc = run_card(args, len, out, cap, used);
    knot_unlock();

    return rc;
}

knot_tool_rc_t knot_fs_start(const knot_args_t *args, void *ctx)
{
    char out[KNOT_FS_TEXT_MAX];
    size_t used = 0;

    (void)ctx;

    knot_tool_rc_t rc = knot_fs_run(args->json, args->len, out, sizeof out, &used);

    if (used > 0)
        knot_tool_emit(out, used);

    return rc;
}
