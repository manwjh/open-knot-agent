#include "knot/args.h"

#include "json/json.h"

#include <stdbool.h>

knot_arg_t knot_arg_text(const char *args, size_t len, const char *key, char *out,
                         size_t cap)
{
    knot_json_t j;

    knot_json_init(&j, args, len);

    if (!knot_json_seek(&j, key) || j.cur != KNOT_JSON_STRING)
        return KNOT_ARG_ABSENT;

    /* The raw token is never shorter than what it decodes to, so a value that
     * fits here fits after unescaping. */
    if (j.len >= cap)
        return KNOT_ARG_LONG;

    knot_json_copy(&j, out, cap);
    return KNOT_ARG_OK;
}

knot_arg_t knot_arg_int(const char *args, size_t len, const char *key, long *out)
{
    knot_json_t j;
    long v = 0;
    size_t i = 0;
    bool negative = false;

    knot_json_init(&j, args, len);

    if (!knot_json_seek(&j, key) || j.cur != KNOT_JSON_NUMBER || j.len == 0)
        return KNOT_ARG_ABSENT;

    if (j.tok[0] == '-') {
        negative = true;
        i = 1;
    }

    if (i >= j.len)
        return KNOT_ARG_ABSENT;

    for (; i < j.len; i++) {
        if (j.tok[i] < '0' || j.tok[i] > '9')
            return KNOT_ARG_ABSENT;
        if (v > (0x7fffffffL - 9) / 10)
            return KNOT_ARG_LONG;
        v = v * 10 + (j.tok[i] - '0');
    }

    *out = negative ? -v : v;
    return KNOT_ARG_OK;
}
