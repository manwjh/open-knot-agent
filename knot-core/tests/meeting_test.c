/* L0: a meeting is a folder, a state file, and one line per settled sentence.
 *
 * The module's whole promise is about where the words land, and none of it
 * needs a microphone: a take's name is its clock, a line is a take and a
 * sentence, and the state file is what a reboot believes. These probes hold the
 * three of them to the shape the storage page promises, and hold the meeting to
 * the card it was given - a state file that names somewhere else is not a
 * meeting this board will write into. */

#include "knot/meeting.h"

#include "host.h"
#include "knot/settings.h"
#include "knot/store.h"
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

/* 2026-11-12T10:30:00Z, a fixed hour so the folder a test expects is the folder
 * the module made. */
#define T0 1794479400

/* A line of minutes, as `meeting.h` bounds it. */
#define LINE_CAP 512u

#define ROOT      "/voice/meet/20261112/103000"
#define STATE     "/voice/meet/state"
#define TAKE      "/voice/rec/20261112/103012.wav"
#define LINE_FILE ROOT "/103012.txt"

static size_t read_back(const char *path, char *out, size_t cap)
{
    knot_file_t *f = knot_file_open(path);

    if (!f)
        return 0;

    long n = knot_file_read(f, 0, out, cap - 1u);

    knot_file_close(f);

    if (n < 0)
        return 0;

    out[n] = '\0';
    return (size_t)n;
}

static void no_clock_is_no_meeting(void)
{
    knot_host_clock_none(true);

    char said[160];
    size_t n = 0;

    probe("a clock with no fix refuses to open",
          !knot_meeting_open(said, sizeof said, &n));
    probe("the refusal says what is missing", strstr(said, "clock") != NULL);
    probe("nothing is open after the refusal", !knot_meeting_on());
}

static void a_meeting_is_a_folder_and_a_state(void)
{
    char said[160];
    size_t n = 0;

    knot_host_clock_none(false);
    knot_host_clock_set(T0);

    probe("a meeting opens", knot_meeting_open(said, sizeof said, &n));
    probe("it says where", strstr(said, ROOT) != NULL);
    probe("it is on", knot_meeting_on());
    probe("where is the folder", strcmp(knot_meeting_where(), ROOT) == 0);

    char state[160];

    probe("the state file names the folder", read_back(STATE, state, sizeof state) > 0);
    probe("the state file is the folder", strcmp(state, ROOT) == 0);

    char status[128];
    size_t sn = knot_meeting_status(status, sizeof status);

    probe("status is on and where", sn > 0 && strstr(status, "on") != NULL &&
                                    strstr(status, ROOT) != NULL);

    probe("a second meeting is refused", !knot_meeting_open(said, sizeof said, &n));
    probe("the refusal names the open one", strstr(said, ROOT) != NULL);
}

static void one_take_one_line(void)
{
    const char *words = "the room agreed";

    probe("the words are written",
          knot_meeting_keep(TAKE, words, strlen(words), true));

    char line[LINE_CAP + 8u];
    size_t n = read_back(LINE_FILE, line, sizeof line);

    probe("the line is there", n > 0);
    probe("the line starts with the take's clock",
          strncmp(line, "103012  ", 8) == 0);
    probe("the line carries the words", strstr(line, "the room agreed") != NULL);
    probe("the line ends in one newline",
          n > 1 && line[n - 1] == '\n' && line[n - 2] != '\n');

    /* A take that reached the service with nothing in it is still a moment of
     * the meeting: the line says so instead of vanishing. */
    probe("a lost take is still a line",
          knot_meeting_keep(TAKE, NULL, 0, false));

    n = read_back(LINE_FILE, line, sizeof line);

    probe("the lost line carries the mark", n > 0 && strstr(line, " ! ") != NULL);
    probe("the lost line is not empty words",
          strstr(line, "nothing was heard") != NULL);

    probe("a take with no name is refused", !knot_meeting_keep("", "x", 1, true));
}

