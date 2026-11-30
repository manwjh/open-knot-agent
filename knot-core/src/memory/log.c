#include "knot_internal.h"

#include "format.h"
#include "memory/records.h"
#include "page.h"

#include "text/text.h"

#include "card/store_route.h"
#include "knot/board_config.h"
#include "knot/card.h"

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

#include <stdio.h>
#include <string.h>

/* How many names a band may pass over before the folder is called full. A band
 * is one folded window, so the file count that forces this is far past any
 * conversation this board can hold; the width is also what a release's drift has
 * to fit inside, and the drift is one name per release. */
#define BAND_NAMES_MAX 1024u

/* The journal is the only truth; every other layer is a bounded view, and every
 * view says what it covers. The three are separated by lifetime, not by size:
 * the window in RAM (turn offsets and lengths), the session on flash (questions,
 * answers, the open and the seal), and the chain on flash (node headers and
 * text). No view grows with the journal, and a view that hits its bound says so
 * in a reading rather than dropping something silently.
 *
 * Record types in the journal. A turn is written by a conversation, a node by
 * the condenser when the window outgrows its budget, an open record marks where
 * one conversation begins, and an index record says which words a turn used.
 *
 * A type number is never reused and a payload is never widened in place, so the
 * numbers in use are not contiguous. Flash carries a journal across builds, and
 * an older firmware meets a record it does not know by skipping it whole; a
 * build that narrowed or widened a payload under the same number would instead
 * be read as a different shape. */
#define REC_OPEN         3u
#define REC_INDEX        5u
/* A turn and the wall clock it was said at. Zero means the clock had no fix when
 * it was said, which is a fact worth keeping rather than a date to invent. */
#define REC_TURN         6u
/* The same turn, carrying the JSON-escaped width of its two halves. A budget
 * that is a promise about the bytes on the wire cannot be kept by charging the
 * bytes before escaping; the writer knows the width once and the reader gets it
 * from the header instead of reading the text again. Type 6 is still read with
 * the estimate, so a journal written by an older build keeps working. */
#define REC_TURN_WIRE    15u
/* One band of the journal, written down: where the band it summarises lives, and
 * its prose.
 *
 * A seal and a summary are the same payload with different consequences: a seal
 * ends the session, so the window starts empty after it, and a summary only
 * moves the window's floor. They are two types because that is the one thing a
 * reader has to act on.
 *
 * The four numbers below carry a header narrower than the one they first carried:
 * the node before this one and the count of turns it folded are recorded by the
 * order of the journal and by the window's own counter, and neither is stored. */
#define REC_SEED        11u
#define REC_SEAL        12u
/* The same two nodes, carrying the name of the file the band was written to
 * before the window let go of it.
 *
 * Flash is the fast copy and the card is the lasting one: a session is sealed
 * here and its whole transcript is written there, so the node keeps text enough
 * to say what the band was about plus where the rest of it is. */
#define REC_SEED_PATHED 13u
#define REC_SEAL_PATHED 14u

/* Payload of a turn record: u32 epoch seconds, u16 question length, the
 * question, the answer. */
#define TURN_HEADER      6u
#define TURN_HEADER_WIRE 8u
#define TURN_WIRE_OFF    6u

/* Payload of a seed node, in the order a reader needs it: where the band it
 * covers begins and ends, when it was written, and how long the text is. The
 * text follows the header.
 *
 * The chain is the order of the records, not a pointer inside them: the scan
 * reads the journal front to back and appends to the table as it goes, so a node
 * before this one is the entry that went in before it. */
#define SEED_HEADER 14u
#define SEED_FROM   0u
#define SEED_TO     4u
#define SEED_EPOCH  8u
#define SEED_LEN    12u

/* A pathed node adds one byte after the header, the length of the name, and the
 * name itself between it and the text. The text therefore starts at
 * `SEED_HEADER + 1 + name`, which is what the node's `head` field records: a
 * reader that stored the offset finds the prose without parsing the name. */
#define SEED_NAME   14u
#define SEED_NAME_MAX KNOT_SESSION_NAME_MAX

/* The widest a seal's frame can be: header, the name of the band's file, and the
 * resume behind it. Release reads the seal back into a buffer this wide. */
#define CLOSED_FRAME_MAX \
    (KNOT_REC_HDR + SEED_NAME + 1u + SEED_NAME_MAX + KNOT_SUMMARY_MAX)

/* Payload of an open record: the epoch the session started at. */
#define OPEN_HEADER  4u

static knot_store_t *g_flash;

/* One entry per turn a legal budget can hold at its densest, so the index is
 * impossible to be the binding limit: a window is always cut by bytes, never by
 * slots, and the oldest turn is never dropped while the budget still had room
 * for it. */
static long g_off[KNOT_WINDOW_TURNS] KNOT_EXT_RAM_BSS;
static uint16_t g_len[KNOT_WINDOW_TURNS] KNOT_EXT_RAM_BSS;
static uint16_t g_count;
static uint16_t g_head;

/* The memory is a chain of nodes, newest last: each one covers a band and names
 * the one before it. The chain itself lives on flash; what is here is the
 * newest few of its headers, because assembly has to choose, charge and date a
 * node before it reads a byte of it, and a volume read costs twenty-five
 * milliseconds. A node written at runtime is appended here by the writer, so the
 * table and the volume never disagree.
 *
 * `g_seed_total` counts the whole chain and is not bounded by the table: a
 * prompt that carries the newest few has to be able to say how many it is not
 * carrying. */
static knot_seed_t g_seed[KNOT_SEED_SLOTS];
static uint16_t g_seed_n;      /* nodes in the table, newest last */
static uint16_t g_seed_total;  /* nodes in the journal */
static uint16_t g_seed_dropped;/* bytes the last node lost to its cap */

/* Where the next band name starts, once this boot has named one. The folder runs
 * ahead of the node count, so a search that began at the count would walk the
 * whole gap on every seal. */
static uint32_t g_band_next;

/* The highest band number on the volume, read once and kept: every seal after
 * the first one needs it, and halving the range answers it in about ten asks. */
static uint32_t g_band_high;
static bool g_band_high_read;

/* How many turns of the open window a condensation has taken over. This is the
 * window's floor and it is per session: a seal empties the window and the count
 * with it. */
static uint16_t g_covered;

static uint32_t g_epoch;       /* 0 while no session is open */
static uint16_t g_sessions;

/* The newest index record. The chain is walked from here backwards: each record
 * names its predecessor, so the whole index costs one offset of RAM at any size
 * the volume reaches. */
static long g_idx_off;

/* Byte offset of the current session's REC_OPEN header in the journal. */
static long g_sess_start = -1;

/* Last seal written by `knot_log_close_session`, kept for release after TF copy. */
static long g_closed_frame_off = -1;
static uint32_t g_closed_frame_bytes;

/* The batch being collected. A record is written when it is full, or when a
 * session closes - a close empties the window, so a turn left out of the index at
 * that moment is reachable through the resume only. */
static char g_batch[KNOT_INDEX_PAYLOAD];
static uint16_t g_batch_len;   /* bytes of turn entries after the header */
static uint8_t g_batch_n;      /* turns in them */

/* Records the boot scan has passed since the last index record it saw. The batch
 * that carried them was RAM, so a reboot between two batches - or any death
 * between one write and the next - leaves them out of the chain while the
 * records themselves stay in the journal. The scan is the one place that sees
 * both, so it collects them here and hands them back to the batch before the
 * boot is done.
 *
 * A turn is one of the records, and so is a node: a seal is the only thing a
 * closed session leaves behind, and an index that skipped it lost the session's
 * every word. The list is a batch of entries plus a few, because a record whose
 * words none could be found for leaves no entry and would otherwise spend a slot
 * the tail still needs. */
enum {
    COVER_TURN = 0,
    COVER_NODE = 1,
    COVER_SLOTS = KNOT_INDEX_BATCH + 8,
};

static struct {
    long off;
    uint16_t len;
    uint16_t head;     /* where a node's prose starts; a turn carries none */
    uint8_t kind;
} g_cover[COVER_SLOTS];
static uint8_t  g_cover_n;
static uint16_t g_cover_lost;  /* records a full list could not hold */

static void index_turn(long off, uint16_t len);
static void note_index(long turn_off, uint16_t turn_len, const char *q,
                       uint16_t qn, const char *a, uint16_t an);
