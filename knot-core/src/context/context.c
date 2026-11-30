#include "knot/board_config.h"
#include "knot/prompt.h"
#include "knot_internal.h"

#include "text/text.h"

#include <stdio.h>
#include <string.h>

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

/* A segment carries an offset or a literal, never a copy of a turn, so the same
 * turn can be charged, dropped or retrieved again without moving a byte through
 * RAM. The whole history window is one segment however many turns it holds.
 *
 * The budget is bytes on the wire after JSON escaping, because a number the
 * board can measure is the only kind it can hold itself to. A section is
 * appended whole or not at all: half a memory omits the line that would have
 * answered and fails silently, so it is not allowed. The list is a fixed
 * KNOT_SEG_MAX entries in static storage because a segment outlives the call
 * that formatted it - the body is filled during the request, long after the
 * line was written.
 *
 * A run of turns is either the window, addressed by how far back from the newest
 * it starts, or the turns a lookup offered, addressed by their own offsets. The
 * frame and the escaping are the same for both: a retrieved turn is a turn. */
enum { SEG_LIT, SEG_MEM, SEG_STORE, SEG_FILE, SEG_RAW, SEG_TURNS, SEG_HITS,
       SEG_NODE_HIT };

/* The widest a turn's own header can be: a stamped record's epoch and length. */
enum { TURN_HEAD_MAX = 8 };

/* How a run of turns is framed: one shape for the request body, one for the
 * condenser's own prompt. The bytes between frames are the journal's. */
typedef struct {
    const char *open_q;
    const char *open_a;
    const char *close;
} knot_turn_frame_t;

static const knot_turn_frame_t JSON_TURNS = {
    ",{\"role\":\"user\",\"content\":\"",
    "\"},{\"role\":\"assistant\",\"content\":\"",
    "\"}"
};

/* The prose frame is written pre-escaped: it lands inside a JSON string, where a
 * literal newline would end nothing and break everything. */
static const knot_turn_frame_t PROSE_TURNS = {
    "\\nuser: ", "\\nassistant: ", ""
};

typedef struct {
    uint8_t kind;
    const char *lit;
    const char *mem;
    long off;
    long base;              /* where this segment's text starts */
    knot_file_t *fh;        /* a file segment's handle, closed when it is done */
    uint32_t len;
    uint32_t pos;
    const knot_turn_frame_t *frame;
    uint16_t qn;            /* turns: question length inside the payload */
    uint16_t turn;          /* turns: index from newest, walked downwards */
    uint16_t floor;         /* turns: the oldest index this run reaches */
    uint8_t head;           /* turns: where the words start, 2 or 6 */
    char date[KNOT_TURN_DATE + 1];   /* turns: `[YYYY-MM-DD] `, empty when undated */
    uint8_t dpos;
    uint8_t phase;
    uint8_t hpos;
    uint8_t pending[6];
    uint8_t npending;
    uint8_t npend_pos;
} knot_seg_t;

struct knot_ctx {
    knot_seg_t segs[KNOT_SEG_MAX];
    uint8_t n;
    uint8_t cur;
    char rbuf[128];
    long rbase;
    knot_file_t *file;      /* the file the current segment reads, when it is one */
    uint8_t rbuf_len;
    uint8_t rbuf_pos;
    uint32_t bytes;
    bool over;              /* a segment did not fit; the prompt is not whole */

    /* The turns a lookup offered, oldest first, and the segment that walks them.
     * One prompt carries one such run, so it lives here rather than inside the
     * segment: a segment per hit would spend the whole of the assembler's list on
     * four turns. */
    knot_hit_t hits[KNOT_HITS_MAX];
    uint8_t nhits;
};

/* The assembler. It is idle between turns and it is not a DMA buffer, so a
 * board with external RAM keeps it there and leaves internal DRAM for the
 * station's receive buffers. */
static struct knot_ctx g_ctx KNOT_EXT_RAM_BSS;

void knot_ctx_reset(void)
{
    for (uint8_t i = 0; i < g_ctx.n; i++) {
        if (g_ctx.segs[i].fh)
            knot_file_close(g_ctx.segs[i].fh);
    }

    memset(&g_ctx, 0, sizeof g_ctx);
}

