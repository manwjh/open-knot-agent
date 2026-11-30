#include "tools/stationtool.h"

#include "knot/args.h"
#include "tools/fstool.h"
#include "knot/card.h"
#include "knot/knot.h"
#include "knot/log.h"
#include "knot/net.h"
#include "knot/board_config.h"
#include "knot/rtos.h"
#include "knot/time.h"
#include "card/store_route.h"

#include <ctype.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

/* The site, the path this tool asks for and a query encoded to three bytes a
 * character: the widest of the three is a search, and it is refused rather than
 * clipped when it does not fit. */
#define URL_BUF     576u
#define PATH_BUF    384u
#define QUERY_MAX   100u

/* A site is bounded by the URL the transport can carry, a token by the width of
 * the header that has to hold it. Both are refused rather than clipped into a
 * URL nobody wrote, which is why neither is sized by the per-call cap: a value
 * this board cannot use is a value it should not accept. */
#define SITE_MAX    223u
#define TOKEN_MAX   192u

/* "Bearer " and the widest token above. */
#define AUTH_BUF    (TOKEN_MAX + 8u)

/* The record being composed for the site. The body is narrower than the
 * arguments cap because the site and the token travel in the same call: a
 * typical URL (30) and token (45) leave just under 400. */
#define POST_BUF    1024u
#define POST_TEXT   384u

/* A post body may come from the volume instead of the argument list. The
 * argument cap is a kilobyte, so a long Markdown file can only travel as a
 * stream; the body is read in 256-byte slices and JSON-escaped as it goes. */
#define BODY_MAX    32768u
#define BODY_BUF    1024u
#define HEAD_MAX    512u
#define TAIL_MAX    512u
#define IMGS_MAX    9u
#define TYPE_MAX    128u

#define ID_MAX       40u

/* A mount point plus a path inside it, as `fs` bounds the same walk. */
#define CARD_PATH_  320u
#define NAME_MAX_    64u

/* Where an answer lands, and how many are kept. A delivery removes everything
 * older than the newest of these, so asking for the same feed twice does not
 * grow without end on a card that is also the journal's. */
#define INBOX       "inbox"
#define KEEP         8u

/* How long the station may be silent before the call gives up. Twenty seconds of
 * nothing is a host that is not answering, and a board waiting on it would sit in
 * `execute` until the cable is pulled. Twenty seconds of *something* is not that:
 * an eighty-kilobyte feed over a card that writes at six megabytes a minute takes
 * longer than the silence it is meant to bound, and a ceiling on the whole
 * request would be a ceiling on the card's write rate - which is not this file's
 * to set. So the clock is reset by every byte that moves, in either direction. */
#define SILENCE_MS 20000u

enum { IDLE, ASKING };
enum { OP_FEED, OP_SEARCH, OP_READ, OP_POST, OP_UPLOAD, OP_ME };
enum { BODY_NONE, BODY_TEXT, BODY_FILE, BODY_JSON, BODY_UPLOAD };
enum { STAGE_HEAD, STAGE_BODY, STAGE_TAIL, STAGE_DONE };

static struct {
    uint8_t state;
    uint8_t op;
    uint32_t touched_at;     /* mono ms of the last byte that moved */
    bool done;
    bool whole;              /* the request ended on its own, not cut short */
    int status;
    FILE *file;              /* the answer, written as it arrives */
    size_t wrote;
    size_t src_pos;
    size_t post_len;
    char url[URL_BUF];
    char auth[AUTH_BUF];
    char post[POST_BUF];
    char path[PATH_BUF];     /* where it is, in the words the model reads */
    char type[TYPE_MAX];     /* the POST content type */
    char receipt[1024];      /* the first bytes of the answer */
    size_t receipt_len;
    char id[ID_MAX + 1];     /* record/upload id, from the answer */
    char public_url[128];    /* record url, from the answer */
} g KNOT_EXT_RAM_BSS;

/* A body that streams from a file: the JSON head and tail are composed once,
 * the middle is read and (for a Markdown body) escaped as it is sent. The
 * escape buffer holds one 256-byte read at its worst (two bytes per input). */
static struct {
    uint8_t mode;
    uint8_t stage;
    FILE *file;
    char head[HEAD_MAX];
    size_t head_len, head_pos;
    char tail[TAIL_MAX];
    size_t tail_len, tail_pos;
    char buf[BODY_BUF];
    size_t buf_len, buf_pos;
    char raw[256];
    size_t raw_len, raw_pos;
    size_t total_len;        /* exact bytes the source will emit */
    char boundary[48];
    bool escape;
    bool image;
} g_body KNOT_EXT_RAM_BSS;

/* The card's own paths for the inbox, outside `g` because they are the same for
 * every call and the loop's stack is already half spent by the time a tool
 * runs. Everything a tool needs while it runs lives here for the same reason. */
static char g_dir[CARD_PATH_];
static char g_file[CARD_PATH_];
static char g_scratch[CARD_PATH_];
static char g_name[NAME_MAX_ + 1];
static char g_stamp[20];
static char g_line[192];

/* ---- where an answer goes ---- */

static const char *op_word(int op)
{
    switch (op) {
    case OP_FEED:   return "feed";
    case OP_SEARCH: return "search";
    case OP_READ:   return "read";
    case OP_POST:   return "post";
    case OP_UPLOAD: return "upload";
    default:        return "me";
    }
}

