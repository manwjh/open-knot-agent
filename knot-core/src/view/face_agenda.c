#include "face.h"

#include "app/app_def.h"
#include "knot/app.h"
#include "clock_digits.h"
#include "json/json.h"
#include "knot/beat.h"
#include "knot/config.h"
#include "knot/knot.h"
#include "knot/state.h"
#include "knot/time.h"
#include "splash.h"
#include "voice/chat.h"
#include "voice/ear.h"

#include <stdio.h>
#include <string.h>

/* The clock: the whole glass, not a page inside the navigation chrome. It
 * borrows the Muse Charm's composition - an OLED-black field, the companion
 * centred and edge-to-edge, the hour in the top-right corner, the date under
 * it, and one next thing due at the bottom - and adapts it to the K10's
 * portrait 240x320 panel and its two keys.
 *
 * The companion is the same 128x128 mark the boot picture draws, so the board
 * introduces itself with the same face it wears at rest. The hour is a thin
 * stroked numeral set of its own, not the terminal font and not the old thick
 * seven-segment glow: a watch face is read at a glance, and the thin strokes
 * leave the companion the weight. The date, the next event and the key hints
 * stay on the text grid, so the cable can read them back like every other face. */

#define CLOCK_TIME_TOP 18
#define CLOCK_TIME_W (5 * KNOT_CLOCK_DIGIT_W)
#define CLOCK_MASCOT_TOP 82
#define CLOCK_MASCOT_W 128
#define CLOCK_MASCOT_H 128

#define CLOCK_CREAM 0xF79Cu     /* the companion and the hour */
#define CLOCK_BUTTER 0xF62Au    /* the little star above the head */
#define CLOCK_BLUSH 0xF534u     /* the two cheeks */
#define CLOCK_PAPER 0x0000u

static screen_t *g_grid;
static int g_rows;

static int g_hour = -1;
static int g_minute;

/* The idle animation. It is deliberately a small vocabulary - a breath, a
 * blink, a star and three orbiters - because the clock is a watch, not a
 * screensaver; the point is that the companion is alive, not that the glass is
 * busy. Everything is integer math: the core may not call libm outside the
 * canvas language. */
static uint32_t g_now;
static int g_bob;
static bool g_blink;
static bool g_speaking;
static bool g_listening;
static uint32_t g_pulse_until;
static int g_last_minute = -1;

/* sin(2*pi*i/32) * 31, rounded. The table gives the orbit and the breath an
 * integer sine without a float in the core. */
static const int8_t SINE[32] = {
     0,   6,  12,  18,  23,  27,  30,  31,
    31,  30,  27,  23,  18,  12,   6,   0,
    -6, -12, -18, -23, -27, -30, -31, -31,
   -30, -27, -23, -18, -12,  -6,   0,   0
};

/* The no-fix hour is the same dim the rest of the UI uses. */
static const uint8_t CLOCK_DASH = 11;   /* '-' in the digit table */

static const char *const WEEKDAYS[7] = {
    "MON", "TUE", "WED", "THU", "FRI", "SAT", "SUN"
};

static const char *const MONTHS[12] = {
    "JAN", "FEB", "MAR", "APR", "MAY", "JUN",
    "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"
};

static void read_clock(void)
{
    int64_t epoch;

    if (!knot_time_epoch(&epoch) || epoch <= 0) {
        g_hour = -1;
        g_minute = 0;
        return;
    }

    const int offset = knot_local_offset();
    int64_t local = epoch + (int64_t)offset * 60;
    int64_t secs = local % 86400;

    if (secs < 0)
        secs += 86400;

    g_hour = (int)(secs / 3600);
    g_minute = (int)(secs / 60 % 60);

    /* A new minute is the one moment the hour changes; give it a short warm
     * flash so the clock is visibly alive even when the companion is still. */
    const int minute = g_hour * 60 + g_minute;

    if (g_last_minute >= 0 && minute != g_last_minute)
        g_pulse_until = knot_time_mono_ms() + 700u;
    g_last_minute = minute;
}