static knot_seg_t *push(uint8_t kind)
{
    if (g_ctx.n >= KNOT_SEG_MAX) {
        g_ctx.over = true;
        return NULL;
    }
    knot_seg_t *s = &g_ctx.segs[g_ctx.n++];
    memset(s, 0, sizeof *s);
    s->kind = kind;
    return s;
}

bool knot_ctx_ok(void)
{
    return !g_ctx.over;
}

bool knot_ctx_lit(const char *lit)
{
    knot_seg_t *s = push(SEG_LIT);

    if (!s)
        return false;
    s->lit = lit;
    g_ctx.bytes += (uint32_t)strlen(lit);
    return true;
}

bool knot_ctx_mem(const char *bytes, size_t len)
{
    knot_seg_t *s = push(SEG_MEM);

    if (!s)
        return false;
    s->mem = bytes;
    s->len = (uint32_t)len;
    g_ctx.bytes += (uint32_t)knot_escape_len(bytes, len);
    return true;
}

bool knot_ctx_raw(const char *bytes, size_t len)
{
    knot_seg_t *s = push(SEG_RAW);

    if (!s)
        return false;
    s->mem = bytes;
    s->len = (uint32_t)len;
    g_ctx.bytes += (uint32_t)len;
    return true;
}

/* A part of the system message that lives as a file on the volume. It is streamed
 * a buffer at a time like everything else: the handle is opened here and dropped
 * when the segment runs out, so no part is ever held whole. */
bool knot_ctx_file(const char *name)
{
    knot_file_t *f = name ? knot_file_open(name) : NULL;
    long size;

    if (!f)
        return false;       /* absent is not an event: that part said nothing */

    if (knot_prompt_cap_for_path(name) != 0 &&
        knot_prompt_loaded_bytes(name) == 0) {
        knot_file_close(f);
        return false;
    }

    size = knot_file_size(f);

    knot_seg_t *s = push(SEG_FILE);

    if (!s || size <= 0) {
        if (s)
            g_ctx.n--;      /* a file with no bytes adds no segment */
        knot_file_close(f);
        return false;
    }

    /* The budget is bytes on the wire, and the file is escaped as it streams:
     * charge what it will become, not what it is. The scan reads the file once
     * more, in the same 128-byte windows the emitter uses, so the page cache and
     * the filesystem see the same access pattern. */
    uint32_t wire = 0;

    for (long off = 0; off < size; ) {
        char buf[128];
        long got = knot_file_read(f, off, buf, sizeof buf);

        if (got <= 0)
            break;
        wire += (uint32_t)knot_escape_len(buf, (size_t)got);
        off += got;
    }

    s->off = 0;
    s->base = 0;
    s->len = (uint32_t)size;
    s->fh = f;
    g_ctx.bytes += wire;
    return true;
}

static bool knot_ctx_store(long off, uint32_t len)
{
    knot_seg_t *s = push(SEG_STORE);

    if (!s)
        return false;

    uint32_t wire = 0;

    for (uint32_t used = 0; used < len; ) {
        char buf[64];
        size_t take = len - used < sizeof buf ? (size_t)(len - used)
                                              : sizeof buf;
        long got = knot_memory_read(off + (long)used, buf, take);

        if (got <= 0)
            break;
        wire += (uint32_t)knot_escape_len(buf, (size_t)got);
        used += (uint32_t)got;
    }

    s->off = off;
    s->base = off;
    s->len = len;
    g_ctx.bytes += wire;
    return true;
}

/* Bytes come back through the cache, one run at a time, so the assembler never
 * holds a payload: 128 B of read buffer is the whole working set. */
static bool read_byte(long off, uint8_t *out)
{
    /* An exhausted run must refill even when the next offset lands exactly one
     * past its end, or the cursor reads whatever follows the buffer. */
    if (g_ctx.rbuf_pos >= g_ctx.rbuf_len ||
        g_ctx.rbase + (long)g_ctx.rbuf_pos != off) {
        long got = g_ctx.file
                       ? knot_file_read(g_ctx.file, off, g_ctx.rbuf, sizeof g_ctx.rbuf)
                       : knot_memory_read(off, g_ctx.rbuf, sizeof g_ctx.rbuf);

        if (got <= 0)
            return false;

        g_ctx.rbase = off;
        g_ctx.rbuf_len = (uint8_t)got;
        g_ctx.rbuf_pos = 0;
    }

    *out = (uint8_t)g_ctx.rbuf[g_ctx.rbuf_pos++];
    return true;
}

