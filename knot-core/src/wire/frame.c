#include "knot/frame.h"

#include "json/json.h"

#include <string.h>

typedef struct {
    char *out;
    size_t cap;
    size_t n;
    bool over;
} sink_t;

static void put(sink_t *s, const char *bytes, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (s->n + 1 >= s->cap) {
            s->over = true;
            return;
        }
        s->out[s->n++] = bytes[i];
    }
}

static void put_escaped(sink_t *s, const char *text)
{
    for (const char *p = text; *p; p++) {
        char c = *p;
        switch (c) {
        case '\\': put(s, "\\\\", 2); break;
        case '"':  put(s, "\\\"", 2); break;
        case '\n': put(s, "\\n", 2); break;
        case '\t': put(s, "\\t", 2); break;
        case '\r': put(s, "\\r", 2); break;
        default:
            if ((unsigned char)c < 0x20)
                break;              /* stripped on both ends */
            put(s, &c, 1);
            break;
        }
    }
}

size_t knot_frame_encode(char *out, size_t cap, const char *t, const char *k,
                         const char *id, const char *v)
{
    sink_t s = { out, cap, 0, false };

    put(&s, "{\"", 2);
    put(&s, "t", 1);
    put(&s, "\":\"", 3);
    put_escaped(&s, t);

    const char *keys[3] = { "k", "id", "v" };
    const char *vals[3] = { k, id, v };

    for (int i = 0; i < 3; i++) {
        if (!vals[i])
            continue;
        put(&s, "\",\"", 3);
        put(&s, keys[i], strlen(keys[i]));
        put(&s, "\":\"", 3);
        put_escaped(&s, vals[i]);
    }

    put(&s, "\"}\n", 3);

    if (s.over) {
        if (cap > 0)
            out[0] = '\0';
        return 0;
    }
    out[s.n] = '\0';
    return s.n;
}

static bool copy_field(knot_json_t *j, char *out, size_t cap)
{
    if (j->cur != KNOT_JSON_STRING)
        return false;
    if (j->len + 1 > cap)
        return false;
    knot_json_copy(j, out, cap);
    return true;
}

bool knot_frame_decode(const char *line, size_t len, knot_frame_t *out)
{
    knot_json_t j;
    memset(out, 0, sizeof *out);
    knot_json_init(&j, line, len);

    if (knot_json_next(&j) != KNOT_JSON_OBJECT_BEGIN)
        return false;

    while (knot_json_next(&j) == KNOT_JSON_KEY) {
        const char *key = j.tok;
        size_t keylen = j.len;

        if (knot_json_next(&j) == KNOT_JSON_END)
            return false;

        char *dst = NULL;
        size_t cap = 0;
        if (keylen == 1 && key[0] == 't') {
            dst = out->t;
            cap = sizeof out->t;
        } else if (keylen == 1 && key[0] == 'k') {
            dst = out->k;
            cap = sizeof out->k;
        } else if (keylen == 2 && key[0] == 'i' && key[1] == 'd') {
            dst = out->id;
            cap = sizeof out->id;
        } else if (keylen == 1 && key[0] == 'v') {
            dst = out->v;
            cap = sizeof out->v;
        }

        if (dst) {
            if (!copy_field(&j, dst, cap))
                return false;
        } else {
            knot_json_skip(&j);
        }
    }

    return out->t[0] != '\0';
}
