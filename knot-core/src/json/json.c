#include "json.h"

#include <stdint.h>
#include <string.h>

static void skip_sep(knot_json_t *j)
{
    while (j->p < j->end) {
        char c = *j->p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ',')
            j->p++;
        else
            break;
    }
}

static void skip_space(knot_json_t *j)
{
    while (j->p < j->end) {
        char c = *j->p;
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            j->p++;
        else
            break;
    }
}

static knot_json_tok_t scan_string(knot_json_t *j)
{
    j->p++;                         /* opening quote */
    j->tok = j->p;
    while (j->p < j->end) {
        if (*j->p == '\\' && j->p + 1 < j->end) {
            j->p += 2;
            continue;
        }
        if (*j->p == '"')
            break;
        j->p++;
    }
    j->len = (size_t)(j->p - j->tok);
    if (j->p < j->end)
        j->p++;                     /* closing quote */

    skip_space(j);
    if (j->p < j->end && *j->p == ':') {
        j->p++;
        return j->cur = KNOT_JSON_KEY;
    }
    return j->cur = KNOT_JSON_STRING;
}

static knot_json_tok_t scan_number(knot_json_t *j)
{
    j->tok = j->p;
    while (j->p < j->end) {
        char c = *j->p;
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' ||
            c == 'e' || c == 'E')
            j->p++;
        else
            break;
    }
    j->len = (size_t)(j->p - j->tok);
    return j->cur = KNOT_JSON_NUMBER;
}

static knot_json_tok_t scan_literal(knot_json_t *j, const char *word,
                                    knot_json_tok_t tok)
{
    size_t n = strlen(word);
    if ((size_t)(j->end - j->p) >= n && memcmp(j->p, word, n) == 0)
        j->p += n;
    else
        j->p = j->end;
    j->tok = word;
    j->len = n;
    return j->cur = tok;
}

void knot_json_init(knot_json_t *j, const char *buf, size_t len)
{
    j->p = buf;
    j->end = buf + len;
    j->tok = buf;
    j->len = 0;
    j->cur = KNOT_JSON_END;
}

knot_json_tok_t knot_json_next(knot_json_t *j)
{
    skip_sep(j);
    if (j->p >= j->end)
        return j->cur = KNOT_JSON_END;

    switch (*j->p) {
    case '{': j->p++; return j->cur = KNOT_JSON_OBJECT_BEGIN;
    case '}': j->p++; return j->cur = KNOT_JSON_OBJECT_END;
    case '[': j->p++; return j->cur = KNOT_JSON_ARRAY_BEGIN;
    case ']': j->p++; return j->cur = KNOT_JSON_ARRAY_END;
    case '"': return scan_string(j);
    case 't': return scan_literal(j, "true", KNOT_JSON_TRUE);
    case 'f': return scan_literal(j, "false", KNOT_JSON_FALSE);
    case 'n': return scan_literal(j, "null", KNOT_JSON_NULL);
    default:
        if (*j->p == '-' || (*j->p >= '0' && *j->p <= '9'))
            return scan_number(j);
        j->p++;                     /* byte the dialect does not name */
        return knot_json_next(j);
    }
}

static int hex4(const char *s)
{
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9')
            v |= c - '0';
        else if (c >= 'a' && c <= 'f')
            v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            v |= c - 'A' + 10;
        else
            return -1;
    }
    return v;
}

static size_t utf8(uint32_t cp, char out[4])
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

/* How many bytes one UTF-8 sequence occupies, read from its lead byte and never
 * more than `left`. A sequence the body cut short is copied a byte at a time, so
 * a malformed body still crosses exactly as it arrived. */
static size_t span(char lead, size_t left)
{
    unsigned char b = (unsigned char)lead;
    size_t n = b < 0x80 ? 1
             : b >= 0xF0 ? 4
             : b >= 0xE0 ? 3
             : b >= 0xC0 ? 2
                         : 1;

    return n <= left ? n : 1;
}

/* Decode one character of a JSON string body, escapes included, and move the
 * cursor past it. Returns the character's length in bytes. */
static size_t unescape(const char **s, const char *end, char *out)
{
    char c = *(*s)++;

    if (c != '\\' || *s >= end) {
        size_t n = span(c, (size_t)(end - *s) + 1u);

        out[0] = c;
        for (size_t i = 1; i < n; i++)
            out[i] = *(*s)++;
        return n;
    }

    char e = *(*s)++;

    switch (e) {
    case 'n': out[0] = '\n'; return 1;
    case 't': out[0] = '\t'; return 1;
    case 'r': out[0] = '\r'; return 1;
    case 'b': out[0] = '\b'; return 1;
    case 'f': out[0] = '\f'; return 1;
    case 'u': {
        int cp = (*s + 4 <= end) ? hex4(*s) : -1;

        if (cp < 0) {
            out[0] = '?';
            return 1;
        }
        *s += 4;
        return utf8((uint32_t)cp, out);
    }
    default:
        out[0] = e;                 /* " \ / */
        return 1;
    }
}

