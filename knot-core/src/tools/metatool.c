#include "metatool.h"

#include "knot_internal.h"

#include "knot/args.h"
#include "knot/config.h"
#include "knot/tool.h"

#include <stdio.h>
#include <string.h>

/* The list a model reads before it knows a name, and the schema it reads before
 * it can call one. Both are the registry's own words: the same summary and the
 * same JSON the table would have carried, so a discovered tool behaves exactly
 * like one that fit. */
knot_tool_rc_t knot_meta_start(const knot_args_t *args, void *ctx)
{
    char name[KNOT_NAME_MAX + 1];
    char out[KNOT_RESULT_MAX];
    size_t used = 0;

    (void)ctx;

    knot_arg_t got = knot_arg_text(args ? args->json : NULL,
                                   args ? args->len : 0, "name", name,
                                   sizeof name);

    if (got == KNOT_ARG_OK && name[0]) {
        size_t n = knot_tools_schema(name, out, sizeof out);

        if (n == 0) {
            char listed[KNOT_TOOL_LIST_MAX];

            knot_tools_names(listed, sizeof listed);
            int wrote = snprintf(out, sizeof out,
                                 "no tool named \"%s\" here; this board offers %s",
                                 name, listed);

            used = wrote > 0 && (size_t)wrote < sizeof out ? (size_t)wrote
                                                          : sizeof out - 1u;
            knot_tool_emit(out, used);
            return KNOT_TOOL_FAILED;
        }

        /* The next round carries this row, which is the whole point of asking:
         * a schema that is read and then not offered would be a round trip
         * spent to learn a name. */
        knot_tools_select_pin(name);
        knot_tool_emit(out, n);
        return KNOT_TOOL_DONE;
    }

    size_t n = knot_tools_names(out, sizeof out);

    if (n == 0) {
        int wrote = snprintf(out, sizeof out, "no tools on this board");

        n = wrote > 0 && (size_t)wrote < sizeof out ? (size_t)wrote
                                                   : sizeof out - 1u;
    }

    knot_tool_emit(out, n);
    return KNOT_TOOL_DONE;
}