static int weekday_of(int64_t epoch, int offset)
{
    int64_t local = epoch + (int64_t)offset * 60;
    int64_t day = local / 86400;

    if (local % 86400 < 0)
        day--;
    int wd = (int)((day + 3) % 7);

    return wd < 0 ? wd + 7 : wd;
}

/* "THU · DEC 3", right-aligned under the hour. */
static void date_line(int64_t epoch, int offset, char *out, size_t cap)
{
    char date[16];
    int year, month, day;

    if (!knot_time_date(epoch, offset, date, sizeof date) ||
        sscanf(date, "%d-%d-%d", &year, &month, &day) != 3 ||
        month < 1 || month > 12) {
        snprintf(out, cap, "NO CLOCK");
        return;
    }

    (void)year;
    snprintf(out, cap, "%s · %s %d", WEEKDAYS[weekday_of(epoch, offset)],
             MONTHS[month - 1], day);
}

/* The nearest firing among the rows, and its index. */
static int nearest_row(void)
{
    int best = -1;
    int64_t due = 0;
    const int n = knot_beat_count();

    for (int i = 0; i < n; i++) {
        const int64_t d = knot_beat_next_due(i);

        if (d > 0 && (due == 0 || d < due)) {
            due = d;
            best = i;
        }
    }
    return best;
}

/* The row's text: the words it will say. A `voice` reminder carries them in
 * the `text` field of its argument, so the line shows the words, not the JSON
 * envelope. A row with no text reads as its tool name. */
static void row_text(int index, char *out, size_t cap)
{
    const char *args = knot_beat_row_text(index);
    const char *tool = knot_beat_row_tool(index);

    if (args && args[0]) {
        knot_json_t j;

        knot_json_init(&j, args, strlen(args));
        if (knot_json_seek(&j, "text") && j.cur == KNOT_JSON_STRING) {
            size_t n = knot_json_copy(&j, out, cap);

            if (n > 0)
                return;
        }
    }
    snprintf(out, cap, "%s", tool);
}

/* The hour's pixels, in the wide numeral table. */
static uint8_t digit_for(char c)
{
    if (c >= '0' && c <= '9')
        return (uint8_t)(c - '0');
    if (c == ':')
        return 10;
    return CLOCK_DASH;
}

static void time_line(uint16_t *line, int width, int y)
{
    read_clock();

    const uint16_t paper = screen_paper_rgb();
    const bool pulse = g_pulse_until && (int32_t)(g_now - g_pulse_until) < 0;
    const uint16_t ink = screen_ink_rgb(g_hour < 0 ? INK_DIM :
                                        pulse ? INK_WARN : INK_TEXT);

    for (int i = 0; i < width; i++)
        line[i] = paper;

    const int top = CLOCK_TIME_TOP;
    const int dy = y - top;

    if (dy < 0 || dy >= KNOT_CLOCK_DIGIT_H)
        return;

    char text[16];

    if (g_hour < 0)
        snprintf(text, sizeof text, "--:--");
    else
        snprintf(text, sizeof text, "%02d:%02d", g_hour, g_minute);

    const int left = width - CLOCK_TIME_W - 12;
    const int at = left > 0 ? left : 0;

    for (int c = 0; c < 5; c++) {
        const uint8_t glyph = digit_for(text[c]);
        const uint8_t *row = knot_clock_digits[glyph][dy];

        for (int x = 0; x < KNOT_CLOCK_DIGIT_W; x++) {
            const int px = at + c * KNOT_CLOCK_DIGIT_W + x;

            if (px < 0 || px >= width)
                continue;
            if (row[x / 8] & (0x80u >> (x % 8)))
                line[px] = ink;
        }
    }
}

/* One pixel line of the companion. The mask is the boot mark's own table: the
 * board introduces itself with the face it wears at rest. The star is butter,
 * the body cream, and the two cheeks a small blush ellipse laid over the body.
 * The eye and mouth holes are transparent in the artwork, so the paper shows
 * through them. */