/* Epoch seconds as `YYYYMMDD-HHMMSS`, the inverse of days-from-civil: no table
 * and no library. A name that sorts the way time does is what lets the prune
 * pick the oldest without reading a date back out of it. */
static void stamp_text(char *out, size_t cap, int64_t epoch)
{
    int64_t days = epoch / 86400;
    int64_t secs = epoch % 86400;

    if (secs < 0) {
        secs += 86400;
        days--;
    }

    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int64_t y = (int64_t)yoe + era * 400;
    unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    unsigned mp = (5u * doy + 2u) / 153u;
    unsigned d = doy - (153u * mp + 2u) / 5u + 1u;
    unsigned m = mp < 10u ? mp + 3u : mp - 9u;

    y += m <= 2u;

    snprintf(out, cap, "%04d%02d%02d-%02d%02d%02d", (int)y, m, d,
             (int)(secs / 3600), (int)(secs / 60 % 60), (int)(secs % 60));
}

/* This tool's own files, so a note the model wrote into the same folder is never
 * what a delivery removes. */
static bool is_answer(const char *name)
{
    size_t n = strlen(name);

    return n > 5u && strcmp(name + n - 5u, ".json") == 0;
}

/* Every card transaction takes the same lock the display holds while a band is
 * going out: the panel's transfer is queued and the driver hands the bus to the
 * next waiter the moment it is released, so a card access that is already
 * waiting lands inside a band that has not finished - which the card driver
 * treats as a fatal command-in-flight and reboots over. */
static unsigned inbox_count(void)
{
    knot_lock();
    DIR *d = opendir(g_dir);

    if (!d) {
        knot_unlock();
        return 0;
    }

    unsigned n = 0;

    for (struct dirent *e = readdir(d); e; e = readdir(d))
        if (is_answer(e->d_name))
            n++;

    closedir(d);
    knot_unlock();
    return n;
}

/* The name leads with the op and the time follows it, so ordering whole names
 * orders the ops first and the deliveries second: `feed-` would be taken for
 * older than any `me-` and removed while it was still the newest answer on the
 * card. The stamp decides, and the name only breaks a tie between two ops that
 * delivered inside the same second. */
static const char *stamp_of(const char *name)
{
    const char *dash = strchr(name, '-');

    return dash ? dash + 1 : name;
}

static bool older_than(const char *a, const char *b)
{
    int by_stamp = strcmp(stamp_of(a), stamp_of(b));

    return by_stamp < 0 || (by_stamp == 0 && strcmp(a, b) < 0);
}

static bool inbox_oldest(void)
{
    knot_lock();
    DIR *d = opendir(g_dir);
    bool any = false;

    if (!d) {
        knot_unlock();
        return false;
    }

    for (struct dirent *e = readdir(d); e; e = readdir(d)) {
        if (!is_answer(e->d_name) || strlen(e->d_name) >= sizeof g_name)
            continue;
        if (any && !older_than(e->d_name, g_name))
            continue;

        snprintf(g_name, sizeof g_name, "%.*s", (int)(sizeof g_name - 1u), e->d_name);
        any = true;
    }

    closedir(d);
    knot_unlock();
    return any;
}

/* The newest KEEP survive; the rest are removed. A card that refuses a removal
 * stops the walk rather than spinning on it. */
static void inbox_prune(void)
{
    int n;

    while (inbox_count() > KEEP) {
        if (!inbox_oldest())
            return;

        n = snprintf(g_scratch, sizeof g_scratch, "%s/%s", g_dir, g_name);

        if (n <= 0 || (size_t)n >= sizeof g_scratch)
            return;

        knot_lock();
        int rc = remove(g_scratch);
        knot_unlock();

        if (rc != 0)
            return;
    }
}

/* Open the file this call's answer lands in. False when the board has no card,
 * or no clock to name the file by: either way the answer has nowhere to go, and
 * that is a refusal the caller can act on. */
