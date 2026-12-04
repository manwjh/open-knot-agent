#ifndef KNOT_VIEW_H
#define KNOT_VIEW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/board_config.h"
#include "knot/face.h"
#include "knot/settings.h"

/* The panel, as a second face of the same agent.
 *
 * Everything the cable carries already describes a turn: the question goes up,
 * the answer comes down. The view is those two streams, buffered and drawn on
 * the board's own screen, so a person can talk to the agent without a laptop
 * attached - and the cable keeps working exactly as it did, because nothing
 * here writes to it.
 *
 * Two faces share one surface. TUI is the conversation window: a navigation row
 * at the top with the app names and the network; a main area under it, one
 * stream of rows with the question and the answer in the order they happened,
 * newest at the bottom, no way back up; and a status row at the bottom whose
 * content belongs to the page that is up. The turn's process is not
 * conversation: a transient note takes the first body row while it is current,
 * and the log lines belong to the cable - and to the web's module log where a
 * module keeps one. The cell the body is drawn at is a setting of the terminal,
 * not a face of its own: two cells are for reading across a room, and the
 * navigation and status rows stay one cell high because those rows are already
 * as wide as the panel. Canvas is the agent's picture. Translate and meeting are
 * apps: the page is the app, and neither one is a turn. */

/* What the panel should say when settings are not ready for a turn. */
typedef enum {
    KNOT_VIEW_HINT_NONE = 0,
    KNOT_VIEW_HINT_NO_NETWORK,
    KNOT_VIEW_HINT_NO_KEY,
    KNOT_VIEW_HINT_FOREIGN,
    /* The board has raised its setup access point: a person can join it and
     * choose a network, so the panel says that instead of sending them to the
     * cable. It is not a failure - it is the one state in which the board is
     * asking to be talked to. */
    KNOT_VIEW_HINT_SETUP,
} knot_view_hint_t;

/* What only the board can measure. The view asks for it once a frame.
 *
 * The typedef name is declared in `knot/face.h` (this header's dependency), so
 * a face can name the pointer it receives without including the whole view;
 * this completes the struct the name points at. */
struct knot_view_status {
    bool net_up;
    knot_view_hint_t hint;
};

typedef void (*knot_view_sense_t)(knot_view_status_t *out);

/* Takes the panel, shows the boot picture, and starts the one task that draws
 * it. The picture stays up until a face is chosen, so the slow half of a boot -
 * a partition being formatted - has something to look at.
 *
 * 0 when there is a screen, -1 when there is not; after -1 every call below is a
 * no-op, so a board without a panel runs the same boot. */
int knot_view_start(knot_view_sense_t sense);

/* Take the boot mark from `logo.hex` on the volume. Called once the volume is
 * mounted: before that the built-in mark is already on the glass. A build with
 * no panel does nothing. */
void knot_view_logo_bind(void);

/* The medium the panel keeps its own preferences in. Call once the board has
 * opened it and before the terminal face is chosen: without it the panel runs on
 * the default cell and forgets a change when it loses power. */
void knot_view_store(const knot_kv_t *kv);

/* The cell the text under the bar is drawn at, on the agent and on the translate
 * and meeting pages: one, or two for reading across a room. The navigation and
 * status rows stay one cell high either way, because those rows are already as
 * wide as the panel.
 * `set` refuses a cell the geometry has no room for.
 *
 * `reset` is the way back to the default, for the full settings wipe that is the
 * one thing a board which cannot interpret what it holds can always be asked.
 * The key is not in the settings table, so that wipe cannot reach it on its own. */
int knot_view_scale(void);
int knot_view_scale_set(int scale);
void knot_view_scale_reset(void);

/* Which face is drawn. `set` refuses a name it does not have, and takes a picture
 * in front of the panel behind it: a face is a request for the glass.
 *
 * `tui`, `translate` and `meeting` enter that app and the glass follows.
 * `face` is the glass alone, which is what the app calls once it has entered.
 * A board asks with `set`. */
int knot_view_face_set(const char *name);
int knot_view_face(const char *name);