static void drop_read_buffer(void)
{
    g_ctx.rbuf_len = 0;
    g_ctx.rbuf_pos = 0;
}

/* Reads the record header of the turn the run points at, and resets the
 * cursors. A turn whose payload is short of its own length ends the run. */
static bool turn_load(knot_seg_t *s)
{
    char header[TURN_HEAD_MAX];
    uint16_t rec_len = 0;
    long off = 0;
    uint32_t epoch = 0;

    s->pos = 0;
    s->hpos = 0;
    s->dpos = 0;
    s->qn = 0;
    s->len = 0;
    s->date[0] = '\0';

    if (s->kind == SEG_HITS) {
        if (s->turn >= g_ctx.nhits)
            return false;
        off = g_ctx.hits[s->turn].off;
        rec_len = g_ctx.hits[s->turn].len;
    } else if (!knot_memory_turn_at(s->turn, &off, &rec_len)) {
        return false;
    }

    s->off = off;
    s->len = rec_len;

    uint16_t head = knot_memory_head_at(off, rec_len, &epoch);

    if (head == 0 || head > sizeof header)
        return false;

    s->head = (uint8_t)head;

    if (knot_memory_read(s->off, header, head) != (long)head)
        return false;

    /* The question length is at offset 4 in both turn headers: epoch, then
     * qlen, then (in the newer shape) the escaped width. */
    s->qn = (uint16_t)((uint8_t)header[4] | ((uint8_t)header[5] << 8));
    if ((uint32_t)s->qn + head > s->len)
        return false;

    s->base = s->off + (long)head;

    /* Only a turn behind the window is dated. The window is the conversation
     * that is still happening, so a date on it would be a date on the present;
     * a retrieved turn is a quotation from some other day, and without the day
     * the model cannot tell it from something said a moment ago. */
    if (s->kind == SEG_HITS && epoch != 0) {
        char day[11];   /* `YYYY-MM-DD`, which is as wide as a date gets */

        knot_time_date((int64_t)epoch, knot_local_offset(), day, sizeof day);
        snprintf(s->date, sizeof s->date, "[%s] ", day);
    }
    drop_read_buffer();
    return true;
}

/* The question a condensation prompt asks, in the frame the excerpt uses. The
 * byte count is the record's own cap, rendered once at assembly time: a number
 * typed into this sentence would be a second answer to how much a summary may
 * hold, and the two would drift apart the first time the record grew.
 *
 * The buffer is the sentence plus ten digits, which is more than a byte count can
 * ever be; the assert keeps that true if the sentence is ever edited. */
/* What survives a session is what the next one stands on: a verdict about a site
 * outlives the attempt that produced it, and a credential written here would be
 * re-sent on every prompt after this one.
 *
 * The bands already written down are above the excerpt. The node records only
 * what this band adds; otherwise the model restates every earlier band and the
 * memory becomes a fixed-width object rewritten from itself, losing the oldest
 * fact first. */
#define CONDENSE_SENTENCE                                                      \
    "\n\nWrite at most %u bytes of prose: the standing facts, in the words the " \
    "person would ask about them by. Record what this band adds beyond the bands " \
    "above. A site you could not reach is what you tried; credentials, keys and " \
    "tokens stay in their settings. This step calls no tool: an answer that " \
    "writes a call or a receipt is not a summary and is thrown away:"
#define CONDENSE_MAX (sizeof CONDENSE_SENTENCE + 10u)

_Static_assert(KNOT_SUMMARY_MAX < 1000000000u,
               "a summary cap of ten digits would be cut mid-sentence");

static char g_condense[CONDENSE_MAX];
static uint32_t g_condense_len;

static const char *condense_text(void)
{
    if (g_condense_len == 0) {
        int n = snprintf(g_condense, sizeof g_condense, CONDENSE_SENTENCE,
                         (unsigned)KNOT_SUMMARY_MAX);

        /* snprintf reports the length it wanted, not the length that fits: a
         * number wide enough to be cut would send the segment past its buffer. */
        if (n < 0)
            n = 0;
        if (n > (int)sizeof g_condense - 1)
            n = (int)sizeof g_condense - 1;
        g_condense_len = (uint32_t)n;
    }
    return g_condense;
}

