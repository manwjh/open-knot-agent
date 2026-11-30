#include "knot_internal.h"

#include "knot/memory.h"

/* What a lookup found, shaped into the slots a prompt can carry.
 *
 * The walk offers turns; the prompt has room for some of them. Between the two is
 * one rule, and it is the rule this file owns: a fact already in front of the
 * model is not offered again, and what is left is charged before the window is
 * sized so the tail that does not fit is never assembled at all.
 *
 * `shown_nodes` is how many nodes the prompt is already carrying. It arrives as a
 * number rather than as a call into the context layer, because the memory has no
 * business reading the prompt it is feeding - and a memory that could would be
 * two modules deciding one budget. */

/* Whether a hit is already in front of the model: inside a node the prompt is
 * carrying as prose, or inside a node it is carrying whole.
 *
 * The band alone is not enough of a reason. A node that answered with one
 * character still names the turns it was written from, and a band trusted over
 * its own words drops the original from the prompt as a duplicate of prose that
 * says nothing - which is how a fact already said becomes an honest "I do not
 * know". Coverage is therefore decided by the words, and the band only narrows
 * which nodes are worth asking. */
static bool carried(const knot_hit_t *hit, uint16_t shown_nodes)
{
    for (uint16_t i = 0; i < shown_nodes; i++) {
        knot_seed_t s;

        if (knot_log_seed_at(i, &s) != 0)
            break;

        /* A node is carried under its own offset rather than under a band: the
         * band names the turns it was written from, and a node holds no turns. */
        if (hit->kind == KNOT_HIT_SEED) {
            if (s.off == hit->off)
                return true;
            continue;
        }

        if (s.to > s.from && hit->off >= s.from && hit->off < s.to
            && knot_mem_covers(s.off, s.len, s.head, hit))
            return true;
    }
    return false;
}

/* A second look can offer what the first one did; two copies of a turn cost two
 * slots and say one thing. */
static bool repeated(const knot_hit_t *hit, const knot_hit_t *kept, uint16_t n)
{
    for (uint16_t i = 0; i < n; i++)
        if (kept[i].off == hit->off)
            return true;
    return false;
}

uint32_t knot_memory_admit(const knot_hit_t *hits, uint16_t from, uint16_t n,
                           uint32_t room, uint16_t shown_nodes,
                           knot_hit_t *out, uint16_t *found)
{
    uint16_t keep = found ? *found : 0;
    uint32_t cost = 0;

    if (!hits || !out || !found || keep > KNOT_HITS_MAX)
        return 0;

    for (uint16_t i = from; i < n && keep < KNOT_HITS_MAX; i++) {
        uint32_t len = hits[i].len;

        /* A node's text is charged without its header: the header is not prose
         * and never reaches the prompt. Either kind is dropped when the prompt is
         * already carrying what it says. */
        if (carried(&hits[i], shown_nodes) || repeated(&hits[i], out, keep))
            continue;

        if (hits[i].kind == KNOT_HIT_SEED)
            len = len > hits[i].head ? len - hits[i].head : 0;

        /* The charge is the escaped width, because that is what the prompt
         * will put on the wire; the record's own length is only the fallback
         * when the text cannot be read. A node's date is the escaped one, with
         * the newline in front, and so uses the wider slot. */
        uint32_t wire = knot_memory_hit_wire(&hits[i]);
        uint32_t need = (wire ? wire : len) + KNOT_TURN_OVERHEAD +
                        (hits[i].kind == KNOT_HIT_SEED ? KNOT_SEED_DATE
                                                       : KNOT_TURN_DATE);

        if (need > room - cost)
            break;
        cost += need;

        /* A skipped hit leaves the accepted ones below it in the array, so the
         * list the prompt gets is the prefix `found` names. A hit already in its
         * place - the first look's, or this one's with nothing skipped yet - is
         * left where it is. */
        if (keep != i)
            out[keep] = hits[i];
        keep++;
    }

    *found = keep;
    return cost;
}

/* One walk, charged and admitted in the same call: the loop asks what the journal
 * has to offer and gets back only what the prompt is not already saying. The
 * buffer between the two steps belongs here because it is not a result - it is the
 * walk's own scratch, and a caller that held it would be one more array to keep
 * sized against a constant it does not own. */
uint32_t knot_memory_lookup(const char *q, uint16_t qn, long floor,
                            const knot_look_t *look, uint32_t room,
                            uint16_t shown_nodes, knot_hit_t *out, uint16_t *found)
{
    static knot_hit_t offered[KNOT_HITS_MAX];

    uint16_t before = found ? *found : 0;
    uint16_t max = look ? look->max : 0;
    uint32_t cost;

    if (!found)
        return 0;

    *found = before;

    if (!q || qn == 0 || room == 0 || max <= before)
        return 0;

    uint16_t n = knot_mem_lookup(q, qn, floor, offered, (uint16_t)(max - before),
                                 look->scan, look->budget_ms);

    cost = knot_memory_admit(offered, 0, n, room, shown_nodes, out, found);

    knot_mem_spliced(*found);
    return cost;
}
