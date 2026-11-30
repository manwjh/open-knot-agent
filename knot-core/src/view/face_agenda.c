#include "face.h"

#include "app/app_def.h"
#include "json/json.h"
#include "knot/beat.h"
#include "knot/config.h"
#include "knot/knot.h"
#include "knot/time.h"
#include "voice/chat.h"

#include <stdio.h>
#include <string.h>

/* The agenda face: one surface, not four views. The top half is the hour -
 * seven-segment digits filled straight into the pixel band, the date and the
 * weekday on the grid above, the colon blinking with the seconds; before the
 * first fix the digits are a dim `--:--`. The bottom half is the schedule -
 * each row's next firing as its wall-clock hour "14:30  drink water", nearest
 * first - so one glance pairs the big clock above with the next thing due
 * below.
 *
 * The navigation and status rows are the presenter's chrome, shared with every
 * page. The bottom body row is the live hearing row: while the person speaks,
 * the sentence being recognised streams into it, so the page shows what the
 * board heard without leaving the glance. The page is passive - it reads the
 * beat's storage and the clock, and it never speaks or holds a resource on its
 * own. The beat's own account of what fired stays in beat/history.txt, off the
 * glass. */

#define GLOW_TOP 0x47F8u   /* accent cyan, the base the glow rises from */
#define WHITE    0xFFFFu
#define BLACK    0x0000u
#define DIM      0x5AEBu   /* the no-fix hour's grey */

/* One digit's seven segments, one bit each, in the usual A-G order. */
enum {
    SEG_A = 1u << 0, SEG_B = 1u << 1, SEG_C = 1u << 2, SEG_D = 1u << 3,
    SEG_E = 1u << 4, SEG_F = 1u << 5, SEG_G = 1u << 6
};

static const uint8_t DIGIT_SEGS[10] = {
    SEG_A | SEG_B | SEG_C | SEG_D | SEG_E | SEG_F,          /* 0 */
    SEG_B | SEG_C,                                          /* 1 */
    SEG_A | SEG_B | SEG_G | SEG_E | SEG_D,                  /* 2 */
    SEG_A | SEG_B | SEG_C | SEG_D | SEG_G,                  /* 3 */
    SEG_F | SEG_G | SEG_B | SEG_C,                          /* 4 */
    SEG_A | SEG_F | SEG_G | SEG_C | SEG_D,                  /* 5 */
    SEG_A | SEG_F | SEG_E | SEG_D | SEG_C | SEG_G,          /* 6 */
    SEG_A | SEG_B | SEG_C,                                  /* 7 */
    SEG_A | SEG_B | SEG_C | SEG_D | SEG_E | SEG_F | SEG_G,  /* 8 */
    SEG_A | SEG_B | SEG_C | SEG_D | SEG_F | SEG_G           /* 9 */
};

/* The grid and the geometry derived from it, settled by `enter`. */
static screen_t *g_grid;
static int g_rows;
static int g_width;      /* panel pixels across */

static int g_digit_w;    /* one digit's width */
static int g_digit_h;    /* one digit's height */
static int g_digit_top;  /* the digits' top pixel line */
static int g_colon_w;    /* the colon's width */
static int g_gap;        /* air between digits and the colon */
static int g_thick;      /* a segment's thickness */
static int g_left;       /* the left edge of the whole digit run */

static int g_date_row;         /* the grid row the date and weekday sit on */
static int g_digit_top_row;    /* the first grid row the digits own */
static int g_digit_bottom_row; /* the last grid row the digits own */
static int g_live_row;         /* the live hearing row, the bottom body row */

static int g_hour;       /* 0..23, or -1 while there is no fix */
static int g_minute;
static bool g_colon_on;  /* the seconds' phase, for the blink */

static uint16_t g_bright;  /* the glow's top colour */
static uint16_t g_dark;    /* the glow's bottom colour */

/* A linear mix in RGB565, the same channel widths the panel's shading uses. */
static uint16_t mix(uint16_t a, uint16_t b, int t, int max)
{
    int ar = (a >> 11) & 31, ag = (a >> 5) & 63, ab = a & 31;
    int br = (b >> 11) & 31, bg = (b >> 5) & 63, bb = b & 31;
    int r, g, bl;

    if (max <= 0)
        return b;

    r = ar + (br - ar) * t / max;
    g = ag + (bg - ag) * t / max;
    bl = ab + (bb - ab) * t / max;
    return (uint16_t)((r << 11) | (g << 5) | bl);
}

/* The glow at a pixel line: the top is the accent lifted toward white, the
 * bottom the accent sunk toward black, so the digits read as lit from above. */
