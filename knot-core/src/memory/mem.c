#include "knot_internal.h"

#include "format.h"
#include "memory/records.h"
#include "text/text.h"

#include <string.h>

/* Retrieval is literal, and this file is where the limitation is: a token is a
 * run of letters, digits, `_` and `-`, or an adjacent pair of ideographs. What
 * a question shares with an old turn byte for byte can be found; what it means
 * cannot, because the board carries no embedding model and no libm to run one.
 *
 * The same reader runs over the turn that is written and the question that is
 * asked. That is the whole of why a match is possible at all, and it is also why
 * the two caps below are shared rather than tuned apart. */

/* FNV-1a over a window of bytes, ASCII folded to lower case: a question typed
 * with a shift held is still the same question. The multiply is the only
 * arithmetic here, which is why this is a hash map in miniature and not a
 * vector space. */
static uint32_t hash_window(const char *p, size_t n)
{
    uint32_t h = 2166136261u;

    for (size_t i = 0; i < n; i++) {
        uint8_t c = (uint8_t)p[i];

        if (c >= 'A' && c <= 'Z')
            c = (uint8_t)(c - 'A' + 'a');
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

static bool ident_byte(uint8_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
        || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

/* A byte that cannot start a sequence is not a character: a stray continuation
 * byte ends a run rather than joining it. */
static size_t utf8_len(uint8_t lead)
{
    if (lead < 0x80)
        return 1;
    if ((lead & 0xF8) == 0xF0)
        return 4;
    if ((lead & 0xF0) == 0xE0)
        return 3;
    if ((lead & 0xE0) == 0xC0)
        return 2;
    return 0;
}

static uint32_t utf8_cp(const char *p, size_t n)
{
    switch (n) {
    case 2:
        return ((uint32_t)(uint8_t)p[0] & 0x1Fu) << 6
             | ((uint32_t)(uint8_t)p[1] & 0x3Fu);
    case 3:
        return ((uint32_t)(uint8_t)p[0] & 0x0Fu) << 12
             | ((uint32_t)(uint8_t)p[1] & 0x3Fu) << 6
             | ((uint32_t)(uint8_t)p[2] & 0x3Fu);
    case 4:
        return ((uint32_t)(uint8_t)p[0] & 0x07u) << 18
             | ((uint32_t)(uint8_t)p[1] & 0x3Fu) << 12
             | ((uint32_t)(uint8_t)p[2] & 0x3Fu) << 6
             | ((uint32_t)(uint8_t)p[3] & 0x3Fu);
    default:
        return (uint8_t)p[0];
    }
}

static bool ideograph(uint32_t cp)
{
    return (cp >= 0x4E00u && cp <= 0x9FFFu) || (cp >= 0x3400u && cp <= 0x4DBFu);
}

/* One token, once: a question that repeats a word is one word. */
static void keep(knot_tok_t *out, uint16_t *n, uint16_t max, uint32_t hash,
                 size_t len)
{
    for (uint16_t i = 0; i < *n; i++) {
        if (out[i].hash == hash && out[i].len == len)
            return;
    }
    if (*n >= max)
        return;

    out[*n].hash = hash;
    out[*n].len = (uint8_t)len;
    (*n)++;
}

/* Whether a run is a number. Digits sit in the same run as letters, so `QG-7712`
 * and `m3` stay whole; this only asks whether the run can be asked for alone. */
static bool numeric_run(const char *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (p[i] < '0' || p[i] > '9')
            return false;
    }
    return n > 0;
}
/* A scan of one text that keeps at most `want` of the `total` candidates it will
 * meet, spread evenly and anchored at the end: the last one is always kept, the
 * one before the end is the first to go, and the thinning grows towards the
 * start. A long sentence therefore loses resolution everywhere rather than
 * losing its middle, and the one word it never loses is the one it ends on -
 * which in a Chinese sentence is the object, the very word a person asks with.
 *
 * `total` is measured by a `counting` pass over the same text. The text is in
 * memory already, so a second pass costs the processor and nothing else; the
 * alternative is a buffer the size of the utterance, and the stack has no room
 * for one. */
typedef struct {
    knot_tok_t *out;
    uint16_t max;
    uint16_t n;
    uint16_t cand;      /* candidates met so far, in the order they are written */
    uint16_t total;     /* candidates the text holds, from the counting pass */
    uint16_t want;      /* how many of them this scan may keep */
    bool counting;
} sink_t;

static void spend_slot(sink_t *s, uint32_t hash, size_t len)
{
    uint16_t i = s->cand++;

    if (s->counting || s->want == 0 || s->total == 0)
        return;

    uint16_t from_end = (uint16_t)(s->total - 1u - i);
    uint16_t spread = (uint16_t)(s->total - 1u);
    uint32_t promised = (uint32_t)(s->want - 1u);

    /* The last candidate is always kept, so the object survives whatever else
     * goes; the other `want - 1` are spread over what is left in front of it,
     * which keeps the count exact - a slot the claim did not ask for would be
     * one taken from a later claim. */
    if (from_end > 0 &&
        (uint32_t)from_end * promised / spread ==
        (uint32_t)(from_end - 1u) * promised / spread)
        return;

    keep(s->out, &s->n, s->max, hash, len);
}

/* Names, codes and numbers: they are what a person asks about by name, and they
 * are rare enough that a hit is worth a prompt slot. A run longer than a token
 * may be is cut to the same width on both sides, so the two still agree. */
static void take_idents(sink_t *s, const char *text, size_t len)
{
    size_t i = 0;

    while (i < len) {
        size_t start = i;

        if (!ident_byte((uint8_t)text[i])) {
            i++;
            continue;
        }
        while (i < len && ident_byte((uint8_t)text[i]))
            i++;

        size_t run = i - start;

        /* One character is a token when it is a digit: a numeral inside an
         * ordinal phrase is a question about that number, and a single numeral
         * is how a person asks it. A single letter is not - it is the tail of a
         * word this reader gave up on, and indexing it matches the inside of
         * names. */
        if (run < 2 && !numeric_run(text + start, run))
            continue;
        if (run > KNOT_TOK_LEN_MAX)
            run = KNOT_TOK_LEN_MAX;

        spend_slot(s, hash_window(text + start, run), run);
    }
}

/* Then the ideographs, in pairs, because Chinese is not written with spaces and
 * a pair is the smallest unit a question and the sentence that answered it are
 * likely to share. A single character matches too much; a triple costs half the
 * reach again for very little. */
static void take_pairs(sink_t *s, const char *text, size_t len)
{
    size_t i = 0;
    size_t prev = 0;
    bool has_prev = false;

    while (i < len) {
        size_t w = utf8_len((uint8_t)text[i]);

        if (w == 0 || i + w > len) {
            i++;
            has_prev = false;
            continue;
        }

        if (w == 3 && ideograph(utf8_cp(text + i, w))) {
            if (has_prev)
                spend_slot(s, hash_window(text + prev, 6u), 6u);
            prev = i;
            has_prev = true;
        } else {
            has_prev = false;
        }
        i += w;
    }
}

/* How many of the `total` candidates a claim may keep when it is entitled to
 * `cap` slots: all of them when they fit, a spread of them when they do not. */
static uint16_t share_of(uint16_t total, uint16_t cap)
{
    return total < cap ? total : cap;
}

/* Names and prose, with no claim for the end: a summary is prose and a question
 * asked of the index is short, so neither has an object at a known end. */
uint16_t knot_mem_tokens(const char *text, size_t len, knot_tok_t *out,
                         uint16_t max)
{
    sink_t s = { .out = out, .max = max, .counting = true };

    if (!text || !out || len == 0 || max == 0)
        return 0;

    take_idents(&s, text, len);
    uint16_t idents = s.cand;

    s.cand = 0;
    take_pairs(&s, text, len);
    uint16_t pairs = s.cand;

    /* A text with no ideograph pairs has no second claim to share with: the
     * words take the whole budget. With pairs, the identifiers keep their
     * third, because a turn that is all numbers still leaves the prose. */
    uint16_t want_i = share_of(idents, pairs ? KNOT_TOK_CLAIM : max);

    s.counting = false;

    s.cand = 0;
    s.total = idents;
    s.want = want_i;
    take_idents(&s, text, len);

    s.cand = 0;
    s.total = pairs;
    s.want = (uint16_t)(max - want_i);
    take_pairs(&s, text, len);

    return s.n;
}

/* A turn is two texts, and a pair cannot straddle them: read as one buffer, the
 * last word of the question and the first of the answer would become a third
 * that nobody wrote. So the two are scanned apart, and the budget between them
 * follows what each holds, with a question that is all but swallowed by a long
 * answer still getting one slot of its own - the question is what the person
 * will ask again with, word for word. */
uint16_t knot_mem_turn(const char *q, uint16_t qn, const char *a, uint16_t an,
                       knot_tok_t *out, uint16_t max)
{
    sink_t s = { .out = out, .max = max, .counting = true };

    if (!out || max == 0)
        return 0;

    take_idents(&s, q, qn);
    take_idents(&s, a, an);
    uint16_t idents = s.cand;

    s.cand = 0;
    take_pairs(&s, q, qn);
    uint16_t pairs_q = s.cand;

    s.cand = 0;
    take_pairs(&s, a, an);
    uint16_t pairs_a = s.cand;

    uint16_t pairs = (uint16_t)(pairs_q + pairs_a);
    /* Without pairs there is no second claim: the words take the whole budget.
     * With pairs, the identifiers keep their third as before. */
    uint16_t want_i = share_of(idents, pairs ? KNOT_TOK_CLAIM : max);
    uint16_t left = (uint16_t)(max - want_i);
    uint16_t want_q = pairs ? (uint16_t)((uint32_t)left * pairs_q / pairs) : 0;
    uint16_t want_a = (uint16_t)(left - want_q);

    if (want_q == 0 && pairs_q > 0 && want_a > 0) {
        want_q = 1;
        want_a--;
    }

    s.counting = false;

    s.cand = 0;
    s.total = idents;
    s.want = want_i;
    take_idents(&s, q, qn);
    take_idents(&s, a, an);

    s.cand = 0;
    s.total = pairs_q;
    s.want = want_q;
    take_pairs(&s, q, qn);

    s.cand = 0;
    s.total = pairs_a;
    s.want = want_a;
    take_pairs(&s, a, an);

    return s.n;
}

/* ---- the walk ---- */

static struct {
    uint32_t walked;     /* index entries looked at, not turns */
    uint32_t read;       /* bytes of index the card gave back */
    uint32_t records;    /* index records read, the unit the volume charges in */
    uint32_t ms;         /* wall time the walk took */
    uint32_t vol_ms;     /* of that, time spent inside the volume */
    uint16_t turns;      /* turns walked, which is what rarity is measured against */
    uint16_t hits;
    uint16_t spliced;    /* of `hits`, the ones the prompt was not already showing */
    uint16_t budget_ms;  /* the clock ceiling this walk was given */
    uint8_t stop;        /* one of knot_mem_stop_t */
} g_last;

/* The index records come out of one buffer: the walk is synchronous and
 * single-threaded, and the header sits in front of the payload in the same
 * read. */
static char g_record[KNOT_REC_HDR + KNOT_INDEX_PAYLOAD];
#define RECORD_PAYLOAD (g_record + KNOT_REC_HDR)

typedef struct {
    long off;
    uint16_t len;
    uint16_t count;      /* what the question's tokens in it are worth */
} cand_t;

/* The best `max` turns, by what the question's tokens in them are worth. A tie
 * goes to the newer turn, which is the one already nearer the window. */
static void offer(cand_t *best, uint16_t *n, uint16_t max, long off,
                  uint16_t len, uint16_t count)
{
    uint16_t weakest = 0;

    if (*n < max) {
        best[*n].off = off;
        best[*n].len = len;
        best[*n].count = count;
        (*n)++;
        return;
    }

    for (uint16_t i = 1; i < *n; i++) {
        if (best[i].count < best[weakest].count)
            weakest = i;
    }
    if (count > best[weakest].count) {
        best[weakest].off = off;
        best[weakest].len = len;
        best[weakest].count = count;
    }
}

/* What one of the question's tokens is worth in the turn that holds it: its
 * rarity in the window, not the fact that it matched. A word every turn in the
 * window holds - the phrasing a person repeats, or the words their question
 * shares with the answer it once got - says nothing about which turn is meant,
 * and counting it was how a question came back with the last turn that asked
 * it. A word one turn holds is the name of what was asked for. */
static uint16_t worth_of(uint16_t df)
{
    return df ? (uint16_t)(KNOT_MEM_WORTH / df) : KNOT_MEM_WORTH;
}

/* Which of the question's tokens this turn holds, and what they are worth.
 * `rarest` receives the smallest document frequency among the matched tokens:
 * it is the whole of the admission test, because a hit that holds only words
 * most of the journal holds is not evidence of anything. */
static uint16_t score_turn(const char *entry, uint8_t ntok, const knot_tok_t *q,
                           uint16_t nq, const uint16_t *df, uint16_t *rarest)
{
    uint32_t score = 0;
    uint16_t best = 0xFFFFu;

    for (uint8_t i = 0; i < ntok; i++) {
        uint32_t hash = get32(entry + (size_t)i * KNOT_INDEX_ENTRY);
        uint16_t len = get16(entry + (size_t)i * KNOT_INDEX_ENTRY + 4);

        for (uint16_t k = 0; k < nq; k++) {
            if (q[k].hash == hash && q[k].len == len) {
                score += worth_of(df[k]);
                if (df[k] < best)
                    best = df[k];
                break;
            }
        }
    }

    *rarest = best;
    return score > 0xFFFFu ? 0xFFFFu : (uint16_t)score;
}

/* How many walked turns hold each of the question's tokens. This is the whole of
 * pass one: the count is what makes a word's weight in a window. */
static void count_df(const char *entry, uint8_t ntok, const knot_tok_t *q,
                     uint16_t nq, uint16_t *df)
{
    for (uint8_t i = 0; i < ntok; i++) {
        uint32_t hash = get32(entry + (size_t)i * KNOT_INDEX_ENTRY);
        uint16_t len = get16(entry + (size_t)i * KNOT_INDEX_ENTRY + 4);

        for (uint16_t k = 0; k < nq; k++) {
            if (q[k].hash == hash && q[k].len == len) {
                if (df[k] < 0xFFFFu)
                    df[k]++;
                break;
            }
        }
    }
}

/* One walk of the index chain, shared by both passes because the reading and the
 * two limits are the same work. Pass one counts how many walked turns hold each
 * of the question's tokens; pass two scores them against what pass one counted.
 * The second walk re-reads records the page cache already holds, so its bill is
 * the processor's and not the volume's. */
typedef struct {
    const knot_tok_t *q;
    uint16_t nq;
    uint16_t *df;        /* pass one: the count being built */
    cand_t *best;        /* pass two: the pool being filled */
    uint16_t max;
    uint16_t nbest;
    uint16_t turns;      /* turns walked so far, the window rarity is measured in */
    long floor_off;
    uint32_t scan;
    bool scoring;
} walk_t;

/* The index page still in RAM stands at the newest place in the chain, at an
 * offset no record on the volume can hold. */
#define KNOT_INDEX_PENDING (-1L)

/* One page of the index: the turns it names, in the order they were said.
 * Answers whether a limit cut it short, which is the one thing the caller has to
 * know - a page half read is not part of the window, because the pass that
 * scores would otherwise count turns the pass that measured never saw. */
static bool walk_page(walk_t *w, const char *buf, long got, uint8_t turns,
                      uint32_t *walked)
{
    long pos = KNOT_INDEX_HEADER;

    for (uint8_t t = 0; t < turns && pos + KNOT_INDEX_TURN <= got; t++) {
        long turn_off = (long)get32(buf + pos);
        uint16_t turn_len = get16(buf + pos + 4);
        uint8_t ntok = (uint8_t)buf[pos + 6];
        const char *entry = buf + pos + KNOT_INDEX_TURN;

        pos += KNOT_INDEX_TURN;

        if (pos + (long)ntok * KNOT_INDEX_ENTRY > got)
            break;  /* a record cut short ends the walk, not the lookup */

        pos += (long)ntok * KNOT_INDEX_ENTRY;

        if (*walked >= w->scan) {
            g_last.stop = KNOT_MEM_STOP_SCAN;
            return true;
        }
        *walked += ntok;
        g_last.walked += ntok;

        /* What the prompt already carries verbatim is not news, and a slot
         * spent on it is a slot the window loses. It is also not evidence of
         * rarity, so both passes skip exactly the same turns. */
        if (w->floor_off >= 0 && turn_off >= w->floor_off)
            continue;

        /* A node is a summary, and a summary repeats the words of the turns it
         * stands in for by design. Counting it as a turn would make every fact a
         * session closed on look common - and the window after a reboot is often
         * the seal and one turn, where that is the difference between a recall
         * and "nothing under those words". So a node is a place a word can be
         * found and not evidence of how common it is: it takes no part in the
         * rarity the rule measures, in either pass. */
        bool seed = knot_log_is_seed(turn_off);

        if (!w->scoring) {
            if (!seed) {
                w->turns++;
                count_df(entry, ntok, w->q, w->nq, w->df);
            }
            continue;
        }

        uint16_t rarest = 0;
        uint16_t score = score_turn(entry, ntok, w->q, w->nq, w->df, &rarest);

        /* The bound the rule admits against. A window shorter than the divisor
         * has no quarter to express: with three turns in it the quotient is
         * zero and no word at all would be admitted, which on a board that has
         * just been told something is every question asked about it. What such a
         * window can still say is which of its words is rarer, so its own
         * minimum carries the rule - a word every turn holds is a topic, and
         * that is the case the divisor exists to put aside. */
        uint32_t allowed = w->turns / KNOT_MEM_RARE;

        if (allowed == 0)
            allowed = 1;

        /* Admissible or not at all. A turn whose only overlap with the
         * question is words a quarter of the journal also holds is a turn
         * about the same topic, not the answer to it - and the board's own
         * "I do not know" is the one record that matches a follow-up best
         * while carrying no fact whatsoever. Rarity ranks; this admits.
         * Nodes are prose already: a sealed session may leave only the
         * resume on flash, so rarity against turn count would silence them. */
        if (score > 0 && (seed || rarest <= allowed))
            offer(w->best, &w->nbest, w->max, turn_off, turn_len, score);
    }

    return false;
}

/* Answers the offset of the oldest record this walk finished, which is the
 * window the next pass may score against: a turn scored against a count that
 * never saw it would look as rare as its own name. */
static long walk_index(walk_t *w, uint32_t began, uint16_t budget_ms,
                       long stop_at)
{
    knot_index_page_t pending;
    uint32_t walked = 0;
    long last = 0;
    bool done = false;
    long off;

    /* The newest page of the index is the one still in RAM: the turns said since
     * the batch was last written. It is walked first and in place, because a
     * fact said a minute ago is exactly what a person asks a board to remember,
     * and a walk that started at the last written record answered nothing about
     * it. It has no offset of its own, so it stands at the newest place in the
     * chain - a negative one, which no record on the volume can hold. */
    knot_log_pending_index(&pending);

    if (pending.turns > 0) {
        if (walk_page(w, pending.bytes, (long)pending.len, pending.turns,
                      &walked))
            return last;   /* the newest page cut: no window to score against */

        last = KNOT_INDEX_PENDING;

        if (stop_at == KNOT_INDEX_PENDING)
            done = true;
    }

    for (off = knot_log_index_tail(); off > 0 && !done; ) {
        char *buf = RECORD_PAYLOAD;
        uint32_t began_read = knot_time_mono_ms();
        long at = off;
        long got = knot_log_read_record_whole(off, g_record, KNOT_INDEX_PAYLOAD);
        uint8_t turns = 0;
        bool cut;

        g_last.vol_ms += knot_time_mono_ms() - began_read;

        /* The clock, because the chain is a pointer walk and the volume charges
         * per link, not per byte: one more record is tens of milliseconds
         * whether it holds one turn or six. A ceiling in entries therefore turns
         * into an unbounded wait as the journal grows, and this is the bound a
         * person actually waits behind.
         *
         * The candidates found so far still have to be checked against the
         * journal, at about the same price each, so that bill is reserved before
         * another record is read. Without the reserve the walk spends the whole
         * budget and every hit found is dropped unverified on the way out. */
        if (budget_ms) {
            uint32_t spent = knot_time_mono_ms() - began;
            uint32_t each = g_last.records ? g_last.vol_ms / g_last.records : 0;
            uint32_t reserve = each * w->nbest;

            if (spent + reserve >= budget_ms) {
                g_last.stop = KNOT_MEM_STOP_TIME;
                done = true;
                break;
            }
        }

        if (got < KNOT_INDEX_HEADER)
            break;      /* an index that does not read is not one to guess at */

        off = (long)get32(buf);
        turns = (uint8_t)buf[4];
        g_last.read += (uint32_t)got;
        g_last.records++;

        cut = walk_page(w, buf, got, turns, &walked);

        /* A record whose turns were all read is part of the window; one the
         * limits cut in half is not, because the next pass would score turns
         * this one never counted. */
        if (!cut)
            last = at;
        else
            done = true;

        if (stop_at && at == stop_at)
            done = true;
    }

    if (!done)
        g_last.stop = KNOT_MEM_STOP_END;

    return last;
}

uint16_t knot_mem_lookup(const char *text, size_t len, long floor_off,
                         knot_hit_t *out, uint16_t max, uint32_t scan,
                         uint16_t budget_ms)
{
    knot_tok_t q[KNOT_TOKENS_MAX];
    cand_t best[KNOT_HITS_MAX];
    uint16_t df[KNOT_TOKENS_MAX];
    uint16_t nq, nbest = 0;

    knot_mem_seen_clear();

    if (!text || !out || max == 0)
        return 0;
    if (max > KNOT_HITS_MAX)
        max = KNOT_HITS_MAX;

    nq = knot_mem_tokens(text, len, q, KNOT_TOKENS_MAX);
    if (nq == 0)
        return 0;

    uint32_t began = knot_time_mono_ms();

    g_last.budget_ms = budget_ms;

    /* Two walks over one window, and the bulk of the clock to the first: it is
     * the one that pays the volume, while the second re-reads records the page
     * cache now holds. Measured here, a record the cache holds costs a
     * millisecond and one that missed costs twenty-five. */
    memset(df, 0, sizeof df);

    walk_t w = {
        .q = q, .nq = nq, .df = df, .best = best, .max = max,
        .floor_off = floor_off, .scan = scan, .scoring = false,
    };
    long window = walk_index(&w, began, (uint16_t)(budget_ms - budget_ms / 3u), 0);

    if (window == 0)
        return 0;   /* no index to read: nothing to score against */

    /* How rare a word has to be is a fraction of the window the first pass read,
     * so that count is what the second pass admits against. */
    g_last.turns = w.turns;

    w.scoring = true;
    walk_index(&w, began, budget_ms, window);
    nbest = w.nbest;


    /* The index is advisory: an entry names an offset the journal may no longer
     * hold as a turn of that length, and a prompt is not the place to find out.
     * What survives the check is offered; a hole is not filled.
     *
     * The check costs a read of its own, so it runs under the same clock as the
     * walk: a bound that covers the walk and not the checks around it is not a
     * bound on what a turn waits for. Measured here, four candidates were three
     * hundred milliseconds - as much again as the walk that found them. */
    uint16_t n = 0;

    for (uint16_t i = 0; i < nbest; i++) {
        if (budget_ms && knot_time_mono_ms() - began >= budget_ms) {
            g_last.stop = KNOT_MEM_STOP_TIME;
            break;
        }

        if (!knot_log_hit_at(best[i].off, best[i].len, &out[n]))
            continue;

        n++;
    }

    g_last.hits = n;
    g_last.ms = knot_time_mono_ms() - began;
    return n;
}

/* What the last lookup cost, so the board can be asked rather than guessed at:
 * entries walked, records read, bytes read, wall time and turns offered.
 *
 * Time is the number that decides a budget. The walk is synchronous inside
 * assembly, so its milliseconds are added to every turn that questions
 * something, and a ceiling chosen without them is a ceiling chosen by feel.
 * Records are counted apart from bytes because the volume charges per record,
 * not per byte: the same walk over the same bytes costs four times as much when
 * the index is spread over four times as many records, which is what a journal
 * many sessions long looks like. */
void knot_mem_stats(knot_mem_cost_t *out)
{
    if (out) {
        out->walked = g_last.walked;
        out->read = g_last.read;
        out->records = g_last.records;
        out->ms = g_last.ms;
        out->vol_ms = g_last.vol_ms;
        out->turns = g_last.turns;
        out->hits = g_last.hits;
        out->spliced = g_last.spliced;
        out->budget_ms = g_last.budget_ms;
        out->stop = g_last.stop;
    }
}

void knot_mem_seen_clear(void)
{
    memset(&g_last, 0, sizeof g_last);
}

void knot_mem_spliced(uint16_t n)
{
    g_last.spliced = n;
}

/* ---- recall, for the model's own question --------------------------------- */

/* A turn record's header is six bytes at most - a stamped turn carries a clock
 * and both shapes carry the question's length - and the reader asks for its
 * length rather than assuming one, so the buffer only has to be large enough for
 * the larger shape. */
#define TURN_HEAD_MAX 8u

/* One hit as text. A turn is the question and then the answer, because an answer
 * without its question is a fact with no subject and a recall that returns one
 * cannot be judged. Both halves come out of the record, whose header says how
 * long the question is; the answer runs to the end.
 *
 * A node is prose already, and the only thing its record's header holds is where
 * the prose starts. Both are cut on a character edge, since the result goes into
 * a JSON string next. */
static size_t hit_text(const knot_hit_t *hit, char *out, size_t cap)
{
    char head[TURN_HEAD_MAX];
    uint32_t skip;
    uint32_t want;
    long got;

    if (cap < 2)
        return 0;

    if (hit->kind == KNOT_HIT_SEED) {
        skip = hit->head;
    } else {
        uint32_t epoch = 0;
        uint16_t h = knot_log_turn_head(hit->off, hit->len, &epoch);

        if (h == 0 || h > sizeof head || (uint32_t)h >= hit->len)
            return 0;
        skip = h;
    }

    if (skip >= hit->len)
        return 0;

    /* Read as much of the payload as the caller can take, from the first word: a
     * cap that cuts the tail still leaves something the model can tell apart
     * from the other hits. */
    want = (uint32_t)hit->len - skip;
    if (want > cap - 1)
        want = (uint32_t)cap - 1;

    got = knot_log_read(hit->off + (long)skip, out, want);
    if (got <= 0)
        return 0;

    return knot_text_whole(out, (size_t)got);
}

/* How much of a record is read to decide whether a node covers it: enough words
 * to tell one subject from another, and small enough that four hits on one turn
 * cost less than a single index record. */
#define COVER_BYTES 256u

/* Whether the prose a node carries says anything the record it stands in for
 * says. A node claims a band, and a band is what the prompt is told it can stop
 * showing - but the claim is only worth its words. A condenser that answers with
 * one character still writes a node, still names its band, and still says
 * nothing; trusting the band alone then deletes the only copy of the fact, which
 * is a loss that looks exactly like an honest "I do not know".
 *
 * Nothing here is semantic: one shared word is enough to call it coverage, and a
 * node that shares none is a stub whatever its band says. */
bool knot_mem_covers(long off, uint16_t len, uint16_t head, const knot_hit_t *hit)
{
    static char prose[COVER_BYTES];
    static char said[COVER_BYTES];
    knot_tok_t mine[KNOT_TOKENS_MAX];
    knot_tok_t theirs[KNOT_TOKENS_MAX];
    uint32_t want, got;
    uint16_t mine_n, theirs_n;
    size_t at;

    if (len <= head || head >= COVER_BYTES)
        return false;

    want = (uint32_t)len - head;
    if (want > sizeof prose - 1)
        want = sizeof prose - 1;

    got = (uint32_t)knot_log_read(off + (long)head, prose, want);
    if (got == 0)
        return false;

    at = knot_text_whole(prose, got);
    mine_n = knot_mem_tokens(prose, (uint16_t)at, mine, KNOT_TOKENS_MAX);

    at = hit_text(hit, said, sizeof said);
    theirs_n = knot_mem_tokens(said, (uint16_t)at, theirs, KNOT_TOKENS_MAX);

    if (mine_n == 0 || theirs_n == 0)
        return false;

    for (uint16_t i = 0; i < mine_n; i++)
        for (uint16_t k = 0; k < theirs_n; k++)
            if (mine[i].hash == theirs[k].hash && mine[i].len == theirs[k].len)
                return true;

    return false;
}

size_t knot_mem_recall(const char *q, size_t qn, char *out, size_t cap,
                       uint16_t max, uint32_t scan, uint16_t budget_ms)
{
    knot_hit_t hits[KNOT_HITS_MAX];
    uint16_t n;
    size_t at = 0;

    if (!out || cap == 0)
        return 0;

    out[0] = '\0';
    n = knot_mem_lookup(q, qn, -1, hits, max, scan, budget_ms);

    /* Newest first is what the walk returns, and what a person means when they
     * say "the one I told you": the most recent mention of a name is the one
     * that governs. */
    for (uint16_t i = 0; i < n; i++) {
        size_t sep = at > 0 ? 1u : 0u;
        size_t got;

        if (at + sep + 2 >= cap)
            break;   /* no room for a separator, a character and the terminator */

        got = hit_text(&hits[i], out + at + sep, cap - at - sep);
        if (got == 0)
            continue;   /* an unreadable hit leaves no separator behind */

        if (sep)
            out[at] = '\n';
        at += sep + got;
        out[at] = '\0';
    }

    return at;
}
