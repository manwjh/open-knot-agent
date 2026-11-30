/* L0: what a journal that was cut short must look like after the next boot.
 *
 * This is the one path in the firmware that runs exactly when something already
 * went wrong, and until now nothing called it. `knot_log_init` walks the volume,
 * finds the first record whose frame does not read whole, and truncates the
 * journal there - so the next append lands on the boundary rather than behind a
 * half record, which would make every record after it unreadable.
 *
 * The cut is made on the medium, not by a reset: a torn record is a record whose
 * frame claims more bytes than the volume holds, and that is what truncating
 * part-way into the newest record leaves behind. */

#include "knot/store.h"
#include "knot/knot.h"
#include "knot_internal.h"
#include "host.h"
#include "text/text.h"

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

/* `knot_log_reset` truncates through the store the last init named, so the boot
 * that gives it a volume comes first. */
static bool boot(void)
{
    return knot_log_init(g_flash) == 0 && knot_log_reset() == 0;
}

/* Two turns, then the second one cut four bytes into its frame: its header is
 * there, its payload and checksum are not. */
static void scan_drops_a_torn_tail(void)
{
    bool ok = boot();

    ok = ok && knot_log_append("q1", 2, "a1", 2) == 0;
    /* Where the second record begins is exactly where the first one ended, so
     * this is the boundary the boot has to come back to - no frame arithmetic
     * and no assumption about the header's size. */
    long second = knot_store_tail(g_flash);

    ok = ok && knot_log_append("q2", 2, "a2", 2) == 0;
    ok = ok && knot_log_count() == 2;

    long newest = -1;
    uint16_t len = 0;
    ok = ok && knot_log_turn(0, &newest, &len) == 0 && newest > 0;

    probe("journal: two whole turns are two turns", ok);

    /* The power stops here: everything from a few bytes into the frame is
     * missing, which is what a write interrupted at the wrong instant leaves. */
    probe("journal: the cut leaves a frame shorter than it claims",
          knot_store_truncate(g_flash, newest + 4) == 0);

    ok = knot_log_init(g_flash) == 0;

    probe("journal: the torn record is not counted", ok && knot_log_count() == 1);
    probe("journal: the volume is truncated where the whole record ended",
          knot_store_tail(g_flash) >= second);

    /* The boot that adopted the journal also indexed the turn the cut left, so
     * the tail moved: what has to hold is that the torn bytes are gone and the
     * newest record is the whole one, not that the volume is the same size it was
     * between the truncation and the index record written after it. */
    long recovered = -1;
    uint16_t recovered_len = 0;
    probe("journal: the newest record is the whole turn",
          knot_log_turn(0, &recovered, &recovered_len) == 0 && recovered > 0 &&
          recovered < second);

    /* The point of the truncation: what comes next reads as following the last
     * whole record, so the journal is still one unbroken line. */
    long after_boot = knot_store_tail(g_flash);
    ok = knot_log_append("q3", 2, "a3", 2) == 0;
    probe("journal: the next append lands after the boot's own records", ok &&
          knot_store_tail(g_flash) > after_boot);

    probe("journal: and reads back after another boot",
          knot_log_init(g_flash) == 0 && knot_log_count() == 2);
}

/* A volume that ends on a whole record must be left alone: the scan walking to
 * the end and truncating anyway would take a whole turn with it every boot. */
static void scan_keeps_a_whole_tail(void)
{
    bool ok = knot_log_init(g_flash) == 0;
    long tail = knot_store_tail(g_flash);
    size_t turns = knot_log_count();

    probe("journal: a whole tail is not truncated away",
          ok && knot_log_init(g_flash) == 0 &&
          knot_store_tail(g_flash) == tail && knot_log_count() == turns);
}

/* A turn enters the index six at a time and the batch waiting to be written lives
 * in RAM: a reboot between two batches leaves the turn in the journal and out of
 * the chain. The boot that adopts the volume indexes what the cut batch was
 * holding, which is what makes something said a minute before the power went
 * findable after it. */
