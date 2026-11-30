#include "tools/contactstool.h"

#include "knot_internal.h"
#include "knot/args.h"
#include "knot/store.h"

#include "json/json.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

/* The whole list is one file on the card, one JSON object per line. Every op
 * reads it into one buffer, so a hundred contacts at a few hundred bytes each
 * stays inside. The buffer is the file's ceiling: an add that would not fit is
 * refused rather than written short, so a reader never meets half a list. */
#define FILE_PATH   "contacts/contacts.jsonl"
#define FILE_MAX    (16u * 1024u)
#define LINE_MAX    512u
#define NAME_MAX    32u
#define EMAIL_MAX   96u
#define PHONE_MAX   24u
#define COMPANY_MAX 48u
#define NOTES_MAX   64u
#define TYPE_MAX    12u
#define OUT_MAX     (KNOT_RESULT_MAX + 1u)

static char g_file[FILE_MAX] KNOT_EXT_RAM_BSS;
static size_t g_len;

/* ---- loading ---- */

/* A missing file is an empty list, not an error: a fresh board has no contacts
 * and that is an ordinary state. */
static bool load(void)
{
    knot_file_t *f = knot_file_open(FILE_PATH);

    g_len = 0;
    if (!f)
        return true;

    long size = knot_file_size(f);

    if (size < 0 || (size_t)size > FILE_MAX) {
        knot_file_close(f);
        return false;
    }

    long got = knot_file_read(f, 0, g_file, (size_t)size);

    knot_file_close(f);
    if (got < 0)
        return false;

    g_len = (size_t)got;
    return true;
}

/* ---- the answer buffer ---- */

typedef struct {
    char *text;
    size_t cap;
    size_t n;
    bool full;
} out_t;

static size_t room(const out_t *o)
{
    return o->n + 1 < o->cap ? o->cap - o->n - 1 : 0;
}

static void put_n(out_t *o, const char *s, size_t len)
{
    if (len > room(o)) {
        o->full = true;
        return;
    }
    memcpy(o->text + o->n, s, len);
    o->n += len;
    o->text[o->n] = '\0';
}

static void put(out_t *o, const char *s)
{
    put_n(o, s, strlen(s));
}