static void note_node_index(long off, uint16_t len, const char *text,
                            uint16_t text_len);
static void note_seed(long off, uint16_t len, uint16_t head, uint32_t epoch,
                      uint32_t from, uint32_t to);
static void begin_session(uint32_t epoch);
static void cover_index(void);

/* One node joins the table. The oldest header leaves when the table is full: the
 * node itself does not, and `g_seed_total` keeps counting it, which is what lets
 * a prompt say how many bands it is not carrying. */
static void note_seed(long off, uint16_t len, uint16_t head, uint32_t epoch,
                      uint32_t from, uint32_t to)
{
    if (g_seed_n == KNOT_SEED_SLOTS) {
        memmove(&g_seed[0], &g_seed[1], sizeof g_seed[0] * (KNOT_SEED_SLOTS - 1));
        g_seed_n--;
    }

    knot_seed_t *s = &g_seed[g_seed_n++];

    s->off = off;
    s->len = len;
    s->head = head;
    s->epoch = epoch;
    s->from = from;
    s->to = to;
    g_seed_total++;
}

uint16_t knot_log_seeds(void)
{
    return g_seed_total;
}

int knot_log_seed_at(uint16_t from_newest, knot_seed_t *out)
{
    if (from_newest >= g_seed_n)
        return -1;
    if (out)
        *out = g_seed[g_seed_n - 1 - from_newest];
    return 0;
}

uint16_t knot_log_seed_dropped(void)
{
    return g_seed_dropped;
}

/* The name of the file a node's band was kept in, or 0 when the node has none.
 * It lives between the header and the text, so this is the only way to read it
 * without knowing where the prose starts. */
size_t knot_log_seed_name(uint16_t from_newest, char *out, size_t cap)
{
    knot_seed_t s;

    if (!out || cap < 2)
        return 0;
    if (knot_log_seed_at(from_newest, &s) != 0 || s.head <= SEED_NAME)
        return 0;

    char head[SEED_NAME + 1u];

    if (knot_store_read(g_flash, s.off, head, sizeof head) != (long)sizeof head)
        return 0;

    uint8_t named = (uint8_t)head[SEED_NAME];

    if (named == 0 || named > SEED_NAME_MAX ||
        (size_t)(SEED_NAME + 1u + named) > s.head)
        return 0;

    size_t n = named < cap - 1u ? named : cap - 1u;

    if (knot_store_read(g_flash, s.off + SEED_NAME + 1u, out, n) != (long)n)
        return 0;

    out[n] = '\0';
    return n;
}

/* A session boundary is a line in the journal, not a thing kept beside it: the
 * window and the count of turns both belong to the session that is open, so both
 * start empty here. The chain does not - it is what the next session is handed,
 * and it is the reason a boundary no longer costs the memory its width. */
static void begin_session(uint32_t epoch)
{
    g_epoch = epoch;
    g_count = 0;
    g_head = 0;
    g_covered = 0;
}

static bool turn_well_formed(uint32_t len)
{
    return len >= TURN_HEADER &&
           len <= (uint32_t)TURN_HEADER_WIRE + KNOT_Q_MAX + KNOT_A_MAX;
}

/* A record the scan has not seen an index record for yet. A later index record
 * clears the list; one that never comes leaves these records to be indexed after
 * the walk, which is what makes a fact said a minute before the power went
 * findable afterwards. */
static void cover_note(long off, uint16_t len, uint16_t head, uint8_t kind)
{
    if (g_cover_n == COVER_SLOTS) {
        g_cover_lost++;
        return;
    }

    g_cover[g_cover_n].off = off;
    g_cover[g_cover_n].len = len;
    g_cover[g_cover_n].head = head;
    g_cover[g_cover_n].kind = kind;
    g_cover_n++;
}

/* How many turns the scan has collected whose payload begins before `to`: the
 * count a seed's band actually took over.
 *
 * A fold absorbs the oldest span of the window and leaves the newer turns in
 * place, so the number of turns it covered is not the number of turns the
 * session has so far. The band's `to` is the journal offset one past the last
 * turn it covers, and the ring still holds those turns in scan order, so
 * counting the entries below that offset reconstructs the same floor the
 * running board had - and a reboot no longer marks the un-folded turns as
 * covered. */
static uint16_t covered_below(uint32_t to)
{
    uint16_t n = 0;

    for (uint16_t i = 0; i < g_count; i++) {
        if ((uint32_t)g_off[i] < to)
            n++;
    }
    return n;
}

/* A record that is whole but unknown is skipped rather than questioned: the
 * journal is a place that grows, and an old build's record is not an error. */
static bool scan_record(long off, uint32_t type, uint32_t len, void *user)
{
    (void)user;

    if ((type == REC_TURN || type == REC_TURN_WIRE) && turn_well_formed(len)) {
        index_turn(off, (uint16_t)len);
        cover_note(off, (uint16_t)len, 0, COVER_TURN);
    } else if ((type == REC_SEED || type == REC_SEAL ||
                type == REC_SEED_PATHED || type == REC_SEAL_PATHED) &&
               len >= SEED_HEADER && len <= SEED_NAME + SEED_NAME_MAX +
                                             KNOT_SUMMARY_MAX) {
        char head[SEED_NAME + 1u];

        if (knot_store_read(g_flash, off, head, sizeof head) !=
            (long)sizeof head)
            return true;

        /* A node with a name in it starts its text after the name; one without
         * starts it straight after the header. `head` is what the reader stores
         * so the prose is found without parsing the name again. */
        uint16_t start = SEED_HEADER;

        if (type == REC_SEED_PATHED || type == REC_SEAL_PATHED) {
            uint8_t named = (uint8_t)head[SEED_NAME];

            if (named > SEED_NAME_MAX)
                return true;
            start = (uint16_t)(SEED_NAME + 1u + named);
        }
        if (len < start)
            return true;

        uint16_t text = get16(head + SEED_LEN);

        if ((uint32_t)text + start != len)
            return true;

        note_seed(off, (uint16_t)len, start, get32(head + SEED_EPOCH),
                  get32(head + SEED_FROM), get32(head + SEED_TO));
        cover_note(off, (uint16_t)len, start, COVER_NODE);

        /* A summary takes over the oldest turns its band names, not every turn
         * the session has said so far: the fold leaves the newer turns in the
         * window, and the band's `to` is what says where it stopped. A node
         * written before the band range was carried keeps the previous floor
         * rather than guessing - over-carrying a turn is recoverable, dropping
         * one from the window is not. */
        if (type == REC_SEED || type == REC_SEED_PATHED) {
            uint32_t to = get32(head + SEED_TO);

            if (to == 0) {
                /* A node a release moved forward carries no range: its band's
                 * turns are gone, and no current turn can be inside it. The
                 * floor stays where it was rather than guessing. */
                knot_log(KNOT_LOG_DEBUG,
                         "journal: a released summary at %ld has no band range",
                         off);
            } else {
                g_covered = covered_below(to);
            }
        } else {
            begin_session(0);
        }
    } else if (type == REC_OPEN && len >= OPEN_HEADER) {
        char head[OPEN_HEADER];

        /* An open with no turns after it is a session that never said anything;
         * the last of them is the one that matters and each one supersedes the
         * window before it. */
        if (knot_store_read(g_flash, off, head, sizeof head) == sizeof head) {
            g_sess_start = off - (long)KNOT_REC_HDR;
            begin_session(get32(head));
        }
    } else if (type == REC_INDEX && len >= KNOT_INDEX_HEADER) {
        /* The chain is not rebuilt here: the newest record is the whole of what a
         * lookup needs to start, and every earlier one is named by the record in
         * front of it. A record covers every turn before it, so anything this
         * scan had collected up to here is already in the chain. */
        g_idx_off = off;
        g_cover_n = 0;
    }
    return true;
}

/* Boot is the only place the volume is read whole. Whatever the last write left
 * behind decides how much is real: a record cut short is dropped, so the next
 * append lands where the scan stopped and the journal stays one unbroken line
 * of records. */
