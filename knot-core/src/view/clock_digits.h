#ifndef KNOT_CLOCK_DIGITS_H
#define KNOT_CLOCK_DIGITS_H

#include <stdint.h>

/* The clock's large numerals: 0-9, colon and hyphen, 24x34 pixels, one bit per
 * pixel with the leftmost pixel in the high bit. The strokes are drawn for this
 * face, not taken from a font: the terminal's glyphs are a text ladder, and the
 * old seven-segment digits were a stopwatch rather than a watch. */
#define KNOT_CLOCK_DIGIT_W 24
#define KNOT_CLOCK_DIGIT_H 34
#define KNOT_CLOCK_DIGIT_BYTES 3
#define KNOT_CLOCK_GLYPHS 12

extern const uint8_t
    knot_clock_digits[KNOT_CLOCK_GLYPHS][KNOT_CLOCK_DIGIT_H][KNOT_CLOCK_DIGIT_BYTES];

#endif
