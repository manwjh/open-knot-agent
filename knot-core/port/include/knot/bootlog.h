#ifndef KNOT_BOOTLOG_H
#define KNOT_BOOTLOG_H

#include <stddef.h>

/* The boot's account, kept on the volume.
 *
 * The panel shows the last rows and the next reset takes them; the cable shows
 * everything and needs somebody to have been watching. Neither answers "did this
 * board restart twice, or did the log merely scroll" after the fact, so every
 * line is also appended to a file that survives a power cut.
 *
 * The card is slow and can be absent, so the file is not on the logging path:
 * lines are copied into a ring by whichever task logs them, and the loop writes
 * the ring out at its own pace. When boot logs cannot be opened the ring still
 * ring and loses it, which costs nothing that was not already lost. */

/* Opens the file and flushes what was collected before the volume was up. Called
 * once, after the volumes are mounted. */
void knot_bootlog_open(void);

/* The sink itself: `knot_log_record(knot_bootlog_feed)`. */
void knot_bootlog_feed(int level, const char *text, size_t len);

/* Called from the board's poll, once per step: rate-limited, and a no-op until a
 * card is open. */
void knot_bootlog_poll(void);

/* The page's copy of the boot: this boot's reset header, then the end of the
 * boot before it. Copied once when the file is opened, before the writer owns
 * it, so a reader never opens a file the loop is writing. The pointer is the
 * platform's buffer and lasts for the boot; *len is 0 when the volume did not
 * answer. */
size_t knot_bootlog_tail(const char **out);

#endif
