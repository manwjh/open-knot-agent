#include "knot/view.h"

#include "knot/app.h"
#include "knot/audio.h"
#include "knot/bus.h"
#include "knot/display.h"
#include "knot/log.h"
#include "knot/net.h"
#include "knot/rtos.h"
#include "knot/settings.h"
#include "knot/state.h"
#include "knot/time.h"

#include "knot/knot.h"          /* knot_local_offset, knot_turn_busy */
#include "knot/vision.h"       /* the chat key's second press */
#include "canvas/board.h"
#include "canvas/canvas.h"
#include "font.h"
#include "key.h"
#include "face.h"
#include "screen.h"
#include "splash.h"
#include "voice/chat.h"
#include "voice/ear.h"
#include "voice/voice.h"

#include <stdio.h>
#include <string.h>

/* The window is a conversation, and a conversation is one stream: the question
 * and the answer arrive at the same cursor in the order they were said, so one
 * ring holds them and the panel never has to decide which half a line belongs
 * to. A ring is measured in rows, because a row is what the screen scrolls -
 * where a line broke is nobody's business.
 *
 * The turn's process is not a row. A note - the wait, the retry, the sentence a
 * failure says before the turn ends - takes the first body row while it is
 * current and is cleared when the conversation moves. The log is not here at
 * all: it is the cable's, and the web's module page where a module keeps one.
 * Three screens of conversation: enough for the last few turns, small enough
 * that the whole window is five kilobytes and never an allocation. It lives in
 * `g`, with the grids and the pixel band. */
#define RING_SLOTS 48
#define LINE_BYTES 104

/* A press is a click, a double or a long. The windows are the keys': A's
 * long press comes back to the conversation, B's hold walks the pages, and B's
 * single press interrupts - which is why B's double window is the shorter one.
 * A click waits its window before it acts; a long fires at its threshold. */
#define KEY_LONG_MS     800u
#define KEY_DOUBLE_MS   300u
#define MENU_LONG_MS    2000u
#define MENU_DOUBLE_MS  200u
#define KEY_TICK_MS     20u

/* The voice field's cost on the bar, in cells: a three-letter word, the column
 * that would be its separator, and the separator itself. Fixed, because both
 * directions are always on the bar whether or not either is doing anything. */

/* The wire's direction, in cells: two letters and the air that separates them
 * from the voice field behind. The picture's mark takes the same slot and is
 * three letters long, which is why the air is two: the row is otherwise full, and
 * a word that came and went would move the rest of it twice per turn. */
#define WIRE_CELLS 4u

/* The hour is the one fact on the navigation row that changes length with what
 * it says: `--:--` before a fix, `HH:MM:SS` after. It is printed at the right
 * edge, and the page name is centred in the room its widest state leaves -
 * padded, never clipped - so the name keeps its column whether the hour shows
 * "--:--" or "HH:MM:SS". The row is read back as text down the cable, where a
 * column is what a reader counts. */
#define CLOCK_CELLS 8u       /* "HH:MM:SS" */

/* Ten frames a second: enough that a streamed answer does not read as bursts,
 * slow enough that a repaint never competes with the cable for the bus. A picture
 * asks for a finer tempo of its own: a storyboard at ten frames reads as a
 * slideshow. */
#define FRAME_MS     100
#define CANVAS_MS    40
#ifdef KNOT_CANVAS_THORVG
#define PAINT_STACK 8192
#else
#define PAINT_STACK 4096
#endif

/* A photograph in the conversation, and the pixels behind it. Three slots: the
 * newest picture and the one above it can both be on the glass at once, and a
 * third press must not take the picture a reader is still looking at. The
 * buffer is the panel's area in bytes - half its pixels, two bytes each - which
 * is what a picture capped at half the body costs; the pool is external RAM on
 * a board that names a section for it. */
#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

#if KNOT_CAMERA
#define PHOTO_SLOTS   1
#define PHOTO_PX_MAX  ((SCREEN_PANEL_LONG * SCREEN_PANEL_SHORT) / 2)
#endif

/* The strip the panel is asked for is half a text row. The bus carries the same
 * bytes either way - a row that changed costs two transfers instead of one, and
 * four at twice the cell - but the scratch buffer the presenter holds is half as
 * large, and the panel already takes one line at a time when it is cleared.
 *
 * A body row at the largest zoom is four strips tall, and the fingerprint table
 * has a slot for each: the stride is the most strips a row can take, never the
 * two a one-cell row happens to have. */
#define BAND_LINES   (KNOT_FONT_CELL_H / 2)
#define STRIPS_MAX   (KNOT_FONT_CELL_H * SCREEN_ZOOM_MAX / BAND_LINES)

typedef struct {
    uint8_t len;      /* bytes written, terminator not counted */
    uint8_t cells;    /* columns used */
    uint8_t ink;
    uint8_t kind;     /* 0 text, 1 a photograph */
    uint8_t slot;     /* which pooled picture, when `kind` is one */
    uint8_t say_from; /* the spoken run of `text`, in this row's bytes */
    uint8_t say_to;   /* ... from here to here; equal is none of it */
    uint16_t photo_id;/* the picture that slot held when this row was added */
    char text[LINE_BYTES];
} line_t;

#if KNOT_CAMERA
/* One scaled photograph. `w` is the panel's width, so a row is a whole line of
 * the band; `h` is its height in pixels and never more than half the body. A
 * build with no eye carries none of this: the pool is the largest buffer the
 * terminal owns, and a board that cannot take a picture has no row to put in
 * it. */
typedef struct {
    uint16_t px[PHOTO_PX_MAX];
    int w;
    int h;
    uint16_t id;
    uint32_t stamp;
} photo_t;

static photo_t g_photo[PHOTO_SLOTS] KNOT_EXT_RAM_BSS;
static uint16_t g_photo_seq;
static uint32_t g_photo_stamp;
#endif

typedef struct {
    line_t line[RING_SLOTS];
    uint16_t head;    /* the slot the next line goes into */
    uint16_t count;
    int cols;         /* wrap width */
    bool cursor;      /* the newest row may still be written into */
} ring_t;

/* The grids, the conversation and the pixel band are the view's RAM. On a board
 * that names an external section they live there. The paint task never writes
 * the volume, so a flash write with the cache off does not read them, and the
 * internal heap stays with the loop's stack and the handshake. The band is the
 * buffer the panel's SPI DMA sends; the DMA on this chip can read external RAM,
 * and the panel flushes the cache before the transfer.
 *
 * The section is zeroed, so it cannot carry an initializer. `view_prime` puts
 * the four sentinels back before anything reads them: no face yet, no switch
 * waiting, one cell, and the widest wrap until a panel says how wide it is. A
 * row can be buffered before the panel exists, which is why the wrap cannot
 * wait for `knot_view_start`. */
static struct {
    bool open;
    bool painted;                 /* the panel holds what `shown` says */
    bool front;                   /* the last frame put the picture up */
    bool touch;                   /* a module changed the glass; draw next tick */
    uint32_t touched_ms;          /* when that touch landed */
    uint32_t touch_logged_ms;     /* the last touch-to-paint line, throttled */
    screen_t drawn;               /* what the active face has drawn */
    screen_t shown;               /* what the panel is showing */
    uint32_t row_hash[SCREEN_MAX_ROWS * STRIPS_MAX];  /* ditto, per strip */
    uint16_t band[SCREEN_MAX_COLS * KNOT_FONT_CELL_W * BAND_LINES];
    ring_t win;
    int face;                     /* -1 until a face is chosen */
    int pending;                  /* a switch waiting for the next frame */
    uint32_t epoch;               /* increments when the face changes */
    int scale;                    /* the cell the terminal body is drawn at */
    bool streamed;                /* fragments are on screen, and are provisional */
    /* The spoken run of the answer the next `say` frame will write: the one
     * fact its writer knows and the words no longer carry, because the tag was
     * stripped before they arrived. Consumed by that frame. */
    size_t say_at;
    size_t say_len;
    /* The board's own voice while a turn has nothing to show yet. It is not a
     * row: one line, above the conversation, cleared when the conversation
     * moves. */
    char note[128];
    bool note_on;
    bool note_strong;
    bool note_live;
    /* The canvas page's committed question, held on the bottom of the picture
     * once the live draft is confirmed. It is the same line the draft used,
     * drawn solid, and it stays until the next input or the page is left. */
    bool canvas_q_on;
    char canvas_q[128];
    struct {
        bool on;
        uint8_t slot;
        uint16_t id;
        int w;
        int h;
    } pin;                        /* the newest photograph, kept for the raw copy */
    bool preview_hold;            /* the picture is a look-at preview, not a face */
    uint32_t preview_until;       /* when an unanswered preview comes down */
    knot_view_stream_t stream;    /* where those fragments began */
    knot_view_status_t status;
    knot_view_sense_t sense;
#if KNOT_FACE_SETUP
    /* The Wi-Fi setup face. `prov_open` is the session, `pending`/`face` are
     * the glass: a person who switches back to the terminal still has an access
     * point waiting, and the board still owns the session until it closes it. */
    knot_view_provision_t prov;
    bool prov_open;
    int prov_back;                /* the face to restore when the session ends */
    knot_view_wifi_t wifi;        /* the board's facts, for a caller without them */
#endif
} g KNOT_EXT_RAM_BSS __attribute__((aligned(4)));

_Static_assert(__builtin_offsetof(__typeof__(g), band) % 4 == 0,
               "the pixel band is a DMA source and must start on a word");
_Static_assert(sizeof(g.band) % 4 == 0,
               "the pixel band length must be a multiple of a word");

static bool g_primed;

/* The faces this firmware ships, in the order the keys walk them. The canvas is
 * a face now: the whiteboard is its own app and its own page, and the picture
 * in front of the panel is that page rather than a layer over the conversation.
 * The settings card, the USB card and the pairing card are the last faces: each
 * is a door, not an app, and they sit after the setup card so the setup face's
 * own index stays put.
 *
 * This is the built-in list, not the table a face is looked up in. The table is
 * `g_faces` below: the built-ins fill its head at boot, and a board's own faces
 * - registered with `knot_view_face_register` - follow them. A board adds a
 * face with one call and never edits this file. */
static const view_face_t *const BUILTIN_FACES[VIEW_FACE_COUNT] = {
    &view_face_tui,
    &view_face_translate,
    &view_face_meeting,
    &view_face_canvas,
    &view_face_agenda,
#if KNOT_FACE_SETUP
    &view_face_setup,
#endif
    &view_face_settings,
    &view_face_usb,
    &view_face_ble,
    &view_face_pairing,
    &view_face_allow,
};

