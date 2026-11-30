/* L0: the page's data plane without a board, a browser or a cable.
 *
 * `knot_web_rows` is what a page reads, so its cursor, its wrapping and its
 * "these rows are gone" answer are the whole contract between the board and the
 * phone. A ring that is off by one is a page that draws half an answer; a cursor
 * that stops advancing is a page that asks forever. Both are cheaper to find
 * here than over Wi-Fi.
 *
 * The question path is tested for the refusal, not for a turn: a core that is
 * not ready cannot take one, and the refusal is the row a page must draw. */

#include "knot/config.h"
#include "knot/web.h"

#include "knot_internal.h"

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

/* Four rows and the question slot: 4 * (KNOT_LINE_MAX + 8) + KNOT_LINE_MAX.
 * Words, so the ring's rows are aligned the way the core reads them. */
static uint32_t g_storage[4u * (KNOT_LINE_MAX / 4u + 2u) + KNOT_LINE_MAX / 4u];

static void sink(const char *t, const char *v)
{
    char line[KNOT_LINE_MAX];
    int n = snprintf(line, sizeof line,
                     "{\"t\":\"%s\",\"id\":\"c0:0\",\"v\":\"%s\"}\n", t, v);

    knot_web_sink(t, "c0:0", line, (size_t)n);
}

static size_t read_rows(uint32_t since, char *out, size_t cap,
                        uint32_t *cursor, bool *lost)
{
    return knot_web_rows(since, out, cap, cursor, lost);
}

static void an_empty_ring_is_an_empty_reply(void)
{
    char out[256];
    uint32_t cursor = 99;
    bool lost = true;

    size_t n = read_rows(0, out, sizeof out, &cursor, &lost);

    probe("empty: a reply is built", n > 0);
    probe("empty: the cursor is the first row", cursor == 1);
    probe("empty: nothing was lost on a fresh page", !lost);
    probe("empty: the array is empty", strstr(out, "\"rows\":[]") != NULL);
    probe("empty: the envelope names busy", strstr(out, "\"busy\":") != NULL);
}

static void rows_arrive_in_order_and_the_cursor_follows(void)
{
    char out[512];
    uint32_t cursor = 0;
    bool lost = true;

    sink("delta", "one");
    sink("say", "two");

    size_t n = read_rows(0, out, sizeof out, &cursor, &lost);

    probe("two: a reply is built", n > 0);
    const char *one = strstr(out, "\"one\"");
    const char *two = strstr(out, "\"two\"");

    probe("two: both rows are there", one != NULL && two != NULL);
    probe("two: the order is the wire's", one && two && one < two);
    probe("two: the cursor is after the last row", cursor == 3);
    probe("two: nothing was lost", !lost);
}

static void a_wrapped_ring_says_what_it_forgot(void)
{
    char out[512];
    uint32_t cursor = 0;
    bool lost = false;

    /* Six more into a four-row ring: the first four are overwritten. */
    sink("delta", "f3");
    sink("delta", "f4");
    sink("delta", "f5");
    sink("delta", "f6");
    sink("delta", "f7");
    sink("delta", "f8");

    size_t n = read_rows(1, out, sizeof out, &cursor, &lost);

    probe("wrap: the reply is built", n > 0);
    probe("wrap: the reader is told rows are gone", lost);
    probe("wrap: the oldest kept row is the first drawn",
          strstr(out, "\"f5\"") != NULL && strstr(out, "\"f4\"") == NULL);
    probe("wrap: the cursor is after the newest", cursor == 9);
    probe("wrap: the envelope says it",
          strstr(out, "\"lost\":true") != NULL);
}

static void a_reader_behind_the_ring_is_told_once(void)
{
    char out[512];
    uint32_t cursor = 0;
    bool lost = false;

    /* since=8 is the newest row: no loss, and one row to read. */
    size_t n = read_rows(8, out, sizeof out, &cursor, &lost);

    probe("behind: the last row is still there", n > 0 && strstr(out, "\"f8\"") != NULL);
    probe("behind: no loss when the cursor is inside the ring", !lost);
    probe("behind: the cursor advances", cursor == 9);
}

/* A body that fills mid-ring has to name the row it left out. The cursor a
 * page reads is the one in the JSON; an out-parameter the board does not pass
 * cannot be the only place that number is right. */