static void mascot_line(uint16_t *line, int width, int y)
{
    const uint16_t paper = screen_paper_rgb();
    const uint16_t cream = CLOCK_CREAM;
    const uint16_t butter = CLOCK_BUTTER;
    const uint16_t ice = screen_ink_rgb(INK_ACCENT);
    const uint16_t blush = CLOCK_BLUSH;
    const int top = CLOCK_MASCOT_TOP + g_bob;
    const int mx = (width - CLOCK_MASCOT_W) / 2;
    const int cx = width / 2;
    const int cy = top + 64;

    for (int i = 0; i < width; i++)
        line[i] = paper;

    /* A slow ring of ice dots behind the body. It breathes with the companion
     * and is sparse enough that the face stays black. */
    const int radius = 76 + SINE[(g_now / 180u) & 31u] / 8;
    const int dy = y - cy;

    if (dy >= -radius - 2 && dy <= radius + 2) {
        const int rlo = (radius - 1) * (radius - 1);
        const int rhi = (radius + 2) * (radius + 2);

        for (int x = 0; x < width; x++) {
            const int dx = x - cx;
            const int d2 = dx * dx + dy * dy;

            if (d2 < rlo || d2 > rhi)
                continue;
            if (((x * 5 + y * 3 + (int)(g_now / 50u)) & 7) == 0)
                line[x] = ice;
        }
    }

    /* Three small orbiters, one ice and two butter, on a 2.5 s circuit. */
    for (int k = 0; k < 3; k++) {
        const int ang = (int)((g_now / 80u + (uint32_t)k * 10u) & 31u);
        const int sx = cx + (SINE[ang] * 76) / 31;
        const int sy = cy + (SINE[(ang + 8) & 31] * 76) / 31;

        if (sy != y)
            continue;
        line[sx] = k == 0 ? ice : butter;
        if (sx + 1 < width)
            line[sx + 1] = paper;
    }

    const int my = y - top;

    if (my >= 0 && my < CLOCK_MASCOT_H) {
        const uint8_t *bits = knot_splash_logo[my];

        for (int x = 0; x < CLOCK_MASCOT_W; x++) {
            const int px = mx + x;

            if (px < 0 || px >= width)
                continue;
            if (!(bits[x / 8] & (0x80u >> (x % 8))))
                continue;

            line[px] = my < 20 ? (g_now / 300u & 1u ? butter : cream) : cream;
        }

        /* The two cheeks sit inside the body. */
        for (int cheek = 0; cheek < 2; cheek++) {
            const int bx = mx + (cheek ? 86 : 42);
            const int by = top + 68;

            if (y < by - 4 || y > by + 4)
                continue;

            const int ey = y - by;
            const int half = 5 - (ey < 0 ? -ey : ey) / 2;

            for (int x = bx - half; x <= bx + half; x++)
                if (x >= 0 && x < width)
                    line[x] = blush;
        }

        /* The eyes are holes in the mask. A blink fills the hole and leaves a
         * thin closed lid; open eyes keep a one-pixel catchlight. */
        static const int eyes[2] = { 48, 79 };

        for (int e = 0; e < 2; e++) {
            const int ex = mx + eyes[e];

            if (g_blink) {
                if (y >= top + 53 && y <= top + 65) {
                    for (int x = ex - 6; x <= ex + 6; x++)
                        if (x >= 0 && x < width)
                            line[x] = cream;
                }
                if (y == top + 59) {
                    for (int x = ex - 5; x <= ex + 5; x++)
                        if (x >= 0 && x < width)
                            line[x] = paper;
                }
            } else if (y == top + 56 && ex - 3 >= 0 && ex - 3 < width) {
                line[ex - 3] = g_listening ? ice : cream;
            }
        }

        /* A mouth that opens while the speaker is making sound. */
        if (g_speaking) {
            const int mh = 2 + (int)((g_now / 70u) % 3u);
            const int mouth_y = top + 80;

            if (y >= mouth_y - mh / 2 && y <= mouth_y + mh / 2) {
                for (int x = mx + 57; x <= mx + 69; x++)
                    if (x >= 0 && x < width)
                        line[x] = paper;
            }
        }

        /* A tiny cross of light beside the antenna star. */
        if (my >= 4 && my <= 5) {
            const int sx = mx + 64;
            const int reach = g_now / 240u & 1u ? 4 : 2;

            for (int x = sx - reach; x <= sx + reach; x++)
                if (x >= 0 && x < width)
                    line[x] = butter;
        }
    }
}