static bool inbox_open_locked(void)
{
    const char *root = knot_sd_root();
    int64_t epoch;
    int n;

    /* The receipt is filed on the card, which is where `/inbox` is routed and
     * where the model and the host were told to read it back. The store is not
     * the inbox: a receipt written there is one nothing that resolves
     * `/inbox/<name>` will ever find, and a board with no card has no inbox. */
    if (!root || !root[0] || !knot_sd_ready())
        return false;

    /* A name without a time cannot be pruned by one, so a delivery before the
     * clock has a fix is refused rather than written under a name that would
     * sort to the end of the list forever. */
    if (!knot_time_epoch(&epoch))
        return false;

    n = snprintf(g_dir, sizeof g_dir, "%s/%s", root, INBOX);
    if (n <= 0 || (size_t)n >= sizeof g_dir)
        return false;

    /* `make_dirs` creates the parents of the path it is given and leaves the last
     * component alone, so the inbox is asked for through a name inside it. */
    n = snprintf(g_scratch, sizeof g_scratch, "%s/x", g_dir);
    if (n <= 0 || (size_t)n >= sizeof g_scratch)
        return false;
    if (!knot_fs_make_dirs(root, g_scratch))
        return false;

    /* The name is a time a person reads back, so it is local like every other
     * stamp the board shows - a receipt filed at 07:47 must not be named 23:47.
     * The order it sorts in is unchanged: one offset shifts all of them. */
    stamp_text(g_stamp, sizeof g_stamp, epoch + (int64_t)knot_local_offset() * 60);

    /* Two calls inside one second would otherwise overwrite each other, and a
     * file the caller was told to read is not a file that may change under it.
     * The width is two digits so the name still sorts by time. */
    for (unsigned seq = 0; seq < 100u; seq++) {
        n = snprintf(g_file, sizeof g_file, "%s/%s-%s-%02u.json",
                     g_dir, op_word(g.op), g_stamp, seq);

        if (n <= 0 || (size_t)n >= sizeof g_file)
            return false;

        struct stat st;

        if (stat(g_file, &st) != 0)
            break;              /* this name is free */

        g_file[0] = '\0';
    }

    if (!g_file[0])
        return false;

    g.file = fopen(g_file, "wb");

    if (!g.file) {
        knot_log(KNOT_LOG_ERROR, "inbox: cannot write %s", g_file);
        return false;
    }

    /* The path the model is told, which is the card's, not the mount point's. */
    n = snprintf(g.path, sizeof g.path, "/%s/%s", INBOX,
                 strrchr(g_file, '/') + 1);

    if (n <= 0 || (size_t)n >= sizeof g.path) {
        fclose(g.file);
        g.file = NULL;
        remove(g_file);
        return false;
    }

    return true;
}

static bool inbox_open(void)
{
    knot_lock();
    bool ok = inbox_open_locked();
    knot_unlock();
    return ok;
}

static void inbox_close(void)
{
    knot_lock();

    if (g.file) {
        fclose(g.file);
        g.file = NULL;
    }

    knot_unlock();
}

/* An answer that never arrived leaves nothing behind: an empty file named as a
 * delivery is worse than no file at all. */
static void inbox_discard(void)
{
    knot_lock();

    if (g.file) {
        fclose(g.file);
        g.file = NULL;
    }

    if (g_file[0])
        remove(g_file);

    knot_unlock();
}

/* ---- the call ---- */

static void on_delta(const char *bytes, size_t len, void *user)
{
    (void)user;

    /* A delta that arrives after the call gave up belongs to a request nobody is
     * reading: writing it would put two answers in one file. */
    if (g.state != ASKING || !g.file)
        return;

    /* Keep the first kilobyte of the answer. A post/upload response names the
     * record and its public url within the first hundred bytes; keeping them
     * here is what lets the receipt carry the id without asking the model to
     * read a 3.5 KB file in a 3 KB exchange. */
    size_t room = sizeof g.receipt - g.receipt_len - 1u;

    if (room > 0) {
        size_t k = len < room ? len : room;

        memcpy(g.receipt + g.receipt_len, bytes, k);
        g.receipt_len += k;
        g.receipt[g.receipt_len] = '\0';
    }

    /* The lock is the display's too: a write that starts while a band is still
     * on the wire is a card transaction inside the panel's transfer. */
    knot_lock();
    size_t n = fwrite(bytes, 1, len, g.file);
    knot_unlock();

    g.wrote += n;
    g.touched_at = knot_time_mono_ms();

    /* A card that stops taking bytes is the one failure worth stopping for: the
     * receipt would name a file that is short of the answer it claims to hold. */
    if (n < len) {
        knot_log(KNOT_LOG_ERROR, "inbox: the card took %u of %u bytes",
                 (unsigned)n, (unsigned)len);
        g.done = true;
        g.status = -1;
    }
}

static void on_done(int status, void *user)
{
    (void)user;
    g.status = status;
    g.done = true;

    /* A negative status is the transport giving up, not the site finishing: what
     * is on the card is the beginning of an answer, and a half-written JSON file
     * named as a delivery reads as a broken answer rather than as a request that
     * did not finish. */
    g.whole = status >= 0;
}

static const knot_net_sink_t SINK = {
    .on_delta = on_delta,
    .on_done = on_done,
    .user = NULL,
    /* The site's refusal is data too: it is the site's own words about what it
     * would not do, and the file is where its answer is kept. */
    .refusals = true,
};

/* ---- a body that comes from a file ---- */

static void body_close(void)
{
    if (g_body.file) {
        fclose(g_body.file);
        g_body.file = NULL;
    }

    g_body.mode = BODY_NONE;
    g_body.stage = STAGE_HEAD;
    g_body.head_len = g_body.head_pos = 0;
    g_body.tail_len = g_body.tail_pos = 0;
    g_body.buf_len = g_body.buf_pos = 0;
    g_body.raw_len = g_body.raw_pos = 0;
    g_body.escape = false;
    g_body.image = false;
}

static bool ends_with(const char *s, const char *suffix)
{
    size_t n = strlen(s);
    size_t m = strlen(suffix);

    if (m > n)
        return false;

    for (size_t i = 0; i < m; i++)
        if (tolower((unsigned char)s[n - m + i]) !=
            tolower((unsigned char)suffix[i]))
            return false;

    return true;
}