int knot_log_init(knot_store_t *flash)
{
    g_flash = flash;
    g_count = 0;
    g_head = 0;
    g_covered = 0;
    g_seed_n = 0;
    g_seed_total = 0;
    g_seed_dropped = 0;
    g_sessions = 0;
    g_epoch = 0;
    g_idx_off = 0;
    g_batch_len = 0;
    g_batch_n = 0;
    g_cover_n = 0;
    g_cover_lost = 0;
    /* A scan that finds no open record leaves no session: the caller that wants
     * one (a boot, a wipe, a test that seals) opens it. Keeping the previous
     * value would name a journal range that is no longer there. */
    g_sess_start = -1;
    g_closed_frame_off = -1;
    g_closed_frame_bytes = 0;

    if (!flash)
        return -1;

    long torn = knot_store_scan(flash, scan_record, NULL);

    if (torn >= 0) {
        knot_log(KNOT_LOG_WARN, "journal: cut short at %ld; %u bytes dropped",
                 torn, (unsigned)(knot_store_tail(flash) - torn));
        knot_store_truncate(flash, torn);
    }

    knot_page_reset();

    cover_index();

    if (g_count > 0)
        knot_log(KNOT_LOG_INFO, "journal: recovered: %u turns, %u covered",
                 (unsigned)g_count, (unsigned)g_covered);
    if (g_seed_total > 0)
        knot_log(KNOT_LOG_INFO, "memory: recovered: %u nodes, %u sessions",
                 (unsigned)g_seed_total, (unsigned)g_sessions);
    return 0;
}

/* Everything the journal holds, gone, with the index rebuilt to say so.
 *
 * The truncation is the same one a torn record gets, taken to the front: a reset
 * has to leave the volume in the shape a clean boot expects, which is no bytes
 * past the tail and no index entry that points into them. Rebuilding through
 * `knot_log_init` rather than clearing the counters here is what keeps that true,
 * because the fields it would have to clear are the fields it already clears. */
int knot_log_reset(void)
{
    if (!g_flash)
        return -1;

    if (knot_store_truncate(g_flash, 0) != 0)
        return -1;

    return knot_log_init(g_flash);
}

static void index_turn(long off, uint16_t len)
{
    /* A full ring is about to drop its oldest slot; if a summary had already
     * taken that turn over, the count of covered turns has to follow it out. A
     * slot dropped while it was still its own turn is a hole in the window: the
     * budget still has room, and the turn that should have filled it is no
     * longer reachable. That is a size mistake rather than a state of the
     * conversation, so it is said out loud once per occurrence instead of
     * leaving a window that looks merely short. */
    if (g_count == KNOT_WINDOW_TURNS) {
        if (g_covered > 0)
            g_covered--;
        else
            knot_log(KNOT_LOG_WARN, "journal: window index full at %u turns; oldest dropped",
                     (unsigned)KNOT_WINDOW_TURNS);
    }

    g_off[g_head] = off;
    g_len[g_head] = len;
    g_head = (uint16_t)((g_head + 1) % KNOT_WINDOW_TURNS);
    if (g_count < KNOT_WINDOW_TURNS)
        g_count++;
}

/* Whether the last record was refused. A refusal is answered-to and not kept,
 * so it is a fact about durability and it must not be silent - but it is not
 * permanent either: the volume says why, and a record that fails for a reason
 * that later clears must not leave a board insisting it has stopped remembering.
 * The flag therefore follows the last append rather than latching on the first
 * failure, and the line is printed when it changes. */
static bool g_refused;

static long append_record(uint32_t type, const char *bytes, size_t len)
{
    long tail = knot_store_tail(g_flash);
    long off = knot_store_append(g_flash, type, bytes, len);

    if (off < 0) {
        if (!g_refused) {
            uint32_t used = 0, total = 0;

            g_refused = true;
            knot_store_stats(g_flash, &used, &total);
            knot_log(KNOT_LOG_ERROR,
                     "journal: refused a record at %u of %u bytes; "
                     "turns are answered and not kept",
                     (unsigned)used, (unsigned)total);
        }
        return -1;
    }

    g_refused = false;

    /* A page holding the tail before this append now describes bytes that have
     * moved; drop it rather than serve a torn view of the record. */
    knot_page_invalidate(g_flash, tail);
    return off;
}

/* The batch is written from the front of its own buffer, so the header can be
 * filled in at the moment the record goes out rather than carried alongside. */
static void flush_index(void)
{
    long off;

    if (g_batch_n == 0)
        return;

    put32(g_batch, (uint32_t)g_idx_off);
    g_batch[4] = (char)g_batch_n;

    off = append_record(REC_INDEX, g_batch, KNOT_INDEX_HEADER + g_batch_len);
    if (off >= 0)
        g_idx_off = off;

    g_batch_len = 0;
    g_batch_n = 0;
}

/* The words of a turn, read back off the volume. Used by the boot pass that
 * indexes the turns a reboot left out: the record already holds them, so a turn
 * noticed this way is indexed exactly as it would have been the moment it was
 * said. */
static void cover_turn(long off, uint16_t len)
{
    static char buf[TURN_HEADER_WIRE + KNOT_Q_MAX + KNOT_A_MAX];
    uint32_t type = 0;

    if (len < TURN_HEADER || len > sizeof buf)
        return;
    if (knot_store_record(g_flash, off, &type, buf, len) != (long)len)
        return;

    /* The record's type says which header it has; its length cannot, because an
     * old turn with enough text is also longer than the newer header. */
    if (type != REC_TURN && type != REC_TURN_WIRE)
        return;

    uint16_t head = type == REC_TURN_WIRE ? TURN_HEADER_WIRE : TURN_HEADER;
    uint16_t qn = get16(buf + 4);

    if (qn > len - head)
        return;

    note_index(off, len, buf + head, qn, buf + head + qn,
               (uint16_t)(len - head - qn));
}

/* The prose of a node, read back the same way. A node is the only thing a
 * closed session leaves behind, so a node the chain never reached took the whole
 * session with it - and the seal is written after the session's own index
 * records were dropped, which is the moment it is most likely to be missed. */
static void cover_node(long off, uint16_t len, uint16_t head)
{
    static char buf[KNOT_SUMMARY_MAX];
    uint16_t text = (uint16_t)(len - head);

    if (len <= head || text > sizeof buf)
        return;
    if (knot_store_read(g_flash, off + head, buf, text) != (long)text)
        return;

    note_node_index(off, len, buf, text);
}

/* A record is in the chain only once a batch of six has been written, and that
 * batch lives in RAM. A reboot - or any death between two batches - therefore
 * leaves the last few records in the journal and out of the chain, and a lookup
 * asked for what was just said answers "nothing under those words". They are
 * still on the volume, so the boot that adopts it reads them back and indexes
 * them, which is what makes a fact said a minute before the power went findable
 * afterwards. */
static void cover_index(void)
{
    for (uint8_t i = 0; i < g_cover_n; i++) {
        if (g_cover[i].kind == COVER_NODE)
            cover_node(g_cover[i].off, g_cover[i].len, g_cover[i].head);
        else
            cover_turn(g_cover[i].off, g_cover[i].len);
    }

    flush_index();

    if (g_cover_lost > 0) {
        knot_log(KNOT_LOG_WARN,
                 "index: %u record(s) found without one; the chain is torn",
                 (unsigned)g_cover_lost);
    }

    g_cover_n = 0;
    g_cover_lost = 0;
}

/* One entry: where the record is, how long it is, and the words it carries. The
 * batch is a fixed record, so an entry that would not fit flushes what is
 * already there and starts the next record with this one. */
static void note_entry(long off, uint16_t len, const knot_tok_t *toks, uint16_t n)
{
    if (n == 0)
        return;
    if (g_batch_n == KNOT_INDEX_BATCH)
        flush_index();

    char *e = g_batch + KNOT_INDEX_HEADER + g_batch_len;

    put32(e, (uint32_t)off);
    put16(e + 4, len);
    e[6] = (char)n;

    for (uint16_t i = 0; i < n; i++) {
        put32(e + KNOT_INDEX_TURN + (size_t)i * KNOT_INDEX_ENTRY, toks[i].hash);
        put16(e + KNOT_INDEX_TURN + (size_t)i * KNOT_INDEX_ENTRY + 4, toks[i].len);
    }

    g_batch_len = (uint16_t)(g_batch_len + KNOT_INDEX_TURN + (size_t)n * KNOT_INDEX_ENTRY);
    g_batch_n++;
}

/* The words of a turn, collected behind it. A turn nobody could tokenise leaves
 * no entry: an empty one would still move the chain along and buy nothing. */