/* Adds a face of the board's own to the panel's table. The built-in faces sit
 * at the head of the table; a registered face follows them and is walked by the
 * keys and named by `knot_view_face_names` like any other. `face` is a `band`
 * face - it draws pixels, and reaches into neither the grid nor the font, which
 * stay the view engine's own. Returns its index (the slot it will be switched
 * to by name), or -1 when the table is full or the face is empty. Call it
 * before `knot_view_start`, or after - a face registered later is found by the
 * next switch. */
int knot_view_face_register(const knot_face_t *face);

/* What the panel shows, in one line for a reader that is not at the glass: the
 * face, and what became of any picture that was drawn - `tui, picture behind`
 * is a picture waiting to be asked for, and `canvas over tui` is the picture
 * itself. This is the state, so a model never has to know a verb to learn it or
 * to compose it out of two readings.
 *
 * The answer is what the next frame will present, not what the last one did: a
 * face switch lands on a frame boundary, so a reading taken right after the
 * request still has to agree with it. */
size_t knot_view_describe(char *out, size_t cap);

/* Bring the picture in front of the panel, or refuse and say why - nothing has
 * been drawn yet, or this panel is not wide enough to carry the raster. 0 when
 * the panel is showing the picture afterwards. */
/* Publish one RGB565 image under `name`, and put it on the canvas at `x,y`.
 *
 * This is the drawing board's image primitive, not a camera face: the pixels are
 * the caller's and must outlive every band that reads them, the canvas stores the
 * pointer, and any UI may publish or show one. The camera uses `camera`; a skill
 * can bring a logo, and a future face can show either without a new module.
 *
 * `knot_view_image` only publishes. `knot_view_image_show` puts it in front in
 * pixels and is the one that needs a panel; `knot_view_canvas_hide` gives the
 * glass back to the face underneath. Answers 0, or -1 when the name is too long,
 * the size is empty, the registry is full, or there is no panel. */
int knot_view_image(const char *name, const uint16_t *rgb, int w, int h);
int knot_view_image_show(const char *name, int x, int y, int w, int h);

/* Show a surface as a look-at preview: it comes back down at the first token of
 * the next answer (or at the first error), and after `hold_ms` if no answer comes,
 * whichever is first. The camera uses this so a `look` shows the frame while the
 * model is reading it and the panel is a terminal again when the answer starts.
 * A UI that owns the canvas uses `show` instead, which is not taken down. */
int knot_view_image_preview(const char *name, int x, int y, int w, int h,
                            uint32_t hold_ms);

void knot_view_canvas_hide(void);

/* The caller has taken the glass: a preview loan is over and an answer must not
 * take this picture down. The screen tool calls it after a script that draws, so
 * a model that composes a photo with captions keeps its picture. */
void knot_view_canvas_keep(void);

/* Put the whiteboard in front, blank or not. 0, or -1 when this panel is too
 * narrow for the raster. */
int knot_view_canvas_front(char *why, size_t cap);

/* The picture is what the glass is showing. A drawing in front is the answer;
 * the speaker stays quiet until the picture leaves. */
bool knot_view_picture_front(void);

/* Whether the glass is holding the picture right now, or why it is not. A caller
 * that has already asked - a `draw` whose script ended in `show` - needs the
 * answer rather than a second request, and the scene's own report cannot give it:
 * the scene knows what was asked of it, and the panel is what decides. 0 when the
 * picture is what the glass holds. */
int knot_view_canvas_on_glass(char *why, size_t cap);

/* The names, for a read-back and for a refusal: "tui translate meeting". */
const char *knot_view_face_names(void);

/* ---- the Wi-Fi status face ------------------------------------------------
 *
 * This is the panel's Wi-Fi card, not an input surface. It says what the
 * station is connected to, and - when the board has raised its own setup
 * hotspot - the hotspot's name, passphrase and page address so a person can
 * join it from a phone. The phone's page is where a network is chosen; the
 * panel only tells the person what to do and what the radio is doing.
 *
 * It is a face like the terminal and the two apps: any of them can switch to
 * it with `knot_view_face_set("setup")` and read it, and a board can bring it
 * up when its own hotspot starts with `knot_view_provision_open`. The facts are
 * copied, so the caller's buffers may die the moment a call returns.
 *
 * A board may register a callback that fills the card from the radio; the face
 * calls it when it is switched to, which is what lets a TUI key or the cable
 * open the same card without knowing anything about Wi-Fi. */
