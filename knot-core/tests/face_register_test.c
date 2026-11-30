/* L0: an external developer's own face, registered through the public header.
 *
 * The promise the three-module seam makes is that a developer can add a screen
 * face - the one thing a board's glass shows - without opening a single core
 * file. This suite is written the way that developer would be: it includes only
 * `knot/face.h` and `knot/view.h`, defines one face (a name and a `band`
 * callback, nothing else), and registers it. It never includes a view-internal
 * header, never touches the grid or the font, and never edits `view.c`.
 *
 * What it asserts is the whole of the contract: a registered face joins the
 * table the keys walk, is switchable by name, and is drawn by its own pixels.
 * If this file compiles and passes, the seam holds for a third-party face. */

#include "knot/face.h"
#include "knot/view.h"

#include "host.h"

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

/* The face a developer writes. It draws pixels and owns nothing: the `band`
 * callback is the whole of it. `enter`, `draw` and `status` are NULL, because a
 * picture face leaves the text grid to the view engine. */
static int g_bands;
static bool demo_band(int row, int first, int lines, int px_width,
                      uint16_t *px, uint32_t *hash)
{
    (void)row;
    (void)first;
    (void)lines;
    (void)px_width;
    (void)px;
    (void)hash;
    g_bands++;
    return true;
}

static const knot_face_t demo_face = {
    .name = "demo",
    .band = demo_band,
};

/* The names the cable reads back are space-joined; a token is a face. */
static bool names_have(const char *name)
{
    const char *names = knot_view_face_names();
    size_t n = strlen(name);

    for (const char *p = names; *p;) {
        size_t span = strcspn(p, " ");

        if (span == n && strncmp(p, name, n) == 0)
            return true;
        p += span;
        while (*p == ' ')
            p++;
    }
    return false;
}

int main(void)
{
    /* A board registers its face before the panel opens, which is the order an
     * app_main uses: no core file is touched, only this public call. */
    int slot = knot_view_face_register(&demo_face);
    probe("face: a board's face registers", slot >= 0);

    /* The built-in table holds ten faces on the host (nine plus the setup
     * card); a board's own lands after them. */
    probe("face: the slot is past the built-ins", slot >= 10);

    /* A second registration of the same face is a second slot - the table is a
     * list, not a set, and a duplicate is the developer's business. */
    int second = knot_view_face_register(&demo_face);
    probe("face: registration is a list, not a set", second == slot + 1);

    /* The empty and unnamed are refused, never half-registered. */
    probe("face: a NULL face is refused",
          knot_view_face_register(NULL) == -1);

    probe("face: the name joins the table", names_have("demo"));

    knot_host_display_attach(true);
    probe("face: the panel opens", knot_view_start(NULL) == 0);
    probe("face: the custom face switches in",
          knot_view_face_set("demo") == 0);

    /* A picture face is asked for its rows every frame; the fingerprint is what
     * decides whether the panel re-fetches them. Presenting once is enough for
     * the band to have run. */
    knot_view_present();
    probe("face: the band is what draws it", g_bands > 0);

    /* An unknown name is still refused, the built-ins still answer, and the
     * board's own face is a first-class name in the same switch. */
    probe("face: an unknown name is refused",
          knot_view_face_set("no-such-face") == -1);
    probe("face: the built-ins still switch",
          knot_view_face_set("tui") == 0);

    /* The table is sized for the apps that are not written yet, not for the
     * eleven the firmware ships: a board fills it to the top, and the next
     * registration is refused rather than silently dropped. "Several more apps,
     * each with a face" is a handful of slots, and the table must swallow every
     * one of them. */
    int filled = 0;
    while (knot_view_face_register(&demo_face) >= 0)
        filled++;
    probe("face: the table takes every app's face before it is full",
          filled >= 18);
    probe("face: the filled table still names the newest face",
          names_have("demo"));

    if (g_failures) {
        fprintf(stderr, "face register: %u of %u failed\n", g_failures, g_checks);
        return 1;
    }

    printf("face register: %u checks passed\n", g_checks);
    return 0;
}