static void note_index(long turn_off, uint16_t turn_len, const char *q,
                       uint16_t qn, const char *a, uint16_t an)
{
    knot_tok_t toks[KNOT_TOKENS_MAX];
    uint16_t n = knot_mem_turn(q, qn, a, an, toks, KNOT_TOKENS_MAX);

    note_entry(turn_off, turn_len, toks, n);
}

/* A node's own words, collected behind it. This is what makes a memory the
 * prompt no longer carries findable: without it a word only a summary ever used
 * is a word no question can reach, and the summary stops being evidence the
 * moment it leaves the view.
 *
 * It spends a node's budget rather than a turn's, and it goes out in a record of
 * its own: the batch holds turns, and a summary is not one. The scratch is
 * static because the tokens are the widest thing on this path and the loop's
 * stack is the smaller purse. */
static void note_node_index(long off, uint16_t len, const char *text,
                            uint16_t text_len)
{
    static knot_tok_t toks[KNOT_TOK_NODE_MAX];
    uint16_t n = knot_mem_tokens(text, text_len, toks, KNOT_TOK_NODE_MAX);

    flush_index();
    note_entry(off, len, toks, n);
    flush_index();
}

int knot_log_append(const char *q, uint16_t qn, const char *a, uint16_t an)
{
    static char payload[TURN_HEADER_WIRE + KNOT_Q_MAX + KNOT_A_MAX];
    uint32_t len = TURN_HEADER_WIRE + qn + an;
    uint32_t wire = (uint32_t)knot_escape_len(q, qn) +
                    (uint32_t)knot_escape_len(a, an);
    int64_t now = 0;

    if (!g_flash)
        return -1;
    if (len > sizeof payload || wire > 0xFFFFu)
        return -1;

    /* Zero when the clock has no fix: a turn said on a board that has not reached
     * an NTP server is still a turn, and inventing a date for it would be the one
     * thing worse than not having one. */
    if (!knot_time_epoch(&now) || now <= 0)
        now = 0;

    put32(payload, (uint32_t)now);
    put16(payload + 4, qn);
    put16(payload + TURN_WIRE_OFF, (uint16_t)wire);
    memcpy(payload + TURN_HEADER_WIRE, q, qn);
    memcpy(payload + TURN_HEADER_WIRE + qn, a, an);

    long off = append_record(REC_TURN_WIRE, payload, len);

    if (off < 0)
        return -1;

    index_turn(off, (uint16_t)len);
    note_index(off, (uint16_t)len, payload + TURN_HEADER_WIRE, qn,
               payload + TURN_HEADER_WIRE + qn, an);
    return 0;
}

/* Opening names the session and takes the window back to empty. Called at boot
 * and after every close, so the window a question is answered in always belongs
 * to exactly one session. */
int knot_log_open_session(uint32_t epoch)
{
    char head[OPEN_HEADER];

    if (!g_flash)
        return -1;

    put32(head, epoch);

    long payload = append_record(REC_OPEN, head, sizeof head);

    if (payload < 0)
        return -1;

    g_sess_start = payload - (long)KNOT_REC_HDR;
    begin_session(epoch);
    return 0;
}

/* Drop a closed session's turns from internal flash while keeping the chain.
 * Only a seal that names a file may be released: that name is the record of a
 * band the volume accepted, and without it the slice on flash is the only copy
 * of those turns. A seal with nowhere to point keeps everything - the prompt
 * loses the turns to the window either way, and a transcript nobody can read
 * beats a transcript nobody kept.
 *
 * The session is compacted rather than truncated whole. A session may have
 * written fold nodes before it sealed - one per window it folded - and those
 * nodes are the only names their band files have. Truncating at the open record
 * would drop them and leave their bands unreachable; so the kept frames (the
 * fold nodes and the seal) are moved to the front of the slice and the turns
 * and index records they came with are left behind. The node's `from`/`to` are
 * zeroed as it moves: they named a band whose turns this release is taking
 * away, and a stale range would make a later turn look as if an old node
 * already carried it. The band file is what the node still points at, and the
 * name in the node is what makes it readable. */
int knot_log_release_closed_session(void)
{
    char frame[CLOSED_FRAME_MAX];
    uint32_t type = 0;
    uint32_t len = 0;
    uint32_t crc = 0;

    if (!g_flash || g_sess_start < 0 || g_closed_frame_off < 0 ||
        g_closed_frame_bytes == 0 ||
        g_closed_frame_bytes > CLOSED_FRAME_MAX)
        return -1;

    if (knot_store_read(g_flash, g_closed_frame_off, frame,
                        g_closed_frame_bytes) != (long)g_closed_frame_bytes)
        return -1;

    knot_rec_unpack((const uint8_t *)frame, &type, &len, &crc);
    if (type != REC_SEAL_PATHED)
        return -1;
    if (KNOT_REC_HDR + len != g_closed_frame_bytes)
        return -1;

    long read = g_sess_start;
    long write = g_sess_start;
    long end = knot_store_tail(g_flash);
    bool kept_seal = false;

    while (read + (long)KNOT_REC_HDR <= end) {
        uint8_t head[KNOT_REC_HDR];
        uint32_t kind = 0;
        uint32_t bytes = 0;
        uint32_t sum = 0;

        if (knot_store_read(g_flash, read, (char *)head, sizeof head) !=
            (long)sizeof head)
            return -1;

        knot_rec_unpack(head, &kind, &bytes, &sum);

        if ((long)bytes > (long)sizeof frame - (long)KNOT_REC_HDR)
            return -1;
        if (read + (long)KNOT_REC_HDR + (long)bytes > end)
            return -1;

        if (kind == REC_SEED || kind == REC_SEAL ||
            kind == REC_SEED_PATHED || kind == REC_SEAL_PATHED) {
            if (bytes < SEED_HEADER)
                return -1;
            if (knot_store_read(g_flash, read + (long)KNOT_REC_HDR,
                                frame + KNOT_REC_HDR, bytes) != (long)bytes)
                return -1;

            put32(frame + KNOT_REC_HDR + SEED_FROM, 0);
            put32(frame + KNOT_REC_HDR + SEED_TO, 0);

            uint32_t moved = knot_crc32_update(0, frame + KNOT_REC_HDR, bytes);

            knot_rec_pack((uint8_t *)frame, kind, bytes, moved);

            if (knot_store_write(g_flash, write, frame,
                                 KNOT_REC_HDR + (size_t)bytes) !=
                (long)(KNOT_REC_HDR + bytes))
                return -1;

            write += (long)KNOT_REC_HDR + (long)bytes;

            if (kind == REC_SEAL || kind == REC_SEAL_PATHED)
                kept_seal = true;
        }

        read += (long)KNOT_REC_HDR + (long)bytes;
    }

    if (!kept_seal || knot_store_truncate(g_flash, write) != 0)
        return -1;

    g_closed_frame_off = -1;
    g_closed_frame_bytes = 0;
    g_sess_start = -1;

    /* The index records for this session were dropped with the turns, and the
     * kept nodes now stand after the last index record from before the session:
     * the boot that adopts the volume indexes what the chain does not reach, so
     * their prose is back in the chain before this returns. */
    return knot_log_init(g_flash);
}

/* One node goes out: its header, the name of the file its band was written to,
 * its text, its entry in the table, and its entry in the index behind it. `type`
 * is REC_SEED for a summary and REC_SEAL for a seal; the two differ only in what
 * a reader does with the window after them.
 *
 * `wanted` is the length the condenser tried to write. What the cap took is kept
 * as a number rather than left in a log line, because a memory that is full is
 * the one fact that tells a reader the question is worth asking of the index. */
