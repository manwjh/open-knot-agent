#include "knot/fail.h"

#include <stdio.h>

/* What the person is told when a turn produced nothing.
 *
 * A fault is not the person's language and not their job: the panel gets one
 * fixed sentence per kind, saying what the board is doing about it, and a hint
 * only when there is something they can do. Anything the board handles itself is
 * reported as being handled - an attempt that will retry says so, rather than
 * showing a failure that has already been absorbed.
 *
 * Keeping this beside the kinds is the point: a new kind cannot reach the panel
 * without a sentence, because the switch has no default that reads as silence.
 * The panel speaks English, like the rest of the glass; the words a person and
 * the model exchange are theirs and are not translated here. */
const char *knot_fail_say(knot_fail_t kind, bool will_retry, const char *host)
{
    const bool named = host && host[0];
    /* One buffer serves the named-host sentences. A host is at most 63 chars
     * plus `:` plus a 5-digit port (69), the longest template is 49 chars, and
     * the terminator is one more, so 160 leaves a margin. */
    static char said[160];

    if (will_retry) {
        switch (kind) {
        case KNOT_FAIL_OFFLINE:
            return "The network is down. Retrying in a moment.";
        case KNOT_FAIL_UNREACHABLE:
            if (named) {
                snprintf(said, sizeof said, "Can't reach %s. Retrying.", host);
                return said;
            }
            return "Can't reach the server. Retrying.";
        case KNOT_FAIL_SERVER:
            if (named) {
                snprintf(said, sizeof said, "%s is failing. Retrying.", host);
                return said;
            }
            return "The server is failing. Retrying.";
        case KNOT_FAIL_BUSY:
            if (named) {
                snprintf(said, sizeof said, "%s is busy. Retrying shortly.", host);
                return said;
            }
            return "Too many requests. Retrying shortly.";
        case KNOT_FAIL_EMPTY:
            return "No answer that time. Asking again.";
        default:
            break;
        }
    }

    switch (kind) {
    case KNOT_FAIL_OFFLINE:
        return "No network. Check the Wi-Fi.";
    case KNOT_FAIL_UNREACHABLE:
        if (named) {
            snprintf(said, sizeof said, "Can't reach %s. Check the address or try again.", host);
            return said;
        }
        return "Can't reach the server. Check the address or try again.";
    case KNOT_FAIL_STALL:
        if (named) {
            snprintf(said, sizeof said, "%s didn't answer. Try again or use another address.", host);
            return said;
        }
        return "The server didn't answer. Try again or use another address.";
    case KNOT_FAIL_MEMORY:
        return "Not enough memory. Restart the board.";
    case KNOT_FAIL_SERVER:
        if (named) {
            snprintf(said, sizeof said, "%s is failing. Try again in a while.", host);
            return said;
        }
        return "The server is failing. Try again in a while.";
    case KNOT_FAIL_BUSY:
        if (named) {
            snprintf(said, sizeof said, "%s is busy. Try again in a while.", host);
            return said;
        }
        return "Too many requests. Try again in a while.";
    case KNOT_FAIL_KEY:
        return "The key or address is wrong. Check the settings.";
    case KNOT_FAIL_MODEL:
        return "This model is not enabled. Choose another one.";
    case KNOT_FAIL_EMPTY:
        return "No answer came back. Ask again.";
    case KNOT_FAIL_SLOW:
        return "Waited too long. This turn was dropped.";
    case KNOT_FAIL_STEPS:
        return "This turn ran out of steps. Break the request into smaller parts.";
    case KNOT_FAIL_INTERNAL:
    case KNOT_FAIL_NONE:
        break;
    }
    return "Something went wrong. This turn didn't finish.";
}