static void live_chunks_keep_utf8(void)
{
    char live[600];
    char row[256];
    char line[LINE_CAP + 8u];
    char words[600];
    int before = knot_meeting_rows();

    knot_meeting_chunk("第一段。", strlen("第一段。"));
    probe("a live chunk is visible",
          knot_meeting_live(live, sizeof live) > 0 &&
          strcmp(live, "第一段。") == 0);

    knot_meeting_heard(0, "");
    probe("the settled chunk is a line", knot_meeting_rows() == before + 1);

    for (unsigned i = 0; i < sizeof words; i += 3u)
        memcpy(words + i, "会", 3u);
    knot_meeting_chunk(words, sizeof words);

    probe("a long Chinese chunk splits into a kept line and a live tail",
          knot_meeting_rows() == before + 2 && knot_meeting_live(live, sizeof live) > 0);
    probe("the live tail is whole UTF-8",
          knot_text_valid_utf8(live, strlen(live)));

    char small[16];
    size_t sn = knot_meeting_live(small, sizeof small);

    probe("a short read stays inside its buffer", sn > 0 && sn < sizeof small);
    probe("a short read is the start, and whole",
          memcmp(small, "会", 3) == 0 && knot_text_valid_utf8(small, sn));
    probe("the glass row is whole UTF-8",
          knot_meeting_row(knot_meeting_rows() - 1, row, sizeof row) > 0 &&
          knot_text_valid_utf8(row, strlen(row)));

    size_t n = read_back(ROOT "/103000-2.txt", line, sizeof line);
    probe("the card line is whole UTF-8",
          n > 0 && knot_text_valid_utf8(line, n));
}

/* The service now settles sentences one at a time. A settled one is a line of
 * minutes at once; the take's end only writes a draft that never settled. */
static void each_settled_sentence_is_its_own_line(void)
{
    char said[160];
    size_t n = 0;
    char row[LINE_CAP];

    knot_meeting_close();
    knot_host_clock_set(T0);

    probe("a meeting opens for the sentence test",
          knot_meeting_open(said, sizeof said, &n));
    probe("the page starts empty", knot_meeting_rows() == 0);

    knot_meeting_hear("第一句。", strlen("第一句。"), false);
    probe("a draft is not a line yet", knot_meeting_rows() == 0);

    knot_meeting_hear("第一句。", strlen("第一句。"), true);
    probe("a settled sentence is a line at once", knot_meeting_rows() == 1);
    probe("the settled line carries a number", knot_meeting_row_seq(0) == 1);
    probe("the line holds the sentence",
          knot_meeting_row(0, row, sizeof row) > 0 &&
              strstr(row, "第一句。") != NULL);

    knot_meeting_hear("第二句。", strlen("第二句。"), false);
    knot_meeting_hear("第二句。", strlen("第二句。"), true);
    probe("the next sentence is its own line", knot_meeting_rows() == 2);
    probe("the next line's number follows", knot_meeting_row_seq(1) == 2);
    probe("the second line holds the second sentence",
          knot_meeting_row(1, row, sizeof row) > 0 &&
              strstr(row, "第二句。") != NULL);

    knot_meeting_heard(0, "");
    probe("the take end writes no third line", knot_meeting_rows() == 2);
}

/* A sentence is not cut to a buffer. A long one is written as numbered files,
 * and the bytes across them are the sentence the service settled, in order.
 * The old line buffer kept 506 bytes and put " ..." where the rest was. */
static void a_long_sentence_is_not_cut(void)
{
    char said[160];
    size_t n = 0;
    char sentence[1600];
    char back[1600];
    size_t len = 0;
    size_t got = 0;

    knot_meeting_close();
    knot_host_clock_set(T0 + 60);           /* 10:31:00: a folder of its own */

    for (unsigned i = 0; i < 100u; i++) {
        memcpy(sentence + len, "你好啊。", 12);
        len += 12u;
    }
    sentence[len] = '\0';

    probe("a meeting opens for the long sentence",
          knot_meeting_open(said, sizeof said, &n));
    knot_meeting_hear(sentence, len, true);
    knot_meeting_close();

    static const char *const names[] = {
        "103100.txt", "103100-2.txt", "103100-3.txt", "103100-4.txt"
    };

    for (unsigned i = 0; i < 4u; i++) {
        char path[160];
        char line[600];
        size_t ln;

        snprintf(path, sizeof path, "/voice/meet/20261112/103100/%s", names[i]);
        ln = read_back(path, line, sizeof line);
        if (ln < 9u)
            continue;

        /* "HHMMSS  " then the words, then the newline. */
        memcpy(back + got, line + 8, ln - 9u);
        got += ln - 9u;
    }

    probe("a long sentence is written whole",
          got == len && memcmp(back, sentence, len) == 0);
}