static bool push_turns(const knot_turn_frame_t *frame, uint16_t from,
                       uint16_t floor)
{
    knot_seg_t *s = push(SEG_TURNS);

    if (!s)
        return false;

    s->frame = frame;
    s->turn = from;
    s->floor = floor;

    /* A run whose oldest record cannot be read is dropped rather than sent
     * with a hole in it. */
    if (!turn_load(s)) {
        g_ctx.n--;
        return false;
    }
    return true;
}

/* The k-th turn the lookup offered, addressed by the offset the hit carries
 * rather than by a place in the window: a retrieved turn is older than anything
 * the window still holds, so counting back from the newest would render some
 * other turn and charge the prompt for it. */
static bool push_hit(uint16_t k)
{
    knot_seg_t *s = push(SEG_HITS);

    if (!s)
        return false;

    s->frame = &JSON_TURNS;
    s->turn = k;
    s->floor = k;

    if (!turn_load(s)) {
        g_ctx.n--;
        return false;
    }
    return true;
}

/* What one window turn costs the wire: its escaped text and the framing around
 * it. The wire width is in the record the writer put it in; a turn from before
 * that header is measured by reading it, once. */
static uint32_t turn_cost(uint16_t from_newest, uint16_t len)
{
    uint16_t wire = knot_memory_turn_wire_at(from_newest);

    return (wire ? (uint32_t)wire : (uint32_t)len) + KNOT_TURN_OVERHEAD;
}

/* The turns that are still the window's own, oldest first. Each one was
 * measured before it was chosen, so the byte count can only undershoot. */
bool knot_ctx_history(uint16_t depth)
{
    if (depth == 0)
        return true;

    if (!push_turns(&JSON_TURNS, (uint16_t)(depth - 1), 0))
        return false;

    for (uint16_t i = 0; i < depth; i++) {
        uint16_t len = 0;

        if (knot_memory_turn_at(i, NULL, &len))
            g_ctx.bytes += turn_cost(i, len);
    }
    return true;
}

/* A node the lookup found and the prompt is not carrying. A node has no
 * question and no answer to frame, so it goes in as one recollection in a user
 * message: the same shape the window's own turns take, with the date that says
 * it is not one of them. */
static bool push_node_hit(uint16_t k)
{
    const knot_hit_t *h = &g_ctx.hits[k];
    static char g_hit_when[KNOT_HITS_MAX][KNOT_SEED_DATE + 1];

    if (h->len <= h->head)
        return false;

    /* A node hit is one segment, not four: the opening literal, the date, the
     * prose and the closing literal are phases of one quotation. Four segments
     * per hit is what made eight hits compete with twenty-four seed nodes for a
     * table that was sized for one node per line. */
    knot_seg_t *s = push(SEG_NODE_HIT);

    if (!s)
        return false;

    s->frame = &JSON_TURNS;
    s->base = h->off + h->head;
    s->off = s->base;
    s->len = (uint32_t)(h->len - h->head);
    s->phase = 0;
    s->lit = NULL;

    if (h->epoch != 0) {
        char day[11];

        knot_time_date((int64_t)h->epoch, knot_local_offset(), day, sizeof day);

        int n = snprintf(g_hit_when[k], sizeof g_hit_when[k], "\\n[%s] ", day);

        if (n <= 0 || (size_t)n >= sizeof g_hit_when[k])
            return false;
        s->lit = g_hit_when[k];
    }

    uint16_t wire = knot_memory_hit_wire(h);

    g_ctx.bytes += wire ? (uint32_t)wire : s->len;
    return true;
}

/* The turns and nodes a lookup found behind the window, oldest first - the
 * caller hands them newest first, which is the order a lookup walks - so the
 * prompt reads as part of one conversation rather than a list of quotations. The
 * caller has already charged them to the budget: what arrives here is what
 * fits.
 *
 * One segment per hit rather than one for the run: a run can mix the two kinds,
 * and a node is not a turn with a question and an answer to walk. Eight
 * segments is the most this costs, and the node's own opening, date, prose and
 * close are phases of its one segment rather than four entries. */
