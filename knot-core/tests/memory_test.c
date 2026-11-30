/* L0: what the board can find again, and what it refuses to claim.
 *
 * Retrieval is literal - a name, a code, a pair of ideographs - and the promise
 * it has to keep is narrow but load-bearing: when a person asks about something
 * they said earlier, the turn that said it comes back, and a question about
 * something nobody said comes back empty rather than with a neighbouring turn.
 *
 * The walk reads a real journal on the host's volume, because the index, the
 * rarity count and the admission rule are one path and a stub would test none of
 * them. */

#include "knot/memory.h"
#include "knot/store.h"
#include "knot_internal.h"
#include "host.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static unsigned g_checks;
static unsigned g_failures;

static void probe(const char *name, bool ok)
{
    g_checks++;

    if (ok)
        return;

    g_failures++;
    fprintf(stderr, "  %s\n", name);
}

static knot_store_t *g_flash;

/* A journal whose third turn carries the facts every case below asks about.
 *
 * Eight turns, because the admission rule wants a window of at least four: a
 * word one turn holds is a quarter of a four-turn window, and a word that common
 * is not evidence of anything. A fixture below that floor would be testing the
 * floor rather than the recall. */
static const char *const TURNS[][2] = {
    { "今天天气怎么样", "外面阴着，没有下雨。" },
    { "帮我看看还剩多少空间", "内部 flash 还剩很多，卡上没有插。" },
    { "记住：板子的代号是白鹭-3，校验数 4719", "好。" },
    { "画个圆", "画好了，一个红色的圆。" },
    { "语音还能用吗", "麦克风在听，喇叭空闲。" },
    { "明天提醒我买电池", "记下了，明天这个时候提醒你。" },
    { "你叫什么", "我是 Knot。" },
    { "晚安", "晚安，明天见。" },
};

#define TURNS_N (sizeof TURNS / sizeof TURNS[0])

/* The first `count` turns, whose index entries sit in the batch until it fills:
 * whether the walk reads them is what `count` decides. */
static bool seed_turns(size_t count)
{
    if (!g_flash || knot_log_init(g_flash) != 0 || knot_log_reset() != 0)
        return false;
    if (knot_log_open_session(knot_session_epoch()) != 0)
        return false;

    for (size_t i = 0; i < count; i++) {
        const char *q = TURNS[i][0];
        const char *a = TURNS[i][1];

        if (knot_log_append(q, (uint16_t)strlen(q), a, (uint16_t)strlen(a)) != 0)
            return false;
    }
    return knot_log_count() == count;
}

static bool seeded(void)
{
    return seed_turns(TURNS_N);
}

static uint16_t look(const char *q, knot_hit_t *hits, uint16_t max)
{
    return knot_mem_lookup(q, strlen(q), -1, hits, max, 1000, KNOT_MEM_MS_AUTO);
}

/* The name a person used comes back with the turn that said it, and the text
 * carries the answer rather than only the question. */
static void a_name_finds_the_turn_that_said_it(void)
{
    knot_hit_t hits[KNOT_HITS_MAX];
    char text[512];
    bool ok = seeded();
    uint16_t n = ok ? look("白鹭", hits, KNOT_HITS_MAX) : 0;
    size_t got = n ? knot_mem_recall("白鹭", 6, text, sizeof text, KNOT_HITS_MAX,
                                     1000, KNOT_MEM_MS_AUTO) : 0;

    probe("recall: the journal holds eight turns", ok);
    probe("recall: a name finds the turn that said it", n == 1);
    probe("recall: and the remember turn is the one",
          n == 1 && hits[0].kind == KNOT_HIT_TURN);
    probe("recall: the prose comes back whole",
          got > 0 && strstr(text, "白鹭-3") != NULL);
    probe("recall: the answer comes with the question",
          got > 0 && strstr(text, "好。") != NULL);
}

/* A number is a token of its own, which is what makes a checksum askable. */
static void a_number_is_its_own_token(void)
{
    knot_hit_t hits[KNOT_HITS_MAX];
    bool ok = seeded();
    uint16_t n = ok ? look("4719", hits, KNOT_HITS_MAX) : 0;

    probe("recall: a number finds its turn", n == 1);
    probe("recall: and it is a turn, not a summary",
          n == 1 && hits[0].kind == KNOT_HIT_TURN);
}

/* A word nobody said is a question with no answer, not a nearby turn: the
 * failure that matters is a confident reply about the wrong subject. */
static void a_word_nobody_said_finds_nothing(void)
{
    knot_hit_t hits[KNOT_HITS_MAX];
    bool ok = seeded();
    uint16_t n = ok ? look("蓝鲸座", hits, KNOT_HITS_MAX) : 0;

    probe("recall: a word no turn holds finds nothing", n == 0);
}

