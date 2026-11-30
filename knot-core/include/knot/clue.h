#ifndef KNOT_CLUE_H
#define KNOT_CLUE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A line the agent can see, naming a file the card holds.
 *
 * A meeting and a translation are not turns. Their words stay on the card, and
 * this list is how the next prompt knows they happened: one line, the time,
 * how many lines, and the path a later turn reads with the file tool. The list
 * itself is `voice/events.txt`, newest at the end. */

/* Append one line. `extra` is a short qualifier such as "into English", or
 * empty. The path is what the line tells the agent to read. False when the
 * card did not take it. */
bool knot_clue_add(const char *kind, const char *path, int lines,
                   const char *extra);

/* The same line, with a better `extra`, in the place the old one held. A
 * meeting is named when it closes and gets its gist when the summary arrives;
 * rewriting the line is what keeps one meeting one clue. A line that is no
 * longer in the tail is appended rather than lost. */
bool knot_clue_update(const char *kind, const char *path, int lines,
                      const char *extra);

/* The newest lines, separated by newlines, into `out`. 0 when the card has
 * none. The bytes are plain text; a prompt escapes them as it sends them. */
size_t knot_clue_recent(char *out, size_t cap);

/* The list's version: bumped when a line is appended. A reader that cached the
 * tail compares this instead of reading the card to find out. A card that
 * appears or disappears is a change too, which is why the key also keeps
 * `knot_sd_ready()`. */
uint16_t knot_clue_generation(void);

#endif
