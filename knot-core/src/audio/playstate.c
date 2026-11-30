#include "knot/audio.h"

#include "knot/rtos.h"

/* The one place the player task and its readers meet, and the mirror of
 * `micstate.c`: a separate block, a separate lock hold, so the two directions
 * never wait on each other's copy. Recording while speaking is the ordinary
 * case here, not a mode the code switches into. */
static struct {
    bool present;
    knot_play_view_t view;
} g;

bool knot_play_view(knot_play_view_t *out)
{
    bool present;

    if (!out)
        return false;

    knot_lock();
    present = g.present;
    if (present)
        *out = g.view;
    knot_unlock();

    return present;
}

void knot_play_publish(const knot_play_view_t *v)
{
    if (!v)
        return;

    knot_lock();
    g.view = *v;
    g.present = true;
    knot_unlock();
}

bool knot_speaking(void)
{
    knot_play_view_t play;

    return knot_play_view(&play) && play.state == KNOT_PLAY_PLAYING;
}

knot_voice_dir_t knot_voice_dir(void)
{
    /* Half duplex: the sounding answer wins, so a board still speaking is not
     * "listening" even though the microphone stays warm under it. */
    if (knot_speaking())
        return KNOT_VOICE_SPEAKING;
    if (knot_listening())
        return KNOT_VOICE_LISTENING;
    return KNOT_VOICE_IDLE;
}
