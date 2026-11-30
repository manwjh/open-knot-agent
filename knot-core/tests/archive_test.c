/* L0: the session archive, from the seal that writes it to the wipe that takes
 * it away.
 *
 * The archive is the one record that leaves the board, so it has to answer four
 * questions a person can ask about it: is it there, is it the session that
 * sealed, can it be read without this firmware, and does the board refuse to
 * treat it as scratch. The text is the contract - a card that needs the board's
 * own reader is not an archive - and every write goes through a `.tmp` name, so
 * a cut can leave nothing rather than half a file.
 *
 * The card here is the host's table, which is a medium a suite can empty; the
 * journal is a real one, because the transcript is rendered from its records. */

#include "knot/memory.h"
#include "knot/store.h"
#include "knot/card.h"
#include "knot_internal.h"
#include "host.h"
#include "memory/records.h"
#include "tools/fstool.h"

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

#define ROOT   "/archive-test"
#define EPOCH  1700000000

static knot_store_t *g_flash;

static bool boot(bool card)
{
    knot_host_set_root(ROOT);
    knot_host_files_erase();
    knot_host_card_attach(card);
    knot_host_clock_set(EPOCH);

    if (!g_flash || knot_log_init(g_flash) != 0 || knot_log_reset() != 0)
        return false;

    /* The tree `knot_card_init` makes at boot carries the band folder, and the
     * host's table only knows the directories a caller makes. */
    (void)knot_file_mkdir("memory");

    /* `knot_memory_init` names the session at boot; a suite that goes straight to
     * the journal does it here so the archive's directory has a clock. */
    return knot_log_open_session(EPOCH) == 0;
}

static bool say(const char *q, const char *a)
{
    return knot_log_append(q, (uint16_t)strlen(q), a, (uint16_t)strlen(a)) == 0;
}

static bool seal(const char *resume, uint16_t span, char *file, size_t cap)
{
    return knot_memory_seal(resume, (uint16_t)strlen(resume), span, 0, file, cap)
           == KNOT_WRITE_OK;
}

/* The file whole, and how many bytes it holds. A file longer than the buffer is
 * a test's mistake rather than a format's, so it answers -1. */
static long slurp(const char *path, char *out, size_t cap)
{
    knot_file_t *f = knot_file_open(path);
    long size;

    out[0] = '\0';

    if (!f)
        return -1;

    size = knot_file_size(f);

    if (size < 0 || (size_t)size >= cap) {
        knot_file_close(f);
        return -1;
    }

    if (knot_file_read(f, 0, out, (size_t)size) != size) {
        knot_file_close(f);
        return -1;
    }

    out[size] = '\0';
    knot_file_close(f);
    return size;
}

static bool count_name(const char *name, void *user)
{
    (void)name;
    (*(unsigned *)user)++;
    return true;
}

static void an_archive_is_text_on_the_card(void)
{
    char file[KNOT_SESSION_NAME_MAX + 1] = "";
    char body[2048] = "";
    char summary[256] = "";
    char meta[256] = "";

    bool ok = boot(true);
    ok = ok && say("remember the code 4719", "noted");
    ok = ok && say("what is the code", "4719");
    ok = ok && seal("the code is 4719", 2, file, sizeof file);

    probe("archive: a sealed session names its band", ok && file[0] != '\0');

    probe("archive: the session directory is there",
          ok && knot_file_exists("session/1700000000"));
    probe("archive: the transcript is text",
          ok && slurp("session/1700000000/transcript.txt", body, sizeof body) > 0);
    probe("archive: the transcript holds the question",
          strstr(body, "remember the code 4719") != NULL);
    probe("archive: the transcript holds the answer",
          strstr(body, "noted") != NULL);
    probe("archive: the transcript holds both turns",
          strstr(body, "what is the code") != NULL);

    probe("archive: the resume is beside it",
          ok && slurp("session/1700000000/summary.txt", summary, sizeof summary) > 0);
    probe("archive: the summary is the seal's words",
          strcmp(summary, "the code is 4719") == 0);

    probe("archive: the header is there",
          ok && slurp("session/1700000000/meta.txt", meta, sizeof meta) > 0);
    probe("archive: the header names the format", strstr(meta, "format 1") != NULL);
    probe("archive: the header names the session",
          strstr(meta, "epoch 1700000000") != NULL);
    probe("archive: the header counts the turns", strstr(meta, "turns 2") != NULL);

    /* The header's checksum is over the bytes the reader gets, not over the
     * journal the writer walked: that is what makes it useful on the card. */
    char body2[2048] = "";
    long len = slurp("session/1700000000/transcript.txt", body2, sizeof body2);
    char crc[32] = "";

    if (len > 0)
        snprintf(crc, sizeof crc, "crc 0x%08lx",
                 (unsigned long)knot_crc32_update(0, body2, (size_t)len));

    probe("archive: the header's checksum is the transcript's",
          len > 0 && crc[0] && strstr(meta, crc) != NULL);
    probe("archive: no temporary name is left behind",
          !knot_file_exists("session/1700000000/transcript.txt.tmp") &&
          !knot_file_exists("session/1700000000/meta.txt.tmp"));
}