static long write_node(uint32_t type, const char *text, uint16_t len,
                       uint32_t from, uint32_t to,
                       uint16_t wanted, const char *name)
{
    static char payload[SEED_NAME + SEED_NAME_MAX + KNOT_SUMMARY_MAX];
    size_t named = 0;
    size_t head = SEED_HEADER;

    if (name && name[0]) {
        named = strlen(name);
        if (named > SEED_NAME_MAX)
            named = SEED_NAME_MAX;
        /* The node type follows the name: a node that has a file to point at
         * carries one, and a node without a file stays the shape it always was. */
        type = type == REC_SEAL ? REC_SEAL_PATHED : REC_SEED_PATHED;
        head = SEED_NAME + 1u + named;
    }

    put32(payload + SEED_FROM, from);
    put32(payload + SEED_TO, to);
    put32(payload + SEED_EPOCH, g_epoch);
    put16(payload + SEED_LEN, len);

    if (named > 0) {
        payload[SEED_NAME] = (char)named;
        memcpy(payload + SEED_NAME + 1u, name, named);
    }
    memcpy(payload + head, text, len);

    long off = append_record(type, payload, head + len);

    if (off < 0)
        return -1;

    note_seed(off, (uint16_t)(head + len), (uint16_t)head, g_epoch, from, to);
    g_seed_dropped = wanted > len ? (uint16_t)(wanted - len) : 0;
    note_node_index(off, (uint16_t)(head + len), text, len);

    if (type == REC_SEAL || type == REC_SEAL_PATHED) {
        g_closed_frame_off = off - (long)KNOT_REC_HDR;
        g_closed_frame_bytes = KNOT_REC_HDR + head + len;
    }

    return off;
}

/* Seals the session with the text the next one starts from. The band ends here:
 * after this record the window is empty, and the node that holds the band is
 * what the next session is handed. */
int knot_log_close_session(const char *resume, uint16_t len,
                           uint32_t from, uint32_t to, uint16_t wanted,
                           const char *file)
{
    /* Both ends of the width are the boundary's business, not the caller's. A
     * seal empties the window it summarised, so a resume of nothing would throw
     * those turns away and leave nothing in their place; that is the one length
     * this record cannot carry. */
    if (!g_flash || !resume || len == 0 || len > KNOT_SUMMARY_MAX)
        return -1;

    /* A seal takes the window away, so everything the band held is written down
     * before it: after this, the index is the only way back to those turns. */
    flush_index();

    if (write_node(REC_SEAL, resume, len, from, to, wanted, file) < 0)
        return -1;

    g_sessions++;
    begin_session(0);
    return 0;
}

uint32_t knot_log_epoch(void)
{
    return g_epoch;
}

/* ---- the transcript a sealed band is kept as ---- */

/* One turn is handed out as the pieces it is made of - a date, the question, a
 * newline, the answer, a blank line - because every piece already exists on the
 * journal and copying them together first cost a buffer as wide as the widest
 * turn. The file gets the same bytes in the same order, and the band walk holds
 * six bytes of state per turn instead of four kilobytes of scratch. */
typedef enum {
    PIECE_NONE = 0,
    PIECE_DATE,
    PIECE_QUESTION,
    PIECE_QUESTION_END,
    PIECE_ANSWER,
    PIECE_ANSWER_END
} piece_t;

typedef struct {
    uint16_t oldest;  /* journal index of the band's oldest turn */
    uint16_t turns;   /* how many turns the file covers */
    uint16_t at;      /* how many are already handed out */
    long     next;    /* ranged walk: the payload offset of the next record */
    long     end;     /* ranged walk: one past the session's last byte */
    uint32_t seen;    /* ranged walk: turns staged, for the archive's header */
    bool     ranged;  /* true: walk the journal, false: walk the window */
    long     text;    /* journal offset of the turn's question */
    uint16_t qn;      /* how long that question is */
    uint16_t an;      /* and the answer behind it */
    uint16_t gone;    /* bytes of the piece in hand already handed out */
    uint8_t  piece;   /* piece_t */
    uint8_t  date_len;
    char     date[16]; /* `[YYYY-MM-DD] `, which is thirteen bytes of pool */
} transcript_t;

/* Points `t` at one turn payload, or leaves it with nothing to hand out when the
 * record does not read as a turn. Both callers start here: the window's walk
 * names a turn by rank, and the archive's names it by the offset the journal
 * kept. */
static void stage_from(transcript_t *t, long off, uint16_t head, uint16_t rec,
                       uint32_t epoch)
{
    t->piece = PIECE_NONE;
    t->gone = 0;
    t->date_len = 0;

    if (rec <= head || head < TURN_HEADER || head > TURN_HEADER_WIRE)
        return;

    char hdr[TURN_HEADER_WIRE];

    if (knot_log_read(off, hdr, head) != (long)head)
        return;

    /* The question length is at offset 4 in both headers: epoch, then qlen,
     * then (in the newer shape) the escaped width. */
    uint16_t qn = (uint16_t)((uint8_t)hdr[4] | ((uint8_t)hdr[5] << 8));

    if ((uint32_t)qn + head > rec || qn > KNOT_Q_MAX)
        return;

    t->text = off + head;
    t->qn = qn;
    t->an = (uint16_t)(rec - head - qn);

    if (epoch != 0) {
        char day[11];

        knot_time_date((int64_t)epoch, knot_local_offset(), day, sizeof day);

        int n = snprintf(t->date, sizeof t->date, "[%s] ", day);

        t->date_len = n > 0 && (size_t)n < sizeof t->date ? (uint8_t)n : 0;
    }

    t->piece = t->date_len > 0 ? PIECE_DATE : PIECE_QUESTION;
}

/* Points `t` at the turn `ordinal` ranks, or leaves it with nothing to hand out
 * when the record cannot be read: a band is written from what the journal still
 * holds, and a turn that is gone is not a turn to invent. */
static void stage_turn(transcript_t *t, uint16_t ordinal)
{
    long off = 0;
    uint16_t rec = 0;

    t->piece = PIECE_NONE;

    if (knot_log_turn(ordinal, &off, &rec) != 0)
        return;

    uint32_t epoch = 0;
    uint16_t head = knot_log_turn_head(off, rec, &epoch);

    if (head == 0)
        return;

    stage_from(t, off, head, rec, epoch);
}

/* The archive's side of the same walk: the next turn on the journal between
 * `next` and `end`, skipping the records that are not turns. The offset moves
 * past every record it reads, so a record that will not parse costs the walk one
 * step rather than the rest of the session. */
static bool stage_next_turn(transcript_t *t)
{
    while (t->next + (long)KNOT_REC_HDR <= t->end) {
        uint32_t type = 0;
        long len = knot_store_record(g_flash, t->next, &type, NULL, 0);

        if (len < 0)
            return false;

        long at = t->next;

        /* The payload has to end inside the slice; the next header may not. A
         * record whose next payload starts past the tail is simply the last
         * one, and the loop condition is what stops the walk there. */
        if (len > t->end - at)
            return false;

        t->next = at + len + (long)KNOT_REC_HDR;

        if (type != REC_TURN && type != REC_TURN_WIRE)
            continue;
        if (len > (long)(TURN_HEADER_WIRE + KNOT_Q_MAX + KNOT_A_MAX))
            continue;

        char epoch_bytes[4];

        if (knot_log_read(at, epoch_bytes, sizeof epoch_bytes) !=
            (long)sizeof epoch_bytes)
            continue;

        uint16_t head = type == REC_TURN_WIRE ? TURN_HEADER_WIRE : TURN_HEADER;

        stage_from(t, at, head, (uint16_t)len, get32(epoch_bytes));

        if (t->piece != PIECE_NONE) {
            t->seen++;
            return true;
        }
    }

    return false;
}

/* The piece in hand, as bytes: either what the journal holds or a literal that
 * separates the pieces. Answers how many of them went into `out`. */
static size_t piece_take(transcript_t *t, char *out, size_t cap)
{
    size_t left;
    size_t take;

    switch (t->piece) {
    case PIECE_DATE:
        left = (size_t)(t->date_len - t->gone);
        take = left < cap ? left : cap;
        memcpy(out, t->date + t->gone, take);
        break;
    case PIECE_QUESTION:
    case PIECE_ANSWER: {
        long at = t->piece == PIECE_QUESTION ? t->text
                                             : t->text + t->qn;
        size_t width = t->piece == PIECE_QUESTION ? t->qn : t->an;

        left = width - t->gone;
        take = left < cap ? left : cap;
        if (take == 0)
            return 0;

        long got = knot_log_read(at + t->gone, out, take);

        if (got <= 0)
            return 0;
        take = (size_t)got;
        break;
    }
    case PIECE_QUESTION_END:
        out[0] = '\n';
        t->gone++;
        return 1;
    default:   /* PIECE_ANSWER_END: the blank line that separates two turns */
        take = cap < 2 ? cap : 2;
        memset(out, '\n', take);
        break;
    }

    t->gone = (uint16_t)(t->gone + take);
    return take;
}

