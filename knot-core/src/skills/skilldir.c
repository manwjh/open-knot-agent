#include "skills/skilldir.h"

#include "knot_internal.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* A mount point, `skills/`, a name and `SKILL.md`. A path that cannot hold its
 * own name would address a different directory, so the length is checked. */
#define PATH_LEN  320u
/* One frontmatter line. A description past this is one the roster would refuse
 * anyway, and a header block that long is not a header block. */
#define LINE_LEN  192u
/* How far a directory sum descends. Two is all a skill needs; the bound is what
 * stops a hostile volume from spending the loop's stack on recursion. */
#define DEPTH_MAX 3u

static const char *g_root;

/* ---- paths ---- */

/* A truncated path is a path to a different directory, so the length is asked
 * for before the bytes are trusted. */
static bool fits(int n, size_t cap)
{
    return n > 0 && (size_t)n < cap;
}

static bool join(char *out, size_t cap, const char *leaf)
{
    return g_root != NULL && fits(snprintf(out, cap, "%s/%s", g_root, leaf), cap);
}

static bool skills_dir(char *out, size_t cap)
{
    return join(out, cap, "skills");
}

static bool skill_dir(char *out, size_t cap, const char *name)
{
    return g_root != NULL
           && fits(snprintf(out, cap, "%s/skills/%s", g_root, name), cap);
}

static bool skill_file(char *out, size_t cap, const char *name)
{
    return g_root != NULL
           && fits(snprintf(out, cap, "%s/skills/%s/SKILL.md", g_root, name), cap);
}

/* ---- names ---- */

bool knot_skill_name_ok(const char *name)
{
    size_t len = strlen(name);

    if (len == 0 || len > KNOT_SKILL_NAME_MAX)
        return false;
    if (name[0] == '-' || name[len - 1] == '-')
        return false;

    for (size_t i = 0; i < len; i++) {
        char c = name[i];

        if (c == '-') {
            if (i > 0 && name[i - 1] == '-')
                return false;
        } else if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
            return false;
        }
    }

    return true;
}

/* ---- frontmatter ---- */

typedef struct {
    char name[KNOT_SKILL_NAME_MAX + 1];
    char desc[LINE_LEN + 1];
    uint8_t origin;
    bool has_name;
    bool has_desc;
} head_t;

/* A value copied out of a line: control bytes become spaces, because a newline
 * in a description would end the roster's one-line-per-skill shape. The tool owns
 * the block, so a value carrying a newline is flattened here rather than
 * refused - on the way in and on the way back out. */
static void one_line(const char *src, char *out, size_t cap)
{
    size_t n = 0;

    while (*src && n + 1 < cap) {
        unsigned char c = (unsigned char)*src++;

        out[n++] = c < 0x20 ? ' ' : (char)c;
    }

    out[n] = '\0';
}

static char *trim(char *s)
{
    size_t n;

    while (*s == ' ' || *s == '\t')
        s++;

    n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = '\0';

    if (n >= 2 && (s[0] == '"' || s[0] == '\'') && s[n - 1] == s[0]) {
        s[n - 1] = '\0';
        s++;
    }

    return s;
}

static uint8_t origin_of(const char *v)
{
    if (strcmp(v, "model") == 0)
        return KNOT_ORIGIN_MODEL;
    if (strcmp(v, "person") == 0)
        return KNOT_ORIGIN_PERSON;
    return KNOT_ORIGIN_UNKNOWN;
}

static void take_line(char *line, head_t *h)
{
    static const struct {
        const char *key;
        size_t len;
    } KEYS[] = {
        { "name:", 5 }, { "description:", 12 }, { "origin:", 7 },
    };

    for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++) {
        if (strncmp(line, KEYS[i].key, KEYS[i].len) != 0)
            continue;

        char *v = trim(line + KEYS[i].len);

        if (i == 0) {
            one_line(v, h->name, sizeof h->name);
            h->has_name = true;
        } else if (i == 1) {
            one_line(v, h->desc, sizeof h->desc);
            h->has_desc = h->desc[0] != '\0';
        } else {
            h->origin = origin_of(v);
        }
        return;
    }
}

/* Frontmatter is the block between the first two `---` lines. Only the three
 * keys a roster entry needs are read; an unknown key is not an error, because
 * the format is shared with every other agent and will grow. */
static void parse_head(const char *text, head_t *h)
{
    const char *p = text;
    bool fence = false;

    memset(h, 0, sizeof *h);

    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char line[LINE_LEN + 1];

        if (len > LINE_LEN)
            len = LINE_LEN;
        memcpy(line, p, len);
        line[len] = '\0';

        /* A CR from a file written on a desk stops at the line, not in it. */
        while (len > 0 && line[len - 1] == '\r')
            line[--len] = '\0';

        if (strcmp(line, "---") == 0) {
            if (fence)
                break;
            fence = true;
        } else if (fence) {
            take_line(line, h);
        }

        p = eol ? eol + 1 : p + strlen(p);
    }
}

