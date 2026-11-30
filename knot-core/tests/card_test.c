/* L0: the removable medium, and the tree that is built on it.
 *
 * The card is the one medium that leaves. Everything above it asks a boolean
 * and reads a sentence, so what this suite holds is that boolean's whole truth
 * table - mounted, unmounted, absent, and a format that needs a card - and the
 * one thing the tree builder does differently when the answer is no.
 *
 * The host's card is its file table with a switch, which is why a suite can
 * test "a board with an empty slot" without a board. */

#include "knot/card.h"
#include "knot/seeds.h"
#include "knot/skill.h"
#include "knot/store.h"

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

static void an_empty_slot_is_not_a_failure(void)
{
    knot_host_card_attach(false);

    probe("a slot with nothing in it does not mount", !knot_sd_mount());
    probe("and it is not ready", !knot_sd_ready());
    probe("and it has no root", knot_sd_root() == NULL);
    probe("and it reports no speed", knot_sd_khz() == 0);
    probe("and the note says so", strcmp(knot_sd_note(), "no card") == 0);

    /* Asking twice is the ordinary case: a writer asks before every write. */
    probe("asking again answers the same", !knot_sd_mount() && !knot_sd_ready());

    probe("formatting nothing is refused", !knot_sd_format());
    probe("and the refusal is about the card",
          strcmp(knot_sd_note(), "no card to format") == 0);

    knot_sd_unmount();
    probe("unmounting an empty slot is not a fault", !knot_sd_ready());
}

static void a_card_mounts_and_reports_itself(void)
{
    knot_host_card_attach(true);

    probe("a card mounts", knot_sd_mount());
    probe("it is ready", knot_sd_ready());
    probe("it has a root", knot_sd_root() != NULL);
    probe("it reports the speed it settled on", knot_sd_khz() > 0);
    probe("the note names the speed",
          strstr(knot_sd_note(), "kHz") != NULL);

    /* A second mount is the state the first one left, not a second initialise. */
    probe("mounting twice is the same mount",
          knot_sd_mount() && knot_sd_ready() && knot_sd_khz() > 0);
}

static void unmounting_is_a_state_not_an_accident(void)
{
    knot_sd_unmount();

    probe("unmounting leaves it not ready", !knot_sd_ready());
    probe("and with no root", knot_sd_root() == NULL);
    probe("and with no speed", knot_sd_khz() == 0);
    probe("and the note says unmounted",
          strcmp(knot_sd_note(), "unmounted") == 0);

    probe("unmounting twice is not a fault", (knot_sd_unmount(), true));

    /* The card is still in the slot: a mount after an unmount is an ordinary
     * cold start, which is what a person pulling and re-seating it asks for. */
    probe("it mounts again", knot_sd_mount() && knot_sd_ready());
}

static void the_tree_follows_the_medium(void)
{
    knot_card_verdict_t with;
    knot_card_verdict_t without;

    knot_host_card_attach(true);
    (void)knot_sd_mount();
    knot_card_init(NULL, &with);

    knot_sd_unmount();
    knot_host_card_attach(false);
    knot_card_init(NULL, &without);

    probe("a board with a card builds the card's tree", with.card);
    probe("a board without one does not", !without.card);

    /* The card's folders are the difference, and they are the media rule's
     * answer rather than a second list: with no medium they are not walked at
     * all. */
    probe("and it builds fewer directories",
          without.dirs_made + without.dirs_found <
              with.dirs_made + with.dirs_found);
    knot_host_card_attach(true);
    (void)knot_sd_mount();
}

/* The skill seed rides the same boot as the prompt seeds: a board that ships
 * the firmware gets the contacts skill without a person writing a file. The
 * volume is the person's, though - a rewrite is kept, not put back. */