/* A fact said a moment ago is the one a person asks about, and it is in the
 * journal before it is in the index: entries leave in a batch. The walk reads
 * the page still in RAM, so a question about the last thing said is answered
 * rather than met with "nothing under those words". */
static void a_fact_said_a_moment_ago_is_found(void)
{
    knot_hit_t hits[KNOT_HITS_MAX];
    bool ok = seed_turns(5);
    uint16_t n = ok ? look("白鹭", hits, KNOT_HITS_MAX) : 0;

    probe("recall: a fact in the batch nobody has written yet is found", n == 1);
    probe("recall: and the turn that said it is offered",
          n == 1 && hits[0].kind == KNOT_HIT_TURN);
}

/* The rarity rule admits against a quarter of the window, and a window smaller
 * than the divisor has no quarter in it: three turns divide to zero, and a bound
 * of zero admits nothing at all. On a board that has just been told something
 * that is every question asked about it, so a window too small to have a quarter
 * admits its rarest word instead. */
static void a_small_window_still_admits_its_rarest_word(void)
{
    const char *q = "板子的代号是白鹭-3";
    knot_hit_t hits[KNOT_HITS_MAX];
    bool ok = seed_turns(0);

    ok = ok && knot_log_append(q, (uint16_t)strlen(q), "好。", 6) == 0;
    uint16_t n = ok ? look("白鹭", hits, KNOT_HITS_MAX) : 0;

    probe("recall: one turn is enough to be asked about", n == 1);
}

/* The other half of the same rule: a word every turn of the window holds is what
 * the window is about, not the answer to a question about it. */
static void a_small_window_rejects_a_word_it_all_holds(void)
{
    const char *first = "今天的天气怎么样";
    const char *second = "明天的天气呢";
    knot_hit_t hits[KNOT_HITS_MAX];
    bool ok = seed_turns(0);

    ok = ok && knot_log_append(first, (uint16_t)strlen(first), "阴着。", 9) == 0;
    ok = ok && knot_log_append(second, (uint16_t)strlen(second), "晴。", 6) == 0;

    uint16_t n = ok ? look("天气", hits, KNOT_HITS_MAX) : 0;

    probe("recall: a word both turns hold is not an answer", n == 0);
}

/* A node is a summary, and a summary repeats the words it summarises by design.
 * Counting it as a turn would let the seal a session was closed with make every
 * fact in it look common - and right after a reboot that seal is most of what
 * the window holds, so the words a person asks about would be refused exactly
 * when the board is asked to remember them. */
static void a_seal_does_not_make_a_fact_common(void)
{
    const char *fact = "记住：仓库暗号是青鹭-7";
    const char *resume = "本段说过仓库暗号是青鹭-7，以后按这个回答。";
    knot_hit_t hits[KNOT_HITS_MAX];
    bool ok = seed_turns(0);

    ok = ok && knot_log_append(fact, (uint16_t)strlen(fact), "好。", 6) == 0;
    ok = ok && knot_log_close_session(resume, (uint16_t)strlen(resume),
                                      0, 0, (uint16_t)strlen(resume),
                                      "memory/band-0001.txt") == 0;

    /* The reboot that follows a session is the state the question is asked in:
     * both records on the volume, both in the chain, nothing in RAM. */
    ok = ok && knot_log_init(g_flash) == 0;

    uint16_t n = ok ? look("青鹭", hits, KNOT_HITS_MAX) : 0;
    bool said = false;

    /* The turn itself, not only the seal that mentions it: a recall that returns
     * the resume has the words but not the thing that was said, and the question
     * "what did I tell you" is answered by the turn. */
    for (uint16_t i = 0; i < n; i++)
        said = said || hits[i].kind == KNOT_HIT_TURN;

    probe("recall: the seal a session closed with does not hide its own fact",
          said);
}

/* A summary is the only copy of the session it replaced, and what a person asks
 * about afterwards are the names in it. A node's record carries no other entry,
 * so its budget is what one page holds rather than a sixth of one: a summary of
 * the width the condenser writes is indexed end to end, and the name in its
 * middle is not the one thinned away. */
static void a_summary_is_indexed_whole(void)
{
    const char *resume =
        "用户点名只在对话里记住、不落盘的三件事：板子代号白鹭-3，校验数 4719，"
        "城市汕头。以后问「板子叫什么」「校验数是多少」「你在哪个城市」时，"
        "按原话答白鹭-3、4719、汕头。";
    knot_hit_t hits[KNOT_HITS_MAX];
    bool ok = seed_turns(0);

    ok = ok && knot_log_append("记住这个", (uint16_t)strlen("记住这个"),
                               "好。", 6) == 0;
    ok = ok && knot_log_close_session(resume, (uint16_t)strlen(resume),
                                      0, 0, (uint16_t)strlen(resume),
                                      "memory/band-0001.txt") == 0;
    ok = ok && knot_log_init(g_flash) == 0;

    uint16_t code = ok ? look("代号", hits, KNOT_HITS_MAX) : 0;
    uint16_t city = ok ? look("汕头", hits, KNOT_HITS_MAX) : 0;

    probe("recall: a name in the middle of a summary is found", code >= 1);
    probe("recall: and the one at its end is found too", city >= 1);
}

