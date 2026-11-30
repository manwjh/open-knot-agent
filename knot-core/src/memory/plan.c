#include "knot_internal.h"

#include "knot/memory.h"

/* The decisions the memory makes about itself: how much of a prompt is its, how
 * much of a window a fold takes, which stretch of the journal a band covers, and
 * whether a resume is about the turns it replaces.
 *
 * None of these reads or writes a record of its own; they answer questions about
 * the window and hand the answer back. That is why they live beside the records
 * rather than inside them: the arithmetic of a fold changes for reasons a record
 * format does not. */

uint32_t knot_memory_seed_share(uint32_t budget)
{
    uint32_t share = budget / KNOT_SEED_SHARE;

    return share < KNOT_SEED_MIN ? KNOT_SEED_MIN : share;
}

uint16_t knot_memory_absorb(uint16_t avail, uint16_t keep, uint32_t budget)
{
    uint32_t used = 0;
    uint16_t span = 0;

    if (keep > avail)
        return 0;

    while (span < (uint16_t)(avail - keep)) {
        uint16_t len = 0;
        uint16_t at = (uint16_t)(avail - 1 - span);

        if (knot_log_turn(at, NULL, &len) != 0)
            break;

        uint16_t wire = knot_memory_turn_wire_at(at);
        uint32_t cost = (wire ? (uint32_t)wire : (uint32_t)len) +
                        KNOT_TURN_OVERHEAD;

        if (used + cost > budget)
            break;

        used += cost;
        span++;
    }
    return span;
}

void knot_memory_band(uint16_t span, uint32_t *from, uint32_t *to)
{
    uint16_t avail = (uint16_t)knot_window_turns();
    long first = 0, last = 0;
    uint16_t len = 0;

    if (!from || !to)
        return;

    *from = 0;
    *to = 0;

    if (span == 0 || span > avail)
        return;
    if (knot_log_turn((uint16_t)(avail - 1), &first, NULL) != 0)
        return;
    if (knot_log_turn((uint16_t)(avail - span), &last, &len) != 0)
        return;

    *from = (uint32_t)first;
    *to = (uint32_t)(last + len);
}

/* How much of one turn the resume check reads. A resume is a few sentences and a
 * turn is bounded by the prompt ceiling; reading either whole would cost a buffer
 * as wide as the widest turn for a question that "is there one word in common"
 * answers in a prefix. */
#define RESUME_TOKENS 16
#define RESUME_BODY   256

bool knot_memory_resume_covers(const char *resume, uint16_t len, uint16_t span)
{
    knot_tok_t words[RESUME_TOKENS];
    uint16_t n = knot_mem_tokens(resume, len, words, RESUME_TOKENS);

    if (n == 0)
        return false;

    uint16_t avail = (uint16_t)knot_window_turns();

    if (span == 0 || span > avail)
        span = avail;

    /* A window of one turn (or none) has no cross-turn evidence to compare. A
     * model's resume of a question like "what time is it now" is a
     * paraphrase, not a quotation, and a shared-token test refuses every short
     * session: the 1-turn close was
     * reported as "the resume says nothing" and the session stayed open. The
     * band still holds the turn, and `len == 0` was rejected above; for a
     * window this narrow a non-empty resume is the whole guard. A wider window
     * still has to share a word, and a span that does not reach the window is
     * still not covered (the check below covers only `span` turns). */
    if (span == avail && avail <= 1)
        return true;

    for (uint16_t i = (uint16_t)(avail - span); i < avail; i++) {
        char body[RESUME_BODY];
        long off = 0;
        uint16_t rec_len = 0;
        uint32_t epoch = 0;

        if (knot_log_turn(i, &off, &rec_len) != 0)
            continue;

        uint16_t head = knot_log_turn_head(off, rec_len, &epoch);

        if (head == 0 || head >= rec_len)
            continue;

        uint16_t body_len = (uint16_t)(rec_len - head);

        if (body_len > sizeof body)
            body_len = (uint16_t)sizeof body;
        if (knot_log_read(off + (long)head, body, body_len) != (long)body_len)
            continue;

        knot_tok_t theirs[RESUME_TOKENS];
        uint16_t m = knot_mem_tokens(body, body_len, theirs, RESUME_TOKENS);

        for (uint16_t a = 0; a < n; a++) {
            for (uint16_t b = 0; b < m; b++) {
                if (words[a].hash == theirs[b].hash)
                    return true;
            }
        }
    }

    return false;
}
