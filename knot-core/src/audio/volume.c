#include "knot/audio.h"

#include <stdio.h>

/* The one volume both directions name. The recorder writes takes under it and
 * the player reads files under it; a synthesis copy and a transcription do too.
 * Two roots that could disagree were two answers to "where is the card". */

#define VOICE_ROOT_MAX 96u

static char g_root[VOICE_ROOT_MAX];

void knot_voice_set_root(const char *root)
{
    if (root && root[0])
        snprintf(g_root, sizeof g_root, "%s", root);
    else
        g_root[0] = '\0';
}

const char *knot_voice_root(void)
{
    return g_root[0] ? g_root : NULL;
}