/* A one-letter run is the tail of a word the reader gave up on, and indexing it
 * matches the inside of names. It is not a question anyone asks. */static void a_single_letter_is_not_a_word(void)
{
    knot_tok_t toks[KNOT_TOKENS_MAX];
    uint16_t n = knot_mem_tokens("a b 7 4719", 10, toks, KNOT_TOKENS_MAX);

    probe("tokens: one letter is dropped, one digit is kept", n == 2);
}

/* A language written with spaces has no ideograph pairs, so there is no second
 * claim to share the budget with: twelve English words are twelve tokens, not
 * the eight the pair share used to cap them at. */
static void english_words_take_the_full_budget(void)
{
    knot_tok_t toks[KNOT_TOKENS_MAX];
    const char *said = "one two three four five six seven eight nine ten eleven twelve";
    uint16_t n = knot_mem_tokens(said, strlen(said), toks, KNOT_TOKENS_MAX);

    probe("budget: twelve english words are all indexed", n == 12);
}

/* Whether a word a person would ask with reaches the index: the same reader runs
 * over the turn and the question, so a match is the token being in both. */
static bool holds(const knot_tok_t *toks, uint16_t n, const char *word)
{
    knot_tok_t q[KNOT_TOKENS_MAX];
    uint16_t qn = knot_mem_tokens(word, strlen(word), q, KNOT_TOKENS_MAX);

    for (uint16_t i = 0; i < qn; i++)
        for (uint16_t k = 0; k < n; k++)
            if (q[i].hash == toks[k].hash && q[i].len == toks[k].len)
                return true;

    return false;
}

/* A turn longer than the budget is thinned, and thinning from the front is what
 * used to happen: a sentence of forty characters was indexed up to the twenty
 * first and the rest of it was a place a question could not reach, which is
 * every fact said at the end of a sentence. The budget now spreads over the
 * whole text, so a word in the middle and the word it ends on both survive.
 *
 * Not every word survives - a turn with twice the budget's worth of pairs loses
 * some, and which ones is not promised. What is promised is that the loss is a
 * spread and not a cut. */
static void a_long_turn_is_thinned_not_cut(void)
{
    const char *said = "记住三件事，只回「好」，不要写进任何文件：这块板子的代号"
                       "是白鹭-3，校验数是 4719，城市是汕头。";
    knot_tok_t toks[KNOT_TOKENS_MAX];
    uint16_t n = knot_mem_turn(said, (uint16_t)strlen(said), "好。", 6, toks,
                               KNOT_TOKENS_MAX);

    probe("budget: a long turn spends the budget and no more",
          n == KNOT_TOKENS_MAX);
    probe("budget: a word from the middle of it is indexed",
          holds(toks, n, "板子") && holds(toks, n, "代号"));
    probe("budget: the word it ends on is indexed", holds(toks, n, "汕头"));
    probe("budget: and its numbers are, which are not prose",
          holds(toks, n, "4719"));
}

/* The cap on the identifier claim: a turn that is all numbers still leaves the
 * prose its words, because a turn nobody can ask a word about is not indexed at
 * all. */
static void a_wall_of_numbers_leaves_the_prose_a_voice(void)
{
    const char *said = "4719 8624 5884 1212 3030 4040 5050 6060 7070 8080 "
                       "校验数是这个";
    knot_tok_t toks[KNOT_TOKENS_MAX];
    uint16_t n = knot_mem_turn(said, (uint16_t)strlen(said), "", 0, toks,
                               KNOT_TOKENS_MAX);

    probe("budget: numbers cannot take the whole budget",
          n <= KNOT_TOKENS_MAX && holds(toks, n, "校验"));
}

/* A turn that fits keeps everything: the budget is a ceiling, not a diet, and a
 * short question indexed at half its words would be a board that forgets what it
 * was just told. */
static void a_turn_that_fits_keeps_every_word(void)
{
    const char *said = "板子的代号是白鹭-3";
    knot_tok_t toks[KNOT_TOKENS_MAX];
    uint16_t n = knot_mem_turn(said, (uint16_t)strlen(said), "好。", 6, toks,
                               KNOT_TOKENS_MAX);

    probe("budget: a short turn keeps its pairs and its code",
          holds(toks, n, "板子") && holds(toks, n, "代号") &&
          holds(toks, n, "白鹭") && holds(toks, n, "-3"));
}