static void scan_indexes_a_turn_the_reboot_left(void)
{
    static const char *const SAID[][2] = {
        { "今天忙吗", "不忙。" },
        { "帮我记个事", "你说。" },
        { "仓库的暗号是青鹭-7", "记下了。" },
        { "还有别的吗", "没有了。" },
        { "谢谢", "不客气。" },
    };
    bool ok = boot();

    for (size_t i = 0; ok && i < sizeof SAID / sizeof SAID[0]; i++)
        ok = knot_log_append(SAID[i][0], (uint16_t)strlen(SAID[i][0]),
                             SAID[i][1], (uint16_t)strlen(SAID[i][1])) == 0;

    /* Five turns never fill the batch of six, so their entries were still in RAM
     * when the power went, and a fresh init is that power going. */
    ok = ok && knot_log_init(g_flash) == 0;

    knot_hit_t hits[4];
    uint16_t found = ok ? knot_mem_lookup("青鹭", 6, -1, hits, 4, 1000,
                                          KNOT_MEM_MS_AUTO) : 0;

    probe("journal: a turn the reboot left out of the index is still found",
          found == 1 && hits[0].off > 0);
}

/* A node arrives at the index the same way a turn does, and the seal is the node
 * most likely to arrive without one: it is written after the session's own index
 * records were dropped, so the batch holding its entry is the only thing that
 * ever knew it. A boot that skipped the node lost the whole session. */
static void scan_indexes_a_node_the_reboot_left(void)
{
    const char *resume = "仓库暗号是青鹭-7，以后照这个叫。";
    uint16_t len = (uint16_t)strlen(resume);
    knot_hit_t hits[4];
    bool ok = boot() && knot_log_open_session(1) == 0 &&
              knot_log_close_session(resume, len, 0, 0, len,
                                     "memory/band-0001.txt") == 0;

    /* The node's entry was in the batch, and the batch was RAM: a fresh init is
     * the power going before it reached the chain. */
    ok = ok && knot_log_init(g_flash) == 0;

    uint16_t found = ok ? knot_mem_lookup("青鹭", 6, -1, hits, 4, 1000,
                                          KNOT_MEM_MS_AUTO) : 0;

    probe("journal: a seal the reboot left out of the index is still found",
          found == 1 && hits[0].off > 0 && hits[0].kind == KNOT_HIT_SEED);
}

/* Two turns and a seal, written by hand: `file` is what decides whether the card
 * holds a copy of those turns. */
static bool seal_two_turns(const char *file)
{
    if (knot_log_open_session(1) != 0)
        return false;
    if (knot_log_append("q1", 2, "a1", 2) != 0)
        return false;
    if (knot_log_append("q2", 2, "a2", 2) != 0)
        return false;

    return knot_log_close_session("resume", 6, 0, 0, 6, file) == 0;
}

/* The turns are dropped from internal flash only when the card holds them, and
 * the seal itself records which case it is: a seal that names a file points at a
 * band the card accepted, and one that names none leaves the slice on flash as
 * the only copy. Releasing that one would drop every turn of the session. */
static void release_refuses_an_unpathed_seal(void)
{
    bool ok = boot() && seal_two_turns(NULL);
    long sealed = knot_store_tail(g_flash);

    probe("seal: a seal with no file is written", ok);
    probe("seal: releasing it is refused",
          knot_log_release_closed_session() != 0);
    probe("seal: and nothing was taken off the volume",
          knot_store_tail(g_flash) == sealed);
}

static void release_drops_a_pathed_seal(void)
{
    bool ok = boot() && knot_log_open_session(1) == 0 &&
              knot_log_append("q1", 2, "a1", 2) == 0 &&
              knot_log_append("q2", 2, "a2", 2) == 0 &&
              knot_log_close_session("resume", 6, 0, 0, 6,
                                     "bands/1.md") == 0;
    long sealed = knot_store_tail(g_flash);

    ok = ok && knot_log_release_closed_session() == 0;

    probe("seal: a pathed seal releases the slice",
          ok && knot_store_tail(g_flash) < sealed);

    /* What is left is the seal and nothing else: no turn survived the release,
     * and the node the next session starts from did. */
    ok = knot_log_init(g_flash) == 0;
    probe("seal: the turns are gone and the seal is not",
          ok && knot_log_count() == 0 && knot_log_seeds() == 1);
}