static const char *mime_for(const char *name)
{
    if (ends_with(name, ".jpg") || ends_with(name, ".jpeg")) return "image/jpeg";
    if (ends_with(name, ".png"))  return "image/png";
    if (ends_with(name, ".webp")) return "image/webp";
    if (ends_with(name, ".gif"))  return "image/gif";
    if (ends_with(name, ".avif")) return "image/avif";
    if (ends_with(name, ".bmp"))  return "image/bmp";
    if (ends_with(name, ".pdf"))  return "application/pdf";
    if (ends_with(name, ".md"))   return "text/markdown";
    if (ends_with(name, ".txt"))  return "text/plain";
    if (ends_with(name, ".zip"))  return "application/zip";
    if (ends_with(name, ".mp3"))  return "audio/mpeg";
    if (ends_with(name, ".wav"))  return "audio/wav";
    if (ends_with(name, ".ogg"))  return "audio/ogg";
    return "application/octet-stream";
}

/* `,"images":[{"id":"..."}]` for a post, or nothing when no ids were given.
 * The ids are upload ids the site returned, never user words: one that is not
 * a short id is refused rather than embedded in a JSON string. */
static bool imgs_tail(char *out, size_t cap, const char *imgs)
{
    size_t n = 0;
    unsigned count = 0;
    const char *p = imgs;

    if (!imgs || !imgs[0])
        return true;

    while (*p) {
        while (*p == ',' || *p == ' ' || *p == '\t')
            p++;

        const char *start = p;

        while (*p && *p != ',' && *p != ' ' && *p != '\t')
            p++;

        size_t len = (size_t)(p - start);

        if (len == 0)
            break;
        if (len > ID_MAX || count >= IMGS_MAX)
            return false;
        for (size_t i = 0; i < len; i++)
            if (!isalnum((unsigned char)start[i]) && start[i] != '-')
                return false;

        int w;

        if (count == 0)
            w = snprintf(out + n, cap - n, ",\"images\":[");
        else
            w = snprintf(out + n, cap - n, ",");

        if (w < 0 || (size_t)w >= cap - n)
            return false;
        n += (size_t)w;

        w = snprintf(out + n, cap - n, "{\"id\":\"%.*s\"}", (int)len, start);
        if (w < 0 || (size_t)w >= cap - n)
            return false;
        n += (size_t)w;
        count++;
    }

    if (count > 0) {
        int w = snprintf(out + n, cap - n, "]");

        if (w < 0 || (size_t)w >= cap - n)
            return false;
    }

    return true;
}

static bool resolve_file(const char *rel, char *full, size_t cap)
{
    while (*rel == '/')
        rel++;

    if (!rel[0])
        return false;

    return knot_path_abs(rel, full, cap);
}

/* Open a Markdown body (or a whole JSON request when the file ends in .json)
 * from the volume. The head and tail are built once; the middle is streamed. */
static bool post_file(const char *rel, const char *imgs)
{
    char full[CARD_PATH_];

    if (!resolve_file(rel, full, sizeof full))
        return false;

    FILE *f = fopen(full, "rb");

    if (!f)
        return false;

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }

    long size = ftell(f);

    if (size < 0 || size > (long)BODY_MAX || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }

    body_close();
    g_body.file = f;
    g_body.stage = STAGE_HEAD;

    if (ends_with(rel, ".json")) {
        int c;

        do {
            c = fgetc(f);
        } while (c == ' ' || c == '\n' || c == '\r' || c == '\t');

        if (c != '{' || fseek(f, 0, SEEK_SET) != 0) {
            body_close();
            return false;
        }

        g_body.mode = BODY_JSON;
        g_body.escape = false;
        g_body.head_len = g_body.tail_len = 0;
        g_body.total_len = (size_t)size;
        return true;
    }

    static const char HEAD[] = "{\"kind\":\"post\",\"body\":\"";
    memcpy(g_body.head, HEAD, sizeof HEAD - 1u);
    g_body.head_len = sizeof HEAD - 1u;

    size_t t = 0;
    g_body.tail[t++] = '"';
    /* The tail buffer outlives the call: without this NUL the strlen below
     * walks into the previous post's image list, and the body ends with a
     * stale `}}}}` that the site answers 500/internal to. */
    g_body.tail[t] = '\0';

    if (!imgs_tail(g_body.tail + t, sizeof g_body.tail - t, imgs)) {
        body_close();
        return false;
    }

    t += strlen(g_body.tail + t);
    g_body.tail[t++] = '}';
    g_body.tail[t] = '\0';
    g_body.tail_len = t;

    /* The source escapes as it streams, so the length has to be counted the
     * same way before the head can carry `Content-Length`. One 256-byte read
     * is the cost; the body itself is then read from the start. */
    size_t escaped = 0;
    int c;

    while ((c = fgetc(f)) != EOF) {
        unsigned char u = (unsigned char)c;

        switch (u) {
        case '"': case '\\': case '\n': case '\r': case '\t':
            escaped += 2u;
            break;
        default:
            if (u >= 0x20)
                escaped++;
        }
    }

    if (ferror(f) || fseek(f, 0, SEEK_SET) != 0) {
        body_close();
        return false;
    }

    g_body.total_len = g_body.head_len + escaped + g_body.tail_len;
    g_body.mode = BODY_FILE;
    g_body.escape = true;
    return true;
}

