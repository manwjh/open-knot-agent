/* The panel as a picture: the K10's own 240x320 grid, drawn by the real
 * presenter, written as a PPM.
 *
 * The host has no glass, and its display port throws every band away - which is
 * the right answer for a suite (a pixel nobody reads back is not evidence) and
 * the wrong one for a person asking what the navigation row looks like now.
 * This is the same port, answered with a framebuffer, so what it writes is the
 * face the board would show rather than a mock-up of it: the grid, the ink
 * table, the glyphs and the nav bar are the build's.
 *
 *     make panel                       # the terminal, microphone on, link up
 *     make panel PANEL=off             # the same with the microphone shut
 *     make panel PANEL=ap              # the setup access point's link
 *     make panel PANEL=say             # an answer, its spoken sentence in its ink
 *
 * The file lands at `build/panel.ppm`; a viewer that opens PPM (or `sips`, or a
 * one-line Pillow call) shows it. The navigation row is printed as text too,
 * because that is the same row a suite asserts on and the two must agree. */

#include "knot/audio.h"
#include "knot/beat.h"
#include "knot/config.h"
#include "knot/display.h"
#include "knot/store.h"
#include "knot/view.h"
#include "knot/vision.h"

#include "app/app_def.h"
#include "host.h"
#include "knot_internal.h"
#include "text/text.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PANEL_W 240
#define PANEL_H 320

static uint16_t fb[PANEL_H][PANEL_W];

/* The port, answered. Bands arrive one row at a time and never overlap, so a
 * plain copy is the whole of the driver. */
int knot_display_open(knot_display_t *out)
{
    out->width = PANEL_W;
    out->height = PANEL_H;
    return 0;
}

void knot_display_blit(int x, int y, int w, int h, uint16_t *rgb)
{
    for (int j = 0; j < h; j++) {
        if (y + j < 0 || y + j >= PANEL_H)
            continue;
        for (int i = 0; i < w; i++) {
            if (x + i < 0 || x + i >= PANEL_W)
                continue;
            fb[y + j][x + i] = rgb[(size_t)j * (size_t)w + (size_t)i];
        }
    }
}

unsigned knot_display_buttons(void) { return 0; }
unsigned knot_display_held(void) { return 0; }

/* A test pattern for the photo row: a red frame around six labelled bands and a
 * white corner, so a row that is dropped, repeated or mirrored is visible in the
 * written PPM. */
static uint16_t g_pattern[320 * 204];

/* The first pattern tells rows apart: six horizontal bands and a white corner.
 * The second one tells columns apart and carries a black cross, so two pictures
 * on the glass at once can never be mistaken for one. */
static void make_pattern(void)
{
    static const uint16_t band[6] = {
        0xF800, 0x07E0, 0x001F, 0xFFE0, 0x07FF, 0xF81F
    };

    for (int y = 0; y < 204; y++) {
        for (int x = 0; x < 320; x++) {
            uint16_t c;

            if (x < 3 || x >= 317 || y < 3 || y >= 201)
                c = 0xF800;
            else if (x < 40 && y < 40)
                c = 0xFFFF;
            else
                c = band[(y * 6) / 204];

            g_pattern[y * 320 + x] = c;
        }
    }
}

/* A board with a link and nothing else to say. `ap` is the one state the board
 * cannot measure and the view is told: the setup access point is up, so there is
 * no station link but there is someone to talk to. */
static int g_ap;

static void sense(knot_view_status_t *out)
{
    out->net_up = !g_ap;
    out->hint = g_ap ? KNOT_VIEW_HINT_SETUP : KNOT_VIEW_HINT_NONE;
}

static void write_ppm(const char *path)
{
    FILE *f = fopen(path, "wb");

    if (!f) {
        fprintf(stderr, "panel: cannot write %s\n", path);
        return;
    }

    fprintf(f, "P6\n%d %d\n255\n", PANEL_W, PANEL_H);

    for (int y = 0; y < PANEL_H; y++) {
        for (int x = 0; x < PANEL_W; x++) {
            const uint16_t v = fb[y][x];

            fputc((v >> 11 & 31) * 255 / 31, f);
            fputc((v >> 5 & 63) * 255 / 63, f);
            fputc((v & 31) * 255 / 31, f);
        }
    }

    fclose(f);
    printf("panel: %s\n", path);
}