/* Whether the piece in hand is spent, and what follows it. */
static void piece_next(transcript_t *t)
{
    switch (t->piece) {
    case PIECE_DATE:
        t->piece = PIECE_QUESTION;
        t->gone = 0;
        break;
    case PIECE_QUESTION:
        t->piece = PIECE_QUESTION_END;
        t->gone = 0;
        break;
    case PIECE_QUESTION_END:
        t->piece = PIECE_ANSWER;
        t->gone = 0;
        break;
    case PIECE_ANSWER:
        t->piece = PIECE_ANSWER_END;
        t->gone = 0;
        break;
    default:
        t->piece = PIECE_NONE;
        break;
    }
}

static size_t transcript_fill(void *user, char *out, size_t cap)
{
    transcript_t *t = user;
    size_t used = 0;

    while (used < cap) {
        if (t->piece == PIECE_NONE) {
            if (t->ranged) {
                if (!stage_next_turn(t))
                    break;
                continue;
            }
            if (t->at >= t->turns)
                break;
            /* The journal counts from the newest turn backwards, so a band read
             * in the order it was lived walks down from its oldest index. */
            stage_turn(t, (uint16_t)(t->oldest - t->at));
            t->at++;
            continue;
        }

        /* How wide the piece is, so a piece that ends inside this window is not
         * mistaken for one that ended at it. */
        size_t width = t->piece == PIECE_DATE ? t->date_len
                     : t->piece == PIECE_QUESTION ? t->qn
                     : t->piece == PIECE_ANSWER ? t->an
                     : t->piece == PIECE_QUESTION_END ? 1u : 2u;

        if (t->gone >= width) {
            piece_next(t);
            continue;
        }

        size_t took = piece_take(t, out + used, cap - used);

        if (took == 0)
            break;          /* the journal refused: the band ends here */
        used += took;
    }

    return used;
}

/* ---- the archive the card keeps ---- */

/* A sealed session, as text: what was said, the resume the next session starts
 * from, and a header that says which session it is and how to check it. The
 * journal slice is not copied. Its record format is the board's own, and a card
 * that needs this board's reader is not an archive a person can take away; so
 * the turns are rendered through the same walk a band is written by, and the
 * card gets bytes any reader can open.
 *
 * Three files, each written under a `.tmp` name and renamed: a file at its real
 * name is a file the medium committed. The directory is the transaction's
 * identity, and its name is the session's epoch - or the epoch and a suffix when
 * a board that never found a clock has already used it, because an archive that
 * overwrites the one before it is not an archive. */
typedef struct {
    transcript_t t;
    uint32_t crc;
} archive_t;

static size_t archive_fill(void *user, char *out, size_t cap)
{
    archive_t *a = user;
    size_t n = transcript_fill(&a->t, out, cap);

    if (n)
        a->crc = knot_crc32_update(a->crc, out, n);
    return n;
}

/* `session/<epoch>`, or the first suffix that is free. A board that never found
 * a time server names every session 0; the suffix is what keeps them apart. */
static bool archive_dir(uint32_t epoch, char *out, size_t cap)
{
    for (unsigned seq = 1; seq <= 999; seq++) {
        int n = seq == 1
                    ? snprintf(out, cap, "session/%lu", (unsigned long)epoch)
                    : snprintf(out, cap, "session/%lu-%u", (unsigned long)epoch, seq);

        if (n <= 0 || (size_t)n >= cap)
            return false;
        if (!knot_file_exists(out))
            return true;
    }

    knot_log(KNOT_LOG_WARN, "session: no free archive name under session/");
    return false;
}

/* One of the archive's files: written beside itself, committed, renamed. */
static bool archive_file(const char *dir, const char *name, const char *bytes,
                         size_t len)
{
    char path[96], tmp[96];

    if (snprintf(path, sizeof path, "%s/%s", dir, name) >= (int)sizeof path)
        return false;
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp)
        return false;

    const bool wrote = knot_file_write(tmp, bytes, len) == (long)len &&
                       knot_file_committed(tmp) == (long)len &&
                       knot_file_rename(tmp, path) == 0;

    if (!wrote)
        (void)knot_file_remove(tmp);
    return wrote;
}

/* Remove what one archive directory holds, then the directory. The names are
 * the ones this writer makes, plus the one shape an older build left; an
 * unknown name is left behind and the removal says it could not finish, which
 * is the honest answer to "forget this" when it cannot. */
static bool archive_erase(const char *dir)
{
    static const char *const FILES[] = {
        "transcript.txt", "summary.txt", "meta.txt",
        "transcript.tmp", "summary.tmp", "meta.tmp",
        "journal.bin",      /* what a build before this one wrote */
    };
    char path[96];
    bool gone = true;

    for (size_t i = 0; i < sizeof FILES / sizeof FILES[0]; i++) {
        if (snprintf(path, sizeof path, "%s/%s", dir, FILES[i]) >= (int)sizeof path) {
            gone = false;
            continue;
        }
        if (!knot_file_remove(path))
            gone = false;
    }

    return knot_file_remove(dir) && gone;
}

int knot_log_archive_session(uint32_t epoch, const char *resume, uint16_t len)
{
    char dir[32], path[96], tmp[96];
    archive_t a;
    long end;
    long bytes;
    int64_t now = 0;
    uint32_t sealed = 0;

    /* The card is where a session goes when a person takes it away; the band on
     * flash is what the board remembers. A board with no card is smaller, not
     * broken: nothing is written and the seal is unaffected. */
    if (!knot_sd_ready())
        return 0;

    if (!g_flash || g_sess_start < 0 || !resume || len == 0)
        return -1;

    end = knot_store_tail(g_flash);
    if (end <= g_sess_start + (long)KNOT_REC_HDR)
        return 0;               /* an open record and nothing after it */

    if (!archive_dir(epoch, dir, sizeof dir))
        return -1;

    if (!knot_file_mkdir("session") || !knot_file_mkdir(dir)) {
        knot_log(KNOT_LOG_WARN, "session: cannot make %s", dir);
        return -1;
    }

    memset(&a, 0, sizeof a);
    a.t.ranged = true;
    a.t.next = g_sess_start + (long)KNOT_REC_HDR;
    a.t.end = end;

    if (snprintf(path, sizeof path, "%s/transcript.txt", dir) >= (int)sizeof path ||
        snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) {
        (void)knot_file_remove(dir);
        return -1;
    }

    /* The transcript is the one file large enough to stream: the card and the
     * panel share a bus, and a chunk at a time keeps the picture alive while a
     * long session is written. */
    bytes = knot_file_write_stream(tmp, archive_fill, &a);

    if (a.t.seen == 0 && bytes == 0) {
        /* A session that sealed without a turn has nothing to take away. */
        (void)knot_file_remove(tmp);
        (void)knot_file_remove(dir);
        return 0;
    }

    if (bytes <= 0 || knot_file_committed(tmp) != bytes ||
        knot_file_rename(tmp, path) != 0) {
        (void)knot_file_remove(tmp);
        (void)knot_file_remove(dir);
        knot_log(KNOT_LOG_WARN, "session: transcript not archived to %s", dir);
        return -1;
    }

    if (!archive_file(dir, "summary.txt", resume, len))
        knot_log(KNOT_LOG_WARN, "session: %s has no summary", dir);

    if (knot_time_epoch(&now) && now > 0)
        sealed = (uint32_t)(now & 0xFFFFFFFF);

    {
        char meta[128];
        int n = snprintf(meta, sizeof meta,
                         "format 1\n"
                         "epoch %lu\n"
                         "sealed %lu\n"
                         "turns %lu\n"
                         "bytes %ld\n"
                         "crc 0x%08lx\n",
                         (unsigned long)epoch, (unsigned long)sealed,
                         (unsigned long)a.t.seen, bytes,
                         (unsigned long)a.crc);

        if (n <= 0 || (size_t)n >= sizeof meta ||
            !archive_file(dir, "meta.txt", meta, (size_t)n))
            knot_log(KNOT_LOG_WARN, "session: %s has no meta", dir);
    }

    knot_log(KNOT_LOG_INFO, "session: archived %ld B, %lu turns to %s",
             bytes, (unsigned long)a.t.seen, dir);
    return 0;
}

/* Visit collects the names first: both filesystems lose their place in a
 * directory whose entries are removed under the walk. */