static void putf_v(out_t *o, const char *fmt, va_list ap)
{
    char buf[256];
    int n = vsnprintf(buf, sizeof buf, fmt, ap);

    if (n < 0) {
        o->full = true;
        return;
    }
    put_n(o, buf, (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1u);
}

static void putf(out_t *o, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    putf_v(o, fmt, ap);
    va_end(ap);
}

/* One wording for one refusal, so the next attempt is a different call. */
static knot_tool_rc_t refuse(out_t *o, size_t *used, const char *fmt, ...)
{
    va_list ap;

    o->n = 0;
    o->text[0] = '\0';
    va_start(ap, fmt);
    putf_v(o, fmt, ap);
    va_end(ap);
    put(o, "\n");
    *used = o->n;
    return KNOT_TOOL_FAILED;
}

/* ---- reading a field ---- */

/* One string field out of one JSON line. True when the field was a string; `out`
 * is empty when absent or not a string. */
static bool field(const char *line, size_t len, const char *key,
                  char *out, size_t cap)
{
    knot_json_t j;

    out[0] = '\0';
    knot_json_init(&j, line, len);
    if (!knot_json_seek(&j, key))
        return false;
    if (j.cur != KNOT_JSON_STRING)
        return false;
    knot_json_copy(&j, out, cap);
    return true;
}

/* Does the line's `key` field equal `want` exactly? The widest field is the
 * email, so one buffer serves every key. */
static bool field_is(const char *line, size_t len, const char *key, const char *want)
{
    char got[EMAIL_MAX];

    if (!field(line, len, key, got, sizeof got))
        return false;
    return strcmp(got, want) == 0;
}

/* ---- walking the list ---- */

typedef bool (*line_fn_t)(const char *line, size_t len, void *user);

static void each_line(line_fn_t fn, void *user)
{
    size_t at = 0;

    while (at < g_len) {
        const char *nl = memchr(g_file + at, '\n', g_len - at);
        size_t len = nl ? (size_t)(nl - (g_file + at)) : (g_len - at);

        if (!fn(g_file + at, len, user))
            return;

        at += len + (nl ? 1u : 0u);
    }
}

/* ---- matching ---- */

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

/* A case-insensitive (ASCII) substring test, so a search for "wang" finds the
 * "Wang" the person typed earlier. An empty needle matches everything. */
static bool ci_contains(const char *hay, const char *needle)
{
    if (!needle[0])
        return true;

    for (const char *h = hay; *h; h++) {
        const char *a = h;
        const char *b = needle;

        while (*a && *b && lower(*a) == lower(*b)) {
            a++;
            b++;
        }
        if (!*b)
            return true;
    }
    return false;
}

/* ---- building one line ---- */

/* Escape `src` into `out`, null-terminated: `knot_escape` writes the bytes and
 * returns their count, leaving the terminator to the caller. False when the
 * escaped form will not fit. */
static bool esc(char *out, size_t cap, const char *src)
{
    size_t n = knot_escape(out, cap - 1u, src, strlen(src));

    if (n >= cap - 1u)
        return false;
    out[n] = '\0';
    return true;
}

/* One JSON line, fields escaped the way the wire wants them. Returns the bytes
 * (newline included), or 0 when it would not fit `cap`. */
static size_t build_line(char *out, size_t cap,
                         const char *id, const char *name, const char *type,
                         const char *email, const char *phone,
                         const char *company, const char *notes)
{
    char n_buf[NAME_MAX * 2 + 1];
    char e_buf[EMAIL_MAX * 2 + 1];
    char p_buf[PHONE_MAX * 2 + 1];
    char c_buf[COMPANY_MAX * 2 + 1];
    char o_buf[NOTES_MAX * 2 + 1];
    int n;

    if (!esc(n_buf, sizeof n_buf, name) ||
        !esc(e_buf, sizeof e_buf, email) ||
        !esc(p_buf, sizeof p_buf, phone) ||
        !esc(c_buf, sizeof c_buf, company) ||
        !esc(o_buf, sizeof o_buf, notes))
        return 0;

    n = snprintf(out, cap,
                 "{\"id\":\"%s\",\"name\":\"%s\",\"type\":\"%s\",\"email\":\"%s\","
                 "\"phone\":\"%s\",\"company\":\"%s\",\"notes\":\"%s\"}\n",
                 id, n_buf, type, e_buf, p_buf, c_buf, o_buf);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}

/* ---- id allocation ---- */

typedef struct {
    unsigned max;
} id_walk_t;

static bool id_walk(const char *line, size_t len, void *user)
{
    id_walk_t *w = user;
    char id[12];

    if (field(line, len, "id", id, sizeof id) && id[0] == 'c' && id[1] == '_') {
        unsigned v = 0;

        for (const char *p = id + 2; *p >= '0' && *p <= '9'; p++)
            v = v * 10u + (unsigned)(*p - '0');
        if (v > w->max)
            w->max = v;
    }
    return true;
}

/* The next id: one past the largest already on the list, so an id is never
 * reused after a removal. */
static unsigned next_id(void)
{
    id_walk_t w = { 0 };

    each_line(id_walk, &w);
    return w.max + 1u;
}

/* ---- the owner ---- */

typedef struct {
    bool found;
} owner_walk_t;

static bool owner_walk(const char *line, size_t len, void *user)
{
    owner_walk_t *w = user;

    if (field_is(line, len, "type", "owner"))
        w->found = true;
    return !w->found;   /* stop once one is found */
}

static bool has_owner(void)
{
    owner_walk_t w = { false };

    each_line(owner_walk, &w);
    return w.found;
}

/* The four types a contact carries, plus the one the person asked to keep
 * apart: `colleague` sits beside `friend` - a workmate is closer than a
 * stranger and not a customer - so the list stays truthful to how people are
 * actually sorted. */
static bool type_valid(const char *type)
{
    return strcmp(type, "owner") == 0 || strcmp(type, "friend") == 0 ||
           strcmp(type, "customer") == 0 || strcmp(type, "other") == 0 ||
           strcmp(type, "colleague") == 0;
}

/* ---- ops ---- */

static knot_tool_rc_t op_add(out_t *o, size_t *used, const char *args, size_t len)
{
    char name[NAME_MAX];
    char type[TYPE_MAX] = "other";
    char email[EMAIL_MAX];
    char phone[PHONE_MAX];
    char company[COMPANY_MAX];
    char notes[NOTES_MAX];
    char line[LINE_MAX];

    email[0] = '\0';
    phone[0] = '\0';
    company[0] = '\0';
    notes[0] = '\0';

    if (knot_arg_text(args, len, "name", name, sizeof name) != KNOT_ARG_OK ||
        !name[0])
        return refuse(o, used, "add needs a name");
    if (knot_arg_text(args, len, "type", type, sizeof type) == KNOT_ARG_LONG)
        return refuse(o, used, "that type is longer than a type can be");
    if (knot_arg_text(args, len, "email", email, sizeof email) == KNOT_ARG_LONG)
        return refuse(o, used, "that email is longer than an address can be");
    if (knot_arg_text(args, len, "phone", phone, sizeof phone) == KNOT_ARG_LONG)
        return refuse(o, used, "that phone is longer than this list carries");
    if (knot_arg_text(args, len, "company", company, sizeof company) == KNOT_ARG_LONG)
        return refuse(o, used, "that company is longer than this list carries");
    if (knot_arg_text(args, len, "notes", notes, sizeof notes) == KNOT_ARG_LONG)
        return refuse(o, used, "that note is longer than this list carries");

    if (!type_valid(type))
        return refuse(o, used, "type is owner, friend, customer, colleague or other");

    if (strcmp(type, "owner") == 0 && has_owner())
        return refuse(o, used, "there is already an owner: change them first");

    unsigned n = next_id();
    char id[12];

    snprintf(id, sizeof id, "c_%04u", n);

    size_t built = build_line(line, sizeof line, id, name, type,
                              email, phone, company, notes);

    if (built == 0)
        return refuse(o, used, "that contact would not fit one line");

    if (g_len + built > FILE_MAX)
        return refuse(o, used, "the list is full: remove one first");

    if (!knot_file_mkdir("contacts"))
        return refuse(o, used, "the card would not take a contacts folder");

    if (knot_file_append(FILE_PATH, line, built) != (long)built)
        return refuse(o, used, "the card would not take the contact");

    memcpy(g_file + g_len, line, built);
    g_len += built;

    put(o, "added ");
    put_n(o, line, built);
    *used = o->n;
    return KNOT_TOOL_DONE;
}

/* One row as `- name (type) email`, the three fields a search or a listing has
 * to name. */
static void render_row(out_t *o, const char *name, const char *type, const char *email)
{
    putf(o, "- %s (%s) %s\n", name, type, email[0] ? email : "(no email)");
}

typedef struct {
    out_t *out;
    const char *q;
    bool by_type;
    unsigned skip;
    unsigned printed;
    bool capped;
} list_walk_t;

static bool list_walk(const char *line, size_t len, void *user)
{
    list_walk_t *w = user;
    char name[NAME_MAX];
    char type[TYPE_MAX];
    char email[EMAIL_MAX];
    bool match;

    (void)field(line, len, "name", name, sizeof name);
    (void)field(line, len, "type", type, sizeof type);
    (void)field(line, len, "email", email, sizeof email);

    if (w->by_type)
        match = !w->q[0] || strcmp(type, w->q) == 0;
    else
        match = ci_contains(name, w->q) || ci_contains(email, w->q);

    if (!match)
        return true;

    if (w->skip > 0) {
        w->skip--;
        return true;
    }

    if (w->out->full) {
        w->capped = true;
        return false;
    }

    render_row(w->out, name, type, email);
    w->printed++;
    return true;
}

static knot_tool_rc_t op_list(out_t *o, size_t *used, const char *args, size_t len,
                              bool find)
{
    char q[EMAIL_MAX] = "";
    long skip = 0;
    list_walk_t w;

    if (knot_arg_text(args, len, "q", q, sizeof q) == KNOT_ARG_LONG)
        return refuse(o, used, "that search is longer than a name or address");
    (void)knot_arg_int(args, len, "skip", &skip);
    if (skip < 0)
        skip = 0;

    w.out = o;
    w.q = q;
    w.by_type = !find;
    w.skip = (unsigned)skip;
    w.printed = 0;
    w.capped = false;

    each_line(list_walk, &w);

    if (w.printed == 0 && !w.capped) {
        if (find)
            putf(o, "no contact matches \"%s\"\n", q);
        else if (q[0])
            putf(o, "no contact of type %s\n", q);
        else
            put(o, "no contacts yet\n");
    }

    if (w.capped)
        putf(o, "[page full; next skip=%u]\n", (unsigned)skip + w.printed);

    *used = o->n;
    return KNOT_TOOL_DONE;
}

static knot_tool_rc_t op_get(out_t *o, size_t *used, const char *args, size_t len)
{
    char want[EMAIL_MAX] = "";
    long skip = 0;
    unsigned passed = 0;
    unsigned printed = 0;
    bool found = false;

    if (knot_arg_text(args, len, "name", want, sizeof want) == KNOT_ARG_LONG)
        return refuse(o, used, "that name is longer than a name can be");
    if (!want[0] &&
        knot_arg_text(args, len, "email", want, sizeof want) == KNOT_ARG_LONG)
        return refuse(o, used, "that address is longer than an address can be");
    if (!want[0])
        return refuse(o, used, "get needs a name or an email");

    (void)knot_arg_int(args, len, "skip", &skip);
    if (skip < 0)
        skip = 0;

    size_t at = 0;

    while (at < g_len) {
        const char *nl = memchr(g_file + at, '\n', g_len - at);
        size_t llen = nl ? (size_t)(nl - (g_file + at)) : (g_len - at);
        bool match = field_is(g_file + at, llen, "name", want)
                  || field_is(g_file + at, llen, "email", want);

        if (match) {
            found = true;
            if (passed < (unsigned)skip) {
                passed++;
            } else if (!o->full) {
                put_n(o, g_file + at, llen);
                put(o, "\n");
                printed++;
            }
        }

        at += llen + (nl ? 1u : 0u);
    }

    if (!found)
        return refuse(o, used, "no contact named %s", want);
    if (printed == 0 && found)
        put(o, "[the match was passed over; lower skip]\n");

    *used = o->n;
    return KNOT_TOOL_DONE;
}

static knot_tool_rc_t op_rm(out_t *o, size_t *used, const char *args, size_t len)
{
    char want[EMAIL_MAX] = "";
    unsigned removed = 0;
    bool owner = false;

    if (knot_arg_text(args, len, "name", want, sizeof want) == KNOT_ARG_LONG)
        return refuse(o, used, "that name is longer than a name can be");
    if (!want[0] &&
        knot_arg_text(args, len, "email", want, sizeof want) == KNOT_ARG_LONG)
        return refuse(o, used, "that address is longer than an address can be");
    if (!want[0])
        return refuse(o, used, "rm needs a name or an email");

    /* First pass: count the matches and refuse to touch the owner. */
    size_t at = 0;

    while (at < g_len) {
        const char *nl = memchr(g_file + at, '\n', g_len - at);
        size_t llen = nl ? (size_t)(nl - (g_file + at)) : (g_len - at);
        bool match = field_is(g_file + at, llen, "name", want)
                  || field_is(g_file + at, llen, "email", want);

        if (match) {
            removed++;
            if (field_is(g_file + at, llen, "type", "owner"))
                owner = true;
        }
        at += llen + (nl ? 1u : 0u);
    }

    if (removed == 0)
        return refuse(o, used, "no contact named %s", want);
    if (owner)
        return refuse(o, used, "the owner cannot be removed");

    /* Second pass: squeeze the matched lines out in place, then write the whole
     * list back. The list is small enough that a whole rewrite is one step. */
    size_t read = 0;
    size_t write = 0;

    while (read < g_len) {
        const char *nl = memchr(g_file + read, '\n', g_len - read);
        size_t llen = nl ? (size_t)(nl - (g_file + read)) : (g_len - read);
        size_t total = llen + (nl ? 1u : 0u);
        bool match = field_is(g_file + read, llen, "name", want)
                  || field_is(g_file + read, llen, "email", want);

        if (!match) {
            if (write != read)
                memmove(g_file + write, g_file + read, total);
            write += total;
        }
        read += total;
    }
    g_len = write;

    if (knot_file_write(FILE_PATH, g_file, g_len) != (long)g_len)
        return refuse(o, used, "the card would not take the removal");

    putf(o, "removed %u contact%s\n", removed, removed == 1 ? "" : "s");
    *used = o->n;
    return KNOT_TOOL_DONE;
}

/* ---- entry ---- */

knot_tool_rc_t knot_contact_run(const char *args, size_t len, char *out,
                                size_t cap, size_t *used)
{
    out_t o = { out, cap, 0, false };
    char op[8] = "";

    *used = 0;
    out[0] = '\0';

    if (knot_arg_text(args, len, "op", op, sizeof op) != KNOT_ARG_OK)
        return refuse(&o, used, "op must be add, get, find, list or rm");

    if (!load())
        return refuse(&o, used, "contacts would not read: the card is gone or the list is too large");

    if (strcmp(op, "add") == 0)
        return op_add(&o, used, args, len);
    if (strcmp(op, "get") == 0)
        return op_get(&o, used, args, len);
    if (strcmp(op, "find") == 0)
        return op_list(&o, used, args, len, true);
    if (strcmp(op, "list") == 0)
        return op_list(&o, used, args, len, false);
    if (strcmp(op, "rm") == 0)
        return op_rm(&o, used, args, len);

    return refuse(&o, used, "op must be add, get, find, list or rm");
}

knot_tool_rc_t knot_contact_start(const knot_args_t *args, void *ctx)
{
    char out[OUT_MAX];
    size_t used = 0;

    (void)ctx;

    knot_tool_rc_t rc = knot_contact_run(args->json, args->len, out, sizeof out,
                                         &used);

    if (used > 0)
        knot_tool_emit(out, used);
    return rc;
}
