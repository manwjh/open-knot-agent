#ifndef KNOT_APP_H
#define KNOT_APP_H

#include <stdbool.h>
#include <stddef.h>

/* The one thing the board is doing for the person in front of it.
 *
 * A turn is a question. These are the other kind of fact: agent, translate or
 * meeting, one at a time, and the page on the glass is that fact rather than a
 * picture of it. Translate and meeting never become a turn. They take the
 * microphone and the one wire, and the agent gets both back when its page does.
 *
 * `set` enters now. A turn that is not inside a tool is cancelled; a tool that
 * is already running finishes, and the rest of its turn is cancelled after it.
 * `request` is the key's: the loop enters on its own step, because opening a
 * folder is the loop's work and not the paint task's.
 *
 * `show` puts the current page on the glass. Boot calls it when the splash
 * gives way, so a meeting that was open when the power went is the page that
 * comes up, and every other boot comes up on the agent. */

/* True when `name` is an app in the registry. The setup card, the settings
 * card, the USB card and the pairing card are pages, not apps. */
bool knot_app_owns(const char *name);

/* The current app's name: `tui`, `translate`, `meeting`, `canvas` or `agenda`. */
const char *knot_app_name(void);

/* The nav bar's badge for `name` - "AGENT", "TRANSLATE", "MEETING", "CANVAS",
 * "AGENDA" - or "" when the name is not an app. The view reads the badge
 * straight from the registry, so it does not carry its own copy of the names. */
const char *knot_app_label(const char *name);

/* The registry as a list, so a nav bar draws every app without carrying its
 * own copy of the names. `count` is how many there are; `at` is the name at
 * that index (0 <= i < count), or NULL past the end. */
unsigned knot_app_count(void);
const char *knot_app_at(unsigned i);

/* True when the app has a page face in the web UI. A panel-only app (the
 * canvas, the agenda) is a placeholder there, but the nav still lists it. */
bool knot_app_web(const char *name);

/* The app a key or a page has asked for and the loop has not entered yet.
 * Empty once that ask has been taken. */
const char *knot_app_pending(void);

/* True while the agent is the page, including a key press that has not been
 * entered yet only when that press asked for the agent. */
bool knot_app_is_agent(void);

/* True while the canvas (the whiteboard as its own app) is the page, including
 * a key press that has not been entered yet only when that press asked for it.
 * The canvas is the second app that runs turns: it is the same loop, with a
 * thin prompt and the one `screen` tool, and nothing is written to the
 * journal. */
bool knot_app_is_canvas(void);

/* True while the agenda is the page, including a key press that has not been
 * entered yet only when that press asked for it. The agenda is the third app
 * that runs turns: it is passive on entry, and the A key invites an ordinary
 * chat turn the same way the agent's own A key does. */
bool knot_app_is_agenda(void);

/* True while the page (or the page a key just asked for) runs turns: the agent,
 * the canvas and the agenda. The one predicate the wire's ask path uses instead
 * of naming all three, so a fourth turn-running app is a row in the table, not
 * a branch here. */
bool knot_app_runs_turn(void);

/* Enter it. 0 when that page is current afterwards, -1 when the name is not an
 * app or the page could not be entered. A fresh meeting page comes up idle; a
 * paused meeting resumes on entry, and a new folder opens on
 * `knot_app_meeting_start`, not on entering the page. `why` is the reason of
 * the last refusal, empty after a page that did open. */
int knot_app_set(const char *name);
const char *knot_app_why(void);

/* Enter it carrying one sentence of intent: the words the person left behind
 * when they asked for the page, handed to the app as its first question. The
 * agent recognises an app switch and passes the remainder of the sentence here,
 * which is what links "open the whiteboard and draw a cat" to the canvas's own
 * turn instead of opening one on the agent. The input is kept only when the
 * page actually opens (rc 0); the caller keeps it otherwise. `len` may be 0
 * for a bare page switch. The buffer is a copy, so the caller's may go away. */
int knot_app_set_input(const char *name, const char *input, size_t len);

/* The one sentence a page switch carried in, or NULL when there is none. The
 * app consumes it - reading clears it - because it is one handover, not a
 * standing fact. */
