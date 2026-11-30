#ifndef KNOT_TEXT_H
#define KNOT_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The least common multiple of the three text widths that reach this board -
 * ASCII at one byte, GBK at two, Chinese UTF-8 at three. A buffer, a chunk or a
 * read sized in multiples of this lands on a character edge far more often than
 * an arbitrary count, which is why the sizes here are drawn from it. */
#define TEXT_UNIT 6u

/* The whole characters of `text` that fit in `len`: `len` itself when that byte
 * lands on a character boundary, less when it does not.
 *
 * Cutting text by a byte count is how a buffer fills, but a boundary is not
 * where a byte count lands: the head keeps a lead byte whose tail went to the
 * next piece, and that piece begins with the tail alone. Each half is invalid
 * UTF-8, so a reader that decodes strictly drops both and the text disappears
 * rather than arriving short. Sizing buffers in `TEXT_UNIT` makes the cut miss
 * most of the time; this makes it safe when it misses. */
size_t knot_text_whole(const char *text, size_t len);

/* Every byte is part of a well-formed UTF-8 character, none truncated at `len`. */
bool knot_text_valid_utf8(const char *text, size_t len);

/* How many bytes `text` becomes inside a JSON string: the same mapping the
 * assembler uses, counted without writing. A budget that is a promise about the
 * bytes on the wire cannot be kept by charging the bytes before escaping -
 * a quotation mark is two bytes there and one here - and a caller that only
 * wants the length should not have to build the string to learn it. */
size_t knot_escape_len(const char *text, size_t len);

/* Where the prose in `text` ends: the offset of the first tool-call envelope, or
 * `len` when there is none.
 *
 * A model that believes it may call tools writes the call into the text itself -
 * the name of the call in angle brackets, the arguments around it - and no wire
 * field says otherwise. Text that reaches a person or a band has to be what the
 * model said, not the call it decided to make, and a call this board never sent
 * is worse than a shorter answer: it is read back on every later prompt as if the
 * board had done something. */
size_t knot_text_prose(const char *text, size_t len);

/* ---- the spoken part of an answer ----
 *
 * A model answers in one body and marks which part is said aloud:
 *
 *     answer  ::=  [detail] "<say>" say "</say>" [detail]
 *
 * One tag pair, no nesting, no attributes. An unclosed `<say>` runs to the
 * end. No tag means the whole answer is spoken - the behaviour a board had
 * before the tag existed, so a model that forgets the tag degrades to
 * "everything is said", never to "nothing is said". */

#define KNOT_SAY_OPEN    "<say>"
#define KNOT_SAY_CLOSE   "</say>"
#define KNOT_SAY_OPEN_N  5u
#define KNOT_SAY_CLOSE_N 6u

/* The two readers of an answer decide what a tag means to them: the speaker
 * keeps the say and drops the detail, and the panel - which shows both - keeps
 * the words and paints the run the say marks. */
#define KNOT_SAY_DISPLAY 0u   /* the panel: keep say + detail, one newline between */
#define KNOT_SAY_SPEAK   1u   /* the speaker: keep the say, drop the detail */

/* Where the spoken part is: `*start` and `*slen` bound the say text inside
 * `text`. No tag: the whole text. `<say>` with no close: to the end. A close
 * with no open: from the start to the close. */
void knot_text_say_span(const char *text, size_t len, size_t *start,
                        size_t *slen);

/* Strip the tags from a whole answer in place, standing one newline where the
 * say ends and the detail begins (none when there is no detail). Returns the
 * new length, which is never more than `len`; `text` is NUL-terminated.
 *
 * `knot_text_say_strip_marked` is the same strip and also reports where the
 * spoken run landed in the result: `*at` and `*slen` bound it, and both are 0
 * when the answer carried no `<say>` tag. The panel is the reader that wants
 * both facts at once - the words the cable reads, and the run inside them the
 * speaker reads - and it cannot recover the second from the tag, because the
 * strip is what removed it. */
size_t knot_text_say_strip(char *text, size_t len);
size_t knot_text_say_strip_marked(char *text, size_t len, size_t *at,
                                  size_t *slen);

/* A streaming filter for the same strip, for a reader that shows or speaks the
 * answer as it arrives and cannot see the whole of it. `feed` writes at most
 * `len + 1` bytes to `out` and returns how many; `finish` flushes what a tag
 * held back at the end. */
typedef struct knot_text_say_filter_s {
    uint8_t state;         /* 0 before <say>, 1 in say, 2 after </say> */
    uint8_t mode;          /* KNOT_SAY_DISPLAY or KNOT_SAY_SPEAK */
    bool say_nonempty;     /* display: the say held a non-blank byte */
    bool emitted_break;    /* display: the newline before the detail went out */
    char pend[KNOT_SAY_CLOSE_N];   /* a tag split across feeds */
    uint8_t pend_n;
} knot_text_say_filter_t;

void knot_text_say_filter_init(knot_text_say_filter_t *f, uint8_t mode);
size_t knot_text_say_filter_feed(knot_text_say_filter_t *f, const char *in,
                                 size_t len, char *out);
size_t knot_text_say_filter_finish(knot_text_say_filter_t *f, char *out);

#endif