/* Open a file for the upload endpoints. The multipart head carries the name and
 * the type; the bytes are streamed raw, so an image is never re-encoded. */
static bool upload_file(const char *rel)
{
    char full[CARD_PATH_];

    if (!resolve_file(rel, full, sizeof full))
        return false;

    FILE *f = fopen(full, "rb");

    if (!f)
        return false;

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }

    long size = ftell(f);

    if (size < 0 || size > (long)BODY_MAX || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }

    const char *name = strrchr(rel, '/');
    name = name ? name + 1 : rel;
    const char *mime = mime_for(name);

    char safe[64];
    size_t sn = 0;

    for (const char *p = name; *p && sn + 1u < sizeof safe; p++)
        safe[sn++] = (*p == '"' || *p == '\r' || *p == '\n') ? '_' : *p;
    safe[sn] = '\0';

    body_close();
    g_body.file = f;
    g_body.stage = STAGE_HEAD;
    g_body.mode = BODY_UPLOAD;
    g_body.escape = false;
    g_body.image = strncmp(mime, "image/", 6u) == 0;

    snprintf(g_body.boundary, sizeof g_body.boundary, "----knot-%08x",
             (unsigned)knot_time_mono_ms());

    int n = snprintf(g_body.head, sizeof g_body.head,
                     "--%s\r\nContent-Disposition: form-data; name=\"file\"; "
                     "filename=\"%s\"\r\nContent-Type: %s\r\n\r\n",
                     g_body.boundary, safe, mime);

    if (n <= 0 || (size_t)n >= sizeof g_body.head) {
        body_close();
        return false;
    }

    g_body.head_len = (size_t)n;

    n = snprintf(g_body.tail, sizeof g_body.tail, "\r\n--%s--\r\n",
                 g_body.boundary);

    if (n <= 0 || (size_t)n >= sizeof g_body.tail) {
        body_close();
        return false;
    }

    g_body.tail_len = (size_t)n;
    g_body.total_len = g_body.head_len + (size_t)size + g_body.tail_len;

    n = snprintf(g.type, sizeof g.type, "multipart/form-data; boundary=%s",
                 g_body.boundary);

    if (n <= 0 || (size_t)n >= sizeof g.type) {
        body_close();
        return false;
    }

    return true;
}

static size_t body_source(char *out, size_t cap)
{
    size_t n = 0;

    while (n < cap) {
        if (g_body.buf_pos < g_body.buf_len) {
            size_t k = g_body.buf_len - g_body.buf_pos;

            if (k > cap - n)
                k = cap - n;
            memcpy(out + n, g_body.buf + g_body.buf_pos, k);
            g_body.buf_pos += k;
            n += k;
            continue;
        }

        if (g_body.stage == STAGE_HEAD) {
            size_t k = g_body.head_len - g_body.head_pos;

            if (k > cap - n)
                k = cap - n;
            memcpy(out + n, g_body.head + g_body.head_pos, k);
            g_body.head_pos += k;
            n += k;
            if (g_body.head_pos >= g_body.head_len)
                g_body.stage = STAGE_BODY;
            continue;
        }

        if (g_body.stage == STAGE_BODY) {
            if (g_body.raw_pos >= g_body.raw_len) {
                g_body.raw_len = fread(g_body.raw, 1, sizeof g_body.raw,
                                       g_body.file);
                g_body.raw_pos = 0;

                if (g_body.raw_len == 0) {
                    g_body.stage = STAGE_TAIL;
                    continue;
                }
            }

            size_t take = g_body.raw_len - g_body.raw_pos;
            size_t b = 0;

            if (g_body.escape) {
                for (size_t i = 0; i < take; i++) {
                    unsigned char c = (unsigned char)g_body.raw[g_body.raw_pos + i];

                    switch (c) {
                    case '"':  g_body.buf[b++] = '\\'; g_body.buf[b++] = '"';  break;
                    case '\\': g_body.buf[b++] = '\\'; g_body.buf[b++] = '\\'; break;
                    case '\n': g_body.buf[b++] = '\\'; g_body.buf[b++] = 'n';  break;
                    case '\r': g_body.buf[b++] = '\\'; g_body.buf[b++] = 'r';  break;
                    case '\t': g_body.buf[b++] = '\\'; g_body.buf[b++] = 't';  break;
                    default:
                        if (c >= 0x20)
                            g_body.buf[b++] = (char)c;
                    }
                }
            } else {
                memcpy(g_body.buf, g_body.raw + g_body.raw_pos, take);
                b = take;
            }

            g_body.raw_pos += take;
            g_body.buf_len = b;
            g_body.buf_pos = 0;
            continue;
        }

        if (g_body.stage == STAGE_TAIL) {
            size_t k = g_body.tail_len - g_body.tail_pos;

            if (k > cap - n)
                k = cap - n;
            memcpy(out + n, g_body.tail + g_body.tail_pos, k);
            g_body.tail_pos += k;
            n += k;
            if (g_body.tail_pos >= g_body.tail_len)
                g_body.stage = STAGE_DONE;
            continue;
        }

        break;
    }

    if (n > 0)
        g.touched_at = knot_time_mono_ms();

    return n;
}