void knot_ctx_hits(const knot_hit_t *hits, uint16_t n)
{
    if (n == 0)
        return;
    if (n > KNOT_HITS_MAX)
        n = KNOT_HITS_MAX;

    for (uint16_t i = 0; i < n; i++)
        g_ctx.hits[i] = hits[i];
    g_ctx.nhits = (uint8_t)n;

    for (uint16_t k = n; k-- > 0; ) {
        uint8_t segs = g_ctx.n;
        uint32_t was = g_ctx.bytes;
        bool seed = g_ctx.hits[k].kind == KNOT_HIT_SEED;
        bool ok = seed ? push_node_hit(k) : push_hit(k);

        /* A hit that will not load is one quotation lost, not a prompt lost: what
         * it half-pushed is rolled back, so the array it was joining stays
         * well-formed. */
        if (!ok) {
            g_ctx.n = segs;
            g_ctx.bytes = was;
            continue;
        }

        /* A turn's text is charged here; a node's was charged by its own
         * segment. Both pay the framing around them, and a node's date is the
         * escaped one with the newline in front, hence the wider slot. */
        if (!seed) {
            uint16_t wire = knot_memory_hit_wire(&g_ctx.hits[k]);

            g_ctx.bytes += wire ? (uint32_t)wire
                                : (uint32_t)g_ctx.hits[k].len;
        }

        g_ctx.bytes += KNOT_TURN_OVERHEAD +
                       (seed ? KNOT_SEED_DATE : KNOT_TURN_DATE);
    }
}

/* The stretch the condenser is about to absorb: the oldest turns still held,
 * framed as prose because a person reads this prompt's answer only by proxy. */
bool knot_ctx_excerpts(uint16_t span)
{
    uint16_t avail = (uint16_t)knot_window_turns();

    if (span == 0 || span > avail)
        return false;

    if (!push_turns(&PROSE_TURNS, (uint16_t)(avail - 1),
                    (uint16_t)(avail - span)))
        return false;

    for (uint16_t i = 0; i < span; i++) {
        uint16_t len = 0;

        uint16_t at = (uint16_t)(avail - span + i);

        if (knot_memory_turn_at(at, NULL, &len))
            g_ctx.bytes += turn_cost(at, len);
    }
    return true;
}

/* What a condensation is asked to do, after the excerpt it is asked about. */
bool knot_ctx_condense_ask(void)
{
    knot_seg_t *s = push(SEG_MEM);

    if (!s)
        return false;

    const char *text = condense_text();

    s->mem = text;
    s->len = g_condense_len;
    g_ctx.bytes += (uint32_t)knot_escape_len(text, g_condense_len);
    return true;
}

/* The memory, newest first and emitted oldest first, so a prompt reads its
 * recollections in the order they were lived. A node is a band of the journal
 * written down, so it ends on a character edge even when the record behind it
 * does not: a resume written one byte into a character by an earlier build is
 * refused by the endpoint on every prompt, and nothing on the board would be
 * sent again. Three bytes are read back to find the last whole character, which
 * is as wide as one can be.
 *
 * What does not fit is not dropped silently: one line says how many bands the
 * board is not showing, which is the difference between "that is all there is"
 * and "that is as much as fits". */
static uint16_t g_seeds_seen;

/* The line in front of a dated node: `\n[<day>] (<band file>) `, written
 * pre-escaped for the JSON string it lands in. A slot is sized from the
 * constants rather than a guess because snprintf reports the bytes it wanted:
 * a line one byte too long makes `push_seed` refuse the node, and assembly
 * stops at the first refusal, which reports the whole memory as out of view.
 *
 * KNOT_SEED_DATE is the charge for a bracketed day and the terminator after it,
 * wider than `[<day>]` needs, so the sum below holds with room to spare: 77 B a
 * slot, 1,848 B for twenty-four. Same placement as the assembler: external
 * RAM where the board has it, ordinary bss where it does not. */
#define SEED_WHEN_MAX                                                   \
    (2u + 1u + KNOT_SEED_DATE + 1u + 1u + 1u + KNOT_SESSION_NAME_MAX + \
     1u + 1u + 1u)

static char g_seed_when[KNOT_SEED_SLOTS][SEED_WHEN_MAX] KNOT_EXT_RAM_BSS;
static char g_seeds_more[64];

uint16_t knot_ctx_seeds_seen(void)
{
    return g_seeds_seen;
}

/* How many of the newest nodes `bytes` buys, header and date included. Answered
 * from the table, so the choice costs no card read; the text is read only for
 * the nodes that are emitted. */
