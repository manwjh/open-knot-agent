#include "knot/net.h"

#include <string.h>

/* Maps an HTTP status and a snippet of the response body to the kind of failure
 * the person is told about, and to the sentence the log keeps. Returns false when
 * neither says anything beyond the generic case. */

static bool has(const char *hay, const char *needle)
{
    return hay && needle && strstr(hay, needle) != NULL;
}

static bool fail(knot_fail_t *kind, const char **text, knot_fail_t what,
                 const char *said)
{
    if (kind)
        *kind = what;
    if (text)
        *text = said;
    return true;
}

bool knot_http_fail(int http_status, const char *body, knot_fail_t *kind,
                   const char **text)
{
    if (has(body, "Invalid token"))
        return fail(kind, text, KNOT_FAIL_KEY,
                    "no answer: llm.key was refused");

    if (has(body, "model_not_found") || has(body, "No available channel")
        || has(body, "no access to model"))
        return fail(kind, text, KNOT_FAIL_MODEL,
                    "no answer: llm.model is not routed on the server "
                    "(pick one your key can use)");

    if (http_status == 429 || has(body, "rate_limit"))
        return fail(kind, text, KNOT_FAIL_BUSY,
                    "no answer: the endpoint is rate-limiting; wait and try again");

    /* A gateway timeout is the gateway answering slowly, not the board: it is
     * the same thing to do as a busy endpoint, so it is the same word. */
    if (http_status == 502 || http_status == 504)
        return fail(kind, text, KNOT_FAIL_SERVER,
                    "no answer: the gateway timed out; try again");

    if (http_status == 503 && body && body[0])
        return fail(kind, text, KNOT_FAIL_SERVER,
                    "no answer: the endpoint is temporarily unavailable");

    /* The request the board built was refused as malformed: that is the board's
     * own fault and saying the same words again will be refused again. */
    if (http_status == 400 && has(body, "invalid JSON"))
        return fail(kind, text, KNOT_FAIL_INTERNAL,
                    "no answer: the request body was not valid JSON (check prompt/tools.md)");

    return false;
}