static size_t post_source(void *ctx, char *out, size_t cap)
{
    (void)ctx;

    if (g_body.mode != BODY_NONE && g_body.mode != BODY_TEXT)
        return body_source(out, cap);

    size_t left = g.post_len - g.src_pos;
    size_t n = left < cap ? left : cap;

    memcpy(out, g.post + g.src_pos, n);
    g.src_pos += n;

    /* Sending is progress too: a prompt large enough to take a while is not a
     * host that has gone quiet. */
    if (n > 0)
        g.touched_at = knot_time_mono_ms();

    return n;
}

static knot_tool_rc_t refuse(const char *why)
{
    knot_tool_emit(why, strlen(why));
    knot_tool_emit("\n", 1);
    return KNOT_TOOL_FAILED;
}

/* Why a request did not start. The transport names the reason, and a caller that
 * cannot tell a missing clock from a missing card cannot fix either. */
static const char *start_why(int rc)
{
    switch (rc) {
    case KNOT_NET_BUSY:     return "the wire is busy: ask again in a moment";
    case KNOT_NET_NO_CLOCK: return "no clock yet: a certificate cannot be judged";
    case KNOT_NET_NO_LINK:  return "no link: the board has no address yet";
    case KNOT_NET_BAD_URL:  return "that site is not a URL this transport can open";
    default:                return "the site could not be opened";
    }
}

static const char *status_why(int status)
{
    switch (status) {
    case 401: return "the site refused the token: check the one the skill holds";
    case 402: return "not enough points for that";
    case 404: return "not found: no such record";
    case 409: return "the site refused this step";
    case 413: return "the site is out of upload room";
    case 429: return "too many requests: wait a moment, then ask again";
    case -1:  return "no answer: the connection ended early";
    default:
        return status >= 500 ? "the site failed this request"
                             : "the site refused the request";
    }
}

static bool url_encode(char *out, size_t cap, const char *src)
{
    static const char HEX[] = "0123456789ABCDEF";
    size_t n = 0;

    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        unsigned char c = *p;
        bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                     (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                     c == '.' || c == '~';

        if (plain) {
            if (n + 1 >= cap)
                return false;
            out[n++] = (char)c;
        } else {
            if (n + 3 >= cap)
                return false;
            out[n++] = '%';
            out[n++] = HEX[c >> 4];
            out[n++] = HEX[c & 0x0F];
        }
    }

    out[n] = '\0';
    return true;
}

/* The body as the station reads it: one JSON string, so a quote or a newline in
 * what the model wrote cannot end the object early. */
static bool post_body(const char *text, const char *imgs)
{
    static const char HEAD[] = "{\"kind\":\"post\",\"body\":\"";
    size_t n = sizeof HEAD - 1u;

    if (n + 2u >= sizeof g.post)
        return false;
    memcpy(g.post, HEAD, n);

    for (const char *p = text; *p; p++) {
        char buf[8];
        size_t k = 0;

        switch (*p) {
        case '"':  buf[k++] = '\\'; buf[k++] = '"';  break;
        case '\\': buf[k++] = '\\'; buf[k++] = '\\'; break;
        case '\n': buf[k++] = '\\'; buf[k++] = 'n';  break;
        case '\r': buf[k++] = '\\'; buf[k++] = 'r';  break;
        case '\t': buf[k++] = '\\'; buf[k++] = 't';  break;
        default:
            if ((unsigned char)*p < 0x20)
                continue;       /* a control byte a JSON string cannot hold */
            buf[k++] = *p;
        }

        if (n + k + 2u >= sizeof g.post)
            return false;
        memcpy(g.post + n, buf, k);
        n += k;
    }

    g.post[n++] = '"';

    if (imgs && imgs[0]) {
        size_t room = sizeof g.post - n - 2u;

        if (!imgs_tail(g.post + n, room, imgs))
            return false;
        n += strlen(g.post + n);
    }

    g.post[n++] = '}';
    g.post[n] = '\0';
    g.post_len = n;
    return true;
}

static int op_from(const char *op)
{
    if (strcmp(op, "feed") == 0)   return OP_FEED;
    if (strcmp(op, "search") == 0) return OP_SEARCH;
    if (strcmp(op, "read") == 0)   return OP_READ;
    if (strcmp(op, "post") == 0)   return OP_POST;
    if (strcmp(op, "upload") == 0) return OP_UPLOAD;
    if (strcmp(op, "me") == 0)     return OP_ME;
    return -1;
}

/* The site, one path, and the encoding the path needs. A site may be written
 * with a trailing slash; the request joins them with exactly one. */
static bool build_path(char *path, size_t cap, int op, const char *q, const char *id,
                       bool *get)
{
    char enc[QUERY_MAX * 3 + 1];

    *get = true;

    switch (op) {
    case OP_FEED:
        snprintf(path, cap, "/api/agent/information");
        return true;
    case OP_ME:
        snprintf(path, cap, "/api/agent/profile");
        return true;
    case OP_READ:
        snprintf(path, cap, "/api/agent/intel/%s", id);
        return true;
    case OP_SEARCH:
        if (!url_encode(enc, sizeof enc, q))
            return false;
        snprintf(path, cap, "/api/agent/search?q=%s", enc);
        return true;
    case OP_UPLOAD:
        snprintf(path, cap, g_body.image ? "/api/agent/uploads"
                                         : "/api/agent/files");
        *get = false;
        return true;
    default:
        snprintf(path, cap, "/api/agent/intel");
        *get = false;
        return true;
    }
}