const char *knot_app_input(size_t *len);
void knot_app_input_clear(void);

/* What an app left behind when the person left it: the canvas's scene summary,
 * handed to the agent as one read-once fact. The mirror of `knot_app_input`,
 * which carries the sentence in; this carries the state out, so the agent knows
 * what the app did without having kept any of the app's own memory. */
void knot_app_handback_set(const char *text, size_t len);
const char *knot_app_handback(size_t *len);
void knot_app_handback_clear(void);

/* What a person's sentence does to the glass, taken from the words rather than
 * from a tool. The pages are `tui`, `translate`, `meeting`, `agenda` and
 * `clock` (the agenda's big clock view); `canvas` is the whiteboard as its own
 * app.
 *
 * `canvas` enters the whiteboard app, carrying the rest of the sentence as its
 * first question when the words asked for more than the page. `away` puts the
 * picture behind and returns to the agent: the two leave verbs are this, and
 * they do not open a turn. `clear` empties the picture and leaves the page up. `draw`
 * is a circle, a box or a bar the words already name: the board draws it and
 * does not ask the model to. A drawing the words do not name is `canvas` with
 * `only` false, so the sentence stays the canvas's question. `only` is true
 * when the sentence was that act and nothing else. False when the words name
 * neither a page nor the layer. */
bool knot_page_from_words(const char *text, size_t len, const char **mode,
                          bool *only);

/* Do what `knot_page_from_words` named. 1 when the words were only that change
 * and the caller must not open a turn, 0 when the glass moved and a question
 * remains, -1 when the words named nothing or the page did not open. Leaving
 * the whiteboard returns to the agent page. */
int knot_page_take(const char *text, size_t len);

/* Do what a mode already names, without reading the sentence again. `mode` is
 * `tui`, `translate`, `meeting`, `agenda`, `clock`, `canvas`, `away`, `clear`
 * or `draw`. `script` is the picture for `draw` and is ignored otherwise. The
 * answers are the same as `knot_page_take`. */
int knot_page_act(const char *mode, bool only, const char *script);

/* A circle, a bar or a box this board can place by itself. `shape` is `circle`,
 * `bar` or `box`. `colour` is one of r g b y o c p k w. `big` and `small`
 * together, or neither, is the ordinary size. -1 when the shape or the colour
 * is not one of those. */
int knot_page_picture(const char *shape, char colour, bool big, bool small,
                      char *script, size_t cap);

/* Characters left once punctuation and space are gone. A page command is a
 * short sentence; the count is what decides, and it is characters, not bytes. */
size_t knot_page_span(const char *text, size_t len);

/* The one line a reading is told to answer with. The session sends it; the
 * words that come back are read by `knot_page_from_line`. */
const char *knot_page_reading(void);

/* The reading's one line. Same modes as `knot_page_from_words`, plus `none`
 * when the line says the sentence is a question. False when the line is not
 * one of those commands. A `draw` fills `script`. */
bool knot_page_from_line(const char *answer, const char **mode, bool *only,
                         char *script, size_t cap);

/* The sentence is about the glass and this answer did not come from a call.
 * A picture the words already drew never reaches here: it does not open a
 * turn. True means the turn should ask once for the call before the answer
 * is kept, because a kept claim is what the next turn reads as fact. */
bool knot_page_needs_a_call(const char *question, size_t qlen,
                            const char *answer, size_t alen);

/* Ask the loop to enter it. 0 when the name is an app. */
int knot_app_request(const char *name);

/* Enter a request that is waiting, or arm the cancel of a turn that is in the
 * way. Called from the loop, every step. */
void knot_app_poll(void);

/* The meeting's control, shared by the page, the link and the key. Start enters
 * the meeting page and opens its folder; entering the page alone opens no new
 * meeting, and a paused one is resumed. A start is refused while the ended
 * page's summary is still being written, so the page is not cleared under it.
 * Stop closes the folder but leaves the page up. Both are requests: the loop
 * acts on them on a later step. `toggle` is the cable's single word for the
 * same pair. 0 when the request was accepted, -1 when the name is not an app or
 * the summary is still owed. */
