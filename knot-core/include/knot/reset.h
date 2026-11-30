#ifndef KNOT_RESET_H
#define KNOT_RESET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Returning the board to a state someone chose on purpose.
 *
 * Booting only ever adopts. `knot_init` reads what is there, completes what is
 * missing and destroys nothing; that is what makes a reboot safe, and it is also
 * why a board that has been used cannot be brought back to a known state by
 * rebooting it. So a reset is a separate verb with its own contract rather than a
 * flag on the existing one.
 *
 * It names what it destroys, because the state on this board has two owners:
 *
 *  - settings and memory are the firmware's. The firmware wrote them, it can
 *    account for every byte of them, and clearing them is complete: afterwards
 *    the board behaves as it did when it was first told what to do.
 *  - the card is the person's. The two seeds are the firmware's gift, but every
 *    word under `prompt/`, every skill under `skills/` and every file under
 *    `notes/` was written by someone. Destroying those is never a side effect of
 *    clearing anything else, so `KNOT_RESET_CARD` is its own flag and is never
 *    implied by another one.
 *
 * A reset does not rebuild the running process. It writes the state and stops;
 * the next boot is what adopts it. That keeps the operation to one pass with one
 * verdict instead of a second boot path that could half-succeed, and it makes the
 * result easy to state: after a reset and a reboot the board is at the state this
 * firmware starts from. */

enum {
    KNOT_RESET_SETTINGS = 1u << 0,  /* the table, back to factory values */
    KNOT_RESET_MEMORY   = 1u << 1,  /* the journal: turns, summaries, sessions */
    KNOT_RESET_CARD     = 1u << 2,  /* the tree under the card root, then reseeded */
};

enum {
    KNOT_RESET_OK = 0,
    KNOT_RESET_BUSY,      /* a turn is in flight; its bytes are not to be cut */
    KNOT_RESET_EMPTY,     /* no scope was named */
    KNOT_RESET_FAILED     /* the medium refused the first thing asked of it */
};

/* What one pass did. A count rather than a boolean, because the difference
 * between "nothing needed doing" and "everything was cleared" is the whole
 * question a person asks after a reset. */
typedef struct {
    uint8_t  scope_done;     /* the flags this pass carried out */
    uint16_t files_removed;  /* the person's files that `KNOT_RESET_CARD` took */
    uint16_t dirs_removed;
    uint16_t files_seeded;   /* the seeds the tree was left with */
    bool     card_read_only; /* the card answered but refused a write */
    uint32_t ms;
} knot_reset_verdict_t;

/* Carry out `scope`. Declared paths are card-relative and routed to internal flash
 * or TF, so the pass takes no root: whichever volume a name lives on is the one
 * the routing already chose. If TF is not ready, TF dirs are skipped; flash dirs
 * still clear.
 *
 * The order is fixed and not the caller's to choose: settings, then memory, then
 * the card. Each step is more destructive than the one before it, so a pass that
 * is cut short by a power loss has done the cheapest thing and left the expensive
 * one alone. */
int knot_reset(uint8_t scope, knot_reset_verdict_t *out);

/* The verdict as the tail of one log line. */
int knot_reset_verdict_text(const knot_reset_verdict_t *v, char *out, size_t cap);

#endif