typedef struct {
    char station[33];  /* the Wi-Fi the station is on; empty when it is not */
    char address[16];  /* that network's address; empty when there is none */
    char ssid[33];     /* the board's setup hotspot; empty when it is not open */
    char pass[65];     /* the hotspot's passphrase; empty when it is open */
    char url[40];      /* the page on that hotspot, without a scheme */
    char state[80];    /* the one sentence under the two facts */
    bool failed;       /* the last attempt ended badly: draw `state` as an error */
} knot_view_provision_t;

/* Where the card's facts come from when the face is opened by a caller that
 * does not have them - a key, the `screen` tool, a widget face. The board
 * registers this once; the face calls it when `setup` is entered. It must fill
 * only the fields it knows and leave the rest zeroed. */
typedef void (*knot_view_wifi_t)(knot_view_provision_t *out);
void knot_view_wifi_sense(knot_view_wifi_t sense);

/* Show the Wi-Fi card, and keep its facts for the next frame. Called when the
 * board wants the card in front of a person (the hotspot just came up, or a
 * join failed); a second call updates the facts and brings the face back if a
 * person had switched away. 0 when the panel took it, -1 when this build has no
 * panel. */
int knot_view_provision_open(const knot_view_provision_t *info);

/* New facts for a face that may already be open. Unlike `open`, this does not
 * move the glass: a person reading the TUI stays there until they ask for the
 * face, and the facts are what they see when they do. */
void knot_view_provision_update(const knot_view_provision_t *info);

/* The card session is over: the next frame is the face that was up before it.
 * Safe to call when it was never opened. The card is still a normal face, so a
 * person can switch back to it and see the current facts. */
void knot_view_provision_close(void);

/* The pairing face's QR code: a flat `side` x `side` module matrix, row-major,
 * each byte 0 (light) or 1 (dark), with the quiet zone already folded in. The
 * provisioning image renders it centred above the face's text, so the phone's
 * provisioning app scans the glass instead of a person typing the proof of
 * possession. `matrix == NULL` or `side <= 0` clears it and the face falls back
 * to text alone. The bytes must stay valid for as long as the face is up; call
 * before the pairing face is shown (before the paint task reads it). */
void knot_view_pairing_qr(const uint8_t *matrix, int side);

/* One sample of the keys, from the paint loop. `edges` went down since the
 * previous sample and `held` are down now; the gesture machine reads the level,
 * so a key that is still held is seen on every sample.
 *
 * Every key is a click, a double or a long:
 *
 * - a click is confirmed after the double window passes with no second press;
 * - a double is confirmed on the second release;
 * - a long is confirmed at its threshold, and its release does not also click.
 *
 * A's click is the ear on every page - it opens the page's voice input and the
 * next click closes it; its double takes a photo on the agent, and its long
 * (800 ms) comes back to the conversation - except on the agent itself, where
 * there is no home to go to, so the same press opens the settings card. On that
 * card B's long press (2 s) hands the card to a PC (showing the USB card on the
 * way), and a press or long press of A - or a short press of B - comes back to
 * the agent. B's click is the page's own control: it interrupts a turn, pauses
 * a meeting or resumes a paused one, and toggles the mouth where that is the
 * page's idle action. B's long (2 s) stops the page's work and leaves the page
 * up. B's double window is 200 ms, not A's 300: its click is the interrupt, and
 * an interrupt that waits long enough to be a double is not one. The single
 * action is late by its own window because the board cannot know yet which
 * gesture it is. */

/* The three gestures a key press can be, as the state machine confirms them. */
typedef enum {
    KNOT_KEY_CLICK = 0,
    KNOT_KEY_DOUBLE,
    KNOT_KEY_LONG
} knot_key_gesture_t;

void knot_view_keys(unsigned edges, unsigned held);