knot_tool_rc_t knot_station_start(const knot_args_t *args, void *ctx)
{
    /* Static for the same reason `path` is: the loop's stack is already half
     * spent by the time a tool runs, and a call is single-flight behind
     * `g.state`, so one copy of these outlives its use. */
    static char path[PATH_BUF];
    static char site[SITE_MAX + 1];
    static char token[TOKEN_MAX + 1];

    char op[8] = "";
    char q[QUERY_MAX + 1] = "";
    char id[ID_MAX] = "";
    char text[POST_TEXT] = "";
    char fpath[CARD_PATH_] = "";
    char imgs[IMGS_MAX * (ID_MAX + 2u) + 1u] = "";

    (void)ctx;

    if (g.state != IDLE)
        return refuse("a knot call is already running");

    /* A call abandoned by whoever was waiting on it can still own a file. The
     * card is where the answer was going, and a handle left open is a handle the
     * next delivery cannot have. */
    if (g_file[0])
        inbox_discard();
    body_close();
    g.type[0] = '\0';

    if (knot_arg_text(args->json, args->len, "op", op, sizeof op) != KNOT_ARG_OK)
        return refuse("no op: say feed, search, read, post, upload or me");

    int which = op_from(op);

    if (which < 0)
        return refuse("unknown op: say feed, search, read, post, upload or me");

    /* The site and its token are the whole account, and the skill is where they
     * live: nothing here is stored, so a call that omits either is a call the
     * tool cannot guess at. Telling them apart is the difference between a fix
     * and a guess. */
    knot_arg_t got_site = knot_arg_text(args->json, args->len, "site", site, sizeof site);

    if (got_site == KNOT_ARG_LONG)
        return refuse("that site URL is longer than this tool can ask with");
    if (got_site != KNOT_ARG_OK || !site[0])
        return refuse("no site: give the base URL the skill names");

    knot_arg_t got_token = knot_arg_text(args->json, args->len, "token", token,
                                         sizeof token);

    if (got_token == KNOT_ARG_LONG)
        return refuse("that token is longer than this tool can carry");
    if (got_token != KNOT_ARG_OK || !token[0])
        return refuse("no token: give the token the skill holds for that site");

    if (which == OP_SEARCH) {
        knot_arg_t got = knot_arg_text(args->json, args->len, "q", q, sizeof q);

        if (got == KNOT_ARG_LONG)
            return refuse("search takes at most a hundred bytes of words");
        if (got != KNOT_ARG_OK || !q[0])
            return refuse("search needs q: the words to look for");
    }
    if (which == OP_READ &&
        knot_arg_text(args->json, args->len, "id", id, sizeof id) != KNOT_ARG_OK)
        return refuse("read needs id: the record to open");

    if (which == OP_POST) {
        knot_arg_t got_path = knot_arg_text(args->json, args->len, "path", fpath,
                                            sizeof fpath);
        knot_arg_t got_text = knot_arg_text(args->json, args->len, "text", text,
                                            sizeof text);
        knot_arg_t got_imgs = knot_arg_text(args->json, args->len, "imgs", imgs,
                                            sizeof imgs);

        if (got_path == KNOT_ARG_LONG)
            return refuse("path is longer than the volume allows");
        if (got_imgs == KNOT_ARG_LONG)
            return refuse("imgs is longer than nine upload ids");

        if (got_path == KNOT_ARG_OK && fpath[0]) {
            if (got_text == KNOT_ARG_OK && text[0])
                return refuse("say text or path, not both");
            if (!post_file(fpath, imgs))
                return refuse("no readable post file, or it is over 32 KB");
        } else {
            if (got_text != KNOT_ARG_OK || !text[0])
                return refuse("post needs text or path");
            if (!post_body(text, imgs))
                return refuse("that text is longer than one record may carry");
            g_body.mode = BODY_TEXT;
        }
    }

    if (which == OP_UPLOAD) {
        knot_arg_t got = knot_arg_text(args->json, args->len, "path", fpath,
                                       sizeof fpath);

        if (got != KNOT_ARG_OK || !fpath[0])
            return refuse("upload needs path: the file to send");
        if (!upload_file(fpath))
            return refuse("no readable upload file, or it is over 32 KB");
    }

    bool get = true;

    if (!build_path(path, sizeof path, which, q, id, &get))
        return refuse("those words are longer than this site searches for");

    size_t site_len = strlen(site);

    while (site_len > 0 && site[site_len - 1] == '/')
        site_len--;

    int n = snprintf(g.url, sizeof g.url, "%.*s%s", (int)site_len, site, path);

    if (n <= 0 || (size_t)n >= sizeof g.url)
        return refuse("that site is longer than this tool can ask with");

    n = snprintf(g.auth, sizeof g.auth, "Bearer %s", token);
    if (n <= 0 || (size_t)n >= sizeof g.auth)
        return refuse("that token is longer than this tool can carry");

    g.op = (uint8_t)which;
    g.wrote = 0;
    g.done = false;
    g.whole = false;
    g.status = 0;
    g.src_pos = 0;
    g.id[0] = '\0';
    g.public_url[0] = '\0';
    g.receipt_len = 0;
    g_file[0] = '\0';

    if (!g.type[0])
        snprintf(g.type, sizeof g.type, "application/json");

    /* The file is opened before the socket, so no byte of the answer can arrive
     * with nowhere to land, and the state says so before the transport can
     * deliver inside `start`. */
    g.state = ASKING;
    g.touched_at = knot_time_mono_ms();

    if (!inbox_open()) {
        g.state = IDLE;
        body_close();
        return refuse("no volume or no clock: the answer has nowhere to be kept");
    }

    size_t body_len = g_body.mode == BODY_TEXT ? g.post_len : g_body.total_len;
    int rc = get ? knot_net_get_wait(g.url, g.auth, true, &SINK, SILENCE_MS)
                 : knot_net_post_len(g.url, g.auth, g.type, body_len,
                                     post_source, NULL, &SINK, SILENCE_MS);

    if (rc != KNOT_NET_STARTED) {
        g.state = IDLE;
        body_close();
        inbox_discard();
        return refuse(start_why(rc));
    }

    knot_log(KNOT_LOG_DEBUG, "knot: %s %s -> %s", op, g.url, g.path);
    return KNOT_TOOL_RUNNING;
}

