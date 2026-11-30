#include "knot/op.h"

#include "knot/args.h"

#include <string.h>

/* Long enough for the largest table this core has: thirteen names of nine bytes,
 * two separators between each pair, one terminator. A table that grows past this
 * loses whole names from the end of the sentence, not the middle of one. */
#define OP_NAMES_CAP 192

const knot_op_t *knot_op_find(const knot_op_t *ops, const char *name)
{
    if (!ops || !name)
        return NULL;

    for (; ops->name; ops++)
        if (strcmp(ops->name, name) == 0)
            return ops;

    return NULL;
}

size_t knot_op_names(const knot_op_t *ops, char *out, size_t cap)
{
    size_t n = 0;

    if (!out || cap == 0)
        return 0;

    out[0] = '\0';

    if (!ops)
        return 0;

    for (; ops->name; ops++) {
        /* `a, b or c`: the last row is the one joined by " or ". `ops[1]` is a
         * row because a table only ends on the NULL name row. */
        const char *sep = n > 0 ? (ops[1].name ? ", " : " or ") : "";
        const size_t sl = strlen(sep);
        const size_t nl = strlen(ops->name);

        if (n + sl + nl + 1 > cap)
            break;

        memcpy(out + n, sep, sl);
        n += sl;

        memcpy(out + n, ops->name, nl);
        n += nl;
        out[n] = '\0';
    }

    return n;
}

knot_tool_rc_t knot_op_run(const knot_op_t *ops, const char *op,
                           char *out, size_t cap, size_t *used,
                           const char *args, size_t len)
{
    char names[OP_NAMES_CAP];

    if (!op || !op[0]) {
        knot_op_names(ops, names, sizeof names);
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED, "no op: say %s\n", names);
    }

    const knot_op_t *row = knot_op_find(ops, op);

    if (!row) {
        knot_op_names(ops, names, sizeof names);
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED, "no op '%s': say %s\n",
                          op, names);
    }

    return row->run(out, cap, used, args, len);
}

knot_tool_rc_t knot_op_dispatch(const knot_op_t *ops, const char *args, size_t len,
                                char *out, size_t cap, size_t *used)
{
    char op[12] = "";
    char names[OP_NAMES_CAP];

    switch (knot_arg_text(args, len, "op", op, sizeof op)) {
    case KNOT_ARG_ABSENT:
        knot_op_names(ops, names, sizeof names);
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED, "no op: say %s\n", names);
    case KNOT_ARG_LONG:
        /* Longer than any name the table carries, so it names no row: the
         * sentence lists them instead of repeating the mistake. */
        knot_op_names(ops, names, sizeof names);
        return knot_reply(out, cap, used, KNOT_TOOL_FAILED,
                          "no op is called that: say %s\n", names);
    case KNOT_ARG_OK:
        break;
    }

    return knot_op_run(ops, op, out, cap, used, args, len);
}