int knot_app_meeting_start(void);
int knot_app_meeting_stop(void);
int knot_app_meeting_toggle(void);
bool knot_app_meeting_stopping(void);

/* A short press of the chat key A, and a short press of the menu key B,
 * dispatched to the page that is up. A is the ear: each app opens or closes its
 * own voice input and gives the key no other meaning. B is the page's own
 * control. Each app carries both handlers in its descriptor; a page without
 * one does nothing on that key. A layer in front - a canvas board or the setup
 * card - is closed by the view before either is called. */
void knot_app_key_a(void);
void knot_app_key_b(void);

/* A meeting resumed from its state file is the app. Anything else is the
 * agent. The glass is still the splash; `show` is what replaces it. */
void knot_app_boot(void);

/* The current page, on the glass. */
void knot_app_show(void);

/* The B key's long press: stop what the app is doing without leaving it. The
 * agent stops its turn and its voice, translate stops its session, the meeting
 * ends and writes its one-screen summary. The page stays up. */
void knot_app_stop(void);

/* The B key's long press inside the settings card: hand the card to a PC. The
 * agent's turn, chat and voice are stopped first, the USB card comes up, and
 * the loop asks the board for the drive once the turn is idle; the board then
 * restarts into the card reader. */
void knot_app_usb(void);

/* Hand the board to BLE Wi-Fi provisioning: the agent's turn, chat and voice
 * are stopped first, and the loop asks the board for the BLE boot once the
 * turn is idle. The board then writes otadata to name the provisioning image
 * and restarts into it. The settings card's long A hooks here. */
void knot_app_ble_prov(void);

/* The lifecycle one page is in. The words are the cable's and the page's; the
 * status row uses the four-cell code so a narrow panel keeps the clock.
 *
 * `off` means the service is not running, not that the board is off. `starting`
 * and `stopping` are the transitions; `busy` is running with work in flight;
 * `fault` is the last action refused, and `why` says why. */
typedef enum {
    KNOT_APP_OFF = 0,
    KNOT_APP_STARTING,
    KNOT_APP_ON,
    KNOT_APP_BUSY,
    KNOT_APP_STOPPING,
    KNOT_APP_FAULT
} knot_app_state_t;

/* The lifecycle of `name`, or of the current page when `name` is NULL. A name
 * that is not an app answers off. */
knot_app_state_t knot_app_state(const char *name);

/* The canonical word and the panel's four-cell code. The strings are static;
 * a caller does not free them. */
const char *knot_app_state_name(knot_app_state_t state);
const char *knot_app_state_code(knot_app_state_t state);

/* What a page can occupy. A declaration is what the app may hold; held is the
 * runtime mask. The registry refuses an exclusive bit another app holds and
 * names the owner; `why` receives the reason. */
enum {
    KNOT_RES_MIC     = 1u << 0,
    KNOT_RES_ASR     = 1u << 1,
    KNOT_RES_WIRE    = 1u << 2,
    KNOT_RES_TURN    = 1u << 3,
    KNOT_RES_SPEAKER = 1u << 4,
    KNOT_RES_CARD    = 1u << 5,
    KNOT_RES_CAMERA  = 1u << 6,
    KNOT_RES_PANEL   = 1u << 7,
    KNOT_RES_JOURNAL = 1u << 8,
    KNOT_RES_TOOLS   = 1u << 9
};

/* The declared mask for an app; 0 for a name that is not an app. */
unsigned knot_app_resources(const char *name);

/* The bits the app holds now. */
unsigned knot_app_held(const char *name);

/* 0 when the claim is granted; -1 when the name is not an app, the mask is not
 * declared, or an exclusive bit is held by another app. */
int knot_res_claim(const char *name, unsigned mask, char *why, size_t cap);
void knot_res_release(const char *name, unsigned mask);

/* "mic asr wire", or "none"; the order is the bit order. */
size_t knot_res_text(unsigned mask, char *out, size_t cap);

/* One bit's word, or "" when `one` is not exactly one resource bit. */
const char *knot_res_name(unsigned one);

#endif