/* The string value of `key` in the answer's first kilobyte, unescaped enough
 * for an id or a url. It is a scan, not a parser: the keys we ask for are
 * unique in the shapes the site returns, and a wrong hit only yields a wrong
 * receipt, never a wrong request. */
static bool json_take(const char *json, const char *key, char *out, size_t cap)
{
    const char *p = strstr(json, key);

    if (!p || cap == 0)
        return false;

    p += strlen(key);

    size_t n = 0;

    while (*p && *p != '"' && n + 1u < cap) {
        if (*p == '\\') {
            p++;
            if (!*p)
                break;
        }
        out[n++] = *p++;
    }

    out[n] = '\0';
    return n > 0;
}

/* What the model is told: the status, how much of it there is, and the file to
 * read. The words between those facts are the site's, not this tool's. */
static knot_tool_rc_t answer(void)
{
    bool kept = g.whole && (g.status == 200 || g.status == 201);
    bool filed = g.whole && g.wrote > 0;
    int n;

    body_close();
    inbox_close();

    if (g.receipt_len > 0) {
        json_take(g.receipt, "\"id\":\"", g.id, sizeof g.id);
        json_take(g.receipt, "\"url\":\"", g.public_url, sizeof g.public_url);
    }

    char extra[160];
    size_t used = 0;

    extra[0] = '\0';

    if (g.id[0])
        used += (size_t)snprintf(extra + used, sizeof extra - used,
                                ", id %s", g.id);
    if (used < sizeof extra && g.public_url[0])
        used += (size_t)snprintf(extra + used, sizeof extra - used,
                                ", %s", g.public_url);

    /* An answer that never arrived in full leaves nothing behind, and the receipt
     * does not name a file that was removed: an empty or half-written file would
     * read as a delivery whose records were cut off, not as one that did not
     * finish. The bytes that did arrive are still counted, because how far it got
     * is the one number that separates a slow host from a dead one. */
    if (!filed) {
        inbox_discard();

        if (g.wrote > 0)
            n = snprintf(g_line, sizeof g_line, "status %d: %s (%u B arrived)\n",
                         g.status, status_why(g.status), (unsigned)g.wrote);
        else
            n = snprintf(g_line, sizeof g_line, "status %d: %s\n", g.status,
                         status_why(g.status));
    } else if (kept) {
        n = snprintf(g_line, sizeof g_line, "status %d, %u B in %s%s\n", g.status,
                     (unsigned)g.wrote, g.path, extra);
    } else {
        n = snprintf(g_line, sizeof g_line, "status %d, %u B in %s: %s\n", g.status,
                     (unsigned)g.wrote, g.path, status_why(g.status));
    }

    if (n > 0 && (size_t)n < sizeof g_line)
        knot_tool_emit(g_line, (size_t)n);

    g.wrote = 0;
    g.path[0] = '\0';
    g_file[0] = '\0';   /* delivered: nothing left for a later call to discard */
    g.id[0] = '\0';
    g.public_url[0] = '\0';
    g.receipt_len = 0;
    g.type[0] = '\0';

    /* Every file the card took counts against the same handful, refusal or not:
     * a token that stops working would otherwise fill the folder a few bytes at
     * a time. */
    if (filed)
        inbox_prune();

    return kept ? KNOT_TOOL_DONE : KNOT_TOOL_FAILED;
}

knot_tool_rc_t knot_station_poll(void *ctx)
{
    (void)ctx;

    if (g.state != ASKING)
        return KNOT_TOOL_DONE;

    knot_net_poll();

    if (!g.done) {
        if (knot_time_mono_ms() - g.touched_at < SILENCE_MS)
            return KNOT_TOOL_RUNNING;

        /* Twenty seconds of a silent host. Handing the wire back is the only way
         * out of `execute`; on_done(-1) follows at once, and `answer` throws away
         * the part of the answer that did arrive. */
        knot_net_cancel();
        g.state = IDLE;
        return answer();
    }

    g.state = IDLE;
    return answer();
}
