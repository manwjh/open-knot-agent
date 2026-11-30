#include "face.h"

#include "knot/app.h"
#include "knot/transform.h"
#include "knot/translate.h"
#include "voice/ear.h"


#include <stdio.h>
#include <string.h>

/* The two-way interpreter's face. The body is two fixed zones - A above, B
 * below - each holding one whole language: its own sentences and the other
 * side's translations into it. A sentence's source lands in its language's
 * zone and its translation in the other zone, so each person reads one
 * language and nothing else. The band between the zones names the languages
 * and never moves. Live recognition stays at the bottom of its own zone, in
 * dim ink and at most two rows. The model never sees this page. */

#define TR_LIVE_ROWS 2

static void clear_body(screen_t *s, int row)
{
    const int bottom = screen_main_bottom(s);

    for (; row <= bottom; row++)
        screen_clear_row(s, row, INK_PAPER);
}

/* The page's own reason, when the app opened degraded: a board with no
 * recogniser keeps the glass and states the missing capability at the top,
 * instead of a page that looks ready and a key that does nothing. Two rows at
 * most, so the zones still have room for the exchange that was already read. */
static int banner(screen_t *s, int row)
{
    const char *why = knot_app_why();
    int rows;
    int room;

    if (!why || !why[0] || row >= s->rows)
        return row;

    room = s->rows - row;
    rows = screen_rows(why, strlen(why), screen_cols(s, row));
    if (rows > 2)
        rows = 2;
    if (rows > room)
        rows = room;

    return row + screen_block(s, row, rows, why, strlen(why), INK_WARN);
}

/* The source line wears the ink of the channel it came in on: a spoken
 * sentence is ordinary text, a typed one the mark. The translation keeps the
 * accent, so what came in, where it came from and what came back are three
 * inks rather than three words. */
static screen_ink_t source_ink(int side, int from_oldest)
{
    return knot_translate_side_source(side, from_oldest) == KNOT_TRANSLATE_TEXT
               ? INK_MARK : INK_TEXT;
}

/* Keep the newest words when the whole draft does not fit its live window. */
static size_t live_tail(const char *text, size_t len, int cols, int rows)
{
    size_t at = 0;

    while (at < len && screen_rows(text + at, len - at, cols) > rows) {
        size_t n = screen_fit_row(text + at, len - at, cols);

        if (n == 0)
            break;
        at += n;
    }

    return at;
}

/* One fixed zone: its transcript laid newest-at-the-bottom inside
 * [ztop .. zbottom]. Live text reserves up to two rows at that same bottom;
 * it cannot borrow a row from the other zone or move the band.
 *
 * The zone holds one language, drawn in the order the exchanges happened: its
 * own sentences (this side's source) and the other side's translations into it
 * (the other side's answer). The two lists share one exchange number, so they
 * interleave rather than stack in two blocks. */
static void draw_zone(screen_t *s, int side, int ztop, int zbottom,
                      const char *live, size_t live_len)
{
    int row = zbottom;
    int i = knot_translate_side_rows(side) - 1;
    int j = knot_translate_side_rows(1 - side) - 1;

    if (live && live_len > 0 && row >= ztop) {
        const int room = row - ztop + 1;
        const int rows = room < TR_LIVE_ROWS ? room : TR_LIVE_ROWS;
        const int live_top = row - rows + 1;
        const size_t at = live_tail(live, live_len, screen_cols(s, row), rows);

        (void)view_place(s, live_top, row, live + at, live_len - at, INK_DIM);
        row = live_top - 1;
    }

    while (row >= ztop && (i >= 0 || j >= 0)) {
        const int own_seq = i >= 0 ? knot_translate_side_seq(side, i) : -1;
        const int other_seq = j >= 0 ? knot_translate_side_seq(1 - side, j) : -1;

        if (i >= 0 && (j < 0 || own_seq > other_seq)) {
            char src[256];

            src[0] = '\0';
            if (knot_translate_side_row(side, i, src, sizeof src, NULL, 0) > 0 &&
                src[0] != '\0')
                row = view_place(s, ztop, row, src, strlen(src),
                                 source_ink(side, i));
            i--;
        } else if (j >= 0) {
            char dst[256];

            dst[0] = '\0';
            (void)knot_translate_side_row(1 - side, j, NULL, 0, dst, sizeof dst);
            if (dst[0] != '\0')
                row = view_place(s, ztop, row, dst, strlen(dst),
                                 knot_translate_side_fault(1 - side, j)
                                     ? INK_WARN : INK_ACCENT);
            else
                row = view_place(s, ztop, row, "Translating...",
                                 sizeof("Translating...") - 1, INK_DIM);
            j--;
        } else {
            break;
        }
    }
}