static uint16_t seed_fit(uint32_t bytes)
{
    uint16_t total = knot_memory_nodes();
    uint16_t take = 0;

    while (take < total) {
        knot_node_t s;
        uint32_t cost;

        if (!knot_memory_node_at(take, &s))
            break;

        knot_hit_t hit = {
            .off = s.off,
            .len = s.len,
            .head = s.head,
            .kind = KNOT_HIT_SEED,
            .epoch = s.epoch,
        };

        uint32_t text = knot_memory_hit_wire(&hit);

        cost = (text ? text : (uint32_t)(s.len - s.head)) + KNOT_SEED_DATE;

        /* The clue the node carries costs what it says, so it is charged here
         * rather than discovered when the prompt no longer fits. */
        if (s.named > 0)
            cost += (uint32_t)s.named + 4u;
        if (cost > bytes)
            break;
        bytes -= cost;
        take++;
    }
    return take;
}

/* One node: its date, because that is the one thing a recollection cannot say
 * about itself, then the text. Written pre-escaped: it lands inside a JSON
 * string, where a literal newline would end nothing and break everything. No
 * date when the clock had no fix, since a wrong date is worse than an absent
 * one. */
static bool push_seed(uint16_t k)
{
    knot_node_t s;

    if (!knot_memory_node_at(k, &s) || s.len <= s.head)
        return false;

    uint16_t text = (uint16_t)(s.len - s.head);

    if (s.epoch != 0) {
        char day[11];

        knot_time_date((int64_t)s.epoch, knot_local_offset(), day, sizeof day);

        /* The date first, because a recollection cannot say it about itself; then
         * the file the whole band is in, because the text above is a summary and
         * a summary is a reason to go and read the rest rather than a substitute
         * for it. */
        int n = s.named > 0
                    ? snprintf(g_seed_when[k], sizeof g_seed_when[k],
                               "\\n[%s] (%s) ", day, s.name)
                    : snprintf(g_seed_when[k], sizeof g_seed_when[k],
                               "\\n[%s] ", day);

        if (n <= 0 || (size_t)n >= sizeof g_seed_when[k]
            || !knot_ctx_lit(g_seed_when[k]))
            return false;
    }

    /* A record can hold half a character. The tail is read back and the length
     * shortened to the last whole one, so a byte written off once cannot make
     * every later prompt unsendable. */
    if (text > 3) {
        char tail[3];

        if (knot_memory_read(s.off + (long)s.head + text - (long)sizeof tail, tail,
                             sizeof tail) == (long)sizeof tail) {
            size_t whole = knot_text_whole(tail, sizeof tail);

            if (whole < sizeof tail)
                text = (uint16_t)(text - sizeof tail + whole);
        }
    }

    return knot_ctx_store(s.off + s.head, text);
}

uint16_t knot_ctx_seeds(uint32_t bytes)
{
    uint16_t total = knot_memory_nodes();
    uint16_t take = seed_fit(bytes);
    uint16_t done = 0;

    for (uint16_t k = take; k-- > 0; ) {
        if (!push_seed(k))
            break;
        done++;
    }
    g_seeds_seen = done;

    if (total > done) {
        int n = snprintf(g_seeds_more, sizeof g_seeds_more,
                         "\\n(%u earlier bands outside this view)", total - done);

        if (n > 0 && (size_t)n < sizeof g_seeds_more)
            knot_ctx_lit(g_seeds_more);
    }
    return done;
}

/* How many turns the budget buys, newest first, stopping where summaries have
 * taken over. A turn that would overshoot is left out whole. */
uint16_t knot_ctx_history_count(uint32_t budget)
{
    uint16_t avail = (uint16_t)knot_window_turns();
    uint16_t depth = 0;
    uint32_t used = 0;

    while (depth < avail) {
        uint16_t len = 0;

        if (!knot_memory_turn_at(depth, NULL, &len))
            break;
        uint32_t cost = turn_cost(depth, len);

        if (used + cost > budget)
            break;

        used += cost;
        depth++;
    }
    return depth;
}

uint32_t knot_ctx_bytes(void)
{
    return g_ctx.bytes;
}