static uint16_t glow_at(int y)
{
    int t = y - g_digit_top;

    if (t < 0)
        t = 0;
    if (t > g_digit_h)
        t = g_digit_h;
    return mix(g_bright, g_dark, t, g_digit_h);
}

/* A digit's left edge. The run is D0 gap D1 gap colon gap D2 gap D3, centred. */
static int digit_left(int slot)
{
    int offset = slot * (g_digit_w + g_gap);

    if (slot >= 2)
        offset += g_colon_w + g_gap;
    return g_left + offset;
}

/* The colon's left edge, between digit 1 and digit 2. */
static int colon_left(void)
{
    return g_left + 2 * (g_digit_w + g_gap);
}

/* Which segment a pixel (relative to a digit's top-left) belongs to, or 0. */
static uint8_t seg_at(int x, int y)
{
    const int hh = g_digit_h / 2 - g_thick;  /* a vertical bar's height */
    const int g0 = g_digit_h / 2 - g_thick / 2;

    if (y < 0 || y >= g_digit_h)
        return 0;

    if (y < g_thick)
        return SEG_A;
    if (y >= g0 && y < g0 + g_thick)
        return SEG_G;
    if (y >= g_digit_h - g_thick)
        return SEG_D;

    const bool left = x >= 0 && x < g_thick;
    const bool right = x >= g_digit_w - g_thick && x < g_digit_w;

    if (left || right) {
        if (y >= g_thick && y < g_thick + hh)
            return left ? SEG_F : SEG_B;
        if (y >= g_digit_h / 2 && y < g_digit_h / 2 + hh)
            return left ? SEG_E : SEG_C;
    }

    return 0;
}

static void geometry(void)
{
    g_width = g_grid->cols * KNOT_FONT_CELL_W;
    g_rows = g_grid->rows;

    g_colon_w = 4;
    g_gap = 3;

    /* The digits, the colon and the air are the panel's width, and the digit
     * shape is fixed, so the width decides the height. A two-to-one ratio
     * lifts the digits toward filling the top half instead of a ribbon
     * floating in a tall blank. */
    const int room = g_width - g_colon_w - 4 * g_gap;

    g_digit_w = room / 4;
    if (g_digit_w < 16)
        g_digit_w = 16;
    if (4 * g_digit_w + g_colon_w + 4 * g_gap > g_width)
        g_digit_w--;

    g_digit_h = g_digit_w * 2;
    g_thick = g_digit_h / 14;
    if (g_thick < 3)
        g_thick = 3;

    const int run = 4 * g_digit_w + g_colon_w + 4 * g_gap;

    g_left = (g_width - run) / 2;

    /* The rows: navigation (0), the date (1), the digits (2..half), the
     * schedule (half+1..), the live hearing row and the status row last. The
     * halfway row splits the body into a clock above and a list below. */
    g_date_row = 1;
    g_digit_top_row = 2;
    g_live_row = g_rows - 2;
    g_digit_bottom_row = (g_date_row + g_live_row) / 2;

    g_digit_top = screen_top(g_grid, g_digit_top_row);
    const int bottom_px = screen_top(g_grid, g_digit_bottom_row) +
                          screen_px(g_grid, g_digit_bottom_row);

    if (g_digit_top + g_digit_h > bottom_px)
        g_digit_h = bottom_px - g_digit_top;
    else
        g_digit_top += (bottom_px - g_digit_top - g_digit_h) / 2;

    g_bright = mix(GLOW_TOP, WHITE, 1, 3);
    g_dark = mix(GLOW_TOP, BLACK, 2, 3);
}

/* The local weekday name, Monday = 0. The epoch is a Thursday, so three is the
 * offset to Monday. */
static const char *const WEEKDAYS[7] = {
    "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"
};

static int weekday_of(int64_t epoch, int offset)
{
    int64_t local = epoch + (int64_t)offset * 60;
    int64_t day = local / 86400;

    if (local % 86400 < 0)
        day--;
    int wd = (int)((day + 3) % 7);

    return wd < 0 ? wd + 7 : wd;
}

static void read_clock(void)
{
    int64_t epoch;

    if (!knot_time_epoch(&epoch) || epoch <= 0) {
        g_hour = -1;
        g_minute = 0;
        g_colon_on = false;
        return;
    }

    const int offset = knot_local_offset();
    int64_t local = epoch + (int64_t)offset * 60;
    int64_t secs = local % 86400;

    if (secs < 0)
        secs += 86400;

    g_hour = (int)(secs / 3600);
    g_minute = (int)(secs / 60 % 60);
    g_colon_on = ((int)(secs % 60) & 1) == 0;
}

/* The date and weekday on the grid above the digits; a board without a fix
 * says `--:--` quietly. */
