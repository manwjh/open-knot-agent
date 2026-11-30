#ifndef KNOT_VOICE_OWNER_H
#define KNOT_VOICE_OWNER_H

#include <stdbool.h>

/* The one app consuming a single voice input, and its policy.
 *
 * The session - open the ear, collect the words, end the input - is the core's
 * and never changes. The owner is the per-app decision that does change: whether
 * VAD silence ends the input, and where the committed words go. An app sets the
 * owner when it opens the ear and clears it when the input is over, so the one
 * confirm path (`maybe_ask` in intake.c) can serve every single-voice app
 * without knowing which one it is. */

typedef struct knot_voice_owner {
    const char *name;            /* "turn" or "translate", for logs and status */
    bool auto_end;               /* VAD silence ends the input after held speech */
    bool (*commit)(bool confirmed);   /* the sink: commit its own words, then close */
} knot_voice_owner_t;

/* The current owner, or NULL when no single-voice app is listening. A meeting
 * and a cable path ear are not owners - they are routed before the owner and
 * keep their own confirm. */
void knot_voice_owner_set(const knot_voice_owner_t *owner);
const knot_voice_owner_t *knot_voice_owner(void);

#endif