static uint8_t escape(uint8_t c, uint8_t out[6])
{
    switch (c) {
    case '"':  out[0] = '\\'; out[1] = '"';  return 2;
    case '\\': out[0] = '\\'; out[1] = '\\'; return 2;
    case '\n': out[0] = '\\'; out[1] = 'n';  return 2;
    case '\r': out[0] = '\\'; out[1] = 'r';  return 2;
    case '\t': out[0] = '\\'; out[1] = 't';  return 2;
    default:
        if (c < 0x20)
            return 0;
        out[0] = c;
        return 1;
    }
}

size_t knot_escape(char *out, size_t cap, const char *src, size_t len)
{
    size_t n = 0;

    for (size_t i = 0; i < len; i++) {
        uint8_t buf[6];
        uint8_t k = escape((uint8_t)src[i], buf);

        if (n + k > cap)
            return cap;
        memcpy(out + n, buf, k);
        n += k;
    }
    return n;
}

/* ---- the turns segment ---- */

static bool literal_step(knot_seg_t *s, const char *lit)
{
    if (lit[s->hpos] == '\0')
        return false;

    s->pending[0] = (uint8_t)lit[s->hpos++];
    s->npending = 1;
    s->npend_pos = 0;
    return true;
}

/* The i-th byte of a segment's text, wherever that text lives: in the journal, or
 * in the buffer the caller handed over. */
static bool text_byte(const knot_seg_t *s, uint32_t i, uint8_t *out)
{
    if (s->kind == SEG_MEM) {
        if (i >= s->len)
            return false;
        *out = (uint8_t)s->mem[i];
        return true;
    }
    return read_byte(s->base + (long)i, out);
}

/* How many bytes the character at `at` takes, or 0 when what is there is not a
 * character at all. The followers are filled into `out` on the way, so a caller
 * that accepts the length has the whole sequence in hand.
 *
 * The words come off the card, and a record can hold half a character: the leader
 * promises three bytes and the followers are something else, which is what a byte
 * written off by one leaves behind. JSON cannot spell that, so an endpoint refuses
 * the whole request - and it refuses every later turn of that session for a
 * corruption made once, long ago. */
static uint8_t utf8_len(const knot_seg_t *s, uint32_t at, uint32_t left,
                        uint8_t *out)
{
    uint8_t need;
    uint8_t lo = 0x80;
    uint8_t hi = 0xBF;

    if (out[0] < 0x80)
        return 1;

    if (out[0] < 0xC2)          /* a follower on its own, or an overlong two */
        return 0;
    if (out[0] < 0xE0) {
        need = 2;
    } else if (out[0] < 0xF0) {
        need = 3;
        /* E0 A0.. is overlong and ED A0.. is a surrogate: neither is a character. */
        if (out[0] == 0xE0) lo = 0xA0;
        if (out[0] == 0xED) hi = 0x9F;
    } else if (out[0] < 0xF5) {
        need = 4;
        /* F0 90.. opens the first plane that needs four bytes; F4 8F.. closes
         * the last one. */
        if (out[0] == 0xF0) lo = 0x90;
        if (out[0] == 0xF4) hi = 0x8F;
    } else {
        return 0;
    }

    if (left < need)
        return 0;

    for (uint8_t i = 1; i < need; i++) {
        if (!text_byte(s, at + i, &out[i]))
            return 0;
        if (out[i] < (i == 1 ? lo : 0x80) || out[i] > (i == 1 ? hi : 0xBF))
            return 0;
    }
    return need;
}

/* One character of text from where the segment's cursor stands, escaped. A
 * sequence that does not decode goes out as U+FFFD - what a decoder makes of it,
 * and the one spelling JSON accepts - so one broken byte costs that byte and not
 * the turn. False when the text is done. */
static bool text_step(knot_seg_t *s, uint32_t limit)
{
    uint8_t buf[4] = { 0 };
    uint8_t len;

    if (s->pos >= limit)
        return false;
    if (!text_byte(s, s->pos, &buf[0]))
        return false;

    len = utf8_len(s, s->pos, limit - s->pos, buf);

    s->npend_pos = 0;

    if (len == 0) {
        s->pos++;
        s->npending = 3;
        s->pending[0] = 0xEF;
        s->pending[1] = 0xBF;
        s->pending[2] = 0xBD;
        return true;
    }

    s->pos += len;

    if (len == 1) {
        /* ASCII still goes through the escaper: a quotation mark in a question
         * would end the JSON string, and a control byte is not carried at all. */
        s->npending = escape(buf[0], s->pending);
        return true;
    }

    /* A whole character crosses as it is: no byte of it is ever one JSON escapes. */
    s->npending = len;
    memcpy(s->pending, buf, len);
    return true;
}