/* How many faces one table may hold: the built-ins and a board's own, together.
 * A face is a pointer, so this table's cost is thirty-two words - room for the
 * ten the firmware ships and twenty-two more for the apps that are not
 * written yet, because each app that comes brings a face and some bring two.
 * The headroom costs one small static table; a board that still runs out raises
 * the number here and pays the same small price. */
#define VIEW_FACE_SLOTS 32

/* The table a face is looked up in, and how many slots it holds today. Indexed
 * by `g.face` and `g.pending`, so an index is what a switch names and what a
 * board's registration returns. */
static const view_face_t *g_faces[VIEW_FACE_SLOTS];
static int g_face_count;

#if KNOT_FACE_SETUP
#define SETUP_FACE 5

_Static_assert(SETUP_FACE < VIEW_FACE_COUNT, "the setup face left the table");
#endif

/* The frame-bus slot the view holds. -1 until `knot_view_start` subscribes; the
 * view is the one reader of the semantic stream that draws the conversation, so
 * it subscribes once the panel exists and keeps the slot for the life of the
 * boot. */
static int g_bus_slot = -1;

/* The view's reader of the semantic stream. The glass wants the conversation
 * and nothing else: a fragment, the retraction of one, the answer that closes
 * it, and a turn's failure. A settings row, a tool answer and a refusal are for
 * the cable; the bus hands every frame to every reader, and this reader drops
 * what it does not draw. */
static void view_on_event(const char *t, const char *id, const char *v, size_t len)
{
    (void)id;

    if (strcmp(t, "delta") != 0 && strcmp(t, "drop") != 0 &&
        strcmp(t, "say") != 0 && strcmp(t, "err") != 0)
        return;

    knot_view_frame(t, v, len);
}

static void view_prime(void)
{
    if (g_primed)
        return;
    g.face = -1;
    g.pending = -1;
    g.scale = 1;
    g.win.cols = SCREEN_MAX_COLS;

    /* The built-in faces sit at the head of the runtime table. A board that
     * registers a face before the panel exists reaches `view_prime` through
     * `knot_view_face_register`, so the built-ins are always here before any
     * registration is appended. */
    for (int i = 0; i < (int)VIEW_FACE_COUNT; i++)
        g_faces[i] = BUILTIN_FACES[i];
    g_face_count = (int)VIEW_FACE_COUNT;

    g_primed = true;
}

/* The panel's own preferences live in the medium the settings use, under keys
 * the settings table does not know: which cell a body is drawn at is a fact
 * about this glass, and no turn runs on it. */
#define SCALE_KEY "view.scale"

static const knot_kv_t *g_kv;

/* The one font the board has. The canvas draws words from it too, so it is
 * registered here rather than in a face: a face is a way of looking at the panel
 * and the picture is part of what the board can say, whichever face is up. */
static const knot_glyphs_t FONTS = { KNOT_FONT_CELL_H, knot_font_glyph };

/* ---- the stream --------------------------------------------------------- */

static line_t *newest(ring_t *r)
{
    return &r->line[(r->head + RING_SLOTS - 1) % RING_SLOTS];
}

static line_t *add(ring_t *r, uint8_t ink)
{
    line_t *l = &r->line[r->head];

    r->head = (uint16_t)((r->head + 1) % RING_SLOTS);
    if (r->count < RING_SLOTS)
        r->count++;

    l->len = 0;
    l->cells = 0;
    l->ink = ink;
    l->kind = 0;
    l->slot = 0;
    l->say_from = 0;
    l->say_to = 0;
    l->photo_id = 0;
    l->text[0] = '\0';
    r->cursor = true;
    return l;
}

static void put(line_t *l, const char *bytes, size_t len, int cells, uint8_t ink)
{
    memcpy(l->text + l->len, bytes, len);
    l->len = (uint8_t)(l->len + len);
    l->text[l->len] = '\0';
    l->cells = (uint8_t)(l->cells + (unsigned)cells);
    l->ink = ink;
}

/* Text flows into rows: a wide glyph never straddles two, and a row with no
 * room for what comes next starts another. When the cursor is open the text
 * continues the newest row - that is what makes a streamed answer arrive as one
 * paragraph instead of a row per frame.
 *
 * `mark_at` and `mark_len` name the run of this text the speaker reads, in the
 * text's own bytes; the rows it touches remember the range so the face can
 * paint it apart. A caller with nothing to mark passes 0, 0 - which is also
 * what an answer with no `<say>` tag has to say. */
static void flow(ring_t *r, const char *text, size_t len, uint8_t ink,
                 size_t mark_at, size_t mark_len)
{
    view_prime();

    for (size_t i = 0; i < len;) {
        size_t took = 0;
        uint32_t cp = knot_font_utf8(text + i, len - i, &took);

        if (took == 0)
            break;

        const size_t at = i;
        i += took;

        if (cp == '\n') {
            add(r, ink);
            continue;
        }

        char blank = ' ';
        const char *bytes = text + i - took;
        int width = 1;

        if (cp < 0x20) {
            bytes = &blank;
            took = 1;
        } else if (cp <= 0xFFFF) {
            const uint8_t *rows;
            width = knot_font_glyph(cp, &rows) == 2 ? 2 : 1;
        }

        line_t *l = r->cursor && r->count ? newest(r) : add(r, ink);

        if (l->cells + (size_t)width > (size_t)r->cols ||
            l->len + took + 1 > LINE_BYTES)
            l = add(r, ink);

        const bool marked = mark_len != 0 &&
                            at >= mark_at && at < mark_at + mark_len;

        if (marked && l->say_from == l->say_to)
            l->say_from = l->len;

        put(l, bytes, took, width, ink);

        if (marked)
            l->say_to = l->len;
    }
}

/* One thing said, on rows of its own: the next writer starts below it rather
 * than continuing it. `mark_at` and `mark_len` are the spoken run, as `flow`
 * takes them. */
static void say_row(ring_t *r, const char *text, size_t len, uint8_t ink,
                    size_t mark_at, size_t mark_len)
{
    r->cursor = false;
    flow(r, text, len, ink, mark_at, mark_len);
    r->cursor = false;
}

static const char *at(const ring_t *r, size_t from_newest, uint8_t *ink)
{
    size_t seen = 0;

    for (size_t i = 0; i < r->count; i++) {
        const line_t *l = &r->line[(r->head + RING_SLOTS - 1 - i) % RING_SLOTS];

        if (seen++ == from_newest) {
            if (ink)
                *ink = l->ink;
            return l->text;
        }
    }

    return NULL;
}

size_t knot_view_count(void)
{
    return g.win.count;
}

const char *knot_view_line(size_t from_newest, uint8_t *ink)
{
    return at(&g.win, from_newest, ink);
}

void knot_view_touch(void)
{
    if (!g.open)
        return;

    knot_lock();
    if (!g.touch) {
        /* The first unserved touch keeps its timestamp: a burst reports the
         * wait from the moment the glass first went stale, not from its tail. */
        g.touch = true;
        g.touched_ms = knot_time_mono_ms();
    }
    knot_unlock();
}

#if KNOT_CAMERA
/* Scale one frame into a pooled picture: the panel's width, an aspect-true
 * height no larger than half the body, and the photograph centred in the black
 * its width leaves. The loop runs once per press, on the loop's task, so the
 * paint task only ever copies lines it already has. */
static void scale_into(photo_t *p, const uint16_t *src, int sw, int sh, int width)
{
    /* The body's height, not the pixel offset its first row starts at:
     * `screen_main_px` is a y coordinate on the panel, and using it as a height
     * made a photograph eight pixels tall. */
    int main_px = screen_main_rows(&g.drawn) * KNOT_FONT_CELL_H * g.drawn.zoom;

    if (main_px <= 0)
        main_px = KNOT_BOARD_PANEL_HEIGHT;

    int cap_h = main_px / 2;

    /* Eight rows is the most a picture may take: at cell 1 that is half
     * the body, at cell 2 four rows of 32 px. The paragraph below keeps room to
     * answer in, which is what the old unlimited half-body cap lost. */
    if (cap_h > 8 * KNOT_FONT_CELL_H)
        cap_h = 8 * KNOT_FONT_CELL_H;
    if (cap_h < KNOT_FONT_CELL_H)
        cap_h = KNOT_FONT_CELL_H;
    if (cap_h > PHOTO_PX_MAX / (width > 0 ? width : 1))
        cap_h = PHOTO_PX_MAX / (width > 0 ? width : 1);

    int fit_h = (int)((long)width * sh / (sw > 0 ? sw : 1));

    if (fit_h > cap_h)
        fit_h = cap_h;
    if (fit_h < 1)
        fit_h = 1;

    int fit_w = (int)((long)sw * fit_h / (sh > 0 ? sh : 1));

    if (fit_w > width)
        fit_w = width;
    if (fit_w < 1)
        fit_w = 1;

    const int x0 = (width - fit_w) / 2;
    uint16_t *dst = p->px;

    for (int y = 0; y < fit_h; y++, dst += width) {
        int sy = (int)((long)y * sh / fit_h);
        const uint16_t *srow = src + (size_t)sy * (size_t)sw;

        for (int x = 0; x < width; x++)
            dst[x] = 0;
        for (int x = 0; x < fit_w; x++) {
            int sx = (int)((long)x * sw / fit_w);

            dst[x0 + x] = srow[sx];
        }
    }

    p->w = width;
    p->h = fit_h;
}

int knot_view_photo(const char *label, const uint16_t *rgb, int w, int h)
{
    if (!label || !rgb || w <= 0 || h <= 0)
        return -1;

    knot_lock();

    int width = g.drawn.cols > 0 ? g.drawn.cols * KNOT_FONT_CELL_W
                                 : KNOT_BOARD_PANEL_WIDTH;
    int slot = -1;
    uint32_t oldest = 0xFFFFFFFFu;

    for (int i = 0; i < PHOTO_SLOTS; i++) {
        if (g_photo[i].id == 0) {
            slot = i;
            break;
        }
        if (g_photo[i].stamp < oldest) {
            oldest = g_photo[i].stamp;
            slot = i;
        }
    }

    photo_t *p = &g_photo[slot];

    p->id = ++g_photo_seq;
    if (p->id == 0)
        p->id = ++g_photo_seq;
    p->stamp = ++g_photo_stamp;
    scale_into(p, rgb, w, h, width);

    /* The picture joins the conversation as a row of its own: it scrolls with
     * the words around it, and the answer starts below its last pixel row. The
     * path rides in the row, so a picture whose pooled pixels are gone still
     * reads as what it was. */
    line_t *l = add(&g.win, (uint8_t)INK_TEXT);
    size_t n = strlen(label);

    if (n >= LINE_BYTES)
        n = LINE_BYTES - 1u;
    memcpy(l->text, label, n);
    l->text[n] = '\0';
    l->len = (uint8_t)n;
    l->cells = 0;
    l->kind = 1;
    l->slot = (uint8_t)slot;
    l->photo_id = p->id;
    g.win.cursor = false;

    /* The newest picture is also the one the loop reads back to write the raw
     * copy beside the JPEG; this is that reference, and the next question
     * clears it. */
    g.pin.on = true;
    g.pin.slot = (uint8_t)slot;
    g.pin.id = p->id;
    g.pin.w = p->w;
    g.pin.h = p->h;

    knot_unlock();
    knot_view_touch();
    return 0;
}