/* `…` is three bytes, and a cut that lands inside a character is a description
 * the model reads as garbage. */
static void truncate_desc(const char *src, char *out, size_t cap)
{
    size_t n = KNOT_SKILL_DESC_MAX;
    size_t len = strlen(src);

    if (len <= n) {
        snprintf(out, cap, "%s", src);
        return;
    }

    while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80)
        n--;

    memcpy(out, src, n);
    memcpy(out + n, "\xE2\x80\xA6", 3);
    out[n + 3] = '\0';
}

/* ---- size ---- */

static uint32_t dir_bytes(const char *dir, unsigned depth)
{
    uint32_t sum = 0;
    DIR *d = opendir(dir);

    if (!d)
        return 0;

    for (struct dirent *e = readdir(d); e; e = readdir(d)) {
        char child[PATH_LEN];
        struct stat st;

        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        if (snprintf(child, sizeof child, "%s/%s", dir, e->d_name) >= (int)sizeof child)
            continue;
        if (stat(child, &st) != 0)
            continue;

        if (S_ISDIR(st.st_mode)) {
            if (depth < DEPTH_MAX)
                sum += dir_bytes(child, depth + 1u);
        } else {
            sum += (uint32_t)st.st_size;
        }

        /* Past the cap the exact figure buys nothing: the answer is the refusal. */
        if (sum > KNOT_SKILL_BYTES_MAX)
            break;
    }

    closedir(d);
    return sum;
}

/* ---- reading ---- */

knot_skill_rc_t knot_skill_read(const char *name, knot_skill_t *out)
{
    char file[PATH_LEN];
    char dir[PATH_LEN];
    char text[LINE_LEN * 4];
    struct stat st;

    if (!knot_skill_name_ok(name))
        return KNOT_SKILL_BAD_NAME;
    if (!skill_file(file, sizeof file, name) || !skill_dir(dir, sizeof dir, name))
        return KNOT_SKILL_IO;
    if (stat(file, &st) != 0)
        return KNOT_SKILL_NO_FILE;
    if (st.st_size > (long)KNOT_SKILL_BODY_MAX)
        return KNOT_SKILL_TOO_LARGE;

    FILE *f = fopen(file, "rb");

    if (!f)
        return KNOT_SKILL_IO;

    /* The header is read whole; a `---` past this is one the parser would not
     * have found inside the block it was given anyway. */
    size_t got = fread(text, 1, sizeof text - 1, f);

    fclose(f);
    text[got] = '\0';

    head_t h;

    parse_head(text, &h);

    if (!h.has_desc)
        return KNOT_SKILL_NO_DESC;
    if (h.has_name && strcmp(h.name, name) != 0) {
        /* The directory is what a read has to name, so a declared name that
         * disagrees would make the roster route somewhere that does not open. */
        knot_log(KNOT_LOG_WARN, "skill: %s declares the name %s", name, h.name);
    }

    /* The sum is a limit, not a fact the roster keeps: it is asked once, here,
     * and a directory past it never becomes an entry. */
    if (dir_bytes(dir, 0) > KNOT_SKILL_BYTES_MAX)
        return KNOT_SKILL_DIR_TOO_LARGE;

    memset(out, 0, sizeof *out);
    snprintf(out->name, sizeof out->name, "%s", name);
    truncate_desc(h.desc, out->desc, sizeof out->desc);
    out->origin = h.origin;
    out->body = (uint16_t)st.st_size;

    return KNOT_SKILL_OK;
}

/* ---- writing ---- */

static bool make_dir(const char *path)
{
    struct stat st;

    if (stat(path, &st) == 0)
        return S_ISDIR(st.st_mode);

    return mkdir(path, 0777) == 0;
}

static knot_skill_rc_t make_skill_dir(const char *name)
{
    char skills[PATH_LEN];
    char dir[PATH_LEN];

    if (!skills_dir(skills, sizeof skills) || !skill_dir(dir, sizeof dir, name))
        return KNOT_SKILL_IO;
    if (!make_dir(skills) || !make_dir(dir))
        return KNOT_SKILL_IO;

    return KNOT_SKILL_OK;
}

