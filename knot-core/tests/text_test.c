/* L0: where the prose in a model's answer ends.
 *
 * A model that believes it may call tools writes the call into the text itself,
 * and the board has no field that says otherwise - the envelope arrives as
 * ordinary bytes and would be stored as a band, re-sent on every later prompt,
 * and read by the next model as something this board did. `knot_text_prose` is
 * the one place that decides where prose stops, so it is tested against the
 * spellings that have actually arrived rather than against the shape they share
 * with ordinary text: `<` is a character a person can write. */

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

static size_t prose_of(const char *text)
{
    return knot_text_prose(text, strlen(text));
}

static void prose_runs_to_the_end(void)
{
    const char *plain = "The board keeps 50 bytes in notes/eval.txt.";
    const char *less = "a < b, and the answer is still prose";

    probe("prose: an answer with no envelope is whole",
          prose_of(plain) == strlen(plain));
    probe("prose: a less-than sign is a character, not a call",
          prose_of(less) == strlen(less));
    probe("prose: no text is no prose", knot_text_prose(NULL, 0) == 0);
}

/* The four spellings a call has arrived in: the DeepSeek fullwidth envelope, the
 * Hermes `<tool_call>` block, and the two a model writes when it believes its
 * arguments are XML. */
static void prose_stops_at_an_envelope(void)
{
    static const struct {
        const char *text;
        const char *said;
    } cases[] = {
        { "I'll write the band now.\n\n" "<\xef\xbd\x9c" "\xef\xbd\x9c" "DSML calls>",
          "I'll write the band now.\n\n" },
        { "Facts: the card holds 50 bytes.\n<tool_call>{", 
          "Facts: the card holds 50 bytes.\n" },
        { "The answer is two.\n<function=fs>write</function>", "The answer is two.\n" },
        { "Kept nothing.\n" "<|tool" "\xe2\x96\x81" "call|>{}", "Kept nothing.\n" },
        { "<tool_call>{}", "" },
    };

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++)
        probe("prose: an envelope ends the text at the envelope",
              prose_of(cases[i].text) == strlen(cases[i].said));
}

/* The budget is charged on this count, so it has to agree with the escaper
 * byte for byte: the four escapes double, a control byte disappears, and a
 * UTF-8 character keeps its width. */
static void escaped_width_is_the_wire_width(void)
{
    probe("escape: a quote is two bytes",
          knot_escape_len("a\"b", 3) == 4);
    probe("escape: a newline is two bytes",
          knot_escape_len("a\nb", 3) == 4);
    probe("escape: a backslash is two bytes",
          knot_escape_len("a\\b", 3) == 4);
    probe("escape: a control byte is not carried",
          knot_escape_len("a\x01" "b", 3) == 2);
    probe("escape: a UTF-8 character keeps its width",
          knot_escape_len("\xe4\xb8\xad", 3) == 3);
    probe("escape: empty text costs nothing",
          knot_escape_len("", 0) == 0);
}

/* ---- the spoken part ---- */

static void span_of(const char *text, size_t *start, size_t *slen)
{
    knot_text_say_span(text, strlen(text), start, slen);
}

static void say_span_finds_the_spoken_part(void)
{
    size_t s = 99, n = 99;

    span_of("<say>hi</say>detail", &s, &n);
    probe("say span: a tagged answer bounds the say", s == 5 && n == 2);

    span_of("hello", &s, &n);
    probe("say span: no tag is all spoken", s == 0 && n == 5);

    span_of("<say>to the end", &s, &n);
    probe("say span: an unclosed tag runs to the end", s == 5 && n == 10);

    span_of("said</say>kept", &s, &n);
    probe("say span: a close with no open ends at the close", s == 0 && n == 4);

    span_of("<say></say>detail", &s, &n);
    probe("say span: an empty say is empty", s == 5 && n == 0);

    span_of("", &s, &n);
    probe("say span: nothing is nothing", s == 0 && n == 0);
}

/* Feed a whole string through a fresh filter and NUL the result. */
static size_t filter_once(const char *in, uint8_t mode, char *out, size_t cap)
{
    knot_text_say_filter_t f;

    knot_text_say_filter_init(&f, mode);
    size_t n = knot_text_say_filter_feed(&f, in, strlen(in), out);
    n += knot_text_say_filter_finish(&f, out + n);
    if (n < cap)
        out[n] = '\0';
    return n;
}

static bool filter_equals(const char *in, uint8_t mode, const char *want)
{
    char out[256];

    return filter_once(in, mode, out, sizeof out) == strlen(want) &&
           strcmp(out, want) == 0;
}