bool knot_view_photo_pinned(int *id, int *w, int *h)
{
    if (!g.pin.on)
        return false;

    if (id)
        *id = (int)g.pin.id;
    if (w)
        *w = g.pin.w;
    if (h)
        *h = g.pin.h;
    return true;
}

const uint16_t *knot_view_photo_pixels(int *w, int *h)
{
    if (!g.pin.on || g.pin.slot >= PHOTO_SLOTS)
        return NULL;

    if (w)
        *w = g.pin.w;
    if (h)
        *h = g.pin.h;
    return g_photo[g.pin.slot].px;
}

#else
int knot_view_photo(const char *label, const uint16_t *rgb, int w, int h)
{
    (void)label;
    (void)rgb;
    (void)w;
    (void)h;
    return -1;
}
#endif

/* Whether a streamed answer is already on the glass. This reads `g.streamed`,
 * a provisional-answer flag with nothing to do with the camera, so it lives
 * outside the camera block: `face_tui.c` calls it on every build with a panel,
 * camera or not. */
bool knot_view_streamed(void)
{
    return g.streamed;
}

bool knot_view_item(size_t from_newest, knot_view_row_t *out)
{
    if (!out)
        return false;
    if (from_newest >= g.win.count)
        return false;

    const line_t *l = &g.win.line[(g.win.head + RING_SLOTS - 1 - from_newest) % RING_SLOTS];

    out->text = l->text;
    out->ink = l->ink;
    out->kind = l->kind;
    out->rgb = NULL;
    out->id = 0;
    out->w = 0;
    out->h = 0;
    out->say_from = l->say_from;
    out->say_to = l->say_to;

#if KNOT_CAMERA
    if (l->kind == 1 && l->slot < PHOTO_SLOTS) {
        const photo_t *p = &g_photo[l->slot];

        if (p->id == l->photo_id && p->h > 0 && p->w > 0) {
            out->rgb = p->px;
            out->id = (int)l->photo_id;
            out->w = p->w;
            out->h = p->h;
        }
    }
#endif

    return true;
}

/* ---- the chrome --------------------------------------------------------- */

/* "--:--" is the whole of an unfixed clock: a board that has not heard from an
 * NTP server has no right to show an hour, and a zero would be a lie a person
 * would believe. */
static void knot_clock_text(char *out, size_t cap)
{
    int64_t epoch;

    if (!knot_time_epoch(&epoch)) {
        snprintf(out, cap, "--:--");
        return;
    }

    int64_t secs = (epoch + (int64_t)knot_local_offset() * 60) % 86400;

    if (secs < 0)
        secs += 86400;

    /* The local hour, the same offset the agent and the schedule read. A board
     * that was never told its zone still shows the default local hour; the
     * owner checks the zone if the hour is wrong. */
    snprintf(out, cap, "%02d:%02d:%02d", (int)(secs / 3600),
             (int)(secs / 60 % 60), (int)(secs % 60));
}

/* A fact is drawn whole or not at all: half a word at the right edge is a word
 * the reader completes with a guess, and the text the row is read back as would
 * carry the half. */
static int status_row(const screen_t *s)
{
    return s->rows > 0 ? s->rows - 1 : 0;
}

static bool status_fits(const screen_t *s, int at, size_t cells)
{
    return at >= 0 && (size_t)at + cells <= (size_t)screen_cols(s, status_row(s));
}

static bool nav_fits(const screen_t *s, size_t at, size_t cells)
{
    return at + cells <= (size_t)screen_cols(s, 0);
}

void view_status_band(screen_t *s)
{
    screen_shade_row(s, status_row(s), INK_BAR, INK_PAPER);
}

int view_status_text(screen_t *s, int at, const char *text, screen_ink_t ink)
{
    const size_t n = text ? strlen(text) : 0;

    if (n == 0 || !status_fits(s, at, n))
        return 0;

    screen_text(s, at, status_row(s), text, n, ink);
    return (int)n;
}

/* The air between two facts. `used` is what the field just drew at `at`; a
 * field that drew nothing - no wire, no room - gets no gap either, because a
 * row of absent facts read as blanks is a row that only looks broken at one
 * width. Returns where the next field starts. */
int view_status_next(const screen_t *s, int at, int used)
{
    if (used <= 0)
        return at;

    at += used;
    return at < s->cols ? at + 1 : at;
}

/* The wire's own word: `Ti` while the request goes up, `To` while the answer
 * comes down, and nothing while nothing is on the wire. The page chooses
 * whether this fact is one of its key ones. */
int view_status_wire(screen_t *s, int at)
{
    const knot_net_flow_t flow = knot_net_flow();

    if (flow == KNOT_NET_IDLE || !status_fits(s, at, 2))
        return 0;

    screen_text(s, at, status_row(s),
                flow == KNOT_NET_SENDING ? "Ti" : "To", 2, INK_ACCENT);
    return 2;
}

/* The navigation row is global: the board's own state on the left, then the one
 * name of the page that is up - or the word `SWITCHING` while the loop is
 * between two pages. There is no app activity here; each page says its own key
 * facts in its status row. All text is upper case.
 *
 * The four pictograms answer the four questions that are true of the whole
 * board whichever page is up: is sound being taken, is the speaker on, is
 * there a link, and is the page running. Eight cells for the four, one for the
 * air, and the rest of the row for the one name, centred in what is left -
 * thirty, which is the whole of the K10's row. */
#define NAV_ICON_CELLS 8
#define NAV_GROUP_GAP  1

/* The longest name the bar draws on its own - `TRANSLATE` and `SWITCHING` are
 * both nine cells - and the clock's own eight. The name is centred in the room
 * the two leave, so the assert covers both. */
_Static_assert(NAV_ICON_CELLS + NAV_GROUP_GAP + 9 + (int)CLOCK_CELLS
                   <= SCREEN_PANEL_SHORT / KNOT_FONT_CELL_W,
               "the navigation row must fit the K10's narrow face");

/* The page's lifecycle as one of three silhouettes - running, working,
 * refused - or off. The lifecycle is the app's and not the turn's, so this
 * changes when the page starts or faults and not on every token; the work word
 * (`THINK`, `EXEC`) is the page's own, in its status row. A page that is
 * not running wears the same slash the listening icon does, so `off` reads as
 * one idea in both slots. */
static knot_icon_t health_icon(screen_ink_t *ink)
{
    switch (knot_app_state(NULL)) {
    case KNOT_APP_ON:
        *ink = INK_TEXT;
        return KNOT_ICON_HEALTH_OK;
    case KNOT_APP_BUSY:
    case KNOT_APP_STARTING:
    case KNOT_APP_STOPPING:
        *ink = INK_ACCENT;
        return KNOT_ICON_HEALTH_BUSY;
    case KNOT_APP_FAULT:
        *ink = INK_ERROR;
        return KNOT_ICON_HEALTH_FAULT;
    default:
        *ink = INK_DIM;
        return KNOT_ICON_HEALTH_OFF;
    }
}

/* The left group, in the order a person reads it: the ear and the mouth side by
 * side - the two halves of one speech loop, hear then speak - then the link
 * that reaches the model, then the page's own health.
 *
 * Both voice icons read the composed snapshot, not a device state: the ear says
 * whether speech is being turned into text (the input axis), and the mouth says
 * whether the board will speak (the switch) with an accent while it is doing so.
 * The microphone itself stays warm, so neither icon ever says "microphone off". */
static void nav_state(screen_t *s, const knot_view_status_t *status)
{
    knot_state_view_t board;
    screen_ink_t ink;

    knot_state_read(&board);

    switch (board.input) {
    case KNOT_IN_HEARING:
    case KNOT_IN_SETTLING:
        /* Speech is being turned into text - the one state ink carries, so a
         * quiet microphone and a take written for nobody read the same shape. */
        screen_icon(s, 0, 0, KNOT_ICON_LISTENING, INK_ACCENT);
        break;
    case KNOT_IN_ARMING:
        /* The microphone is open but no words are flowing yet. */
        screen_icon(s, 0, 0, KNOT_ICON_LISTENING, INK_TEXT);
        break;
    default:
        screen_icon(s, 0, 0, KNOT_ICON_LISTENING_OFF, INK_DIM);
        break;
    }

    /* The second icon is the speaker, beside the ear: the one global switch
     * that says whether the board will speak. On is the open speaker, off the
     * same with the shared slash, so `off` reads as one idea in this slot too.
     * The accent while the mouth is producing is the activity riding the switch,
     * so expectation and reality share one glyph. */
    screen_icon(s, 2, 0,
                board.voice_on ? KNOT_ICON_SPEAKER : KNOT_ICON_SPEAKER_OFF,
                board.output != KNOT_OUT_QUIET ? INK_ACCENT :
                board.voice_on ? INK_TEXT : INK_DIM);

    const bool ap = status->hint == KNOT_VIEW_HINT_SETUP;
    const knot_icon_t link = ap ? KNOT_ICON_WIFI_AP
                                : status->net_up ? KNOT_ICON_WIFI
                                                 : KNOT_ICON_WIFI_OFF;

    screen_icon(s, 4, 0, link,
                ap ? INK_ACCENT : status->net_up ? INK_TEXT : INK_DIM);

    /* The fourth icon is the page's health. The word is read after
     * `health_icon` has written it: in one argument list the order is
     * unspecified, and the two would race for the same slot. */
    const knot_icon_t health = health_icon(&ink);

    screen_icon(s, 6, 0, health, ink);
}

/* The one name the bar wears for a page: the app's canonical word drawn as its
 * capitals. The registry names it; the view reads it, so it carries no copy of
 * its own. The setup card is not a page of its own here - it sits over the
 * page it came from. */

