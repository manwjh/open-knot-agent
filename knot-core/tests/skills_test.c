/* L0: the roster line a prompt pays for on every request.
 *
 * The filesystem half of a skill is board code; what the loop depends on is the
 * rendered bytes - one line per live skill, in name order, and a section that is
 * never silently blank. A blank section is where a model starts naming the skills
 * it would have written, so an empty roster says so in words.
 *
 * Filling the roster through `knot_skills_insert` rather than a directory keeps
 * this a test of the rendering contract: the walk that feeds it is the same
 * insert, with a directory in front of it. */

#include "knot_internal.h"
#include "knot/skill.h"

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

static size_t render(char *out, size_t cap)
{
    memset(out, 'x', cap);
    return knot_skills_render(out, cap);
}

static void put(const char *name, const char *desc, uint16_t body)
{
    knot_skill_t sk;

    memset(&sk, 0, sizeof sk);
    snprintf(sk.name, sizeof sk.name, "%s", name);
    snprintf(sk.desc, sizeof sk.desc, "%s", desc);
    sk.body = body;
    knot_skills_insert(&sk);
}

/* One line per skill, naming the file rather than carrying it: a body read into
 * the roster would be paid for by every turn that never uses it. */
static void a_line_per_skill_in_name_order(void)
{
    char text[1024];
    size_t len;

    knot_skills_reset();
    put("drawing", "how the canvas language works", 900);
    put("blink", "drive the backlight", 40);

    len = render(text, sizeof text);

    probe("roster: both are live", knot_skills_count() == 2);
    probe("roster: the line names the skill, its text and its file",
          strstr(text, "- blink: drive the backlight (skills/blink/SKILL.md)\n") != NULL);
    probe("roster: the names come out sorted",
          strstr(text, "- blink:") && strstr(text, "- drawing:") &&
          strstr(text, "- blink:") < strstr(text, "- drawing:"));
    probe("roster: the body stays on the volume", strstr(text, "900") == NULL);
    probe("roster: every line is whole", len > 0 && text[len - 1] == '\n');
}

/* A fresh board has no skills, and the prompt still points at this file. Saying
 * "none live" is what stops the pointer from reading as "you decide". */
static void an_empty_roster_says_it_is_empty(void)
{
    char text[512];
    size_t len;

    knot_skills_reset();
    len = render(text, sizeof text);

    probe("roster: an empty roster scans as zero live", knot_skills_count() == 0);
    probe("roster: it still renders", len > 0);
    probe("roster: and it says none are live", strstr(text, "none live") != NULL);
    probe("roster: the header is still carried", len > 0 && strchr(text, '-') != NULL);
}

/* A refused directory is named with the reason, because the reason is what the
 * model needs to repair its own write. */
static void a_skip_carries_its_reason(void)
{
    char text[512];

    knot_skills_reset();
    knot_skills_skip("broken", KNOT_SKILL_NO_DESC);
    render(text, sizeof text);

    probe("roster: a skip line names the directory and the reason",
          strstr(text, "- skipped: broken (description missing)\n") != NULL);
    probe("roster: a skipped directory is not live", knot_skills_count() == 0);
    probe("roster: a skip alone is not mistaken for an empty volume",
          strstr(text, "none live") == NULL);
}

/* A buffer too small for a line drops the line rather than cutting it: half a
 * path addresses somewhere else, and half a reason reads as a different rule. */
static void a_short_buffer_ends_on_a_line_boundary(void)
{
    char full[1024];
    char text[1024];
    size_t total;
    size_t cut;

    knot_skills_reset();
    put("blink", "drive the backlight", 40);
    put("drawing", "how the canvas language works", 900);

    total = render(full, sizeof full);
    cut = total > 20 ? total - 20 : 0;
    probe("roster: the whole roster fits the test buffer",
          total > 0 && total < sizeof full);

    size_t len = render(text, cut);

    probe("roster: a short buffer still holds whole lines",
          len > 0 && len < cut && text[len - 1] == '\n');
    probe("roster: and holds no partial line of either kind",
          strstr(text, "how the canvas language") == NULL &&
          (strstr(text, "how the canvas") == NULL));
    probe("roster: the dropped line is the one that did not fit",
          strstr(text, "- blink:") != NULL);
}

/* Too small to hold even the header is too small to hold a section: an answer
 * is a whole number of lines, or it is nothing. */
static void a_buffer_below_the_header_renders_nothing(void)
{
    char text[64];

    knot_skills_reset();
    put("blink", "drive the backlight", 40);
    probe("roster: a buffer below the header yields nothing",
          render(text, 16) == 0 && text[0] == '\0');
}

int main(void)
{
    a_line_per_skill_in_name_order();
    an_empty_roster_says_it_is_empty();
    a_skip_carries_its_reason();
    a_short_buffer_ends_on_a_line_boundary();
    a_buffer_below_the_header_renders_nothing();

    if (g_failures) {
        fprintf(stderr, "skills: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("skills: %u checks passed\n", g_checks);
    return 0;
}
