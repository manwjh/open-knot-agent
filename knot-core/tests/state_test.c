/* L0: the composed state's truth table.
 *
 * The board's three user-facing axes are pure projections, so their truth table
 * is a test rather than a hope: every combination of the raw facts maps to
 * exactly one word, the precedence is fixed, and the words are a closed set that
 * the panel, the web and the API all read. No module is booted here - the pure
 * functions do not touch one, which is the point. */

#include "knot/state.h"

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

/* Every 4-bit combination lands on exactly the word the precedence names:
 * EXEC > THINK > LISTEN (hearing or settling) > IDLE. */
static void the_work_table_is_total(void)
{
    for (int m = 0; m < 16; m++) {
        const bool tool = (m & 1) != 0;
        const bool owed = (m & 2) != 0;
        const bool hearing = (m & 4) != 0;
        const bool settling = (m & 8) != 0;
        const knot_work_t want = tool ? KNOT_WORK_EXEC :
                                 owed ? KNOT_WORK_THINK :
                                 (hearing || settling) ? KNOT_WORK_LISTEN :
                                 KNOT_WORK_IDLE;

        probe("work: every combination has exactly one word",
              knot_state_work(tool, owed, hearing, settling) == want);
    }
}

/* HEARING > SETTLING > ARMING > OFF, every 3-bit combination. */
static void the_input_table_is_total(void)
{
    for (int m = 0; m < 8; m++) {
        const bool audio = (m & 1) != 0;
        const bool ending = (m & 2) != 0;
        const bool mic = (m & 4) != 0;
        const knot_input_t want = audio ? KNOT_IN_HEARING :
                                  ending ? KNOT_IN_SETTLING :
                                  mic ? KNOT_IN_ARMING : KNOT_IN_OFF;

        probe("input: every combination has exactly one word",
              knot_state_input(audio, ending, mic) == want);
    }
}

/* SOUND > SYNTH > QUIET, every 2-bit combination. */
static void the_output_table_is_total(void)
{
    for (int m = 0; m < 4; m++) {
        const bool sound = (m & 1) != 0;
        const bool synth = (m & 2) != 0;
        const knot_output_t want = sound ? KNOT_OUT_SOUND :
                                   synth ? KNOT_OUT_SYNTH : KNOT_OUT_QUIET;

        probe("output: every combination has exactly one word",
              knot_state_output(sound, synth) == want);
    }
}

/* The words are the vocabulary the panel, the web and the API share, so a test
 * pins them and no surface may invent a synonym. */
static void the_names_are_the_vocabulary(void)
{
    probe("work: idle is the word", strcmp(knot_work_name(KNOT_WORK_IDLE), "IDLE") == 0);
    probe("work: listen is the word", strcmp(knot_work_name(KNOT_WORK_LISTEN), "LISTEN") == 0);
    probe("work: think is the word", strcmp(knot_work_name(KNOT_WORK_THINK), "THINK") == 0);
    probe("work: exec is the word", strcmp(knot_work_name(KNOT_WORK_EXEC), "EXEC") == 0);

    probe("input: off is the word", strcmp(knot_input_name(KNOT_IN_OFF), "OFF") == 0);
    probe("input: arming is the word", strcmp(knot_input_name(KNOT_IN_ARMING), "ARMING") == 0);
    probe("input: hearing is the word", strcmp(knot_input_name(KNOT_IN_HEARING), "HEARING") == 0);
    probe("input: settling is the word", strcmp(knot_input_name(KNOT_IN_SETTLING), "SETTLING") == 0);

    probe("output: quiet is the word", strcmp(knot_output_name(KNOT_OUT_QUIET), "QUIET") == 0);
    probe("output: synth is the word", strcmp(knot_output_name(KNOT_OUT_SYNTH), "SYNTH") == 0);
    probe("output: sound is the word", strcmp(knot_output_name(KNOT_OUT_SOUND), "SOUND") == 0);
}

int main(void)
{
    the_work_table_is_total();
    the_input_table_is_total();
    the_output_table_is_total();
    the_names_are_the_vocabulary();

    if (g_failures) {
        fprintf(stderr, "state: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("state: %u checks passed\n", g_checks);
    return 0;
}