static void view_nav_bar(screen_t *s, const knot_view_status_t *status)
{
    const char *pend = knot_app_pending();
    const char *label;
    screen_ink_t ink;
    char clock[12];
    int cols;
    int cells;
    int at;
    int clock_at;
    int clock_len;

    if (s->rows <= 0)
        return;

    screen_shade_row(s, 0, INK_BAR, INK_PAPER);

    if (status)
        nav_state(s, status);

    /* The bar names one page, not the list of them: the page that is up, or
     * `SWITCHING` while the loop is between two. The current page is a block;
     * the switch is the accent, because it is still an ask rather than a fact.
     */
    if (pend[0]) {
        label = "SWITCHING";
        ink = INK_ACCENT;
    } else if (g.face >= 0 && g_faces[g.face] == &view_face_pairing) {
        /* The pairing card is the provisioning boot's whole glass: there is no
         * agent underneath it, so the bar must not claim there is. */
        label = "PAIRING";
        ink = INK_BADGE;
    } else if (g.face >= 0 && g_faces[g.face] == &view_face_usb) {
        /* The USB card is the provisioning boot's disk face: the bar names the
         * drive, not an agent that is not running. */
        label = "USB";
        ink = INK_BADGE;
    } else if (g.face >= 0 && g_faces[g.face] == &view_face_ble) {
        /* The BLE card is the hand-over on the way to the provisioning boot, so
         * the bar says what is about to happen, not what is already gone. */
        label = "BLE";
        ink = INK_BADGE;
    } else if (g.face >= 0 && g_faces[g.face] == &view_face_allow) {
        /* The allow card is the access gate's glass; the bar names the gate,
         * not the agent waiting underneath it. */
        label = "ALLOW";
        ink = INK_BADGE;
    } else {
        label = knot_app_label(knot_app_name());
        ink = INK_BADGE;
    }

    /* The hour sits at the right edge; the name is centred in the room the
     * clock's budget leaves, so it does not shift between `--:--` and
     * `HH:MM:SS`. */
    cols = screen_cols(s, 0);
    knot_clock_text(clock, sizeof clock);
    clock_len = (int)strlen(clock);
    clock_at = cols - clock_len;

    if (nav_fits(s, (size_t)clock_at, (size_t)clock_len))
        screen_text(s, clock_at, 0, clock, (size_t)clock_len, INK_TEXT);

    cells = (int)strlen(label);
    at = NAV_ICON_CELLS + NAV_GROUP_GAP;
    at += (cols - (int)CLOCK_CELLS - at - cells) / 2;

    if (!nav_fits(s, (size_t)at, (size_t)cells))
        return;

    screen_text(s, at, 0, label, (size_t)cells, ink);
}

/* ---- the panel ---------------------------------------------------------- */

/* One strip of a row, as the presenter sends it: where it lands on the panel,
 * how many pixel lines it holds, and which fingerprint slot it owns. The last
 * strip of the last row can be shorter than the others, because a zoom that does
 * not divide the panel's height leaves that row with the remainder. */
typedef struct {
    int first;                  /* this strip's first pixel line within the row */
    int y;                      /* ... and its first pixel line on the panel */
    int lines;
    unsigned slot;
} strip_t;

static bool next_strip(const screen_t *s, int row, int *at, strip_t *out)
{
    const int pixels = screen_px(s, row);

    if (*at >= pixels)
        return false;

    out->first = *at;
    out->lines = pixels - *at < BAND_LINES ? pixels - *at : BAND_LINES;
    out->y = screen_top(s, row) + *at;
    out->slot = (unsigned)row * STRIPS_MAX + (unsigned)(*at / BAND_LINES);

    *at += BAND_LINES;
    return true;
}

/* A row the terminal made a photograph. The grid says which picture and which
 * of its lines this row's top shows; the band is the panel's own width, so a
 * line is a copy. A line past the picture - the half-cell a row's height leaves
 * - is black, which is the frame the photograph sits in. */
#if KNOT_CAMERA
static const photo_t *photo_by_id(int id)
{
    if (id <= 0)
        return NULL;

    for (int i = 0; i < PHOTO_SLOTS; i++) {
        if (g_photo[i].id == (uint16_t)id)
            return &g_photo[i];
    }
    return NULL;
}

static void paint_photo_row(int r, int width)
{
    const photo_t *p = photo_by_id((int)g.drawn.pic[r]);
    strip_t st;

    for (int at = 0; next_strip(&g.drawn, r, &at, &st);) {
        for (int i = 0; i < st.lines; i++) {
            const int src = (int)g.drawn.pic_at[r] + st.first + i;
            uint16_t *dst = g.band + (size_t)i * (size_t)width;

            if (p && p->w == width && src >= 0 && src < p->h)
                memcpy(dst, p->px + (size_t)src * (size_t)width,
                       (size_t)width * sizeof *dst);
            else
                memset(dst, 0, (size_t)width * sizeof *dst);
        }

        knot_display_blit(0, st.y, width, st.lines, g.band);
    }
}
#endif

static void paint_grid_row(int r)
{
    const int width = g.drawn.cols * KNOT_FONT_CELL_W;

    if (g.painted && screen_same_row(&g.drawn, &g.shown, r))
        return;

    screen_copy_row(&g.shown, &g.drawn, r);

#if KNOT_CAMERA
    if (g.drawn.pic[r]) {
        paint_photo_row(r, width);
        return;
    }
#endif

    strip_t st;

    for (int at = 0; next_strip(&g.drawn, r, &at, &st);) {
        screen_render_lines(&g.drawn, r, st.first, st.lines, g.band);
        knot_display_blit(0, st.y, width, st.lines, g.band);
    }
}

static void paint_grid(void)
{
    for (int r = 0; r < g.drawn.rows; r++)
        paint_grid_row(r);

    g.painted = true;
}

/* A picture face: the band is pixels, so it is compared by the fingerprint the
 * face returned rather than row by row. A still picture transfers nothing, and a
 * frame in which one shape moved transfers the rows that shape reached. */
static void paint_rows(const view_face_t *m)
{
    const int width = g.drawn.cols * KNOT_FONT_CELL_W;

    for (int r = 0; r < g.drawn.rows; r++) {
        strip_t st;

        for (int at = 0; next_strip(&g.drawn, r, &at, &st);) {
            uint32_t hash = 0;

            if (!m->band(r, st.first, st.lines, width, g.band, &hash))
                continue;
            if (g.painted && hash == g.row_hash[st.slot])
                continue;

            knot_display_blit(0, st.y, width, st.lines, g.band);
            g.row_hash[st.slot] = hash;
        }
    }

    g.painted = true;
}

/* The agenda face is a band face with chrome: the digits or the reading lists
 * own the main area's strips, and the navigation and status rows are the
 * presenter's, shared with every page. The draw step writes the grid first (the
 * date, the lists, the live hearing row), then the band paints the strips -
 * pixels for the digits, glyphs for the rest. */
static void paint_agenda(const view_face_t *m)
{
    const int width = g.drawn.cols * KNOT_FONT_CELL_W;

    if (m->draw)
        m->draw(&g.drawn, &g.status);

    /* The clock is the whole glass. Its face has already put the small status
     * icons, the date, the next event and the key hints on the grid; the
     * presenter must not paint the navigation or status bars over them. */
    if (m->full) {
        for (int r = 0; r < g.drawn.rows; r++) {
            strip_t st;

            for (int at = 0; next_strip(&g.drawn, r, &at, &st);) {
                uint32_t hash;

                if (!m->band(r, st.first, st.lines, width, g.band, &hash))
                    continue;
                if (g.painted && hash == g.row_hash[st.slot])
                    continue;

                knot_display_blit(0, st.y, width, st.lines, g.band);
                g.row_hash[st.slot] = hash;
            }
        }

        g.painted = true;
        return;
    }

    for (int r = g.drawn.head; r < g.drawn.rows - g.drawn.foot; r++) {
        strip_t st;

        for (int at = 0; next_strip(&g.drawn, r, &at, &st);) {
            uint32_t hash;

            if (!m->band(r, st.first, st.lines, width, g.band, &hash))
                continue;
            if (g.painted && hash == g.row_hash[st.slot])
                continue;

            knot_display_blit(0, st.y, width, st.lines, g.band);
            g.row_hash[st.slot] = hash;
        }
    }

    /* The navigation row is global; the status row is the caller page's. */
    view_nav_bar(&g.drawn, &g.status);
    view_status_band(&g.drawn);
    if (m->status)
        m->status(&g.drawn, &g.status);

    if (g.drawn.head > 0)
        paint_grid_row(0);
    if (g.drawn.foot > 0)
        paint_grid_row(g.drawn.rows - 1);

    g.painted = true;
}

/* The sentence being recognised, on the bottom of the body, the same two
 * rows the conversation uses. The newest words stay. Zero when the note is a
 * wait or there is nothing to say: those are not the person's draft. The cells
 * are the grid's for this frame only; the scene is not told. */
static int cover_live(screen_t *s)
{
    const char *note = view_note_line();
    const int top = screen_main_top(s);
    const int bottom = screen_main_bottom(s);
    size_t len;
    size_t at = 0;
    int cols;
    int rows;

    if (!view_note_live() || !note || note[0] == '\0' || top > bottom)
        return 0;

    len = strlen(note);
    cols = screen_cols(s, bottom);

    while (at < len && screen_rows(note + at, len - at, cols) > 2) {
        size_t n = screen_fit_row(note + at, len - at, cols);

        if (n == 0)
            break;
        at += n;
    }

    len -= at;
    rows = screen_rows(note + at, len, cols);
    if (rows > 2)
        rows = 2;
    if (rows > bottom - top + 1)
        rows = bottom - top + 1;
    if (rows <= 0)
        return 0;

    screen_block(s, bottom - rows + 1, rows, note + at, len, INK_DIM);
    return rows;
}

/* The canvas page's committed question, on the bottom of the picture in solid
 * ink. It is the line the live draft used - the newest words, frozen once the
 * sentence was confirmed - drawn from the start, two rows at most. */
static int cover_held(screen_t *s)
{
    const char *q = g.canvas_q;
    const int top = screen_main_top(s);
    const int bottom = screen_main_bottom(s);
    size_t len;
    int cols;
    int rows;

    if (!g.canvas_q_on || q[0] == '\0' || top > bottom)
        return 0;

    len = strlen(q);
    cols = screen_cols(s, bottom);
    rows = screen_rows(q, len, cols);
    if (rows > 2)
        rows = 2;
    if (rows > bottom - top + 1)
        rows = bottom - top + 1;
    if (rows <= 0)
        return 0;

    screen_block(s, bottom - rows + 1, rows, q, len, INK_TEXT);
    return rows;
}

/* The picture, in front of the panel: the main area is the canvas's, the
 * navigation and status rows are still chrome. A row the panel already holds is
 * not transferred, which is what makes a still picture free.
 *
 * The draft is laid over the bottom of that picture and nowhere else. Its
 * strip is fingerprinted as the glyphs, so the frame that drops the draft
 * sends the picture back and the paper keeps no word of it. */