static void a_fold_does_not_hide_its_turns(void)
{
    char file[KNOT_SESSION_NAME_MAX + 1] = "";
    char body[2048] = "";

    bool ok = boot(true);
    ok = ok && say("turn one is here", "answered one");
    ok = ok && say("turn two is here", "answered two");
    ok = ok && say("turn three is here", "answered three");
    ok = ok && say("turn four is here", "answered four");

    /* A fold takes the oldest two turns over. The archive reads the session's
     * records, not the window, so all of them have to be in the transcript even
     * though the window no longer holds the first two. */
    static const char folded[] = "turn one and two are answered";

    ok = ok && knot_memory_fold(folded, (uint16_t)(sizeof folded - 1), 2, 0,
                                file, sizeof file) == KNOT_WRITE_OK;

    ok = ok && say("turn five is here", "answered five");
    ok = ok && seal("turns three to five are answered", 3, file, sizeof file);

    probe("archive: a folded session still exports",
          ok && knot_file_exists("session/1700000000"));
    probe("archive: a fold does not hide its turns",
          ok && slurp("session/1700000000/transcript.txt", body, sizeof body) > 0 &&
          strstr(body, "turn one is here") != NULL &&
          strstr(body, "turn two is here") != NULL &&
          strstr(body, "turn five is here") != NULL);
}

static void a_second_session_does_not_overwrite_the_first(void)
{
    char file[KNOT_SESSION_NAME_MAX + 1] = "";
    char body[1024] = "";

    bool ok = boot(true);
    ok = ok && say("first question", "first answer");
    ok = ok && seal("first question first answer", 1, file, sizeof file);
    ok = ok && say("second question", "second answer");
    ok = ok && seal("second question second answer", 1, file, sizeof file);

    probe("archive: a second seal in the same hour does not overwrite the first",
          ok && knot_file_exists("session/1700000000") &&
          knot_file_exists("session/1700000000-2"));

    probe("archive: the first transcript keeps its turn",
          ok && slurp("session/1700000000/transcript.txt", body, sizeof body) > 0 &&
          strstr(body, "first question") != NULL &&
          strstr(body, "second question") == NULL);

    probe("archive: the second transcript holds its own turn",
          ok && slurp("session/1700000000-2/transcript.txt", body, sizeof body) > 0 &&
          strstr(body, "second question") != NULL &&
          strstr(body, "first question") == NULL);
}

static void a_board_with_no_card_archives_nothing(void)
{
    char file[KNOT_SESSION_NAME_MAX + 1] = "";

    bool ok = boot(false);
    ok = ok && say("a turn with no card", "still answered");
    ok = ok && seal("a turn with no card still answered", 1, file, sizeof file);

    probe("archive: no card still seals", ok);
    probe("archive: no card writes no session directory",
          !knot_file_exists("session/1700000000"));
}

