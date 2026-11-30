#include "owner.h"

static const knot_voice_owner_t *g_owner;

void knot_voice_owner_set(const knot_voice_owner_t *owner)
{
    g_owner = owner;
}

const knot_voice_owner_t *knot_voice_owner(void)
{
    return g_owner;
}
