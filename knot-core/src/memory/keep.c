#include "knot_internal.h"

#include "knot/memory.h"
#include "knot/time.h"

/* The two writes that make the loop a loop, in one place: a fold turns a stretch
 * of the window into a band and a node, and a seal turns the whole window into a
 * resume and releases the turns behind it.
 *
 * The order inside each is the promise. A band lands before the node that names
 * it; a seal releases turns only after a file holds them. A caller that assembled
 * these steps itself could reorder them by accident and the only symptom would be
 * a memory that reads as kept and holds nothing, which is why it is one function
 * here and not three calls there. */

/* A session is named by the wall clock when the board has one, so two journals
 * read in order across boards, and by zero when it does not: an unnamed session
 * is honest about it, and the chain's order comes from the records, not from
 * this number. */
uint32_t knot_session_epoch(void)
{
    int64_t now = 0;

    if (!knot_time_epoch(&now) || now <= 0)
        return 0;
    return (uint32_t)(now & 0xFFFFFFFF);
}

/* A band that leaves the window is written to the volume first, and the node that
 * replaces it names the file. A volume that refuses leaves `out` empty and the
 * band is still remembered: a refused write is not a reason to lose a
 * conversation, and the prompt then says nothing about a file that is not there. */
static const char *save_band(uint16_t span, char *out, size_t cap)
{
    uint16_t avail = (uint16_t)knot_window_turns();

    if (span == 0 || span > avail)
        return NULL;
    if (knot_log_band_name(out, cap) == 0)
        return NULL;

    long wrote = knot_log_save_band(out, (uint16_t)(avail - 1), span);

    if (wrote <= 0)
        return NULL;

    knot_log(KNOT_LOG_INFO, "memory: band %s: %u turns, %ld bytes on the volume", out,
             (unsigned)span, wrote);
    return out;
}

knot_write_t knot_memory_fold(const char *text, uint16_t len, uint16_t span,
                              uint16_t wanted, char *file, size_t cap)
{
    if (file && cap)
        file[0] = '\0';

    if (!text || len == 0)
        return KNOT_WRITE_EMPTY;

    uint32_t from = 0, to = 0;

    knot_memory_band(span, &from, &to);

    const char *saved = file && cap ? save_band(span, file, cap) : NULL;

    if (knot_log_summary(text, len, span, from, to, wanted, saved) != 0) {
        if (file && cap)
            file[0] = '\0';
        return KNOT_WRITE_REFUSED;
    }

    return KNOT_WRITE_OK;
}

knot_write_t knot_memory_seal(const char *resume, uint16_t len, uint16_t span,
                              uint16_t wanted, char *file, size_t cap)
{
    if (file && cap)
        file[0] = '\0';

    if (!resume || len == 0)
        return KNOT_WRITE_EMPTY;
    if (!knot_memory_resume_covers(resume, len, span))
        return KNOT_WRITE_UNCOVERED;

    uint32_t from = 0, to = 0;

    knot_memory_band(span, &from, &to);

    uint32_t epoch = knot_log_epoch();
    const char *saved = file && cap ? save_band(span, file, cap) : NULL;

    if (knot_log_close_session(resume, len, from, to, wanted, saved) != 0)
        return KNOT_WRITE_REFUSED;

    /* The card copy does not depend on the band: the archive renders the turn
     * records the session wrote, so a band the volume refused still gets a
     * transcript a person can take away. It runs after the seal and before the
     * release, because the release is what takes those records off flash. */
    if (knot_log_archive_session(epoch, resume, len) != 0)
        knot_log(KNOT_LOG_WARN, "session: card archive failed; %s holds the turns",
                 saved ? saved : "the journal");

    /* A seal with no band file has nowhere to point, so releasing would drop the
     * only copy of those turns. The next session opens either way: its open record
     * is what keeps these turns outside the slice a later seal may drop. */
    if (!saved) {
        if (knot_log_open_session(knot_session_epoch()) != 0)
            knot_log(KNOT_LOG_WARN, "session: could not open the next session");
        return KNOT_WRITE_OK;
    }

    if (knot_log_release_closed_session() != 0)
        knot_log(KNOT_LOG_WARN, "session: flash release failed; chain kept");

    /* The seal ended the session whether the release managed to take the turns
     * or not. Opening the next one is not a consequence of a successful release:
     * a board whose release failed must still have an open record for the turns
     * it is about to answer. */
    if (knot_log_open_session(knot_session_epoch()) != 0)
        knot_log(KNOT_LOG_WARN, "session: could not open the next session");

    return KNOT_WRITE_OK;
}

bool knot_memory_turn(const char *q, uint16_t qn, const char *a, uint16_t an)
{
    return knot_log_append(q, qn, a, an) == 0;
}

uint16_t knot_memory_turns(void)
{
    return (uint16_t)knot_log_count();
}

uint32_t knot_memory_epoch(void)
{
    return knot_log_epoch();
}

uint16_t knot_memory_nodes(void)
{
    return knot_log_seeds();
}

long knot_memory_floor(uint16_t from_newest)
{
    long off = 0;

    if (knot_log_turn(from_newest, &off, NULL) != 0)
        return 0;
    return off;
}

uint16_t knot_memory_searched(void)
{
    knot_mem_cost_t cost = { 0 };

    knot_mem_stats(&cost);
    return cost.turns;
}

void knot_memory_seen_clear(void)
{
    knot_mem_seen_clear();
}