/* The four tiny status icons the clock keeps in the corner: ear, mouth, link,
 * page. They are the same facts the navigation row carries on every other
 * page, at the size a watch face can afford. */
static void draw_icons(screen_t *s, const knot_view_status_t *status)
{
    knot_state_view_t board;
    screen_ink_t ink;

    knot_state_read(&board);

    screen_ink_t ear = INK_DIM;
    if (board.input == KNOT_IN_HEARING || board.input == KNOT_IN_SETTLING)
        ear = INK_ACCENT;
    else if (board.input == KNOT_IN_ARMING)
        ear = INK_TEXT;
    screen_icon(s, 0, 0, board.input == KNOT_IN_HEARING ||
                             board.input == KNOT_IN_SETTLING ||
                             board.input == KNOT_IN_ARMING
                                 ? KNOT_ICON_LISTENING
                                 : KNOT_ICON_LISTENING_OFF,
                ear);

    screen_icon(s, 2, 0,
                board.voice_on ? KNOT_ICON_SPEAKER : KNOT_ICON_SPEAKER_OFF,
                board.output != KNOT_OUT_QUIET ? INK_ACCENT :
                board.voice_on ? INK_TEXT : INK_DIM);

    const bool ap = status && status->hint == KNOT_VIEW_HINT_SETUP;
    const bool net = status && status->net_up;
    screen_icon(s, 4, 0, ap ? KNOT_ICON_WIFI_AP
                            : net ? KNOT_ICON_WIFI : KNOT_ICON_WIFI_OFF,
                ap ? INK_ACCENT : net ? INK_TEXT : INK_DIM);

    switch (knot_app_state(NULL)) {
    case KNOT_APP_ON:
        ink = INK_TEXT;
        screen_icon(s, 6, 0, KNOT_ICON_HEALTH_OK, ink);
        break;
    case KNOT_APP_BUSY:
    case KNOT_APP_STARTING:
    case KNOT_APP_STOPPING:
        screen_icon(s, 6, 0, KNOT_ICON_HEALTH_BUSY, INK_ACCENT);
        break;
    case KNOT_APP_FAULT:
        screen_icon(s, 6, 0, KNOT_ICON_HEALTH_FAULT, INK_ERROR);
        break;
    default:
        screen_icon(s, 6, 0, KNOT_ICON_HEALTH_OFF, INK_DIM);
        break;
    }
}

static void draw_next(screen_t *s, bool fix, int offset)
{
    const int row = g_rows - 5;
    char line[KNOT_BEAT_ARGS + 32];

    screen_clear_row(s, row, INK_PAPER);

    if (knot_beat_refused()[0]) {
        screen_center(s, row, "SCHEDULE ERROR", INK_ERROR);
        return;
    }

    const int at = nearest_row();

    if (at < 0) {
        screen_center(s, row, knot_beat_count() > 0 && !fix ? "WAITING FOR CLOCK"
                                                            : "NO PLANS",
                      INK_DIM);
        return;
    }

    if (!fix) {
        screen_center(s, row, "WAITING FOR CLOCK", INK_DIM);
        return;
    }

    int64_t local = knot_beat_next_due(at) + (int64_t)offset * 60;
    int64_t secs = local % 86400;

    if (secs < 0)
        secs += 86400;

    char text[KNOT_BEAT_ARGS];

    row_text(at, text, sizeof text);
    snprintf(line, sizeof line, "NEXT  %02d:%02d  %s", (int)(secs / 3600),
             (int)(secs / 60 % 60), text);
    screen_center(s, row, line, INK_TEXT);
}

static void draw_live(screen_t *s)
{
    const int row = g_rows - 3;
    const char *proc = view_note_line();
    const bool live = view_note_live();
    const bool strong = view_note_strong();

    screen_clear_row(s, row, INK_PAPER);

    if (!proc || !proc[0]) {
        if (knot_turn_busy())
            proc = "BUSY";
        else
            proc = knot_chat_on() ? "Listening..." : NULL;
    }
    if (!proc)
        return;

    size_t len = strlen(proc);
    const int cols = screen_cols(s, row);
    size_t at = 0;

    /* The newest words win when one row is not enough: the page is a glance,
     * and the beginning of a long draft is the part a person already heard. */
    if (live) {
        while (at < len && screen_rows(proc + at, len - at, cols) > 1) {
            size_t n = screen_fit_row(proc + at, len - at, cols);

            if (n == 0)
                break;
            at += n;
        }
        len -= at;
    }

    screen_block(s, row, 1, proc + at, len, strong ? INK_TEXT : INK_DIM);
}