static void closing_empties_the_state(void)
{
    knot_meeting_close();

    probe("closing turns it off", !knot_meeting_on());
    probe("where is empty when closed", knot_meeting_where()[0] == '\0');

    char state[160];

    probe("the state file is empty", read_back(STATE, state, sizeof state) == 0);

    char status[128];

    probe("status is off", knot_meeting_status(status, sizeof status) > 0 &&
                            strcmp(status, "off") == 0);

    /* Closing the folder is not closing the page: the minutes the page drew
     * stay on the glass for the reader. The next meeting is what clears them. */
    char row[LINE_CAP];
    int rows = knot_meeting_rows();

    probe("the minutes outlive the meeting", rows > 0);
    probe("the newest line is still readable",
          rows > 0 && knot_meeting_row(rows - 1, row, sizeof row) > 0 &&
              row[0] != '\0');

    knot_meeting_close();
    probe("closing twice is not a fault", !knot_meeting_on());
    probe("the second close keeps the minutes too", knot_meeting_rows() == rows);
}

/* A meeting that starts after one was stopped opens on an empty page: the last
 * hour is not allowed to sit under the first minute of the next. */
static void a_new_meeting_starts_with_a_clear_page(void)
{
    char said[160];
    size_t n = 0;

    probe("a stopped meeting can open again",
          knot_meeting_open(said, sizeof said, &n));
    probe("the new meeting starts with no rows", knot_meeting_rows() == 0);

    knot_meeting_close();
    probe("and closes after the clear start", !knot_meeting_on());
}

/* A boot reads the card and believes it, which is the one place a name the
 * board did not write could arrive. A resumed meeting also finds its page: the
 * newest lines on the card are the window the board opens on, not an empty
 * one. */
static void boot_trusts_only_its_own_folder(void)
{
    const char *good = ROOT;
    const char *last = "105959  the resumed line\n";
    bool found = false;
    char row[LINE_CAP];

    (void)knot_file_write(ROOT "/105959.txt", last, strlen(last));
    (void)knot_file_write(STATE, good, strlen(good));
    (void)knot_meeting_resume();

    probe("a meeting open at power loss is open again", knot_meeting_on());
    probe("and it is the same folder", strcmp(knot_meeting_where(), ROOT) == 0);

    for (int i = 0; i < knot_meeting_rows(); i++) {
        (void)knot_meeting_row(i, row, sizeof row);
        if (strstr(row, "the resumed line") != NULL)
            found = true;
    }
    probe("the resumed page opens on the card's lines", found);

    knot_meeting_close();

    const char *elsewhere = "/etc/passwd";

    (void)knot_file_write(STATE, elsewhere, strlen(elsewhere));
    (void)knot_meeting_resume();

    probe("a state file naming elsewhere is not a meeting", !knot_meeting_on());

    (void)knot_file_write(STATE, "", 0);
    (void)knot_meeting_resume();

    probe("an empty state file is no meeting", !knot_meeting_on());

    knot_meeting_close();
}

int main(void)
{
    knot_host_set_root("/meeting-test");
    if (knot_settings_open(knot_host_kv()) != 0) {
        fprintf(stderr, "meeting: settings did not open\n");
        return 1;
    }

    no_clock_is_no_meeting();
    a_meeting_is_a_folder_and_a_state();
    one_take_one_line();
    live_chunks_keep_utf8();
    each_settled_sentence_is_its_own_line();
    a_long_sentence_is_not_cut();
    closing_empties_the_state();
    a_new_meeting_starts_with_a_clear_page();
    boot_trusts_only_its_own_folder();

    if (g_failures) {
        fprintf(stderr, "meeting: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("meeting: %u checks passed\n", g_checks);
    return 0;
}
