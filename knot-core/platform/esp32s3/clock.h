#ifndef KNOT_CLOCK_H
#define KNOT_CLOCK_H

#include <stdbool.h>
#include <stdint.h>

/* The hour across a reset, in the two quantities that can actually be measured.
 *
 * This chip's RTC domain is cleared by the reset the board actually gets - the
 * EN pin, which is what the flasher and the auto-reset circuit both drive. The
 * reset-cause register goes with it, so a reset cannot be told from a power cycle
 * by asking, and there is nothing in the RTC to inherit. Both are measured, not
 * assumed.
 *
 * So flash carries two numbers, because they answer two different questions:
 *
 *   the last known moment   what this boot reads before a server speaks. Written
 *                           every half minute, so a reset costs that much of the
 *                           hour rather than everything since the last correction.
 *
 *   the uptime since the    how stale the hour is. Time spent powered off cannot
 *   last correction         be measured and does not need to be: nothing drifts
 *                           while the board is off, so a correction is owed
 *                           against the time the oscillator actually ran.
 *
 * What the second number cannot cover is the hour itself: the moment written
 * down is the moment of the write, so every boot starts that much behind, by
 * however long the board was off. That gap is why a boot asks a server even when
 * the inherited hour reads plausibly - the stored value is a placeholder until
 * one does.
 *
 * Keeping them apart is what stops the clock walking backwards: the moment only
 * ever moves forward with the board's own uptime, and the correction counter
 * never touches it. */

/* This boot's hour, inherited from the last one. False when nothing usable was
 * stored, which is the one case that has to wait for a server. */
bool knot_clock_boot(void);

/* Seconds the oscillator has run since the last server correction, across
 * resets. This is the drift that has actually accumulated. */
uint32_t knot_clock_ran_s(void);

/* Write down where the hour is now and how long the oscillator has run, so the
 * next boot continues from here instead of from the last correction. */
void knot_clock_persist(void);

/* A server has answered: the moment is right and the drift is zero again. */
void knot_clock_keep(void);

#endif