/* The band between the two zones carries the languages: `↑ <A>` on the left,
 * `↓ <B>` on the right, so naming a language spends none of the body's rows.
 * The arrows point the way each person reads - up into A, down into B - and the
 * side carrying the conversation wears the badge, so the glass still names who
 * is being heard. */
static void draw_band(screen_t *s, int row)
{
    const char *a = knot_translate_lang_own();
    const char *b = knot_translate_lang_other();
    const char *aname = a && a[0] ? a : "?";
    const char *bname = b && b[0] ? b : "?";
    const int cols = screen_cols(s, row);
    char left[40];
    char right[40];
    int ln;
    int rn;

    ln = snprintf(left, sizeof left, "\xe2\x86\x91 %s", aname);
    rn = snprintf(right, sizeof right, "\xe2\x86\x93 %s", bname);
    if (ln < 0)
        ln = 0;
    if (rn < 0)
        rn = 0;

    /* The arrow is a wide glyph, two cells; the rest is one cell a byte. */
    const int rw = 3 + (int)strlen(bname);

    screen_clear_row(s, row, INK_DIM);
    screen_text(s, 0, row, left, (size_t)ln,
                knot_translate_active() == KNOT_TRANSLATE_A
                    ? INK_BADGE : INK_TEXT);
    screen_text(s, cols - rw, row, right, (size_t)rn,
                knot_translate_active() == KNOT_TRANSLATE_B
                    ? INK_BADGE : INK_TEXT);
}

static void draw(screen_t *s, const knot_view_status_t *status)
{
    int top = screen_main_top(s);
    const int bottom = screen_main_bottom(s);
    int mid;
    int live_side;
    char hear[256];
    const char *live;
    size_t hn;

    (void)status;

    clear_body(s, top);
    top = banner(s, top);

    if (!knot_translate_on()) {
        view_place(s, top, bottom, "No speech path",
                   sizeof("No speech path") - 1, INK_DIM);
        return;
    }

    mid = top + (bottom - top) / 2;
    live_side = knot_translate_hearing_side();

    hn = knot_translate_hearing(hear, sizeof hear);
    live = hn > 0 ? hear : NULL;
    if (!live && knot_translate_rows() == 0) {
        live = knot_translate_listening() ? "Listening..." : "Press A";
        hn = strlen(live);
    }

    /* The midpoint depends only on the body's geometry. Neither history nor a
     * growing live sentence can move the band or resize the other zone. */
    if (mid - 1 >= top && mid + 1 <= bottom) {
        draw_zone(s, KNOT_TRANSLATE_A, top, mid - 1,
                  live_side == KNOT_TRANSLATE_A ? live : NULL, hn);
        draw_band(s, mid);
        draw_zone(s, KNOT_TRANSLATE_B, mid + 1, bottom,
                  live_side == KNOT_TRANSLATE_B ? live : NULL, hn);
    } else {
        draw_band(s, mid);
    }
}

static void enter(screen_t *s)
{
    screen_zoom_foot(s, 1, 1, knot_view_scale());
}

/* The status row keeps the live state, whether translations are spoken, the
 * number of exchanges and the wire. */
static void status(screen_t *s, const knot_view_status_t *st)
{
    const char *word;
    screen_ink_t word_ink;

    /* The word and the ink that marks it are chosen together, so the two can
     * never disagree: the ear that is listening is the one the accent picks
     * out, and every other word is plain. */
    if (knot_translate_settling() || knot_transform_busy()) {
        word = "BUSY";
        word_ink = INK_ACCENT;
    } else if (knot_translate_listening()) {
        word = "LISTEN";
        word_ink = INK_TEXT;
    } else if (knot_translate_on()) {
        word = "READY";
        word_ink = INK_ACCENT;
    } else {
        word = "OFF";
        word_ink = INK_ACCENT;
    }

    char lines[16];
    int at = 0;

    (void)st;
    snprintf(lines, sizeof lines, "%d %s", knot_translate_rows(),
             knot_translate_rows() == 1 ? "LINE" : "LINES");

    at = view_status_next(s, at, view_status_text(s, at, word, word_ink));
    /* The B key toggles the speaker; while it is on every translation that
     * arrives is spoken, so the word mirrors the nav bar's speaker icon. */
    if (knot_mouth_speak())
        at = view_status_next(s, at, view_status_text(s, at, "SAY", INK_ACCENT));
    at = view_status_next(s, at, view_status_text(s, at, lines, INK_DIM));
    (void)view_status_wire(s, at);
}

const view_face_t view_face_translate = {
    .name = "translate",
    .enter = enter,
    .draw = draw,
    .status = status,
};