/* One gesture, asked for by a person over the cable or a page: the same event
 * the key state machine confirms, injected behind the state machine so a script
 * can drive the board without the buttons. `key` is one of the `KNOT_KEY_*`
 * bits in `knot/display.h`. This is the one path every gesture answers to, so a
 * synthetic press and a real one land in the same place. */
void knot_view_key_emit(unsigned key, knot_key_gesture_t gesture);

/* The two streams a turn has on this face: what a person asked and what the
 * core answered. They are one window, so they are one buffer: the order they
 * arrive in is the order a conversation would have read them. The question is
 * written when the turn opens, so a cable row, a page's ask and the board's own
 * microphone all reach the glass through the same call, in the same colour.
 *
 * A frame is length-delimited, not a string: a `delta` is a slice of an answer
 * that has no terminator of its own. */
void knot_view_input(const char *text, size_t len);
void knot_view_frame(const char *t, const char *v, size_t len);

/* A line of the board's own in the conversation - a menu of options, a hint -
 * that scrolls with the words around it. It is neither a question nor an answer,
 * so it carries neither the prompt nor the answer's ink. */
void knot_view_menu(const char *text, size_t len);

/* The run of the next answer that the speaker reads, in the answer's own bytes.
 * The frame that writes an answer carries the words with the `<say>` tag
 * already stripped, so this is the one thing a writer of that frame knows and
 * the face cannot recover; it arrives just before the frame, is consumed by it,
 * and marks nothing when `len` is 0. */
void knot_view_say_mark(size_t at, size_t len);

/* Ask the paint task to draw on its next tick instead of waiting for the frame
 * timeout. A module that changed what the glass shows calls this after the
 * change; touches inside one 20 ms tick coalesce into one frame. */
void knot_view_touch(void);

/* Where a stream of `delta` fragments began, in the panel's own terms: the rows
 * it had, the line it was writing into and how far. A fragment is provisional -
 * the turn may still decide the words are not its answer - so the panel keeps
 * the place to go back to, and `drop` sends it there. */
typedef struct {
    uint16_t head;    /* the row the next line would have gone into */
    uint16_t count;   /* rows on the panel at the mark */
    uint16_t rows;    /* rows the stream has opened since */
    uint8_t len;      /* bytes in the line it was writing into */
    uint8_t cells;    /* columns in that line */
} knot_view_stream_t;

/* One line of the panel's own voice while a turn has nothing to show yet, or
 * while it is being retried: a wait note or the sentence for a failure that has
 * not ended the turn. It takes the first row of the body for as long as it is
 * current and is not a row of history - the conversation keeps its room. It is
 * cleared by the next question, the first token of the answer, or the failure's
 * own row, whichever comes first. */
void knot_view_note(const char *text);

/* The sentence being recognised, in the same gray place as the wait note.
 * A later snapshot replaces it. It is not a row of the conversation, and the
 * question that follows takes it down. */
void knot_view_hear(const char *text, size_t n);

/* The canvas page's committed question, held on the bottom of the picture once
 * the live draft is confirmed. It is the same line the draft used, drawn solid
 * rather than gray, and it stays until the next input replaces it or the page
 * is left. A NULL or empty text clears it. */
void knot_view_canvas_question(const char *text, size_t len);

/* The photograph of the turn, inserted into the conversation as a row of its
 * own: it scrolls with the words around it. The pixels are scaled once to the
 * panel's width and capped so the picture is whole at either cell; its path
 * rides in the row, so a row whose pooled pixels are gone still reads as what
 * it was.
 *
 * Only the newest photograph is kept on the glass; older ones live in the
 * card's index and are read again on demand. Answers 0 when the picture was
 * inserted. */
int knot_view_photo(const char *label, const uint16_t *rgb, int w, int h);

/* Whether a photograph was inserted, and how many pixels tall it is - the most
 * recent one, for the loop to write its raw copy beside the JPEG. A suite reads
 * it the way it reads the conversation: through the public face. */
bool knot_view_photo_pinned(int *id, int *w, int *h);

/* Whether a streamed answer is already on the glass. A face that draws a wait
 * line reads this: the line is over the moment the first fragment arrives. */
bool knot_view_streamed(void);