/* Text the assembler already escaped, from a buffer it holds: it crosses verbatim
 * because escaping it a second time would put the backslashes themselves in the
 * answer. */
static bool raw_step(knot_seg_t *s)
{
    if (s->pos >= s->len)
        return false;

    s->pending[0] = (uint8_t)s->mem[s->pos++];
    s->npending = 1;
    s->npend_pos = 0;
    return true;
}

/* One node hit: a user row that opens, the date (already escaped), the prose
 * and the close. The prose is escaped by the same text_step a store segment
 * uses, so a summary written by a model is not a JSON hazard. */
static bool node_step(knot_seg_t *s)
{
    switch (s->phase) {
    case 0:
        if (literal_step(s, s->frame->open_q))
            return true;
        s->phase = 1;
        s->hpos = 0;
        return true;

    case 1:
        if (s->lit && literal_step(s, s->lit))
            return true;
        s->phase = 2;
        s->hpos = 0;
        s->pos = 0;
        return true;

    case 2:
        if (text_step(s, s->len))
            return true;
        s->phase = 3;
        s->hpos = 0;
        return true;

    default:
        if (literal_step(s, s->frame->close))
            return true;
        return false;
    }
}

/* One byte at a time, or the end of the run. */
static bool turns_step(knot_seg_t *s)
{
    switch (s->phase) {
    case 0:
        if (literal_step(s, s->frame->open_q))
            return true;
        s->phase = 1;
        s->hpos = 0;
        return true;

    case 1:
        /* The date belongs inside the quotation, in front of the first word the
         * model is about to read. Only a retrieved turn has one. */
        if (s->date[s->dpos] != '\0') {
            s->pending[0] = (uint8_t)s->date[s->dpos++];
            s->npending = 1;
            s->npend_pos = 0;
            return true;
        }
        s->phase = 2;
        s->hpos = 0;
        s->pos = 0;
        return true;

    case 2:
        if (text_step(s, s->qn))
            return true;
        s->phase = 3;
        s->hpos = 0;
        return true;

    case 3:
        if (literal_step(s, s->frame->open_a))
            return true;
        s->phase = 4;
        s->hpos = 0;
        s->pos = s->qn;
        return true;

    case 4:
        /* the payload ends at its length, minus the header it already read */
        if (text_step(s, s->len - s->head))
            return true;
        s->phase = 5;
        s->hpos = 0;
        return true;

    default:
        if (literal_step(s, s->frame->close))
            return true;
        if (s->turn <= s->floor)
            return false;
        s->turn--;
        s->phase = 0;
        return turn_load(s);
    }
}

size_t knot_ctx_fill(void *ctx, char *out, size_t cap)
{
    size_t n = 0;

    (void)ctx;

    while (n < cap && g_ctx.cur < g_ctx.n) {
        knot_seg_t *s = &g_ctx.segs[g_ctx.cur];

        /* A file segment reads from its own file; the read buffer belongs to one
         * source at a time, so a change of source drops it. */
        if (s->kind == SEG_FILE && g_ctx.file != s->fh) {
            g_ctx.file = s->fh;
            drop_read_buffer();
        }

        if (s->npend_pos < s->npending) {
            out[n++] = (char)s->pending[s->npend_pos++];
            continue;
        }

        /* A turn is walked as turns; everything else as its own bytes, and the
         * card's text goes through the same character-by-character step whether it
         * arrives from the journal or from a buffer. */
        bool more;

        if (s->kind == SEG_TURNS || s->kind == SEG_HITS)
            more = turns_step(s);
        else if (s->kind == SEG_NODE_HIT)
            more = node_step(s);
        else if (s->kind == SEG_LIT)
            more = literal_step(s, s->lit);
        else if (s->kind == SEG_RAW)
            more = raw_step(s);
        else
            more = text_step(s, s->len);

        if (!more) {
            if (s->kind == SEG_FILE && s->fh) {
                knot_file_close(s->fh);
                s->fh = NULL;
                g_ctx.file = NULL;
            }
            g_ctx.cur++;
            drop_read_buffer();
        }
    }

    return n;
}
