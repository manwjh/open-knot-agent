#ifndef KNOT_GATE_H
#define KNOT_GATE_H

#include <stdbool.h>

/* The access gate's glass: a modal card that asks the owner to allow or deny a
 * pending web client, with the A and B keys as the two answers.
 *
 * The decision and its state live on the board - which peer is asking, whether
 * the answer is still in time, what "allow" records. The core only owns the
 * card and the two buttons' wiring, so a board that never calls into this pays
 * one face's worth of flash and nothing else.
 *
 * `handlers` is set once before the first prompt: `allow` runs on the A key and
 * `deny` on the B key. `prompt` copies the name of the source and shows the
 * card; `dismiss` drops it and restores the app's own face; `pending` is
 * whether the card is up. */

void knot_gate_handlers(void (*allow)(void), void (*deny)(void));
void knot_gate_prompt(const char *who);
void knot_gate_dismiss(void);
bool knot_gate_pending(void);

#endif