/* A seal written while the clock had a fix carries the day and the band's file,
 * and both go into the line in front of the node. That line has to fit the slot
 * it is rendered into: a clipped line is a node the prompt cannot frame, and
 * assembly stops at it, so the whole memory is reported as out of view rather
 * than carried. The band name is a path, which is the widest it gets. */
static void seeds_carry_a_dated_node(void)
{
    static char prompt[4096];
    size_t n;
    uint16_t seen;
    bool ok = boot() && knot_log_open_session(1) == 0 &&
              knot_log_append("q1", 2, "a1", 2) == 0 &&
              knot_log_append("q2", 2, "a2", 2) == 0 &&
              knot_log_close_session("resume", 6, 0, 0, 6,
                                     "memory/band-0001.txt") == 0;

    knot_ctx_reset();
    seen = knot_ctx_seeds(sizeof prompt);

    n = knot_ctx_fill(NULL, prompt, sizeof prompt - 1);
    prompt[n] = '\0';

    probe("seeds: a dated node is carried",
          ok && knot_log_seeds() == 1 && seen == 1);
    probe("seeds: its segment reaches the prompt",
          strstr(prompt, "resume") != NULL);
    probe("seeds: and is not counted as out of view",
          strstr(prompt, "outside this view") == NULL);
}

/* A band is the file a node points at, so the bytes in it are the whole of what
 * a later reader can recover: every turn in the order it was said, each one a
 * question, a line break, its answer and a blank line. The band is walked from
 * the journal a piece at a time instead of assembled in a buffer first, so this
 * is the test that says the pieces still come out in that order, and that a
 * clock with a fix puts the day in front of a turn while a clock without one
 * puts nothing there. */
static void a_band_holds_its_turns_in_order(void)
{
    static char text[256];
    static const char want[] = "hello\nworld\n\nsecond\nanswer\n\n";

    knot_host_clock_none(true);

    bool ok = boot() && knot_log_open_session(1) == 0 &&
              knot_log_append("hello", 5, "world", 5) == 0 &&
              knot_log_append("second", 6, "answer", 6) == 0;

    long len = ok ? knot_log_save_band("memory/band-0001.txt", 1, 2) : -1;
    knot_file_t *f = len >= 0 ? knot_file_open("memory/band-0001.txt") : NULL;
    size_t n = 0;

    if (f) {
        long got = knot_file_read(f, 0, text, sizeof text);

        n = got > 0 ? (size_t)got : 0;
        knot_file_close(f);
    }

    probe("band: the two turns reach the file", len == (long)(sizeof want - 1));
    probe("band: in the order they were said",
          n == sizeof want - 1 && memcmp(text, want, n) == 0);

    /* The same band with a clock that has a fix: the day goes in front of each
     * turn, and the separator behind it is unchanged. */
    knot_host_clock_set(1793318400);
    ok = boot() && knot_log_open_session(1) == 0 &&
         knot_log_append("hello", 5, "world", 5) == 0 &&
         knot_log_append("second", 6, "answer", 6) == 0;

    len = ok ? knot_log_save_band("memory/band-0002.txt", 1, 2) : -1;
    f = len >= 0 ? knot_file_open("memory/band-0002.txt") : NULL;
    n = 0;

    if (f) {
        long got = knot_file_read(f, 0, text, sizeof text - 1);

        n = got > 0 ? (size_t)got : 0;
        text[n] = '\0';
        knot_file_close(f);
    }

    probe("band: a dated turn is the same turn with a day in front",
          len > (long)(sizeof want - 1) && n > 0 && text[0] == '[' &&
          strstr(text, "] hello\nworld\n\n[") != NULL &&
          n >= 8 && memcmp(text + n - 8, "answer\n\n", 8) == 0);

    knot_host_clock_none(false);
}

/* A wiped journal leaves its band files behind, and a node whose band write was
 * refused names none; the folder can therefore run ahead of the node count. With
 * the search as wide as the gap it once crossed, the board stopped naming bands
 * and kept every closed band on flash. The count is a starting point, not the
 * name. */