static void probe_scale_2(void)
{
    (void)knot_view_scale_set(2);
    (void)knot_view_face_set("tui");
    knot_view_present();
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "ok";
    const char *out = argc > 2 ? argv[2] : "build/panel.ppm";

    g_ap = strcmp(mode, "ap") == 0;

    if (knot_view_start(sense) != 0) {
        fprintf(stderr, "panel: the view would not start\n");
        return 1;
    }

    /* A microphone the board has, so the icon has a state to show: `ok` is one
     * listening, anything else is one that is shut. */
    knot_host_mic_attach(true);

    if (!g_ap && strcmp(mode, "off") != 0) {
        knot_mic_view_t mic = { .state = KNOT_MIC_LISTENING };

        knot_mic_publish(&mic);
    }

    if (strcmp(mode, "anim") == 0) {
        /* A short strip of the clock's own animation: the real view, the real
         * face, one frame every 50 ms. The file name carries the frame. */
        knot_view_face_set("agenda");

        for (int i = 0; i < 120; i++) {
            char name[64];

            knot_view_present();
            snprintf(name, sizeof name, "build/anim-%03d.ppm", i);
            write_ppm(name);
            knot_host_clock_advance(50);
        }
        return 0;
    } else if (strcmp(mode, "splash") == 0) {
        /* Leave the boot face up: this is the picture a cold boot draws before
         * the volume is mounted. */
    } else if (strcmp(mode, "clock") == 0 || strcmp(mode, "agenda") == 0) {
        knot_view_face_set("agenda");
    } else {
        knot_view_face_set(g_ap ? "setup" : "tui");
    }

    /* "agenda" plants a schedule so the list half has rows to show: the next
     * firing of each, nearest first, as the wall-clock hour a person reads. */
    if (strcmp(mode, "agenda") == 0) {
        static const char sched[] =
            "daily 09:00 voice {\"op\":\"say\",\"text\":\"Drink water\",\"id\":\"r1\"}\n"
            "daily 14:30 voice {\"op\":\"say\",\"text\":\"Team meeting\",\"id\":\"r2\"}\n"
            "daily 18:00 mon-fri voice {\"op\":\"say\",\"text\":\"Pick up kids\",\"id\":\"r3\"}\n"
            "daily 21:30 voice {\"op\":\"say\",\"text\":\"Take medicine\",\"id\":\"r4\"}\n";
        (void)knot_file_write(KNOT_BEAT_FILE, sched, strlen(sched));
        (void)knot_beat_start();
    }

    /* Two frames: the first applies the face, the second draws it against the
     * status the sense function has filled in. */
    knot_view_present();
    knot_view_present();

    if (strcmp(mode, "busy") == 0) {
        static const char q[] = "Is there a meeting about the launch today?";

        knot_view_input(q, sizeof q - 1u);
        knot_core.state = KNOT_STATE_REQUEST;
        knot_core.has_question = true;
        knot_view_present();
        knot_view_present();
    }

    if (strcmp(mode, "long") == 0) {
        static const char q[] = "Hello, tell me about this device.";
        static const char a[] =
            "This is a very small embedded development board. It has a "
            "thirty-column screen, can join Wi-Fi, record audio and take a "
            "photo. It listens to you, turns what you say into an answer, and "
            "reads that answer back to you. All of this runs on a small chip, "
            "and it remembers what you asked without the cloud.";

        knot_view_input(q, sizeof q - 1u);
        for (int i = 0; i < 8; i++)
            knot_view_frame("delta", a, sizeof a - 1u);
        knot_view_frame("say", a, sizeof a - 1u);
        knot_view_present();
        knot_view_present();
    }

    if (strcmp(mode, "say") == 0) {
        /* The answer's own order: the strip reports the spoken run, the mark
         * tells the glass where it is, and the frame carries the words without
         * the tag. The sentence the speaker reads is painted apart. */
        static const char q[] = "What time is it now?";
        static const char raw[] =
            "<say>It is 3:20 in the afternoon.</say> Two things are left today: a review at four, and the gym at six.";

        char answer[sizeof raw];
        size_t at = 0, n = 0;

        memcpy(answer, raw, sizeof raw);
        const size_t len = knot_text_say_strip_marked(answer, sizeof raw - 1u,
                                                      &at, &n);

        knot_view_input(q, sizeof q - 1u);
        for (int i = 0; i < 6; i++)
            knot_view_frame("delta", answer, len);
        knot_view_say_mark(at, n);
        knot_view_frame("say", answer, len);
        knot_view_present();
        knot_view_present();
    }

    if (strncmp(mode, "photo", 5) == 0) {
        static const char a[] =
            "The photo shows a test pattern: six coloured horizontal bands and a white block in the top-left corner.";

        if (strcmp(mode, "photo-zoom") == 0 ||
            strcmp(mode, "photo-zoom-short") == 0)
            probe_scale_2();

        /* The flow: the key press takes the photograph, shows it, and offers the
         * quick-action menu; the person's next words answer the menu. */
        make_pattern();
        knot_view_input("take a photo, photos/pattern-1.jpg",
                        strlen("take a photo, photos/pattern-1.jpg"));
        printf("photo: inserted %d\n",
               knot_view_photo("photos/pattern-1.jpg", g_pattern, 320, 204));

        unsigned count = 0;
        const knot_vision_option_t *opts = knot_vision_options(&count);

        for (unsigned i = 0; i < count; i++) {
            char line[48];

            snprintf(line, sizeof line, "%u) %s", i + 1u, opts[i].label);
            knot_view_menu(line, strlen(line));
        }

        if (strcmp(mode, "photo-scroll") == 0) {
            for (int i = 0; i < 6; i++)
                knot_view_frame("delta", a, sizeof a - 1u);
            knot_view_frame("say", a, sizeof a - 1u);
        }

        knot_view_present();
        knot_view_present();
    }

    char line[SCREEN_MAX_COLS * 3 + 1];

    if (knot_view_row(line, sizeof line, 0) >= 0)
        printf("panel: navigation [%s]\n", line);

    write_ppm(out);
    return 0;
}