static void paint_canvas(const view_face_t *m)
{
    const int width = g.drawn.cols * KNOT_FONT_CELL_W;
    const int top_px = screen_main_px(&g.drawn);
    static int covered;
    /* The person's instruction is laid over the picture on the pages that hear:
     * the agent's, and the canvas's, whose follow-up voice turns are heard the
     * same way. While it is a live draft it is gray; once confirmed it freezes
     * on the same line, solid. The other picture pages are read-only and lay
     * nothing over it. */
    int held = 0;

    if (m == &view_face_tui || m == &view_face_canvas) {
        if (view_note_live())
            held = cover_live(&g.drawn);
        else if (g.canvas_q_on)
            held = cover_held(&g.drawn);
    }
    const int bottom = screen_main_bottom(&g.drawn);
    const int cover_from = bottom - held + 1;

    if (held == 0 && covered > 0) {
        for (int i = 0; i < covered && bottom - i >= screen_main_top(&g.drawn); i++)
            screen_clear_row(&g.drawn, bottom - i, INK_PAPER);
    }
    covered = held;

    for (int r = g.drawn.head; r < g.drawn.rows - g.drawn.foot; r++) {
        strip_t st;
        const bool words = held > 0 && r >= cover_from;

        for (int at = 0; next_strip(&g.drawn, r, &at, &st);) {
            uint32_t hash;

            if (words)
                screen_render_lines(&g.drawn, r, st.first, st.lines, g.band);
            else
                knot_canvas_board_band(st.y - top_px, st.lines, g.band);
            hash = screen_fingerprint(g.band, st.lines * width);
            if (g.painted && hash == g.row_hash[st.slot])
                continue;

            knot_display_blit(0, st.y, width, st.lines, g.band);
            g.row_hash[st.slot] = hash;
        }
    }

    /* The navigation row is global; the status row is the caller page's. */
    view_nav_bar(&g.drawn, &g.status);
    view_status_band(&g.drawn);
    if (m && m->status)
        m->status(&g.drawn, &g.status);

    if (g.drawn.head > 0)
        paint_grid_row(0);
    if (g.drawn.foot > 0)
        paint_grid_row(g.drawn.rows - 1);

    g.painted = true;
}

/* Whether this panel can carry the canvas at all. The canvas is a fixed-width
 * raster - its band is `KNOT_CANVAS_WIDTH` pixels a line - and `paint_canvas`
 * blits each line at the grid's own width. A panel whose grid is a different
 * width - a portrait face, or a narrower glass - would read every line from the
 * tail of the one before it: the picture would arrive sheared rather than
 * scaled. Nothing crops or resamples it, so the honest answer
 * is that this panel does not show one. */
static bool canvas_fits(void)
{
    return knot_canvas_fits(g.drawn.cols * KNOT_FONT_CELL_W);
}

/* The picture moves, and a storyboard at 10 frames a second reads as a
 * slideshow; text arriving does not, so the two tempos stay separate. */
static uint32_t tempo(void)
{
    if (g.face >= 0 && g_faces[g.face]->frame_ms)
        return g_faces[g.face]->frame_ms;
    return knot_canvas_board_shown() ? CANVAS_MS : FRAME_MS;
}

static void view_key(unsigned edges, unsigned held);
static const view_face_t *face_now(void);

static void present(void)
{
    view_prime();

    knot_view_status_t status = g.status;
    const view_face_t *m;

    if (g.sense)
        g.sense(&status);

    /* The keys are sampled by the paint task between frames; a press and a
     * release can both happen in one frame's sleep, and a double press cannot
     * wait for a repaint to be seen. This function only draws. */
    /* Both facts are asked under the lock the paint task takes, and this is
     * before it is taken here: whether a picture exists, and whether the panel is
     * showing it. They are what the bar says, so they belong to the frame that is
     * about to be drawn rather than to the one before it. */
    /* A preview is a loan of the glass, not a face the caller owns: an answer
     * that never comes must not leave a photograph over the terminal forever.
     * The deadline is checked here, on the paint task, so it is independent of
     * the turn's thread being blocked in a tool. */
    if (g.preview_hold && (int32_t)(knot_time_mono_ms() - g.preview_until) >= 0) {
        knot_lock();
        if (g.preview_hold) {
            g.preview_hold = false;
            knot_canvas_board_show(false);
        }
        knot_unlock();
    }

    const bool wanted = knot_canvas_board_shown();
    const bool front = wanted && canvas_fits();

    knot_lock();
    g.status = status;

    /* A wait note belongs to the round that is waiting. A tool call can end
     * that round without a `delta` or a `say`, so no text frame clears it; the
     * state is what says the wait is over. */
    {
        const knot_state_t state = knot_state();

        if (g.note_on && (state == KNOT_STATE_DECIDE ||
                          state == KNOT_STATE_EXECUTE ||
                          state == KNOT_STATE_COMMIT))
            g.note_on = false;
    }

    if (g.pending >= 0) {
        g.face = g.pending;
        g.pending = -1;
        g.epoch++;
        /* What the panel holds belongs to the face that was up, so the whole of
         * this frame is new whatever it draws. The note belongs to the page that
         * was up too: a wait for a turn is not news on the page a person just
         * asked for, and the canvas's held question stays with its page. */
        g.painted = false;
        g.note_on = false;
        g.canvas_q_on = false;

#if KNOT_FACE_SETUP
        /* The Wi-Fi card is the one face whose facts live outside the view: a
         * key, the cable or a widget can ask for it without having them. Ask
         * the board for a reading on every entry, so a card reached by a key is
         * as current as one opened by the AP itself. */
        if (g_faces[g.face] == &view_face_setup && g.wifi) {
            knot_view_provision_t info;

            memset(&info, 0, sizeof info);
            g.wifi(&info);
            g.prov = info;
        }
#endif

        if (g_faces[g.face]->enter)
            g_faces[g.face]->enter(&g.drawn);
    }

    /* A picture in front of the panel is the whole frame. It is opaque and it is
     * the thing a person asked to look at, so the face behind it is not drawn and
     * not transferred - and while it is behind, no band is computed and nothing
     * is stepped, which is what makes "put the canvas away" cost nothing at all.
     * The draft being recognised is laid on the bottom of the picture for as
     * long as it is a draft.
     *
     * A panel the raster is not wide enough for keeps its text face instead, and
     * says so once: a canvas that silently did nothing would read as a broken
     * tool rather than as a panel that cannot show one. */
    static bool refused;

    if (wanted && !front && !refused) {
        refused = true;
        knot_log(KNOT_LOG_ERROR,
                 "canvas: this panel is %d px wide and the raster %d; nothing drawn",
                 g.drawn.cols * KNOT_FONT_CELL_W, KNOT_CANVAS_WIDTH);
    }

    if (front != g.front) {
        /* A change of layer invalidates every row: the panel holds the other
         * one, and a face whose grid has not changed would otherwise skip its
         * blit and leave the picture on the glass. */
        g.front = front;
        g.painted = false;
    }
    /* Until a face is chosen the boot picture is the face: a board that never
     * chooses one keeps showing the mark rather than an empty grid. */
    m = g.face >= 0 ? g_faces[g.face] : &view_face_splash;

    if (front) {
        knot_canvas_board_step(knot_time_mono_ms());
        paint_canvas(m);
        knot_unlock();
        return;
    }

    if (m == &view_face_splash) {
        splash_set_hint(status.hint);
        splash_set_status(view_note_line(), view_note_strong());
    }

    /* A picture face is asked for its rows every frame: the fingerprint is
     * what decides, so a row the panel already holds is not transferred and
     * a still picture costs the bus nothing. */
    if (m->band) {
        if (m == &view_face_agenda)
            paint_agenda(m);
        else
            paint_rows(m);
    } else if (m->draw) {
        m->draw(&g.drawn, &status);
        /* The navigation row is global; the status row is this page's own. The
         * presenter fixes the row and its band, then asks the page what to say
         * there. */
        view_nav_bar(&g.drawn, &status);
        view_status_band(&g.drawn);
        if (m->status)
            m->status(&g.drawn, &status);
        paint_grid();
    }

    knot_unlock();
}

/* The touch the paint task has not drawn yet, and when it landed. */
static bool take_touch(uint32_t *when)
{
    bool touched;

    knot_lock();
    touched = g.touch;
    if (touched) {
        g.touch = false;
        *when = g.touched_ms;
    }
    knot_unlock();
    return touched;
}

/* One task draws, for the whole life of the board: it takes the lock and the
 * bus, and nothing else here takes either. */
static void paint_task(void *arg)
{
    (void)arg;

    /* The first frame is due at once, then the glass keeps its own tempo. */
    uint32_t drawn_at = knot_time_mono_ms() - tempo();

    for (;;) {
        /* The keys are sampled every 20 ms, even when nothing is drawn: a press
         * and a release inside one frame are two events, and a double press
         * cannot wait for the next repaint to be seen. */
        view_key(knot_display_buttons(), knot_display_held());

        const uint32_t now = knot_time_mono_ms();
        uint32_t touched_at = 0;
        const bool touched = take_touch(&touched_at);

        /* A touch is drawn on this 20 ms tick, so a burst of deltas becomes one
         * frame. The tempo stays as the fallback for the clock and the status
         * row, which are not touched by anything. */
        if (touched || (uint32_t)(now - drawn_at) >= tempo()) {
            present();
            drawn_at = now;

            if (touched) {
                const uint32_t after = knot_time_mono_ms();

                /* One line a second at most: the log is a measurement, not a
                 * trace. */
                if ((uint32_t)(after - g.touch_logged_ms) >= 1000u) {
                    g.touch_logged_ms = after;
                    knot_log(KNOT_LOG_INFO, "view: touched frame %u ms",
                             (unsigned)(after - touched_at));
                }
            }
        }

        knot_delay_ms(KEY_TICK_MS);
    }
}

void knot_view_logo_bind(void)
{
    splash_logo_bind();
}

/* A new cell reaches the glass only through `enter`: the row heights are stated
 * there. So the face that is up is asked to enter again, and a switch already
 * waiting reads the value when it lands. Before the panel exists there is no
 * geometry to restate and no lock to take. Returns whether the cell moved,
 * which is the only thing worth writing down. */
static bool scale_apply(int scale)
{
    view_prime();

    bool moved = g.scale != scale;

    if (!g.open) {
        g.scale = scale;
        return moved;
    }

    knot_lock();
    if (moved) {
        g.scale = scale;
        if (g.face >= 0 && g_faces[g.face]->enter && g.pending < 0)
            g.pending = g.face;
    }
    knot_unlock();

    return moved;
}

int knot_view_scale(void)
{
    int scale;

    view_prime();
    knot_lock();
    scale = g.scale;
    knot_unlock();
    return scale;
}