static void a_band_name_steps_past_the_files_a_release_left(void)
{
    static const char filler[] = "x";
    char name[KNOT_SESSION_NAME_MAX + 1];
    char second[KNOT_SESSION_NAME_MAX + 1];
    char third[KNOT_SESSION_NAME_MAX + 1];
    bool ok = boot() && knot_log_open_session(1) == 0 &&
              knot_log_append("q", 1, "a", 1) == 0;
    unsigned written = 0;

    /* A folder whose names run past the count by more than the old search could
     * take: 70 files, no node naming any of them. */
    for (unsigned i = 1; ok && i <= 70; i++) {
        char path[40];

        snprintf(path, sizeof path, "memory/band-%04u.txt", i);
        if (knot_file_write(path, filler, 1) != 1)
            break;

        written++;
    }

    probe("band: the folder takes the names a release left behind",
          ok && written == 70);

    probe("band: the folder's own count is what the board reads",
          knot_log_bands() == 70);

    size_t got = ok ? knot_log_band_name(name, sizeof name) : 0;

    probe("band: a folder ahead of the count still yields a name", got > 0);
    probe("band: and it is the first name past the files",
          got > 0 && strcmp(name, "memory/band-0071.txt") == 0);

    /* The same name is not offered twice: the search remembers where it stopped,
     * so the second call costs one look rather than the whole gap again. */
    size_t again = knot_log_band_name(second, sizeof second);

    probe("band: the next call moves past the name just issued",
          again > 0 && strcmp(second, "memory/band-0072.txt") == 0);

    knot_file_write(name, filler, 1);
    size_t third_len = knot_log_band_name(third, sizeof third);

    probe("band: a name that landed meanwhile is stepped over",
          third_len > 0 && strcmp(third, "memory/band-0073.txt") == 0);

    /* The loop as one reading: the folder's count reaches it, and the journal
     * beside it, so a chain that stopped talking to another shows in one line
     * rather than in three that each look fine. */
    char line[512];

    knot_memory_cycle(line, sizeof line);
    probe("cycle: the loop is answered in one line",
          strstr(line, "71 bands") != NULL && strstr(line, "journal") != NULL);
}

/* A fold takes the oldest turns of the window and leaves the newer ones where
 * they are. The boot that adopts the journal has to reconstruct that same floor
 * from the band's byte range: a boot that counted every turn said so far as
 * covered would silently drop the un-folded tail of the window. */
static void scan_a_fold_leaves_the_window_whole(void)
{
    static const char summary[] = "the first three turns";
    uint16_t len = (uint16_t)strlen(summary);
    uint32_t from = 0, to = 0;
    bool ok = boot() && knot_log_open_session(1) == 0;

    for (int i = 1; ok && i <= 5; i++) {
        char q[8], a[8];

        snprintf(q, sizeof q, "q%d", i);
        snprintf(a, sizeof a, "a%d", i);
        ok = knot_log_append(q, (uint16_t)strlen(q), a,
                             (uint16_t)strlen(a)) == 0;
    }

    knot_memory_band(3, &from, &to);
    ok = ok && from > 0 && to > from;
    ok = ok && knot_log_summary(summary, len, 3, from, to, len, NULL) == 0;

    for (int i = 6; ok && i <= 7; i++) {
        char q[8], a[8];

        snprintf(q, sizeof q, "q%d", i);
        snprintf(a, sizeof a, "a%d", i);
        ok = knot_log_append(q, (uint16_t)strlen(q), a,
                             (uint16_t)strlen(a)) == 0;
    }

    probe("scan: a fold leaves the newer turns in the window",
          ok && knot_log_count() == 7 && knot_window_turns() == 4 &&
              knot_window_covered() == 3);

    /* The power goes and the boot reads the same records back. */
    ok = knot_log_init(g_flash) == 0;

    probe("scan: a reboot reconstructs the fold's floor, not the whole window",
          ok && knot_log_count() == 7 && knot_window_turns() == 4 &&
              knot_window_covered() == 3 && knot_log_seeds() == 1);
}

/* A session can fold a window before it seals. Those fold nodes are the only
 * names their band files have, so a release that truncates the whole session
 * would leave the bands on flash and nothing pointing at them. The kept frames
 * are moved together: the turns go, the chain does not. */