static void paint_date(screen_t *s, bool fix, int64_t epoch, int offset)
{
    if (!fix) {
        screen_center(s, g_date_row, "--:--", INK_DIM);
        return;
    }

    char line[KNOT_BEAT_ARGS + 16];
    char date[16];

    knot_time_date(epoch, offset, date, sizeof date);
    snprintf(line, sizeof line, "%s %s", date, WEEKDAYS[weekday_of(epoch, offset)]);
    screen_center(s, g_date_row, line, INK_DIM);
}

/* Fill one pixel line of the digit area and the colon. */
static void clock_line(uint16_t *line, int px_width, int y)
{
    const uint16_t paper = screen_paper_rgb();
    const int dy = y - g_digit_top;
    int digits[4];

    for (int i = 0; i < px_width; i++)
        line[i] = paper;

    if (g_hour < 0) {
        /* --:-- : every digit a dash, the colon dim too. */
        const int g0 = g_digit_h / 2 - g_thick / 2;

        if (dy >= g0 && dy < g0 + g_thick) {
            for (int s = 0; s < 4; s++) {
                const int x0 = digit_left(s);

                for (int x = x0 + g_thick; x < x0 + g_digit_w - g_thick; x++)
                    if (x >= 0 && x < px_width)
                        line[x] = DIM;
            }
        }
        return;
    }

    digits[0] = g_hour / 10;
    digits[1] = g_hour % 10;
    digits[2] = g_minute / 10;
    digits[3] = g_minute % 10;

    if (dy < 0 || dy >= g_digit_h)
        return;

    for (int s = 0; s < 4; s++) {
        const int x0 = digit_left(s);
        const uint8_t seg = DIGIT_SEGS[digits[s]];

        for (int x = 0; x < g_digit_w; x++) {
            const int ax = x0 + x;
            uint8_t here;

            if (ax < 0 || ax >= px_width)
                continue;
            here = seg_at(x, dy);
            if (here && (seg & here))
                line[ax] = glow_at(y);
        }
    }

    /* The colon: two dots, blinking with the seconds. */
    const int cx = colon_left();
    const int dot_h = g_thick;
    const int top_dot = g_digit_top + g_digit_h / 3 - dot_h / 2;
    const int bot_dot = g_digit_top + g_digit_h * 2 / 3 - dot_h / 2;

    if (g_colon_on) {
        for (int x = cx; x < cx + g_colon_w; x++) {
            if (x < 0 || x >= px_width)
                continue;
            if (y >= top_dot && y < top_dot + dot_h)
                line[x] = glow_at(y);
            if (y >= bot_dot && y < bot_dot + dot_h)
                line[x] = glow_at(y);
        }
    }
}

/* The local hour and minute of an epoch, "HH:MM". */
static void hm(int64_t epoch, int offset, char *out, size_t cap)
{
    int64_t local = epoch + (int64_t)offset * 60;
    int64_t secs = local % 86400;

    if (secs < 0)
        secs += 86400;
    snprintf(out, cap, "%02d:%02d", (int)(secs / 3600), (int)(secs / 60 % 60));
}

/* The nearest firing among the rows, 0 when there is none or there is no fix. */
static int64_t nearest_due(void)
{
    int64_t best = 0;
    const int n = knot_beat_count();

    for (int i = 0; i < n; i++) {
        const int64_t d = knot_beat_next_due(i);

        if (d > 0 && (best == 0 || d < best))
            best = d;
    }
    return best;
}

/* The row's text: the words it will say. A `voice` reminder carries them in
 * the `text` field of its argument, so the list shows the words, not the JSON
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

/* Collect every row's (due, text) into `due`/`text`, nearest first. */
static int collect_rows(int64_t *due, char (*text)[KNOT_BEAT_ARGS], int max)
{
    int n = knot_beat_count();
    int m = 0;

    if (n > max)
        n = max;

    for (int i = 0; i < n; i++) {
        const int64_t d = knot_beat_next_due(i);

        if (d <= 0)
            continue;
        due[m] = d;
        row_text(i, text[m], KNOT_BEAT_ARGS);
        m++;
    }

    for (int i = 1; i < m; i++) {
        const int64_t d = due[i];
        char tmp[KNOT_BEAT_ARGS];

        snprintf(tmp, sizeof tmp, "%s", text[i]);
        int j = i;

        while (j > 0 && due[j - 1] > d) {
            due[j] = due[j - 1];
            memmove(text[j], text[j - 1], KNOT_BEAT_ARGS);
            j--;
        }
        due[j] = d;
        snprintf(text[j], KNOT_BEAT_ARGS, "%s", tmp);
    }
    return m;
}

/* The schedule, one row per next firing as its wall-clock hour. The rows read
 * nearest first, so the line at the top is the one a person needs first, and
 * the big clock above it names the same hour the line does. A board with no
 * rows says so, centred in the list's own half. */