int knot_view_scale_set(int scale)
{
    char value[2];

    if (scale < 1 || scale > SCREEN_ZOOM_MAX)
        return -1;

    /* The medium is written only when the cell moves. Asking for the cell it
     * already has is not a reason to spend a commit, and that commit would land
     * on whichever task asked - which may be the loop, mid-turn. */
    if (!scale_apply(scale))
        return 0;

    if (g_kv) {
        value[0] = (char)('0' + scale);
        value[1] = '\0';
        g_kv->set(SCALE_KEY, value);
    }
    return 0;
}

void knot_view_scale_reset(void)
{
    scale_apply(1);

    if (g_kv)
        g_kv->erase(SCALE_KEY);
}

void knot_view_store(const knot_kv_t *kv)
{
    char value[8];
    int n;

    g_kv = kv;
    if (!kv)
        return;

    n = kv->get(SCALE_KEY, value, sizeof value);
    if (n == 1 && value[0] >= '1' && value[0] <= '0' + SCREEN_ZOOM_MAX)
        scale_apply(value[0] - '0');
}

int knot_view_start(knot_view_sense_t sense)
{
    knot_display_t panel;

    view_prime();

    if (g.open)
        return 0;

    if (knot_display_open(&panel) != 0 || panel.width <= 0 || panel.height <= 0) {
        knot_log(KNOT_LOG_WARN, "view: no panel: the log stays on the cable");
        return -1;
    }

    knot_lock_init();

    /* Before the first frame, so the canvas can draw words the moment it is
     * shown - including in the boot picture's place, which `show` may take. */
    knot_canvas_glyphs(&FONTS);

    g.sense = sense;

    int cols = panel.width / KNOT_FONT_CELL_W;
    int rows = panel.height / KNOT_FONT_CELL_H;

    if (!screen_size(&g.drawn, cols, rows)) {
        knot_log(KNOT_LOG_WARN, "view: panel %dx%d is %dx%d cells, past the grid's %dx%d",
                 panel.width, panel.height, cols, rows,
                 SCREEN_MAX_COLS, SCREEN_MAX_ROWS);
    }
    screen_size(&g.shown, g.drawn.cols, g.drawn.rows);

    /* Rows buffered before a face was chosen were wrapped for the widest grid; a
     * narrower panel simply wraps what comes next tighter. Read back from the
     * grid, because the grid is what a panel wider than `SCREEN_MAX_COLS` gets
     * and a row wrapped for more columns than it has would be cut at its edge. */
    g.win.cols = g.drawn.cols;
    g.open = true;

    /* The panel reads the conversation off the bus now, rather than from a
     * call the wire made straight into this file: one subscription, made once
     * a panel exists, and a second screen on the same board could hold its own
     * slot beside this one. */
    if (g_bus_slot < 0)
        g_bus_slot = knot_bus_event_subscribe(view_on_event);

    /* The boot picture is drawn here, before the paint task exists, so the panel
     * is never blank while the driver and the volumes come up. */
    if (view_face_splash.enter)
        view_face_splash.enter(&g.drawn);
    paint_rows(&view_face_splash);

    if (knot_task_start("paint", paint_task, NULL, PAINT_STACK,
                        KNOT_TASK_ABOVE_CORE) != 0) {
        knot_log(KNOT_LOG_ERROR, "view: no task for the panel: the screen stays on the mark");
        return -1;
    }
    return 0;
}

int knot_view_face_register(const knot_face_t *face)
{
    if (!face || !face->name || !face->name[0])
        return -1;

    /* A face is named like a tool: one short word the cable reads back and a
     * person types. A longer name is refused rather than half-shown. */
    if (strlen(face->name) >= KNOT_FACE_NAME_MAX)
        return -1;

    /* A board registers its faces before the panel opens, so this may be the
     * first call the view hears: prime the built-in table first, then append. */
    view_prime();

    if (g_face_count >= (int)VIEW_FACE_SLOTS)
        return -1;

    g_faces[g_face_count] = face;
    return g_face_count++;
}

int knot_view_face(const char *name)
{
    if (!name)
        return -1;

    for (int i = 0; i < g_face_count; i++) {
        if (strcmp(g_faces[i]->name, name) != 0)
            continue;

        /* One transition, under one lock: a face is a request for the glass, and
         * a picture in front of the panel would hide the answer to it, so the
         * picture steps aside in the same instant the request is written. A
         * reader that saw the face assigned while the picture was still up would
         * be told `tui` about a glass the picture still covers - which is the
         * reading that made a model redraw what it had already drawn. */
        view_prime();
        knot_lock();
        g.pending = i;
        g.preview_hold = false;
        knot_canvas_board_show(false);
        knot_unlock();
        return 0;
    }
    return -1;
}

int knot_view_face_set(const char *name)
{
    /* Naming an app enters it, and the glass follows. The setup card is only
     * a page. */
    if (knot_app_owns(name))
        return knot_app_set(name);

    return knot_view_face(name);
}

#if KNOT_FACE_SETUP

const knot_view_provision_t *view_provision_state(void)
{
    return &g.prov;
}

void knot_view_wifi_sense(knot_view_wifi_t sense)
{
    g.wifi = sense;
}

int knot_view_provision_open(const knot_view_provision_t *info)
{
    if (!info || !g.open)
        return -1;

    view_prime();
    knot_lock();
    g.prov = *info;

    if (!g.prov_open) {
        /* A face that was already the setup face is not a place to go back to:
         * a board that opens a session while the table is showing it would
         * close onto itself. */
        g.prov_back = (g.face < 0 || g.face == SETUP_FACE) ? 0 : g.face;
        g.prov_open = true;
    }

    g.pending = SETUP_FACE;
    g.preview_hold = false;
    knot_canvas_board_show(false);
    knot_unlock();

    return 0;
}

void knot_view_provision_update(const knot_view_provision_t *info)
{
    if (!info || !g.open)
        return;

    knot_lock();
    g.prov = *info;
    knot_unlock();
}

void knot_view_provision_close(void)
{
    if (!g.open)
        return;

    view_prime();
    knot_lock();
    g.prov_open = false;

    if (g.pending == SETUP_FACE || g.face == SETUP_FACE)
        g.pending = g.prov_back >= 0 && g.prov_back < g_face_count
                    ? g.prov_back : 0;
    knot_unlock();
}

#else

/* The face is not linked on this build. The calls stay defined so a board's
 * app_main does not carry an #ifdef; they answer "this panel cannot". */

void knot_view_wifi_sense(knot_view_wifi_t sense)
{
    (void)sense;
}

int knot_view_provision_open(const knot_view_provision_t *info)
{
    (void)info;
    return -1;
}

void knot_view_provision_update(const knot_view_provision_t *info)
{
    (void)info;
}

void knot_view_provision_close(void)
{
}

#endif /* KNOT_FACE_SETUP */

/* The names, for a read-back and for a refusal: "tui translate meeting setup",
 * in the table's order. Every face in the table is visible; a future face that
 * is only reachable by name would need a rule here. The buffer is sized for
 * the whole table - every slot a face can take, at the widest legal name - so
 * a board that registers faces never loses a name to the end of the string. */
const char *knot_view_face_names(void)
{
    static char names[VIEW_FACE_SLOTS * (KNOT_FACE_NAME_MAX + 1)];
    size_t at = 0;

    for (int i = 0; i < g_face_count; i++)
        at += (size_t)snprintf(names + at, sizeof names - at, "%s%s",
                               at ? " " : "", g_faces[i]->name);
    return names;
}

/* The picture is shown only on a panel the raster is wide enough for, which is
 * the one thing about it the glass decides rather than the caller. Both facts
 * live with the paint task, so this is only ever read under the lock. */
static bool picture_front(void)
{
    return knot_canvas_board_shown() && canvas_fits();
}

bool knot_view_picture_front(void)
{
    bool front;

    knot_lock();
    front = picture_front();
    knot_unlock();
    return front;
}

/* Asking whether the glass holds a picture, under the lock. A blank board is
 * not a picture, and a panel narrower than the raster cannot hold one. Bringing
 * the whiteboard out is a different question: an empty board is still the board. */
static int cannot_show(char *why, size_t cap)
{
    if (!knot_canvas_board_drawn()) {
        if (why && cap)
            snprintf(why, cap, "nothing is drawn yet: a picture is brought out "
                     "after it exists, and drawing brings it out by itself");
        return -1;
    }
    if (!canvas_fits()) {
        if (why && cap)
            snprintf(why, cap, "this panel is %d px wide and the raster %d: it "
                     "cannot carry a picture", g.drawn.cols * KNOT_FONT_CELL_W,
                     KNOT_CANVAS_WIDTH);
        return -1;
    }
    return 0;
}

size_t knot_view_describe(char *out, size_t cap)
{
    int n;

    if (!out || cap == 0)
        return 0;

    /* One lock for the whole sentence: the face, the picture's existence and the
     * layer are three facts a reader must not see half combined. */
    view_prime();
    knot_lock();
    const char *face = g.pending >= 0 ? g_faces[g.pending]->name :
                       (g.face < 0 ? "splash" : g_faces[g.face]->name);
    const bool front = picture_front();
    const bool drawn = knot_canvas_board_drawn();

    if (front)
        n = snprintf(out, cap, "canvas over %s", face);
    else if (drawn)
        n = snprintf(out, cap, "%s, picture behind", face);
    else
        n = snprintf(out, cap, "%s", face);
    knot_unlock();

    if (n <= 0)
        return 0;
    return (size_t)n < cap ? (size_t)n : cap - 1;
}

int knot_view_image(const char *name, const uint16_t *rgb, int w, int h)
{
    knot_lock();
    int rc = knot_canvas_image(name, rgb, w, h);
    knot_unlock();
    return rc;
}

int knot_view_image_show(const char *name, int x, int y, int w, int h)
{
    if (!g.open)
        return -1;

    int rc = knot_canvas_board_photo(name, x, y, w, h);

    if (rc == 0) {
        /* An explicit show owns the glass: whatever preview was up before is
         * replaced, not left with a deadline that would take this one down. */
        knot_lock();
        g.preview_hold = false;
        knot_unlock();
        knot_voice_interrupt();
    }
    return rc;
}

int knot_view_image_preview(const char *name, int x, int y, int w, int h,
                            uint32_t hold_ms)
{
    int rc = knot_view_image_show(name, x, y, w, h);

    if (rc != 0)
        return rc;

    knot_lock();
    g.preview_hold = true;
    g.preview_until = knot_time_mono_ms() + (hold_ms ? hold_ms : 30000u);
    knot_unlock();
    return 0;
}

void knot_view_canvas_hide(void)
{
    knot_lock();
    g.preview_hold = false;
    knot_canvas_board_show(false);
    knot_unlock();
}

void knot_view_canvas_keep(void)
{
    knot_lock();
    g.preview_hold = false;
    knot_unlock();
}