static void a_short_body_keeps_the_row_it_left_out(void)
{
    char big[512];
    char small[512];
    uint32_t cursor = 0;
    bool lost = true;

    sink("delta", "aa");
    sink("delta", "bb");

    size_t full = read_rows(9, big, sizeof big, &cursor, &lost);

    probe("short: both rows fit in a wide body",
          full > 0 && !lost && cursor == 11 &&
          strstr(big, "\"aa\"") != NULL && strstr(big, "\"bb\"") != NULL &&
          strstr(big, "\"more\":false") != NULL &&
          strstr(big, "\"cursor\":11") != NULL);

    size_t cap = full;
    size_t narrow = 0;
    uint32_t narrow_cursor = 0;

    while (cap > 32u) {
        uint32_t c = 0;

        cap--;
        size_t n = read_rows(9, small, cap, &c, NULL);

        if (n > 0 && strstr(small, "\"aa\"") != NULL && strstr(small, "\"bb\"") == NULL) {
            narrow = n;
            narrow_cursor = c;
            break;
        }
    }

    probe("short: a narrow body returns the first row only", narrow > 0);
    probe("short: the cursor is the row that did not fit", narrow_cursor == 10);
    probe("short: the envelope names that row",
          narrow > 0 && strstr(small, "\"cursor\":10") != NULL);
    probe("short: the envelope says more is waiting",
          narrow > 0 && strstr(small, "\"more\":true") != NULL);

    size_t n = read_rows(narrow_cursor, big, sizeof big, &cursor, &lost);

    probe("short: the following read has the rest",
          n > 0 && !lost && cursor == 11 && strstr(big, "\"bb\"") != NULL);
}

static void a_question_waits_for_the_loop(void)
{
    char out[512];
    uint32_t cursor = 0;

    probe("ask: the first question is taken", knot_web_ask("hello", 5));
    probe("ask: a second is refused", !knot_web_ask("again", 5));
    probe("ask: a question past the slot is refused",
          !knot_web_ask("x", KNOT_LINE_MAX));

    /* Not ready, so the poll cannot open a turn; the refusal is the row. */
    knot_web_poll();

    size_t n = knot_web_rows(9, out, sizeof out, &cursor, NULL);

    probe("ask: the refusal is a row", n > 0 && strstr(out, "did not take") != NULL);
    probe("ask: the slot is free again", knot_web_ask("again", 5));
}

static void a_console_refusal_is_not_a_conversation_row(void)
{
    char out[512];
    uint32_t cursor = 0;

    /* Two rows, both `err`: the console's has no turn id, the turn's has one. */
    knot_web_sink("err", "", "{\"t\":\"err\",\"v\":\"agent.rounds: value refused\"}\n",
                  strlen("{\"t\":\"err\",\"v\":\"agent.rounds: value refused\"}\n"));
    knot_web_sink("err", "c0:1", "{\"t\":\"err\",\"id\":\"c0:1\",\"v\":\"cancelled\"}\n",
                  strlen("{\"t\":\"err\",\"id\":\"c0:1\",\"v\":\"cancelled\"}\n"));

    size_t n = knot_web_rows(10, out, sizeof out, &cursor, NULL);

    probe("err: a console refusal is not a conversation row",
          n > 0 && strstr(out, "value refused") == NULL);
    probe("err: a turn's refusal is", n > 0 && strstr(out, "cancelled") != NULL);
}

static void a_buffer_that_is_not_a_ring_is_refused(void)
{
    static uint32_t small[16];

    probe("init: a tiny buffer is refused",
          knot_web_init(small, sizeof small) == 0);
}

int main(void)
{
    unsigned rows = knot_web_init(g_storage, sizeof g_storage);

    probe("init: four rows and a question slot", rows == 4);

    an_empty_ring_is_an_empty_reply();
    rows_arrive_in_order_and_the_cursor_follows();
    a_wrapped_ring_says_what_it_forgot();
    a_reader_behind_the_ring_is_told_once();
    a_short_body_keeps_the_row_it_left_out();
    a_question_waits_for_the_loop();
    a_console_refusal_is_not_a_conversation_row();
    a_buffer_that_is_not_a_ring_is_refused();

    if (g_failures) {
        fprintf(stderr, "web: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("web: %u checks passed\n", g_checks);
    return 0;
}