static void the_contact_skill_seed_lands_with_the_tree(void)
{
    const knot_skill_seed_t *seed = knot_skill_seeds;
    knot_card_verdict_t v;
    knot_file_t *f;

    knot_host_card_attach(true);
    (void)knot_sd_mount();
    knot_card_init(NULL, &v);

    f = knot_file_open(seed->path);
    probe("the contacts skill is written on boot", f != NULL);
    if (f) {
        static char buf[KNOT_SKILL_BODY_MAX + 1];
        long n = knot_file_read(f, 0, buf, sizeof buf);
        knot_file_close(f);
        probe("and it carries the firmware's bytes",
              n == (long)seed->len && memcmp(buf, seed->bytes, seed->len) == 0);
    }

    probe("and its directory was made", knot_file_exists(seed->dir));

    /* A person's copy is theirs: the next boot keeps it instead of the seed. */
    (void)knot_file_write(seed->path, "theirs", 6);
    knot_card_init(NULL, &v);
    f = knot_file_open(seed->path);
    probe("a rewrite survives the next boot",
          f != NULL && knot_file_size(f) == 6);
    knot_file_close(f);

    knot_host_card_attach(true);
    (void)knot_sd_mount();
}

/* The third state: the medium lent out as sectors, with the filesystem kept off
 * it for as long as somebody else owns the volume. */
static void a_held_card_is_a_block_device(void)
{
    static uint8_t buf[512];
    uint32_t last;

    knot_host_card_attach(true);
    probe("a volume is mounted to lend", knot_sd_mount() && knot_sd_ready());

    probe("a mounted card can be taken for block access", knot_sd_hold());
    probe("the filesystem is off it", !knot_sd_ready());
    probe("and the module says it is held", knot_sd_held());
    probe("with the card's own geometry",
          knot_sd_sector_size() == 512 && knot_sd_sectors() > 0);

    /* One owner at a time: the FAT cannot come back while the sectors are out. */
    probe("a mount is refused while held", !knot_sd_mount());
    probe("and the refusal says held", strstr(knot_sd_note(), "held") != NULL);
    probe("a format is refused while held", !knot_sd_format());
    probe("and the unmount is not the borrower's to make",
          (knot_sd_unmount(), knot_sd_held()));

    last = knot_sd_sectors() - 1u;

    probe("the first sector reads", knot_sd_read(0, buf, 1) == 1);
    probe("the last sector reads", knot_sd_read(last, buf, 1) == 1);
    probe("a sector past the end is refused", knot_sd_read(last + 1u, buf, 1) == -1);
    probe("a run that leaves the medium is refused",
          knot_sd_read(last, buf, 2) == -1);
    probe("a write inside the medium is taken", knot_sd_write(0, buf, 1) == 1);
    probe("a write past the end is refused",
          knot_sd_write(last + 1u, buf, 1) == -1);
    probe("nothing is known about the geometry once released",
          (knot_sd_release(), knot_sd_sectors() == 0));

    probe("giving it back clears the hold", !knot_sd_held());
    probe("and the filesystem may have it again",
          knot_sd_mount() && knot_sd_ready());
}

static void an_empty_slot_cannot_be_lent(void)
{
    static uint8_t buf[512];

    knot_sd_unmount();
    knot_host_card_attach(false);

    probe("an empty slot cannot be held", !knot_sd_hold());
    probe("and nothing is held", !knot_sd_held());
    probe("and a read is refused", knot_sd_read(0, buf, 1) == -1);
    probe("and a write is refused", knot_sd_write(0, buf, 1) == -1);
    probe("and there is no geometry",
          knot_sd_sector_size() == 0 && knot_sd_sectors() == 0);

    knot_host_card_attach(true);
    (void)knot_sd_mount();
}

int main(void)
{
    knot_host_set_root("/card-test");

    an_empty_slot_is_not_a_failure();
    a_card_mounts_and_reports_itself();
    unmounting_is_a_state_not_an_accident();
    the_tree_follows_the_medium();
    the_contact_skill_seed_lands_with_the_tree();
    a_held_card_is_a_block_device();
    an_empty_slot_cannot_be_lent();

    if (g_failures) {
        fprintf(stderr, "card: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("card: %u checks passed\n", g_checks);
    return 0;
}