knot_skill_rc_t knot_skill_write(const char *name, const char *desc,
                                 const char *body, size_t len,
                                 knot_skill_origin_t origin)
{
    char raw[KNOT_SKILL_DESC_MAX + 4];
    char title[KNOT_SKILL_DESC_MAX + 4];
    char head[KNOT_SKILL_DESC_MAX + 96];
    char file[PATH_LEN];

    if (!knot_skill_name_ok(name))
        return KNOT_SKILL_BAD_NAME;

    one_line(desc, raw, sizeof raw);
    truncate_desc(raw, title, sizeof title);

    if (title[0] == '\0')
        return KNOT_SKILL_NO_DESC;

    const char *from = origin == KNOT_ORIGIN_MODEL ? "model"
                       : origin == KNOT_ORIGIN_PERSON ? "person" : "unknown";

    int n = snprintf(head, sizeof head,
                     "---\nname: %s\ndescription: %s\norigin: %s\n---\n\n",
                     name, title, from);

    if (n < 0 || (size_t)n + len > KNOT_SKILL_BODY_MAX)
        return KNOT_SKILL_TOO_LARGE;

    knot_skill_rc_t rc = make_skill_dir(name);

    if (rc != KNOT_SKILL_OK)
        return rc;
    if (!skill_file(file, sizeof file, name))
        return KNOT_SKILL_IO;

    FILE *f = fopen(file, "wb");

    if (!f)
        return KNOT_SKILL_IO;

    bool ok = fwrite(head, 1, (size_t)n, f) == (size_t)n
              && (len == 0 || fwrite(body, 1, len, f) == len);

    if (fclose(f) != 0)
        ok = false;

    /* A half-written skill is worse than none: it would be read back as a body
     * that stops in the middle of a step. */
    if (!ok) {
        unlink(file);
        return KNOT_SKILL_IO;
    }

    return KNOT_SKILL_OK;
}

knot_skill_rc_t knot_skill_append(const char *name, const char *body, size_t len)
{
    char file[PATH_LEN];
    struct stat st;

    if (!knot_skill_name_ok(name))
        return KNOT_SKILL_BAD_NAME;
    if (!skill_file(file, sizeof file, name))
        return KNOT_SKILL_IO;
    if (stat(file, &st) != 0)
        return KNOT_SKILL_NOT_FOUND;
    if ((size_t)st.st_size + len > KNOT_SKILL_BODY_MAX)
        return KNOT_SKILL_TOO_LARGE;

    FILE *f = fopen(file, "ab");

    if (!f)
        return KNOT_SKILL_IO;

    bool ok = len == 0 || fwrite(body, 1, len, f) == len;

    if (fclose(f) != 0)
        ok = false;

    return ok ? KNOT_SKILL_OK : KNOT_SKILL_IO;
}

knot_skill_rc_t knot_skill_remove(const char *name)
{
    char file[PATH_LEN];
    char dir[PATH_LEN];

    if (!knot_skill_name_ok(name))
        return KNOT_SKILL_BAD_NAME;
    if (!skill_file(file, sizeof file, name) || !skill_dir(dir, sizeof dir, name))
        return KNOT_SKILL_IO;

    if (unlink(file) != 0)
        return errno == ENOENT ? KNOT_SKILL_NOT_FOUND : KNOT_SKILL_IO;

    /* Only an empty directory goes, which is the case for a skill this tool
     * wrote; anything else there was put there by someone who meant it. */
    rmdir(dir);
    return KNOT_SKILL_OK;
}

/* ---- scanning ---- */

uint8_t knot_skills_scan(const char *root)
{
    char dir[PATH_LEN];

    knot_skills_reset();
    g_root = root;

    if (!skills_dir(dir, sizeof dir))
        return 0;

    DIR *d = opendir(dir);

    if (!d)
        return 0;

    for (struct dirent *e = readdir(d); e; e = readdir(d)) {
        char path[PATH_LEN];
        struct stat st;

        if (e->d_name[0] == '.')
            continue;
        if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path)
            continue;
        if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode))
            continue;

        knot_skill_t sk;
        knot_skill_rc_t rc = knot_skill_read(e->d_name, &sk);

        /* A directory with no SKILL.md is not a skill and not a mistake. */
        if (rc == KNOT_SKILL_NO_FILE)
            continue;

        if (rc == KNOT_SKILL_OK && knot_skills_insert(&sk))
            continue;

        if (rc == KNOT_SKILL_OK)
            rc = KNOT_SKILL_FULL;

        knot_skills_skip(e->d_name, rc);
        knot_log(KNOT_LOG_WARN, "skill: %s skipped: %s", e->d_name,
                 knot_skill_rc_text(rc));
    }

    closedir(d);
    return (uint8_t)knot_skills_count();
}

uint8_t knot_skills_rescan(void)
{
    return knot_skills_scan(g_root);
}