static void say_filter_display(void)
{
    probe("say display: a tag pair becomes a newline",
          filter_equals("<say>hi</say>detail", KNOT_SAY_DISPLAY, "hi\ndetail"));
    probe("say display: no tag is unchanged",
          filter_equals("hello", KNOT_SAY_DISPLAY, "hello"));
    probe("say display: no detail leaves no newline",
          filter_equals("<say>poem</say>", KNOT_SAY_DISPLAY, "poem"));
    probe("say display: an empty say is the detail alone",
          filter_equals("<say></say>detail", KNOT_SAY_DISPLAY, "detail"));
    probe("say display: the detail's own blank is the gap",
          filter_equals("<say>hi</say>\n\ndetail", KNOT_SAY_DISPLAY, "hi\ndetail"));
    probe("say display: a say of blanks leaves no gap",
          filter_equals("<say> \n</say>detail", KNOT_SAY_DISPLAY, " \ndetail"));
}

static void say_filter_speak(void)
{
    probe("say speak: only the say is kept",
          filter_equals("<say>hi</say>detail", KNOT_SAY_SPEAK, "hi"));
    probe("say speak: no tag is all spoken",
          filter_equals("hello", KNOT_SAY_SPEAK, "hello"));
    probe("say speak: an unclosed tag keeps to the end",
          filter_equals("<say>poem", KNOT_SAY_SPEAK, "poem"));
    probe("say speak: a close drops the detail",
          filter_equals("said</say>kept", KNOT_SAY_SPEAK, "said"));
}

/* The in-place form agrees with the streaming display filter, byte for byte. */
static bool strip_equals(const char *in, const char *want)
{
    char buf[256];

    strcpy(buf, in);
    size_t n = knot_text_say_strip(buf, strlen(buf));
    return n == strlen(want) && strcmp(buf, want) == 0;
}

static void say_strip_in_place(void)
{
    probe("say strip: a tag pair becomes a newline",
          strip_equals("<say>hi</say>detail", "hi\ndetail"));
    probe("say strip: no tag is unchanged",
          strip_equals("hello", "hello"));
    probe("say strip: no detail leaves no newline",
          strip_equals("<say>poem</say>", "poem"));
    probe("say strip: an empty say is the detail alone",
          strip_equals("<say></say>detail", "detail"));
    probe("say strip: a close with no open drops it",
          strip_equals("said</say>kept", "saidkept"));
}

/* The strip that also says where the spoken run landed: the panel paints the
 * two runs in different inks, and the tag that said which was which is gone by
 * the time it has the words. */
static bool strip_mark(const char *in, const char *want, size_t want_at,
                       size_t want_n)
{
    char buf[256];
    size_t at = 99, n = 99;

    strcpy(buf, in);
    size_t len = knot_text_say_strip_marked(buf, strlen(buf), &at, &n);

    return len == strlen(want) && strcmp(buf, want) == 0 &&
           at == want_at && n == want_n;
}

static void say_strip_marks_the_run(void)
{
    probe("say mark: the run with nothing before it",
          strip_mark("<say>hi</say>detail", "hi\ndetail", 0, 2));
    probe("say mark: the run after a detail",
          strip_mark("x<say>hi</say>y", "xhi\ny", 1, 2));
    probe("say mark: an unclosed run is the tail",
          strip_mark("<say>poem", "poem", 0, 4));
    probe("say mark: no tag marks nothing",
          strip_mark("hello", "hello", 0, 0));
    probe("say mark: an empty say marks nothing",
          strip_mark("<say></say>detail", "detail", 0, 0));
    probe("say mark: a close with no open marks what it ends",
          strip_mark("said</say>kept", "saidkept", 0, 4));
    probe("say mark: nothing is nothing", strip_mark("", "", 0, 0));
}

/* A tag arriving on a feed boundary must still be recognised, not leaked. */
static void say_filter_split(void)
{
    knot_text_say_filter_t f;
    char out[256];
    size_t n;

    knot_text_say_filter_init(&f, KNOT_SAY_DISPLAY);
    n = knot_text_say_filter_feed(&f, "<sa", 3, out);
    n += knot_text_say_filter_feed(&f, "y>hi</sa", 8, out + n);
    n += knot_text_say_filter_feed(&f, "y>detail", 8, out + n);
    n += knot_text_say_filter_finish(&f, out + n);
    out[n] = '\0';
    probe("say filter: a tag split across feeds is stripped",
          n == strlen("hi\ndetail") && strcmp(out, "hi\ndetail") == 0);
}

int main(void)
{
    prose_runs_to_the_end();
    prose_stops_at_an_envelope();
    escaped_width_is_the_wire_width();
    say_span_finds_the_spoken_part();
    say_filter_display();
    say_filter_speak();
    say_strip_in_place();
    say_strip_marks_the_run();
    say_filter_split();

    if (g_failures) {
        fprintf(stderr, "text: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("text: %u checks passed\n", g_checks);
    return 0;
}