typedef struct {
    char names[8][24];
    unsigned n;
    bool bad;       /* a name the walk could not hold; the wipe must not guess */
} archive_visit_t;

static bool archive_visit(const char *name, void *user)
{
    archive_visit_t *v = user;

    /* A name that does not fit the collector is not truncated: a shortened name
     * would name something else, the removal would answer "gone", and the wipe
     * would walk the same entry for ever. */
    if (strlen(name) >= sizeof v->names[0]) {
        v->bad = true;
        return true;
    }

    if (v->n < sizeof v->names / sizeof v->names[0])
        snprintf(v->names[v->n++], sizeof v->names[0], "%s", name);
    return true;
}

static bool band_visit(const char *name, void *user)
{
    archive_visit_t *v = user;

    if (strncmp(name, "band-", 5) != 0)
        return true;
    if (strlen(name) >= sizeof v->names[0]) {
        v->bad = true;
        return true;
    }
    if (v->n < sizeof v->names / sizeof v->names[0])
        snprintf(v->names[v->n++], sizeof v->names[0], "%s", name);
    return true;
}

/* A wipe walks its folder at most this many times before it calls the medium
 * broken. The count is a ceiling on a misbehaving walk, not on a card's
 * capacity: each pass takes up to eight names, and the ceiling is far past any
 * folder a conversation makes. */
#define CLEAR_PASSES 4096u

/* The bands are the memory's own transcripts - `memory/band-NNNN.txt` - and a
 * wipe takes them with the journal. A release does not, because a band is the
 * only verbatim copy of the turns it covers; a wipe is the one caller that has
 * decided the conversation is not to be kept at all. Only band names go: the
 * folder is the memory's, and a name the memory did not write is not this
 * function's to delete.
 *
 * An emptied folder also clears the name cache: the names run densely from one,
 * and that is what makes `band_high` a binary search rather than a walk. */
int knot_log_bands_clear(void)
{
    if (!knot_file_exists("memory")) {
        g_band_high_read = false;
        g_band_next = 0;
        return 0;
    }

    for (unsigned pass = 0; pass < CLEAR_PASSES; pass++) {
        archive_visit_t v;

        memset(&v, 0, sizeof v);

        if (knot_file_each("memory", band_visit, &v) < 0)
            return -1;

        if (v.bad) {
            knot_log(KNOT_LOG_WARN, "memory: a band name is too long to take");
            return -1;
        }

        if (v.n == 0) {
            g_band_high_read = false;
            g_band_next = 0;
            return 0;
        }

        for (unsigned i = 0; i < v.n; i++) {
            char path[64];

            snprintf(path, sizeof path, "memory/%s", v.names[i]);

            if (!knot_file_remove(path))
                return -1;
        }
    }

    knot_log(KNOT_LOG_WARN, "memory: the band folder would not empty");
    return -1;
}

/* `wipe memory` reaches the card too. The journal is what the board answers
 * from, and every archive is a copy of a journal that no longer exists; a
 * person who asks the board to forget should not have to know which medium
 * kept which half. */
int knot_log_archive_clear(void)
{
    if (!knot_sd_ready() || !knot_file_exists("session"))
        return 0;

    for (unsigned pass = 0; pass < CLEAR_PASSES; pass++) {
        archive_visit_t v;

        memset(&v, 0, sizeof v);

        if (knot_file_each("session", archive_visit, &v) < 0)
            return -1;
        if (v.bad) {
            knot_log(KNOT_LOG_WARN, "session: a name under session/ is too long to take");
            return -1;
        }
        if (v.n == 0)
            return 0;

        for (unsigned i = 0; i < v.n; i++) {
            char dir[40];

            snprintf(dir, sizeof dir, "session/%s", v.names[i]);

            if (!archive_erase(dir)) {
                knot_log(KNOT_LOG_WARN, "session: %s would not go", dir);
                return -1;
            }
        }
    }

    knot_log(KNOT_LOG_WARN, "session: the archive folder would not empty");
    return -1;
}

/* The highest band number on the volume, or 0 when the folder holds none. The
 * names run without gaps - a name is only written where it was free - so
 * "taken" and "before the end" are the same answer, and halving the range finds
 * the end in about ten asks instead of walking the whole folder. */
static uint32_t band_high(void)
{
    if (g_band_high_read)
        return g_band_high;

    g_band_high_read = true;

    uint32_t lo = 1;
    uint32_t hi = BAND_NAMES_MAX;
    uint32_t found = 0;

    while (lo <= hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        char path[32];

        snprintf(path, sizeof path, "memory/band-%04u.txt", (unsigned)mid);

        if (knot_file_exists(path)) {
            found = mid;
            lo = mid + 1u;
        } else {
            hi = mid - 1u;
        }
    }

    g_band_high = found;
    return found;
}

/* The name the next band gets on flash. It counts nodes rather than seconds,
 * so a board whose clock never found an NTP server still names its files, and
 * two bands written inside the same second still get two names.
 *
 * The folder is part of the name because the name is what the node carries into
 * the prompt, and the model reads it with `fs`: a bare file name would resolve
 * to the volume's root, where no band is written. `memory/` is also the one
 * folder `fs` refuses to write or delete, so a tidy-up cannot erase a band.
 *
 * The count is where naming starts, not what the name must be. Nodes are the
 * board's memory and bands are the transcripts they point at, but the two are
 * not one lifetime: a wiped journal leaves every band behind, a node whose band
 * write was refused names none, and an older build's release could drop a node
 * while keeping its file. So the folder can run ahead of the count, a taken
 * name is skipped, and the only names ever written are the ones nothing points
 * at.
 *
 * The start is the highest number the folder holds. A name probe costs the width
 * of the folder, because LittleFS answers one by walking its directory, so
 * probing the gap one number at a time is quadratic in the band count - and a
 * folder wide enough to reach the search's own limit stops naming bands at all,
 * which stops the release that keeps the journal small. The names are dense from
 * one, because a name is only written where it was free, so the highest of them
 * is also the count and is found by halving the range. */
size_t knot_log_band_name(char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;

    uint32_t from = (uint32_t)g_seed_total + 1u;
    uint32_t high = band_high();

    if (high + 1u > from)
        from = high + 1u;
    if (g_band_next > from)
        from = g_band_next;

    for (uint32_t taken = 0; taken < BAND_NAMES_MAX; taken++) {
        uint32_t seq = from + taken;
        int n = snprintf(out, cap, "memory/band-%04u.txt", (unsigned)seq);

        if (n <= 0 || (size_t)n >= cap) {
            out[0] = '\0';
            return 0;
        }
        if (!knot_file_exists(out)) {
            g_band_next = seq + 1u;
            /* The folder is about to reach this number, so the count cached for
             * the reading is behind by one: the next ask re-reads it. */
            g_band_high_read = false;
            return (size_t)n;
        }
    }

    /* A folder holding this many bands is a volume somebody filled on purpose;
     * naming a new one would be choosing which old transcript to lose. */
    knot_log(KNOT_LOG_WARN, "journal: band names exhausted in memory/; the band is kept "
             "in the journal alone");
    out[0] = '\0';
    return 0;
}

/* How many bands the volume holds, for a reading rather than for a prompt. */
uint32_t knot_log_bands(void)
{
    return band_high();
}

/* Writes a band of the window to a file on flash and answers its length, or
 * -1 when the filesystem refused. `oldest` is the journal index of the
 * band's oldest turn and `count` is how many it covers: the file holds exactly
 * those turns, in the order they happened, because it is what a node points at
 * and a node is about one band. */
long knot_log_save_band(const char *name, uint16_t oldest, uint16_t count)
{
    if (!knot_store_open() || !name || !name[0] || count == 0)
        return -1;
    if ((uint32_t)oldest + 1u < count || oldest >= g_count)
        return -1;

    transcript_t t = { .oldest = oldest, .turns = count };
    long len = knot_file_write_stream(name, transcript_fill, &t);

    if (len < 0)
        knot_log(KNOT_LOG_WARN, "journal: band %s not saved: the volume refused it", name);
    return len;
}

/* `span` is how many turns of the open window this node takes over, and `from`
 * and `to` are where those turns live. The node carries only what this band
 * adds: the bands before it are still there, each with its own record. */