static void release_keeps_the_folds_the_session_wrote(void)
{
    static const char fold[] = "the first three turns";
    static const char resume[] = "the session as a whole";
    uint32_t from = 0, to = 0;
    bool ok = boot() && knot_log_open_session(1) == 0;

    for (int i = 1; ok && i <= 5; i++) {
        char q[8], a[8];

        snprintf(q, sizeof q, "q%d", i);
        snprintf(a, sizeof a, "a%d", i);
        ok = knot_log_append(q, (uint16_t)strlen(q), a,
                             (uint16_t)strlen(a)) == 0;
    }

    knot_memory_band(3, &from, &to);
    ok = ok && from > 0 && to > from &&
         knot_log_summary(fold, (uint16_t)strlen(fold), 3, from, to,
                          (uint16_t)strlen(fold), "memory/band-0001.txt") == 0;

    for (int i = 6; ok && i <= 7; i++) {
        char q[8], a[8];

        snprintf(q, sizeof q, "q%d", i);
        snprintf(a, sizeof a, "a%d", i);
        ok = knot_log_append(q, (uint16_t)strlen(q), a,
                             (uint16_t)strlen(a)) == 0;
    }

    knot_memory_band(4, &from, &to);
    ok = ok && from > 0 && to > from &&
         knot_log_close_session(resume, (uint16_t)strlen(resume), from, to,
                                (uint16_t)strlen(resume),
                                "memory/band-0002.txt") == 0;

    probe("release: the seal leaves the window empty and both nodes",
          ok && knot_log_count() == 0 && knot_log_seeds() == 2);

    ok = ok && knot_log_release_closed_session() == 0;

    char fold_name[KNOT_SESSION_NAME_MAX + 1] = "";
    char seal_name[KNOT_SESSION_NAME_MAX + 1] = "";

    ok = ok && knot_log_seed_name(1, fold_name, sizeof fold_name) > 0;
    ok = ok && knot_log_seed_name(0, seal_name, sizeof seal_name) > 0;

    probe("release: the turns go and the fold node stays",
          ok && knot_log_count() == 0 && knot_log_seeds() == 2);
    probe("release: the fold still names its band",
          strcmp(fold_name, "memory/band-0001.txt") == 0);
    probe("release: the seal still names its band",
          strcmp(seal_name, "memory/band-0002.txt") == 0);

    /* A released node must not claim a journal range any more: a later turn
     * lands in the bytes the band used to occupy, and a stale range would let
     * the new turn be dropped as a duplicate of prose it never shared. */
    knot_seed_t seed;

    probe("release: the kept node carries no stale band range",
          knot_log_seed_at(1, &seed) == 0 && seed.from == 0 && seed.to == 0);
}

/* A node a lookup brought back is one user row: opening literal, date, prose,
 * closing literal. It is the one segment kind whose shape is not a turn, and a
 * prompt that carried three of its four pieces would be a JSON string with no
 * end. */
static void a_node_hit_renders_as_one_quotation(void)
{
    static char prompt[4096];
    static const char resume[] = "resume about the band";
    bool ok = boot() && knot_log_open_session(1) == 0 &&
              knot_log_append("q1", 2, "a1", 2) == 0 &&
              knot_log_close_session(resume, (uint16_t)strlen(resume), 0, 0,
                                     (uint16_t)strlen(resume),
                                     "memory/band-0009.txt") == 0;
    knot_node_t node;
    knot_hit_t hit;

    memset(&node, 0, sizeof node);
    memset(&hit, 0, sizeof hit);

    ok = ok && knot_memory_node_at(0, &node);

    hit.off = node.off;
    hit.len = node.len;
    hit.head = node.head;
    hit.kind = KNOT_HIT_SEED;
    hit.epoch = node.epoch;

    knot_ctx_reset();
    knot_ctx_hits(&hit, 1);

    size_t n = knot_ctx_fill(NULL, prompt, sizeof prompt - 1);

    prompt[n] = '\0';

    probe("hits: a node is one user quotation",
          ok && knot_ctx_ok() && n > 0 &&
              strstr(prompt, "\"role\":\"user\"") != NULL &&
              strstr(prompt, "resume about the band") != NULL &&
              strstr(prompt, "\"}") != NULL);
}

/* The budget is charged on the escaped width, and the width is written once
 * with the turn: a reader that had to escape the text again to learn what it
 * costs would turn every turn into two passes over the journal. */
