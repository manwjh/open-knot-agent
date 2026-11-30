#include "knot/canvasapp.h"

#include "asr/asr.h"
#include "canvas/board.h"
#include "knot/app.h"
#include "knot/audio.h"
#include "knot/board_config.h"
#include "knot/config.h"
#include "knot/log.h"
#include "knot/meeting.h"
#include "knot/translate.h"
#include "voice/ear.h"

#include <string.h>

#ifndef KNOT_EXT_RAM_BSS
#define KNOT_EXT_RAM_BSS
#endif

/* The whole of the model's context. The scene is the memory: a later sentence
 * reads what is drawn with `screen stat`, so the prompt carries only who the
 * whiteboard is and how it works; the drawing language lives in the `screen`
 * tool's schema, the one place it is written. No SOUL, no agent roster, no
 * skills, no memory seeds and no clue list - those describe the board's
 * conversation, and this is the whiteboard's. */
static const char PROMPT[] =
    "You are the whiteboard. Draw with one tool, `screen`, and the picture is "
    "your whole memory: before editing, read what is drawn with "
    "screen {\"op\":\"stat\"}. The drawing language is in the tool's schema. "
    "Think in strokes, not only circles and boxes: path/to/bend/close outline "
    "any shape (a cat, a house, a face), curve plots a function, chart plots "
    "data, text labels it. Draw what was asked, however complex, rather than "
    "only naming it. "
    "Plan the whole picture first, then draw it in ONE `draw` call: a single "
    "script holds the complete picture - the outline through path/to/bend/close, "
    "then every fill and detail - so it lands in one shot, not stroke by stroke "
    "across calls. Each new shape is a new verb inside that one script; a "
    "shape's id is only known after the script lands, so never edit an id that "
    "script did not create itself. A `bend` is one cubic curve: two controls "
    "then the end, three points in all. "
    "The board starts with black paper; a verb that names no colour picks ink "
    "that contrasts the paper on its own. Change the paper with `paper` only "
    "when the user asks for a different background. "
    "Your reply is the answer, not part of the picture: write words into the "
    "board (text, title, label) only when the user asks for those words. "
    "After a successful draw, answer the user briefly in their language.";

static struct {
    bool on;
    bool voice;   /* a turn has opened on this page: follow-up voice may ask */
} g KNOT_EXT_RAM_BSS;

bool knot_canvas_on(void)
{
    return g.on;
}

bool knot_canvas_wants_voice(void)
{
    return g.on && g.voice;
}

void knot_canvas_voice_engage(void)
{
    if (!g.on || g.voice)
        return;

    g.voice = true;
    knot_log(KNOT_LOG_INFO, "canvas: engaged; the microphone may open turns");
}

void knot_canvas_voice_disengage(void)
{
    if (!g.on || !g.voice)
        return;

    g.voice = false;
    /* One instruction is spent. The loop no longer re-arms the recorder on
     * every idle step, so the microphone the chat key closed stays closed, and
     * the next spoken instruction wants the A key again. */
    knot_log(KNOT_LOG_INFO, "canvas: disengaged; press A to speak again");
}

const char *knot_canvas_prompt(void)
{
    return PROMPT;
}

void knot_canvas_start(void)
{
    g.on = true;
    g.voice = false;

    /* A cold page has no handover and no open turn, so the room's noise is not
     * a drawing. The microphone is opened by the loop only once the page is
     * engaged - by a turn or the A key (see knot_canvas_voice_engage). */
    knot_log(KNOT_LOG_INFO, "canvas: on");
}

/* What the agent needs to know about the scene when the page is left: the one
 * line summary - how many shapes, the paper, whether it is shown - and not the
 * per-shape vertices. `knot_canvas_board_summary` answers exactly that, so the
 * handback does not cut a full `stat` on a separator it would have to guess. */
static void handback_scene(void)
{
    char summary[KNOT_RESULT_MAX];

    if (!knot_canvas_board_drawn())
        return;

    knot_canvas_board_summary(0, summary, sizeof summary);

    knot_app_handback_set(summary, strlen(summary));
    knot_log(KNOT_LOG_INFO, "canvas: handing back: %s", summary);
}

void knot_canvas_stop(void)
{
    g.on = false;
    g.voice = false;

    /* This runs on the loop, which owns the session; only the key path has to
     * defer. The picture outlives the page, so nothing here clears the scene;
     * the summary of it is handed back to the agent, whose next prompt reads
     * what was drawn without ever having kept the canvas's own memory. */
    handback_scene();

    /* Leaving the page gives the microphone back unless a meeting, a
     * translation or the cable's ear still wants it. */
    knot_asr_interrupt();

    if (!knot_meeting_on() && !knot_translate_listening() && !knot_ear_wants_mic())
        (void)knot_rec_enable(false);
    knot_log(KNOT_LOG_INFO, "canvas: off");
}