/* The clock is why a retrieval can stop early, and the report has to say which
 * ceiling stopped it: a bounded walk that reports "the end of the journal" is a
 * reading a person would act on. */
static void a_stopped_walk_names_the_ceiling(void)
{
    knot_mem_cost_t cost = { 0 };
    knot_hit_t hits[KNOT_HITS_MAX];
    bool ok = seeded();

    if (ok)
        (void)look("板子", hits, KNOT_HITS_MAX);

    knot_mem_stats(&cost);

    probe("recall: the walk says what it spent", ok && cost.walked > 0);
    probe("recall: and why it stopped",
          ok && (cost.stop == KNOT_MEM_STOP_END || cost.stop == KNOT_MEM_STOP_SCAN));
}

/* The four decisions the memory makes about itself, each answered without a
 * record behind it: the share of a budget it claims, the span a fold takes, the
 * stretch of the journal a band covers, and whether a resume is about the turns
 * it replaces. They are the loop's only view of how a fold is shaped, so a change
 * here is the change that reaches the prompt. */
static void the_memory_owns_its_own_arithmetic(void)
{
    /* One node is the floor: below it the prompt would carry a line saying a
     * memory exists instead of the memory. */
    probe("plan: a tiny budget still holds one node",
          knot_memory_seed_share(0) == KNOT_SEED_MIN);
    probe("plan: a wide budget is a share of it",
          knot_memory_seed_share(KNOT_SEED_SHARE * 10000u) == 10000u);

    /* A fold never reaches into the turns `keep` protects. */
    bool ok = seeded();

    probe("plan: a fold with nothing to take takes nothing",
          ok && knot_memory_absorb(0, 0, 4096) == 0);
    probe("plan: the turns kept are not the fold's",
          ok && knot_memory_absorb(2, 2, 4096) == 0);
    probe("plan: a budget too small for one turn folds nothing",
          ok && knot_memory_absorb(8, 0, 1) == 0);

    uint16_t span = ok ? knot_memory_absorb(8, 0, 1u << 20) : 0;

    probe("plan: a budget that holds every turn folds every unprotected one",
          ok && span == 8);

    /* A band names the oldest stretch the fold took, both ends: one end alone
     * would name a band one turn wide at the wrong end of it. */
    uint32_t from = 0, to = 0;

    if (ok)
        knot_memory_band(2, &from, &to);

    probe("plan: a band covers a stretch, not a point",
          ok && from > 0 && to > from);

    uint32_t none_from = 1, none_to = 1;

    knot_memory_band(0, &none_from, &none_to);
    probe("plan: a fold of nothing names no band",
          none_from == 0 && none_to == 0);

    /* A resume that shares no word with what it replaces is an acknowledgement,
     * and sealing on it would delete the turns it was meant to carry. */
    probe("plan: a resume about nothing covers nothing",
          !knot_memory_resume_covers("ok", 2, 8));
    probe("plan: a resume speaking of the turns covers them",
          ok && knot_memory_resume_covers("白鹭", 6, 8));

    /* A one-turn window has no cross-turn evidence: a paraphrase that shares no
     * token is not a silence, and the seal still writes the band that holds the
     * turn. The old guard refused this close and left the session open. */
    bool one = seed_turns(1);
    char file[KNOT_SESSION_NAME_MAX + 1];

    probe("plan: a one-turn resume need not share a word",
          one && knot_memory_resume_covers("总结", 6, 1));
    probe("plan: a one-turn seal is written",
          one && knot_memory_seal("总结", 6, 1, 0, file, sizeof file)
                 == KNOT_WRITE_OK);

    /* An empty window is not a window whose turns were lost. */
    bool empty = seed_turns(0);

    probe("plan: closing an empty window is not a loss",
          empty && knot_memory_resume_covers("总结", 6, 0));
}

int main(void)
{
    g_flash = knot_store_open();

    probe("memory: the volume opens", g_flash != NULL);

    if (g_flash) {
        a_name_finds_the_turn_that_said_it();
        a_number_is_its_own_token();
        a_word_nobody_said_finds_nothing();
        a_fact_said_a_moment_ago_is_found();
        a_small_window_still_admits_its_rarest_word();
        a_small_window_rejects_a_word_it_all_holds();
        a_seal_does_not_make_a_fact_common();
        a_summary_is_indexed_whole();
        a_single_letter_is_not_a_word();
        english_words_take_the_full_budget();
        a_long_turn_is_thinned_not_cut();
        a_wall_of_numbers_leaves_the_prose_a_voice();
        a_turn_that_fits_keeps_every_word();
        a_stopped_walk_names_the_ceiling();
        the_memory_owns_its_own_arithmetic();
    }

    if (g_failures) {
        fprintf(stderr, "memory: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("memory: %u checks passed\n", g_checks);
    return 0;
}
