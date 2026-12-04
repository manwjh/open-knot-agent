#ifndef KNOT_DISPLAY_H
#define KNOT_DISPLAY_H

#include <stdbool.h>
#include <stdint.h>

/* The panel, reduced to the two things a character grid needs: a rectangle of
 * RGB565 pixels, and the keys beside it. Where the rectangle goes is the
 * driver's business, which is what keeps the grid above it testable on a host
 * with no screen - and what lets a board answer every call without one, so no
 * caller carries a #ifdef of its own.
 *
 * One task draws. The bus underneath the panel is shared with the card, and a
 * second writer would interleave with a transfer rather than queue behind it. */
typedef struct {
    int width;
    int height;
} knot_display_t;

/* The keys the board ships with, as one bit per key. Which pin is "next" is the
 * driver's business: above this line a key is what it means, not where it is.
 *
 * `KNOT_KEY_CHAT` is the A key on the K10 and keeps its historical name. On
 * every page a short press is the ear: it opens that page's voice input, and
 * the next press closes it - the chat on the agent and the clock, translate's
 * own sentence, the meeting's take. On the meeting page a closed ear starts an
 * idle meeting or resumes a paused one, and an open ear pauses it. A double
 * press takes a photo into the conversation (on the agent page), and a long
 * press (800 ms) comes back to the agent.
 * `KNOT_KEY_PREV` and `KNOT_KEY_NEXT` are the menu keys: a short press of
 * `KNOT_KEY_NEXT` interrupts the page that is up - the setup card or the canvas
 * in front is closed first, and otherwise the agent cancels its turn and
 * translate drops the sentence in flight. On the meeting page that short press
 * pauses a take or resumes a paused one; only its long press ends the meeting.
 * A double press of `KNOT_KEY_NEXT` is reserved, and holding it for two seconds
 * stops the page's work, the page staying up. A short press of
 * `KNOT_KEY_PREV` is reserved. A board with one spare key walks forward alone.
 * One with three keeps `KNOT_KEY_OK` as a spare, acting on the press when a face
 * gives it a job. */
enum {
    KNOT_KEY_PREV = 1u << 0,
    KNOT_KEY_OK   = 1u << 1,
    KNOT_KEY_NEXT = 1u << 2,
    KNOT_KEY_CHAT = 1u << 3   /* the voice conversation, on or off */
};

/* 0 and a size when a panel answered; -1 when there is none, or the driver is
 * not built in at all.
 *
 * The panel comes up dark. The glass keeps the last frame it was shown through a
 * reset, and switching the display on is what puts that frame back under the
 * light, so the driver fills the whole rectangle with black before it switches
 * on. Black is not a colour here but the absence of a picture: an unlit panel
 * looks the same, so the clear fills nothing a person can see, and the first
 * frame to appear is the board's own. Any other fill would show as a flash of
 * that colour on every boot. */
int knot_display_open(knot_display_t *out);

/* Draws one band and returns once the panel has finished reading it. The panel
 * and the card share one SPI host, and the card answers with a polling
 * transaction: one that starts while a pixel transfer is still running trips an
 * SPI assertion and reboots the board. A transfer that cannot outlive this call
 * is what keeps that from being every caller's problem - and it is why a caller
 * drawing band after band into one buffer needs no wait of its own.
 *
 * The pixels are RGB565 with red in the high bits, whichever way this CPU stores
 * a `uint16_t`. A panel whose bus takes the other byte order is the driver's
 * problem, and it fixes it in place before handing the band over: the buffer is
 * already the caller's scratch and is spent after the call. */
void knot_display_blit(int x, int y, int w, int h, uint16_t *rgb);

/* The keys that went down since the previous call. The paint task samples every
 * 20 ms, which is what makes a click and a double distinguishable; a caller that
 * polls slower than that can lose a press that went down and up between two
 * samples. The sample is also what `knot_display_held` reports, so the two are
 * one read. */
unsigned knot_display_buttons(void);

/* Keys that were down at the last `knot_display_buttons` sample. A hold is
 * read from this, not from a second trip to the pins. */
unsigned knot_display_held(void);

/* One step of a "wait for a deliberate press" poll. The keys must come up
 * first, because the hold that asked for this mode may still be down when the
 * board restarts into it, and that hold is not a fresh ask. `armed` is the
 * caller's memory across polls: it becomes true once every key has been seen
 * up. Returns true on the first poll a key is down again after that.
 *
 * Both one-shot personalities that hand the board over for a whole boot - the
 * USB drive and the BLE provisioning image - sample the keys this way, so the
 * shared rhythm lives here rather than in two serve loops. */
static inline bool knot_display_new_press(bool *armed)
{
    if (knot_display_held() == 0) {
        *armed = true;
        return false;
    }

    return *armed;
}

#endif