static void draw_list(screen_t *s, int top, int bottom, int offset, bool fix)
{
    int64_t due[KNOT_BEAT_ENTRIES];
    char text[KNOT_BEAT_ENTRIES][KNOT_BEAT_ARGS];
    const int m = collect_rows(due, text, KNOT_BEAT_ENTRIES);

    if (m == 0) {
        const char *empty = "no schedule";

        if (knot_beat_refused()[0])
            empty = "schedule error";
        else if (knot_beat_count() > 0)
            empty = fix ? "no upcoming" : "waiting for clock";
        screen_center(s, top + (bottom - top) / 2, empty, INK_DIM);
        return;
    }

    for (int i = 0; i < m && top <= bottom; i++, top++) {
        char line[KNOT_BEAT_ARGS + 32];
        char when[16];

        hm(due[i], offset, when, sizeof when);
        snprintf(line, sizeof line, "%s  %s", when, text[i]);
        screen_block(s, top, 1, line, strlen(line), INK_TEXT);
    }
}

/* The live hearing row: the sentence being recognised, in dim ink on the
 * bottom body row. The newest words stay when one row is not enough. A wait
 * note or a failure keeps the same row while a turn is busy. */
static void draw_live(screen_t *s)
{
    const char *proc = view_note_line();
    const bool live = view_note_live();
    const bool strong = view_note_strong();

    screen_clear_row(s, g_live_row, INK_PAPER);

    if (!proc || !proc[0])
        proc = knot_chat_on() ? "Listening..." : NULL;
    if (!proc)
        return;

    size_t len = strlen(proc);
    const int cols = screen_cols(s, g_live_row);
    size_t at = 0;

    if (live) {
        while (at < len && screen_rows(proc + at, len - at, cols) > 1) {
            size_t n = screen_fit_row(proc + at, len - at, cols);

            if (n == 0)
                break;
            at += n;
        }
        len -= at;
    }

    screen_block(s, g_live_row, 1, proc + at, len, strong ? INK_TEXT : INK_DIM);
}

/* Write the grid: the date above the clock, the schedule below it, and the
 * live row at the bottom of the body. The digits themselves are pixels, so
 * they are not part of the grid. */
static void draw(screen_t *s, const knot_view_status_t *status)
{
    (void)status;

    const int top = screen_main_top(s);
    const int bottom = screen_main_bottom(s);

    for (int r = top; r <= bottom; r++)
        screen_clear_row(s, r, INK_PAPER);

    int64_t epoch;
    const bool fix = knot_time_epoch(&epoch) && epoch > 0;
    const int offset = knot_local_offset();

    paint_date(s, fix, epoch, offset);
    draw_list(s, g_digit_bottom_row + 1, g_live_row - 1, offset, fix);

    draw_live(s);
}

/* The digits are pixels; every other row is the grid, so the date, the list
 * and the live row all come from the text the draw step wrote. */
static bool band(int row, int first, int lines, int px_width, uint16_t *px,
                 uint32_t *hash)
{
    if (row >= g_digit_top_row && row <= g_digit_bottom_row) {
        read_clock();

        const int y0 = screen_top(g_grid, row) + first;

        for (int i = 0; i < lines; i++)
            clock_line(px + i * px_width, px_width, y0 + i);
    } else {
        screen_render_lines(g_grid, row, first, lines, px);
    }

    *hash = screen_fingerprint(px, px_width * lines);
    return true;
}

static void enter(screen_t *s)
{
    g_grid = s;

    /* One cell everywhere: the digits are pixels, and the reading lists are a
     * row each, so a page shows the whole schedule without scrolling. */
    screen_zoom_foot(s, 1, 1, 1);
    geometry();

    screen_fill(s, INK_PAPER);
}

static void status(screen_t *s, const knot_view_status_t *st)
{
    (void)st;

    /* An invited conversation takes the first slot; the schedule remains
     * visible beside it whenever the row has room. */
    int at = 0;

    if (knot_chat_on())
        at = view_status_next(s, at, view_status_text(s, at, "LISTEN", INK_TEXT));
    else if (knot_turn_busy())
        at = view_status_next(s, at, view_status_text(s, at, "BUSY", INK_ACCENT));

    const int64_t due = nearest_due();

    if (due > 0) {
        char when[16];

        hm(due, knot_local_offset(), when, sizeof when);
        at = view_status_next(s, at, view_status_text(s, at, "NEXT", INK_ACCENT));
        (void)view_status_text(s, at, when, INK_TEXT);
    }
}

const view_face_t view_face_agenda = {
    .name = "agenda",
    .enter = enter,
    .draw = draw,
    .status = status,
    .band = band,
};