static void a_turn_carries_the_width_it_costs(void)
{
    static const char q[] = "say \"hi\"\nnow";
    static const char a[] = "a\\b";
    uint16_t qn = (uint16_t)strlen(q);
    uint16_t an = (uint16_t)strlen(a);
    uint16_t expected = (uint16_t)(knot_escape_len(q, qn) +
                                   knot_escape_len(a, an));
    bool ok = boot() && knot_log_append(q, qn, a, an) == 0;
    long off = 0;
    uint16_t len = 0;

    ok = ok && knot_log_turn(0, &off, &len) == 0;

    probe("journal: a turn records its escaped width",
          ok && knot_log_turn_wire(off, len) == expected);
    probe("journal: the public reading matches the header",
          ok && knot_memory_turn_wire_at(0) == expected);
    probe("journal: the width is wider than the text it came from",
          expected > qn + an);

    knot_ctx_reset();
    knot_ctx_history(1);

    probe("context: history charges the escaped width",
          ok && knot_ctx_bytes() == (uint32_t)expected + KNOT_TURN_OVERHEAD);

    static char emitted[512];
    size_t filled = knot_ctx_fill(NULL, emitted, sizeof emitted);

    probe("context: the charge is an upper bound on what a turn emits",
          filled <= knot_ctx_bytes() &&
              knot_ctx_bytes() - filled <= KNOT_TURN_OVERHEAD);

    knot_ctx_reset();
    knot_ctx_mem(q, qn);
    filled = knot_ctx_fill(NULL, emitted, sizeof emitted);

    probe("context: a question is charged at its escaped width",
          filled == (size_t)knot_escape_len(q, qn) &&
              knot_ctx_bytes() == filled);
}

/* A journal written before the turn header carried its escaped width still
 * reads: the reader measures the text once and charges that. The type 6 shape
 * is the older one, and a board upgraded across the change must not lose its
 * window or its budget to it. */
static void an_older_turn_is_still_read(void)
{
    static const char q[] = "old";
    static const char a[] = "turn";
    char payload[6 + sizeof q - 1 + sizeof a - 1];

    memset(payload, 0, sizeof payload);
    payload[4] = (char)(sizeof q - 1);
    payload[5] = 0;
    memcpy(payload + 6, q, sizeof q - 1);
    memcpy(payload + 6 + sizeof q - 1, a, sizeof a - 1);

    bool ok = boot() && knot_log_open_session(1) == 0;
    long off = ok ? knot_store_append(g_flash, 6, payload, sizeof payload) : -1;

    ok = ok && off > 0 && knot_log_init(g_flash) == 0;

    uint16_t len = 0;
    long turn = 0;

    ok = ok && knot_log_turn(0, &turn, &len) == 0;
    ok = ok && knot_log_turn_head(turn, len, NULL) == 6;
    ok = ok && knot_log_turn_wire(turn, len) == 0;

    probe("journal: an older turn reads with the narrow header", ok);
    probe("journal: its width is measured from the text",
          ok && knot_memory_turn_wire_at(0) ==
                    (uint16_t)(knot_escape_len(q, sizeof q - 1) +
                               knot_escape_len(a, sizeof a - 1)));

    knot_ctx_reset();
    knot_ctx_history(1);

    probe("context: an older turn still fits the window",
          ok && knot_ctx_bytes() ==
                    (uint32_t)knot_memory_turn_wire_at(0) + KNOT_TURN_OVERHEAD);
}

int main(void)
{
    g_flash = knot_store_open();

    probe("journal: the volume opens", g_flash != NULL);

    if (g_flash) {
        scan_drops_a_torn_tail();
        scan_keeps_a_whole_tail();
        scan_indexes_a_turn_the_reboot_left();
        scan_indexes_a_node_the_reboot_left();
        scan_a_fold_leaves_the_window_whole();
        release_refuses_an_unpathed_seal();
        release_drops_a_pathed_seal();
        release_keeps_the_folds_the_session_wrote();
        a_band_holds_its_turns_in_order();
        a_band_name_steps_past_the_files_a_release_left();
        seeds_carry_a_dated_node();
        a_node_hit_renders_as_one_quotation();
        a_turn_carries_the_width_it_costs();
        an_older_turn_is_still_read();
    }

    if (g_failures) {
        fprintf(stderr, "journal: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("journal: %u checks passed\n", g_checks);
    return 0;
}
