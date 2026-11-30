#ifndef KNOT_LOOP_H
#define KNOT_LOOP_H

/* One step advances one state and returns; it never waits for anything.
 *
 * Everything downstream follows from that: the same code runs under an RTOS
 * task, a `while` loop and a bare-metal `main`; the stack is bounded by the
 * deepest state rather than the longest turn; and a stop is honoured at a state
 * boundary, never where it was read, so no call is left half-done on the wire.
 * The loop also owns the only clock a turn is measured against, which makes a
 * turn's ceiling a property of the board rather than a hope about the peer. */

typedef enum {
    KNOT_STATE_IDLE,
    KNOT_STATE_ASSEMBLE,
    KNOT_STATE_REQUEST,
    KNOT_STATE_STREAMING,
    KNOT_STATE_DECIDE,
    KNOT_STATE_EXECUTE,
    KNOT_STATE_COMMIT
} knot_state_t;


#endif
