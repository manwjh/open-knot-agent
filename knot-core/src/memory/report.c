/* What the memory says about itself, and what it hands back to be read.
 *
 * The record accessors in `log.c` are the module's own: an offset, a header
 * width and a band name are how the journal is laid out, and a caller that knew
 * them would be a second place to change them. Everything here is the answer a
 * caller outside the module actually needs - a turn it can stream, a node with
 * its band already named, a count, a byte budget - so the layout stays in one
 * file. */

#include "knot_internal.h"
#include "knot/memory.h"

#include "memory/page.h"
#include "text/text.h"

int knot_memory_init(knot_store_t *flash)
{
    /* Nothing read before this point belongs to the volume the memory is about
     * to hold: the cache is keyed by volume and offset, and a boot is where the
     * only pages that matter are the ones read from here on. */
    knot_page_reset();

    if (knot_log_init(flash) != 0)
        return -1;

    /* A reboot forfeits the silence measurement rather than the window: the
     * monotonic clock restarted, so no interval can be measured across it, but
     * the turns themselves are still on the volume and still answer a power-cut
     * test. A session is opened only when none was left open. */
    if (knot_log_epoch() == 0)
        (void)knot_log_open_session(knot_session_epoch());
    return 0;
}

int knot_memory_reset(void)
{
    /* Memory is one fact across two media: the journal and bands the board
     * answers from, and the card archives a person takes away. A wipe that
     * cleared one and left the other would answer "forgotten" about a session
     * still on the volume. */
    if (knot_log_reset() != 0)
        return -1;

    /* A reset leaves the volume in the shape a clean boot finds it, and a clean
     * boot has one session open. The board is still running, so open it now
     * instead of waiting for a restart: the next turn has to seal and archive as
     * usual, and a journal that starts a session with no open record is not the
     * shape any later boot can read back. */
    if (knot_log_open_session(knot_session_epoch()) != 0)
        return -1;

    int bands = knot_log_bands_clear();
    int archived = knot_log_archive_clear();

    return bands == 0 && archived == 0 ? 0 : -1;
}

bool knot_memory_journal(uint32_t *used, uint32_t *total, bool *refused)
{
    return knot_log_stats(used, total, refused);
}

void knot_memory_seen(knot_mem_cost_t *out)
{
    knot_mem_stats(out);
}

size_t knot_memory_recall(const char *q, size_t qn, char *out, size_t cap,
                          uint16_t max, uint32_t scan, uint16_t budget_ms)
{
    return knot_mem_recall(q, qn, out, cap, max, scan, budget_ms);
}

bool knot_memory_turn_at(uint16_t from_newest, long *off, uint16_t *len)
{
    return knot_log_turn(from_newest, off, len) == 0;
}

uint16_t knot_memory_head_at(long off, uint16_t len, uint32_t *epoch)
{
    return knot_log_turn_head(off, len, epoch);
}

/* The escaped width of `len` bytes of journal text at `off`, read through the
 * same page cache the assembler uses. A turn whose header carries the width
 * costs one small read; an older turn costs its text, once. */
static uint16_t wire_between(long off, uint16_t len)
{
    char buf[64];
    uint32_t used = 0;
    uint32_t wire = 0;

    while (used < len) {
        size_t take = (uint32_t)(len - used) < sizeof buf
                          ? (size_t)(len - used)
                          : sizeof buf;
        long got = knot_log_read(off + (long)used, buf, take);

        if (got <= 0)
            break;

        wire += (uint32_t)knot_escape_len(buf, (size_t)got);
        used += (uint32_t)got;
    }

    return wire > 0xFFFFu ? 0xFFFFu : (uint16_t)wire;
}

uint16_t knot_memory_turn_wire_at(uint16_t from_newest)
{
    long off = 0;
    uint16_t len = 0;

    if (knot_log_turn(from_newest, &off, &len) != 0)
        return 0;

    uint16_t wire = knot_log_turn_wire(off, len);

    if (wire > 0)
        return wire;

    uint16_t head = knot_log_turn_head(off, len, NULL);

    if (head == 0 || head >= len)
        return 0;

    return wire_between(off + (long)head, (uint16_t)(len - head));
}

uint16_t knot_memory_hit_wire(const knot_hit_t *hit)
{
    if (!hit || hit->len == 0 || hit->head >= hit->len)
        return 0;

    if (hit->kind == KNOT_HIT_SEED)
        return wire_between(hit->off + (long)hit->head,
                            (uint16_t)(hit->len - hit->head));

    uint16_t wire = knot_log_turn_wire(hit->off, hit->len);

    if (wire > 0)
        return wire;

    uint16_t head = knot_log_turn_head(hit->off, hit->len, NULL);

    if (head == 0 || head >= hit->len)
        return 0;

    return wire_between(hit->off + (long)head, (uint16_t)(hit->len - head));
}

long knot_memory_read(long off, char *out, size_t cap)
{
    return knot_log_read(off, out, cap);
}

uint16_t knot_memory_dropped(void)
{
    return knot_log_seed_dropped();
}

bool knot_memory_node_at(uint16_t from_newest, knot_node_t *out)
{
    knot_seed_t s;

    if (!out)
        return false;
    if (knot_log_seed_at(from_newest, &s) != 0)
        return false;

    *out = (knot_node_t){
        .off = s.off,
        .len = s.len,
        .head = s.head,
        .epoch = s.epoch,
        .from = s.from,
        .to = s.to,
        .named = (uint16_t)knot_log_seed_name(from_newest, out->name,
                                              sizeof out->name),
    };
    return true;
}

void knot_memory_state(knot_memory_state_t *out)
{
    knot_seed_t newest;
    uint32_t used = 0;
    uint32_t total = 0;
    bool refused = false;
    knot_index_page_t pending = { 0 };

    if (!out)
        return;

    knot_log_pending_index(&pending);
    out->turns = (uint16_t)knot_log_count();
    out->nodes = knot_log_seeds();
    out->pending = pending.turns;
    out->bands = knot_log_bands();
    out->bytes = 0;
    out->dropped = 0;
    out->from = 0;
    out->to = 0;

    if (knot_log_seed_at(0, &newest) == 0) {
        out->bytes = newest.len > newest.head ? (uint16_t)(newest.len - newest.head) : 0;
        out->dropped = knot_log_seed_dropped();
        out->from = newest.from;
        out->to = newest.to;
    }

    out->journaled = knot_log_stats(&used, &total, &refused);
    out->used = used;
    out->total = total;
    out->refused = refused;
}