static void draw_hints(screen_t *s)
{
    const int row = g_rows - 2;
    const bool chat = knot_chat_on();

    screen_clear_row(s, row, INK_PAPER);

    screen_icon(s, 6, row, KNOT_ICON_LISTENING, chat ? INK_ACCENT : INK_DIM);
    screen_text(s, 8, row, "A TALK", 6, chat ? INK_ACCENT : INK_DIM);

    const bool mouth = knot_mouth_speak();
    screen_icon(s, 17, row, mouth ? KNOT_ICON_SPEAKER : KNOT_ICON_SPEAKER_OFF,
                mouth ? INK_TEXT : INK_DIM);
    screen_text(s, 19, row, "B MUTE", 6, mouth ? INK_TEXT : INK_DIM);
}

/* Write the text grid: the status icons, the date, the next event, the live
 * hearing line and the two key hints. The hour and the companion are pixels and
 * live in `band`. */
static void draw(screen_t *s, const knot_view_status_t *status)
{
    g_now = knot_time_mono_ms();
    g_bob = (SINE[(g_now / 125u) & 31u] * 2) / 31;
    g_blink = (g_now % 4800u) < 180u;

    knot_state_view_t board;
    knot_state_read(&board);
    g_speaking = board.output != KNOT_OUT_QUIET;
    g_listening = board.input == KNOT_IN_HEARING ||
                  board.input == KNOT_IN_SETTLING ||
                  board.input == KNOT_IN_ARMING;

    screen_fill(s, INK_PAPER);

    draw_icons(s, status);

    int64_t epoch;
    const bool fix = knot_time_epoch(&epoch) && epoch > 0;
    const int offset = knot_local_offset();
    char line[32];

    if (fix)
        date_line(epoch, offset, line, sizeof line);
    else
        snprintf(line, sizeof line, "NO CLOCK");

    const int cols = screen_cols(s, 4);
    const int at = cols - (int)strlen(line);

    if (at >= 0)
        screen_text(s, at, 4, line, strlen(line), INK_DIM);
    else
        screen_center(s, 4, line, INK_DIM);

    draw_next(s, fix, offset);
    draw_live(s);
    draw_hints(s);
}

/* Rows 1..3 are the hour; rows 5..13 are the companion. Everything else is the
 * text grid. */
static bool band(int row, int first, int lines, int px_width, uint16_t *px,
                 uint32_t *hash)
{
    const int top = screen_top(g_grid, row) + first;

    if (row >= 1 && row <= 3) {
        for (int i = 0; i < lines; i++)
            time_line(px + i * px_width, px_width, top + i);
    } else if (row >= CLOCK_MASCOT_TOP / KNOT_FONT_CELL_H &&
               row < (CLOCK_MASCOT_TOP + CLOCK_MASCOT_H + KNOT_FONT_CELL_H - 1) /
                         KNOT_FONT_CELL_H) {
        for (int i = 0; i < lines; i++)
            mascot_line(px + i * px_width, px_width, top + i);
    } else {
        screen_render_lines(g_grid, row, first, lines, px);
    }

    *hash = screen_fingerprint(px, px_width * lines);
    return true;
}

static void enter(screen_t *s)
{
    g_grid = s;
    g_rows = s->rows;

    /* The clock is the whole glass: no navigation row, no status row. The face
     * draws its own four small facts and its own key hints. */
    screen_zoom_foot(s, 0, 0, 1);
    screen_fill(s, INK_PAPER);
}

const view_face_t view_face_agenda = {
    .name = "agenda",
    .enter = enter,
    .draw = draw,
    .band = band,
    .full = true,
    .frame_ms = 50,
};