static size_t copy_from(const knot_json_t *j, size_t skip, char *out, size_t cap,
                        bool *cut)
{
    const char *s = j->tok;
    const char *end = j->tok + j->len;
    char buf[4];
    size_t n = 0;

    if (cut)
        *cut = false;

    /* Past what an earlier call already returned. `skip` always lands on a
     * character edge, because only whole characters are ever written. */
    for (size_t done = 0; s < end && done < skip;)
        done += unescape(&s, end, buf);

    while (s < end) {
        size_t nbuf = unescape(&s, end, buf);

        /* A character goes whole or not at all. Half of one here is half of one
         * in the journal, and the endpoint refuses every prompt that carries it
         * afterwards. */
        if (cap == 0 || n + nbuf >= cap) {
            if (cut)
                *cut = true;
            break;
        }

        memcpy(out + n, buf, nbuf);
        n += nbuf;
    }

    if (cap > 0)
        out[n] = '\0';
    return n;
}

size_t knot_json_copy_from(const knot_json_t *j, size_t skip, char *out, size_t cap)
{
    return copy_from(j, skip, out, cap, NULL);
}

size_t knot_json_copy(const knot_json_t *j, char *out, size_t cap)
{
    return copy_from(j, 0, out, cap, NULL);
}

size_t knot_json_copy_checked(const knot_json_t *j, char *out, size_t cap, bool *cut)
{
    return copy_from(j, 0, out, cap, cut);
}

bool knot_json_equals(const knot_json_t *j, const char *text)
{
    size_t n = strlen(text);
    return j->len == n && memcmp(j->tok, text, n) == 0;
}

bool knot_json_seek(knot_json_t *j, const char *key)
{
    while (knot_json_next(j) != KNOT_JSON_END) {
        if (j->cur == KNOT_JSON_KEY && knot_json_equals(j, key)) {
            knot_json_next(j);
            return true;
        }
    }
    return false;
}

void knot_json_skip(knot_json_t *j)
{
    int depth = 0;

    if (j->cur != KNOT_JSON_OBJECT_BEGIN && j->cur != KNOT_JSON_ARRAY_BEGIN)
        return;                     /* a scalar is already consumed */

    for (;;) {
        if (j->cur == KNOT_JSON_OBJECT_BEGIN || j->cur == KNOT_JSON_ARRAY_BEGIN) {
            depth++;
        } else if (j->cur == KNOT_JSON_OBJECT_END ||
                   j->cur == KNOT_JSON_ARRAY_END) {
            depth--;
            if (depth == 0)
                return;
        }
        if (knot_json_next(j) == KNOT_JSON_END)
            return;
    }
}

/* One whole value, told which bracket it starts from: a string is skipped by its
 * quotes, and the depth that returns to zero is the end. Every check below is
 * this walk with a different opening bracket. */
static bool whole(const char *text, size_t len, char open)
{
    size_t i = 0;
    int depth = 0;
    bool string = false;
    bool escape = false;

    if (!text)
        return false;

    while (i < len && (text[i] == ' ' || text[i] == '\t' ||
                       text[i] == '\n' || text[i] == '\r'))
        i++;

    if (i >= len || text[i] != open)
        return false;

    for (; i < len; i++) {
        char c = text[i];

        if (string) {
            if (escape) {
                escape = false;
            } else if (c == '\\') {
                escape = true;
            } else if (c == '"') {
                string = false;
            }
            continue;
        }

        if (c == '"') {
            string = true;
        } else if (c == '{' || c == '[') {
            depth++;
        } else if (c == '}' || c == ']') {
            if (--depth < 0)
                return false;
            if (depth == 0) {
                size_t j = i + 1;

                while (j < len && (text[j] == ' ' || text[j] == '\t' ||
                                   text[j] == '\n' || text[j] == '\r'))
                    j++;
                return j == len;
            }
        }
    }

    return false;
}

/* A tool call's arguments, checked for being whole rather than for being right:
 * one object, every string closed, every bracket paired, and nothing after the
 * closing brace except whitespace. The reader above is deliberately lenient so
 * that a provider's extra keys do not fail a request; a tool that acts, though,
 * cannot be handed a prefix that happens to parse. */
bool knot_json_object_whole(const char *text, size_t len)
{
    return whole(text, len, '{');
}

/* The same for a message list a caller built: one array, or it is not a
 * request. */
bool knot_json_array_whole(const char *text, size_t len)
{
    return whole(text, len, '[');
}