int knot_log_summary(const char *text, uint16_t len, uint16_t span,
                     uint32_t from, uint32_t to, uint16_t wanted,
                     const char *file)
{
    if (!g_flash || len > KNOT_SUMMARY_MAX || span == 0)
        return -1;

    if (write_node(REC_SEED, text, len, from, to, wanted, file) < 0)
        return -1;

    g_covered = (uint16_t)(g_covered + span > g_count ? g_count
                                                      : g_covered + span);
    return 0;
}

size_t knot_log_count(void)
{
    return g_count;
}

/* The turns the window still holds: everything written since the last fold, which
 * is also the stretch a fold may absorb. */
size_t knot_window_turns(void)
{
    return g_count > g_covered ? (size_t)(g_count - g_covered) : 0;
}

/* The same window's other end: what the folds have taken over. A window of few
 * turns is either a budget that is spent or an index that is full, and only the
 * second number tells them apart. */
size_t knot_window_covered(void)
{
    return g_covered;
}

/* 0 is the newest turn: the assembler walks back to find the window, then
 * forward to emit it, and neither direction touches the payload. */
int knot_log_turn(size_t from_newest, long *off, uint16_t *len)
{
    if (from_newest >= g_count)
        return -1;

    size_t idx = (g_head + KNOT_WINDOW_TURNS - 1 - from_newest) % KNOT_WINDOW_TURNS;

    if (off)
        *off = g_off[idx];
    if (len)
        *len = g_len[idx];
    return 0;
}

/* The journal is read through the page cache, which is the only place the layers
 * meet. */
long knot_log_read(long off, char *out, size_t cap)
{
    size_t n = 0;

    if (!g_flash)
        return -1;

    while (n < cap) {
        uint16_t avail = 0;
        const char *p = knot_page_fetch(g_flash, off + (long)n, &avail);

        if (!p || avail == 0)
            break;

        size_t take = (cap - n) < avail ? (cap - n) : avail;
        memcpy(out + n, p, take);
        n += take;
    }

    return n > 0 ? (long)n : -1;
}

/* The page nobody has written yet: handed out as it stands, so a lookup reads
 * the newest turns without a flush of its own. The chain pointer at its front is
 * stale until `flush_index` writes it, and the walk never looks at it. */
void knot_log_pending_index(knot_index_page_t *out)
{
    if (!out)
        return;

    out->bytes = g_batch;
    out->len = g_batch_n ? KNOT_INDEX_HEADER + g_batch_len : 0;
    out->turns = g_batch_n;
}

/* Nothing here rebuilds the chain: the newest record is where a lookup starts,
 * and every earlier one is named by the record in front of it. */
long knot_log_index_tail(void)
{
    return g_idx_off;
}

/* A read on this volume costs its latency, not its bytes: measured on this
 * board, a 140 B record and an 850 B record both take about twenty-five
 * milliseconds, and a volume read costs the same. Two things follow.
 *
 * The header is not read twice. `knot_store_record` needs its own call for the
 * header, because the length it wants is in there; reading the header inside the
 * call that brings the payload makes a walk of hundreds of records pay once per
 * record instead of twice.
 *
 * And a window over several records buys nothing. Index records are separated
 * by the turns they index - about 2.6 KB apart - so consecutive hops in the
 * chain never land in one 2 KB window: it was measured at 2,354 ms against
 * 1,457 ms for the same walk. The chain is a pointer walk over a volume that
 * charges per call, and the cost is paid per link no matter how the read is
 * shaped. That is why the walk is bounded by a clock as well as by `scan`; see
 * `knot_mem_lookup`.
 *
 * `buf` holds `KNOT_REC_HDR` bytes of header in front of the payload, which is
 * written at `buf + KNOT_REC_HDR`. Answers the payload length, or -1. */
long knot_log_read_record_whole(long off, char *buf, size_t cap)
{
    uint32_t type = 0, len = 0, crc = 0;
    long got;

    if (!g_flash || !buf || off < (long)KNOT_REC_HDR)
        return -1;

    /* The header sits immediately before the payload: records are appended one
     * after the other, so `off - KNOT_REC_HDR` is where this one begins. */
    got = knot_store_read(g_flash, off - (long)KNOT_REC_HDR, buf,
                          cap + KNOT_REC_HDR);

    if (got < (long)KNOT_REC_HDR)
        return -1;

    knot_rec_unpack((const uint8_t *)buf, &type, &len, &crc);

    return (long)(len < cap ? len : cap);
}

/* Where the journal stands: bytes written, capacity, and whether the last
 * record was refused. The last of the three is the one that changes a caller's
 * behaviour - a board that is refusing records still answers and no longer
 * remembers - and it is reachable from the cable so a long run can be told apart
 * from a short one without guessing at a file size. */
bool knot_log_stats(uint32_t *used, uint32_t *total, bool *refused)
{
    if (!g_flash || knot_store_stats(g_flash, used, total) != 0)
        return false;
    if (refused)
        *refused = g_refused;
    return true;
}

/* The same question for a node. Its payload does not begin with a turn's header,
 * so the reader asks the record's type and length rather than a shape only turns
 * have; `kind` is what the prompt needs to render it, and `epoch` what it needs
 * to date it.
 *
 * The name of the band's file sits after the header, so the bytes read have to
 * reach one past it: a buffer of the header alone would leave the length of that
 * name unread, and a pathed node would then be refused as the wrong length -
 * which is every node the moment a band can be written. */
bool knot_log_hit_at(long off, uint16_t len, knot_hit_t *hit)
{
    char head[SEED_NAME + 1u];
    uint32_t type = 0;
    long got = knot_store_record(g_flash, off, &type, head, sizeof head);

    if (!hit || got != (long)len)
        return false;

    hit->off = off;
    hit->len = len;

    if (type == REC_SEED || type == REC_SEAL || type == REC_SEED_PATHED ||
        type == REC_SEAL_PATHED) {
        uint16_t start = SEED_HEADER;

        if (type == REC_SEED_PATHED || type == REC_SEAL_PATHED) {
            uint8_t named = (uint8_t)head[SEED_NAME];

            if (named > SEED_NAME_MAX)
                return false;
            start = (uint16_t)(SEED_NAME + 1u + named);
        }
        if (got < (long)start || get16(head + SEED_LEN) + start != len)
            return false;
        hit->kind = KNOT_HIT_SEED;
        hit->head = start;
        hit->epoch = get32(head + SEED_EPOCH);
        return true;
    }

    if (type != REC_TURN && type != REC_TURN_WIRE)
        return false;

    /* A turn's clock is not in this header: `knot_log_turn_head` reads it, and
     * the caller that needs a date already asks for one. */
    hit->kind = KNOT_HIT_TURN;
    hit->head = 0;
    hit->epoch = 0;
    return true;
}

bool knot_log_is_seed(long off)
{
    for (uint8_t i = 0; i < g_seed_n; i++) {
        if (g_seed[i].off == off)
            return true;
    }

    return false;
}

/* The header of the turn at `off`, and the clock it was written at. Answers 0
 * when that offset is not a turn. `epoch` is 0 when the board's clock had no fix
 * when the turn was said, which is an absence rather than a date to guess at. */
uint16_t knot_log_turn_head(long off, uint16_t len, uint32_t *epoch)
{
    char head[TURN_HEADER_WIRE];
    uint32_t type = 0;

    if (epoch)
        *epoch = 0;

    long got = knot_store_record(g_flash, off, &type, head, sizeof head);

    if (got < 0 || got != (long)len)
        return 0;
    if ((type != REC_TURN && type != REC_TURN_WIRE) ||
        !turn_well_formed((uint32_t)got))
        return 0;

    uint16_t header = type == REC_TURN_WIRE ? TURN_HEADER_WIRE : TURN_HEADER;

    if (got < (long)header)
        return 0;

    if (epoch)
        *epoch = get32(head);

    return header;
}

/* The escaped width a new turn carries in its header, 0 for a turn written
 * before the header had the room. The caller falls back to the record's own
 * length plus the framing estimate, which is the same conservative charge the
 * old path used. */
uint16_t knot_log_turn_wire(long off, uint16_t len)
{
    char head[TURN_HEADER_WIRE];
    uint32_t type = 0;

    long got = knot_store_record(g_flash, off, &type, head, sizeof head);

    if (got < 0 || got != (long)len || type != REC_TURN_WIRE ||
        len < TURN_HEADER_WIRE)
        return 0;

    return get16(head + TURN_WIRE_OFF);
}