static void the_memory_writes_and_the_card_keeps(void)
{
    char file[KNOT_SESSION_NAME_MAX + 1] = "";
    char out[KNOT_FS_TEXT_MAX] = "";
    size_t used = 0;

    bool ok = boot(true);
    ok = ok && say("the archive is not scratch", "right");
    ok = ok && seal("the archive is not scratch right", 1, file, sizeof file);

    probe("archive: the session sealed before the file tool is asked", ok);

    static const char forged[] =
        "{\"op\":\"write\",\"path\":\"session/1700000000/transcript.txt\","
        "\"text\":\"forged\"}";
    static const char removal[] = "{\"op\":\"rm\",\"path\":\"session/1700000000\"}";

    (void)knot_fs_run(forged, sizeof forged - 1, out, sizeof out, &used);

    probe("archive: the file tool will not write one",
          strstr(out, "belongs to the memory") != NULL);

    used = 0;
    (void)knot_fs_run(removal, sizeof removal - 1, out, sizeof out, &used);

    probe("archive: the file tool will not delete one",
          strstr(out, "belongs to the memory") != NULL);
    probe("archive: the refusal kept the transcript",
          knot_file_exists("session/1700000000/transcript.txt"));
}

static void wiping_the_memory_takes_the_archives(void)
{
    char file[KNOT_SESSION_NAME_MAX + 1] = "";

    bool ok = boot(true);
    ok = ok && say("forget this", "forgotten");
    ok = ok && seal("forget this forgotten", 1, file, sizeof file);

    char band[KNOT_SESSION_NAME_MAX + 1];

    snprintf(band, sizeof band, "%s", file);

    ok = ok && say("and this", "also forgotten");
    ok = ok && seal("and this also forgotten", 1, file, sizeof file);

    bool there = knot_file_exists("session/1700000000") &&
                 knot_file_exists("session/1700000000-2");
    bool kept = band[0] && knot_file_exists(band);

    probe("archive: two sessions are on the card", ok && there);
    probe("archive: the band is on flash before the wipe", ok && kept);
    probe("archive: a memory wipe succeeds", knot_memory_reset() == 0);
    probe("archive: the wipe takes the band too",
          band[0] && !knot_file_exists(band));
    probe("archive: the wipe leaves no session directory",
          !knot_file_exists("session/1700000000") &&
          !knot_file_exists("session/1700000000-2"));

    unsigned left = 0;

    (void)knot_file_each("session", count_name, &left);

    probe("archive: the wipe leaves the folder itself",
          knot_file_exists("session") && left == 0);

    /* A wipe leaves the board running, not booted: it still has to answer, seal
     * and export without a restart. */
    ok = ok && say("after the wipe", "still remembered");
    ok = ok && seal("after the wipe still remembered", 1, file, sizeof file);

    probe("archive: a wiped board can seal and export again",
          ok && knot_file_exists("session/1700000000"));
}

static void a_name_too_long_stops_the_wipe(void)
{
    char file[KNOT_SESSION_NAME_MAX + 1] = "";
    char long_dir[64] = "session/";
    bool ok = boot(true);

    ok = ok && say("a session to wipe", "noted");
    ok = ok && seal("a session to wipe noted", 1, file, sizeof file);

    /* A name under session/ that the collector cannot hold is not this
     * writer's; the wipe has to refuse it rather than shorten it, remove the
     * wrong name and answer "gone" for ever. */
    memset(long_dir + 8, 'x', 30);
    long_dir[38] = '\0';

    ok = ok && knot_file_mkdir(long_dir);

    probe("archive: a wipe refuses a name it cannot take",
          ok && knot_memory_reset() == -1);
}

int main(void)
{
    g_flash = knot_store_open();

    probe("archive: the volume opens", g_flash != NULL);

    if (g_flash) {
        an_archive_is_text_on_the_card();
        a_fold_does_not_hide_its_turns();
        a_second_session_does_not_overwrite_the_first();
        a_board_with_no_card_archives_nothing();
        the_memory_writes_and_the_card_keeps();
        wiping_the_memory_takes_the_archives();
        a_name_too_long_stops_the_wipe();
    }

    if (g_failures) {
        fprintf(stderr, "archive: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("archive: %u checks passed\n", g_checks);
    return 0;
}