int knot_view_canvas_front(char *why, size_t cap)
{
    int rc;
    bool brought = false;

    knot_lock();

    /* Already up: paper shown before anything was drawn is still the board in
     * front, and asking for it again is not a failure. An empty board comes out
     * too: switching to the whiteboard is the switch, and drawing is not a
     * precondition. A panel the raster does not fit is the one refusal. */
    if (picture_front()) {
        rc = 0;
    } else if (!canvas_fits()) {
        if (why && cap)
            snprintf(why, cap, "this panel is %d px wide and the raster %d: it "
                     "cannot carry a picture", g.drawn.cols * KNOT_FONT_CELL_W,
                     KNOT_CANVAS_WIDTH);
        rc = -1;
    } else {
        knot_canvas_board_show(true);
        rc = 0;
        brought = true;
    }

    if (rc == 0)
        g.preview_hold = false;
    knot_unlock();
    if (brought)
        knot_voice_interrupt();
    return rc;
}

int knot_view_canvas_on_glass(char *why, size_t cap)
{
    int rc;

    knot_lock();
    if (picture_front()) {
        rc = 0;
    } else if (cannot_show(why, cap) != 0) {
        rc = -1;
    } else {
        /* Drawn and the panel could carry it, so the only thing left is that the
         * layer is behind - which a `show` fixes, and which the scene already
         * reported as "behind" in its own answer. */
        if (why && cap)
            snprintf(why, cap, "the picture is behind the panel");
        rc = -1;
    }
    knot_unlock();
    return rc;
}

/* The face the glass is on or about to be on, as one of the table's cards. The
 * splash is the face before the first one is chosen. */
static const view_face_t *face_now(void)
{
    return g.pending >= 0 ? g_faces[g.pending]
           : (g.face >= 0 ? g_faces[g.face] : &view_face_splash);
}

/* The settings card is up: it owns the long presses and nothing else. The card
 * is reached from the agent, so the app is still the agent underneath. */
static bool settings_face(void)
{
    return face_now() == &view_face_settings;
}

/* The USB card is up: the hand-over is in flight and no key is acted on. */
static bool usb_face(void)
{
    return face_now() == &view_face_usb;
}

/* The allow card is up: the access gate's glass, whose A and B are the two
 * answers and nothing else. */
static bool allow_face(void)
{
    return face_now() == &view_face_allow;
}

/* A short press of B: a layer in front is closed first, and with nothing in
 * front the page is asked to interrupt what it is doing. A card in front - the
 * setup card - is closed rather than interrupting the page underneath it. */
static void page_interrupt(void)
{
    if (knot_canvas_board_shown()) {
        knot_canvas_board_show(false);
        return;
    }

#if KNOT_FACE_SETUP
    if (g.face == SETUP_FACE || g.pending == SETUP_FACE) {
        knot_view_provision_close();
        return;
    }
#endif

    knot_app_key_b();
}

/* The A key's long press. On any other face it is the way home: the current
 * scene's exit runs first (the picture, the setup card, and the app's own stop),
 * then the agent. On the agent itself there is no home to go to, so the same
 * press opens the settings card - the one face where the system's own state is
 * read and where the USB hand-over lives. */
static bool setup_open(void)
{
#if KNOT_FACE_SETUP
    return g.face == SETUP_FACE || g.pending == SETUP_FACE;
#else
    return false;
#endif
}

static void page_home(void)
{
    if (knot_app_is_agent() && !knot_canvas_board_shown() && !setup_open()) {
        /* The settings card is the agent's home. Entering it stops a turn in
         * flight outright - the answer and its voice - so the card reads the
         * board's real state rather than the state under a sentence that is
         * still being written or spoken. `knot_app_stop` is the full stop: the
         * turn's cancel, the playback, and the speech generation. */
        knot_app_stop();
        knot_view_face("settings");
        return;
    }

    (void)knot_app_request("tui");
}

/* The B key's long press: the app's own stop, with the page staying up. A layer
 * has no long press; its short press is the close. */
static void page_stop(void)
{
    if (knot_canvas_board_shown() || setup_open())
        return;

    knot_app_stop();
}

/* The keys' windows and their state. A and B are the K10's two; PREV keeps the
 * long-press walk of a three-key board, and OK is a face's when one claims it. */
static const knot_key_profile_t KEY_A = {
    .long_ms = KEY_LONG_MS,
    .double_ms = KEY_DOUBLE_MS,
};
static const knot_key_profile_t KEY_B = {
    .long_ms = MENU_LONG_MS,
    .double_ms = MENU_DOUBLE_MS,
};
static const knot_key_profile_t KEY_PREV = {
    .long_ms = MENU_LONG_MS,
    .double_ms = MENU_DOUBLE_MS,
};

static struct {
    knot_key_state_t a;
    knot_key_state_t b;
    knot_key_state_t prev;
    uint32_t epoch;
} g_keys;

/* A layer in front - a canvas board shown over another page, or the setup card -
 * belongs to the layer: its keys are the layer's own, not the page underneath.
 *
 * The canvas is an app of its own now, so its board being shown is not a layer
 * over it: `app_canvas_key_a` is what engages the microphone there, and taking
 * the A key straight to `knot_chat_toggle` skipped that engage. The ear opened,
 * the words arrived, and `turn_ask` dropped them as a cold canvas page. */
static bool layer_front(void)
{
    return (knot_canvas_board_shown() && !knot_app_is_canvas()) || setup_open();
}

static void key_action(const knot_key_event_t *ev)
{
    /* The gesture belongs to the page it began on. A click held for its window
     * across a page switch is not the new page's to answer. */
    if (ev->epoch != g.epoch)
        return;

    /* The USB card is the hand-over already in flight: no key is acted on, and
     * the restart is on its way. */
    if (usb_face())
        return;

    /* The settings card shows the system's state and nothing else. Entering it
     * did nothing substantive, and its keys are the card's two doors and the way
     * out: A's long press asks for BLE Wi-Fi provisioning, B's long press hands
     * the card to a PC, and a short press of either comes back to the agent. */
    if (settings_face()) {
        if (ev->gesture == KNOT_KEY_LONG) {
            if (ev->key == KNOT_KEY_NEXT)
                knot_app_usb();          /* long B: hand the card to a PC */
            else
                knot_app_ble_prov();     /* long A: BLE Wi-Fi provisioning */
        } else if (ev->gesture == KNOT_KEY_CLICK) {
            knot_view_face("tui");       /* short A/B: back to the agent */
        }
        return;
    }

    /* The allow card's two answers are its whole key surface: A allows, B
     * denies, and no other gesture reaches the page underneath while it is up. */
    if (allow_face()) {
        if (ev->gesture == KNOT_KEY_CLICK) {
            if (ev->key == KNOT_KEY_CHAT)
                view_gate_answer(true);   /* A allows */
            else if (ev->key == KNOT_KEY_NEXT)
                view_gate_answer(false);  /* B denies */
        }
        return;
    }

    switch (ev->key) {
    case KNOT_KEY_CHAT:
        if (ev->gesture == KNOT_KEY_CLICK) {
            if (layer_front())
                (void)knot_chat_toggle();
            else
                knot_app_key_a();
        } else if (ev->gesture == KNOT_KEY_DOUBLE) {
            /* The hardest gesture, saved for the page that owns the eye. */
            if (knot_app_is_agent())
                knot_vision_photo_request();
        }
        else
            page_home();
        return;

    case KNOT_KEY_NEXT:
        if (ev->gesture == KNOT_KEY_CLICK)
            page_interrupt();
        else if (ev->gesture == KNOT_KEY_LONG)
            page_stop();
        return;

    case KNOT_KEY_PREV:
        return;                 /* the app's; the menu walk is gone */

    default:
        return;                 /* OK is the face's when a face claims it */
    }
}

/* Clear a key's gesture state for a new page. A key still held has already
 * spent its press opening that page, so it is left marked down-and-spent: its
 * release produces nothing, where a fresh zero would read that release as a
 * click on the page it just opened. */
static void reset_key(knot_key_state_t *state, bool down)
{
    knot_key_reset(state);

    if (down) {
        state->down = true;
        state->long_fired = true;
    }
}

/* One sample of the keys, from the paint task. The task calls this every 20 ms;
 * the draw still happens at its own tempo. A key that is still held is sampled
 * on every call, which is what lets a long press reach its threshold between
 * frames. */
static void view_key(unsigned edges, unsigned held)
{
    (void)edges;

    const uint32_t now = knot_time_mono_ms();
    knot_key_event_t ev;

    /* A new page is a new gesture; a pending click from the page before it is
     * not carried into this one. A key still held when the page changes has
     * already spent its press opening that page, so it is left marked
     * down-and-spent: its release produces nothing, where a fresh zero would
     * read that release as a click on the page it just opened. */
    if (g_keys.epoch != g.epoch) {
        reset_key(&g_keys.a, (held & KNOT_KEY_CHAT) != 0u);
        reset_key(&g_keys.b, (held & KNOT_KEY_NEXT) != 0u);
        reset_key(&g_keys.prev, (held & KNOT_KEY_PREV) != 0u);
        g_keys.epoch = g.epoch;
    }

    if (knot_key_sample(&g_keys.a, &KEY_A, KNOT_KEY_CHAT,
                        (held & KNOT_KEY_CHAT) != 0u, now, g.epoch, &ev))
        key_action(&ev);

    if (knot_key_sample(&g_keys.b, &KEY_B, KNOT_KEY_NEXT,
                        (held & KNOT_KEY_NEXT) != 0u, now, g.epoch, &ev))
        key_action(&ev);

    if (knot_key_sample(&g_keys.prev, &KEY_PREV, KNOT_KEY_PREV,
                        (held & KNOT_KEY_PREV) != 0u, now, g.epoch, &ev))
        key_action(&ev);
}

void knot_view_keys(unsigned edges, unsigned held)
{
    view_key(edges, held);
}

void knot_view_key_emit(unsigned key, knot_key_gesture_t gesture)
{
    /* The same event the state machine confirms, aimed at the same action: a
     * synthetic press and a real one land in the one place. The epoch is the
     * page now up, so the gesture is this page's to answer. */
    knot_key_event_t ev = {
        .key = key,
        .gesture = gesture,
        .at = knot_time_mono_ms(),
        .epoch = g.epoch,
    };
    key_action(&ev);
}