/* The newest picture's pixels, for the loop to write beside the JPEG. The buffer
 * belongs to the view and stays valid until the next photograph. */
const uint16_t *knot_view_photo_pixels(int *w, int *h);

/* One item of the conversation, newest first: its text and ink, or the picture
 * it carries. `rgb` is NULL for a text row - and for a photograph whose slot is
 * gone. `w` is the panel's width and `h` the picture's height in pixels.
 * `say_from` and `say_to` bound the run of `text` the speaker reads, in the
 * row's own bytes; equal values mean the row holds none of that run. */
typedef struct {
    const char *text;
    uint8_t ink;
    uint8_t kind;     /* 0 text, 1 a photograph */
    const uint16_t *rgb;
    int id;           /* the picture's number, for the grid; 0 for text */
    int w;
    int h;
    uint8_t say_from;
    uint8_t say_to;
} knot_view_row_t;

bool knot_view_item(size_t from_newest, knot_view_row_t *out);

/* One frame, on demand. The task started by `knot_view_start` already does this;
 * a host suite calls it to draw without waiting for a task. */
void knot_view_present(void);

/* One cell of the grid, in pixels. A glyph is one cell wide or two, so this is
 * also the unit a wide character is measured in. */
#define KNOT_FONT_CELL_W 8
#define KNOT_FONT_CELL_H 16

/* The grid, in cells. `SCREEN_CELLS_MAX` is what a build reserves; the two
 * maxima are the sides of the rectangle that has to hold it. They are not three
 * independent limits: a 320x240 panel is 600 cells whichever way up it stands -
 * 40x15 landscape, 30x20 portrait - so a rectangle of 40x15 reserves the
 * landscape's shape and throws away five rows of the portrait's same panel. The
 * capacity is the number to raise when a panel grows, and the rectangle follows
 * from it.
 *
 * All three come from the panel the board declares: the long side sets both
 * maxima, and the area over one cell sets the capacity. A board with a different
 * glass changes `KNOT_BOARD_PANEL_*` and nothing here. */
#define SCREEN_PANEL_LONG \
    ((KNOT_BOARD_PANEL_WIDTH) > (KNOT_BOARD_PANEL_HEIGHT) \
         ? (KNOT_BOARD_PANEL_WIDTH) : (KNOT_BOARD_PANEL_HEIGHT))
#define SCREEN_PANEL_SHORT \
    ((KNOT_BOARD_PANEL_WIDTH) > (KNOT_BOARD_PANEL_HEIGHT) \
         ? (KNOT_BOARD_PANEL_HEIGHT) : (KNOT_BOARD_PANEL_WIDTH))

#define SCREEN_MAX_COLS  (SCREEN_PANEL_LONG / KNOT_FONT_CELL_W)
#define SCREEN_MAX_ROWS  (SCREEN_PANEL_LONG / KNOT_FONT_CELL_H)
#define SCREEN_CELLS_MAX (SCREEN_PANEL_LONG * SCREEN_PANEL_SHORT \
                          / (KNOT_FONT_CELL_W * KNOT_FONT_CELL_H))

_Static_assert(SCREEN_MAX_COLS * SCREEN_MAX_ROWS >= SCREEN_CELLS_MAX,
               "the rectangle must hold the capacity it was derived from");

/* One row of the face as it stands on the panel, in the order the rows were
 * drawn and clipped to the grid: `row` counts from the navigation row. Returns the
 * bytes written without a newline, 0 for a row that is blank, and -1 past the
 * last row - the count a caller walks until it is told to stop.
 *
 * A row rather than the whole face because the buffer is the caller's, and a
 * whole-face buffer has to be sized for the worst case: one byte short and the
 * dump stops early, which reads exactly like a panel with fewer rows. It is how
 * a board reports its own screen down a cable when no hand is near it, so "what
 * does the panel say" stops being a question only eyes can answer. */
int knot_view_row(char *out, size_t cap, int row);

/* The ink of one cell on that same grid, or -1 when the cell is not there.
 * The cable reads the text; this is how a suite checks a line's colour. */
int knot_view_cell_ink(int row, int col);

#endif