void knot_view_input(const char *text, size_t len)
{
    static const char prompt[] = "> ";

    if (!text || !len)
        return;

    /* The mark and the question are one paragraph on the rows, and the question
     * flows whole: a question that did not fit a line was never a question a
     * person could read the end of. */
    knot_lock();
    /* A question is the next turn. The photograph of the turn before it stays
     * in the conversation - it scrolls like any row - and only the reference the
     * loop reads back is cleared. The photo key inserts its picture after its
     * own question, so this does not touch that row. */
    g.pin.on = false;
    g.streamed = false;
    g.note_on = false;
    g.note_strong = false;
    g.note_live = false;
    g.note[0] = '\0';

    /* A turn starts below the one before it: one blank row is what makes two
     * exchanges a conversation rather than a wall. The first question needs no
     * gap, and neither does one asked after a row that is already blank. */
    if (g.win.count && newest(&g.win)->len) {
        add(&g.win, (uint8_t)INK_PAPER);
    }

    g.win.cursor = false;
    flow(&g.win, prompt, sizeof prompt - 1, (uint8_t)INK_ACCENT, 0, 0);
    flow(&g.win, text, len, (uint8_t)INK_ACCENT, 0, 0);
    g.win.cursor = false;
    knot_unlock();
    knot_view_touch();
}

void knot_view_menu(const char *text, size_t len)
{
    if (!text || !len)
        return;

    knot_lock();
    say_row(&g.win, text, len, (uint8_t)INK_DIM, 0, 0);
    knot_unlock();
    knot_view_touch();
}

/* The place a stream began, so the panel can go back to it. `rows` counts the
 * rows the stream opens, measured by the ring's own head: a stream longer than
 * the ring has already overwritten what stood in front of it, and the count then
 * names more rows than the ring holds - a retract clears what is left, which is
 * the only honest reading of a mark that old. */
static void mark_stream(ring_t *r)
{
    line_t *newest_open = r->count ? newest(r) : NULL;

    g.stream.head = r->head;
    g.stream.count = r->count;
    g.stream.rows = 0;
    g.stream.len = newest_open ? newest_open->len : 0;
    g.stream.cells = newest_open && r->cursor ? newest_open->cells : 0;
}

/* Back to the mark: the rows the stream opened go, and the line it was writing
 * into is cut where it was. A row that had nothing in it before is a row that did
 * not exist, so the row before it is the one the next writer continues - which is
 * why the cursor stays closed rather than being restored. */
static void unwind(ring_t *r, const knot_view_stream_t *s)
{
    uint16_t rows = s->rows;

    if (rows >= r->count) {
        r->head = 0;
        r->count = 0;
        r->cursor = false;
        return;
    }

    while (rows-- > 0) {
        r->head = (uint16_t)((r->head + RING_SLOTS - 1) % RING_SLOTS);
        r->count--;
    }

    line_t *l = newest(r);

    l->len = s->len;
    l->cells = s->cells;
    l->text[l->len] = '\0';
    r->cursor = false;
}

/* A turn failure names itself: `stall`, `offline`, `internal`, and the rest of
 * the table. Anything else that arrives as `err` is a cable refusal, and the
 * parser's fallback would otherwise read it as this turn dying. */
static bool turn_failure(const char *v)
{
    /* A second question and an empty one reuse a kind's word. A turn's own
     * failure carries the kind and then the diagnosis. */
    if (strcmp(v, "busy") == 0 || strcmp(v, "empty question") == 0)
        return false;

    if (knot_fail_parse(v) != KNOT_FAIL_INTERNAL)
        return true;

    return strncmp(v, "internal", 8) == 0 && (v[8] == '\0' || v[8] == ' ');
}

/* The host the turn's own endpoint names, for a failure sentence that says
 * which service rather than "the server". One static buffer is enough: the
 * panel holds one failure row at a time. */
static const char *turn_host(void)
{
    static char host[80];
    knot_url_host(knot_settings_value("llm.base"), host, sizeof host);
    return host;
}

void knot_view_say_mark(size_t at, size_t len)
{
    knot_lock();
    g.say_at = at;
    g.say_len = len;
    knot_unlock();
}

void knot_view_frame(const char *t, const char *v, size_t len)
{
    if (!t || !v)
        return;

    knot_lock();

    /* The answer is what a look was for: the first token of it gives the panel
     * back to the conversation, and the error that ends a turn does the same.
     * The closing `say` covers a board that never streamed. */
    if (g.preview_hold && (strcmp(t, "delta") == 0 || strcmp(t, "say") == 0 ||
                           (strcmp(t, "err") == 0 && turn_failure(v)))) {
        g.preview_hold = false;
        knot_canvas_board_show(false);
    }

    if (strcmp(t, "delta") == 0) {
        uint16_t before = g.win.head;

        /* The turn has started speaking: the wait note has said what it had to
         * say and the answer takes the first row back. */
        g.note_on = false;

        if (!g.streamed) {
            mark_stream(&g.win);
            g.streamed = true;
        }

        flow(&g.win, v, len, (uint8_t)INK_DIM, 0, 0);

        /* The rows this fragment opened. A fragment usually continues the line
         * the one before it started, so this is zero far more often than not. */
        g.stream.rows = (uint16_t)(g.stream.rows +
            (uint16_t)((g.win.head + RING_SLOTS - before) % RING_SLOTS));
    } else if (strcmp(t, "drop") == 0) {
        /* The turn threw those words away: a first step that called no tool, a
         * stream that died before its end. They are not the answer, and a panel
         * that kept them would show the person two. */
        if (g.streamed) {
            unwind(&g.win, &g.stream);
            g.streamed = false;
        }
    } else if (strcmp(t, "say") == 0) {
        /* The closing frame carries the whole answer, and it is what makes the
         * words the answer. A stream that put them up already did it in the
         * provisional ink and without knowing which of them the speaker reads,
         * so the rows it opened go back and the committed words are laid out
         * once: one answer on the glass, in the answer's ink, with the spoken
         * run marked. The words are the same - the strip both paths obey was
         * tested to agree - so a person sees a change of ink, never a second
         * answer. A `drop` never comes here: it takes the rows back instead. */
        g.note_on = false;
        if (g.streamed) {
            unwind(&g.win, &g.stream);
            g.streamed = false;
        }
        say_row(&g.win, v, len, (uint8_t)INK_TEXT, g.say_at, g.say_len);
        g.say_at = 0;
        g.say_len = 0;
        g.win.cursor = false;
    } else if (strcmp(t, "err") == 0 && turn_failure(v)) {
        /* The cable's value is a kind and a diagnosis; the panel speaks the kind
         * in the person's words rather than showing an English log line. A
         * refusal from the cable (`voice: busy`, `cancelled`) uses the same
         * frame and is not a turn, so it stays off the glass. */
        const char *said = knot_fail_say(knot_fail_parse(v), false, turn_host());

        /* The failure's own row is the outcome. The fragment already drawn is
         * not an answer, and the note that announced the failure would say the
         * same thing twice. */
        g.note_on = false;
        if (g.streamed) {
            unwind(&g.win, &g.stream);
            g.streamed = false;
        }
        say_row(&g.win, said, strlen(said), (uint8_t)INK_ERROR, 0, 0);
    }

    knot_unlock();
    knot_view_touch();
}

const char *view_note_line(void)
{
    return g.note_on ? g.note : NULL;
}

static void set_note(const char *text, bool strong)
{
    size_t len;

    if (!text)
        return;

    len = strlen(text);
    if (len && text[len - 1] == '\n')
        len--;

    knot_lock();
    if (len >= sizeof g.note)
        len = sizeof g.note - 1;
    memcpy(g.note, text, len);
    g.note[len] = '\0';
    g.note_on = len > 0;
    g.note_strong = strong && g.note_on;
    g.note_live = false;
    knot_unlock();
    knot_view_touch();
}

void knot_view_note(const char *text)
{
    set_note(text, false);
}

void knot_view_hear(const char *text, size_t n)
{
    size_t at = 0;

    if (!text || n == 0) {
        if (g.note_live)
            knot_view_note("");
        return;
    }

    /* The gray place is two rows. What does not fit is the older part, so the
     * word that just arrived stays. */
    if (n >= sizeof g.note) {
        at = n - (sizeof g.note - 1u);
        while (at < n && ((unsigned char)text[at] & 0xC0u) == 0x80u)
            at++;
        if (at > n)
            at = n;
    }

    knot_lock();
    n -= at;
    if (n >= sizeof g.note)
        n = sizeof g.note - 1u;
    memcpy(g.note, text + at, n);
    g.note[n] = '\0';
    g.note_on = n > 0;
    g.note_strong = false;
    g.note_live = g.note_on;
    knot_unlock();
    knot_view_touch();
}

void knot_view_canvas_question(const char *text, size_t len)
{
    size_t at = 0;

    if (!text || len == 0) {
        knot_lock();
        g.canvas_q_on = false;
        g.canvas_q[0] = '\0';
        knot_unlock();
        knot_view_touch();
        return;
    }

    /* Keep the newest words, the same window the live draft showed, so the
     * frozen line is the line that was being recognised. */
    if (len >= sizeof g.canvas_q) {
        at = len - (sizeof g.canvas_q - 1u);
        while (at < len && ((unsigned char)text[at] & 0xC0u) == 0x80u)
            at++;
        if (at > len)
            at = len;
    }

    knot_lock();
    len -= at;
    if (len >= sizeof g.canvas_q)
        len = sizeof g.canvas_q - 1u;
    memcpy(g.canvas_q, text + at, len);
    g.canvas_q[len] = '\0';
    g.canvas_q_on = len > 0;
    knot_unlock();
    knot_view_touch();
}

bool view_note_strong(void)
{
    return g.note_on && g.note_strong;
}

bool view_note_live(void)
{
    return g.note_on && g.note_live;
}

void knot_view_present(void)
{
    if (!g.open)
        return;

    present();
}

/* The ink of one cell on the drawn grid. The cable reads the text; a suite
 * reads this when a line's colour is the fact under test. */
int knot_view_cell_ink(int row, int col)
{
    int ink = -1;

    if (!g.open)
        return -1;

    knot_lock();
    if (row >= 0 && row < g.drawn.rows && col >= 0 &&
        col < screen_cols(&g.drawn, row))
        ink = g.drawn.ink[(size_t)row * (size_t)g.drawn.cols + (size_t)col];
    knot_unlock();
    return ink;
}

/* What is on the panel, as text. The drawn grid is the panel - `paint` copies a
 * row into it only when the panel takes that row - so this needs no second
 * buffer and cannot disagree with what a person sees. */
int knot_view_row(char *out, size_t cap, int row)
{
    if (!out || cap == 0)
        return -1;

    out[0] = '\0';

    if (!g.open)
        return -1;

    int written = -1;

    knot_lock();
    if (row >= 0 && row < g.drawn.rows) {
        const char *line = screen_line(&g.drawn, row);
        size_t len = strlen(line);

        /* A row that does not fit its own buffer cannot be reported as a shorter
         * row: a caller joining rows with newlines would move every column after
         * it. Refused whole, so the caller sees the same -1 the last row gives. */
        if (len < cap) {
            memcpy(out, line, len);
            out[len] = '\0';
            written = (int)len;
        }
    }
    knot_unlock();

    return written;
}
