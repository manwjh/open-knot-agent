#include "knot_internal.h"

#include "tools/contactstool.h"
#include "tools/agentmailtool.h"
#include "tools/metatool.h"
#include "tools/fstool.h"
#include "tools/skilltool.h"
#include "tools/stationtool.h"
#include "tools/remindtool.h"
#include "knot/vision.h"

/* The speech path is a build choice, not an observed capability: a board may have
 * the microphone and the speaker and still not have room for the modules that
 * carry a take to a service. The build says so here, and the host build - which
 * always carries the real modules - leaves it at one. */
#ifndef KNOT_SPEECH
#define KNOT_SPEECH 1
#endif

#if KNOT_SPEECH
#include "tools/voicetool.h"
#endif

/* The rows every board offers, in the order they are rendered. A board writes
 * the rows that are its own and registers them first; this table is what the
 * core answers with, so the shared schema and gating are not copied into every
 * board project.
 *
 * Each row states the capability it cannot work without, and the registry
 * renders only what this build observed: a board that cannot hear never offers
 * `voice`, and neither needs a line of branching here. */
static const knot_tool_t ROWS[] = {
    {
        /* The way back to a row that did not fit. It is first because it must
         * survive a table that is already full of the vocabulary: a request that
         * offers it alone is still a request a model can act from. */
        .name = KNOT_META_TOOL_NAME,
        .summary = KNOT_META_TOOL_SUMMARY,
        .schema = KNOT_META_TOOL_SCHEMA,
        .caps = 0,
        .start = knot_meta_start,
    },
    {
        /* The board's own flash, which is where the journal, the prompt and the
         * skills live. No gate: a board that is running has that volume, and the
         * paths that belong to the card refuse per call with the reason. */
        .name = KNOT_FS_TOOL_NAME,
        .summary = KNOT_FS_TOOL_SUMMARY,
        .schema = KNOT_FS_TOOL_SCHEMA,
        .caps = 0,
        .start = knot_fs_start,
    },
#if KNOT_SPEECH
    {
        /* Either device is enough to be worth a row: a board that can only hear
         * is offered the microphone's ops, one that can only speak the speaker's,
         * and a board with neither says nothing about a voice path it does not
         * have.
         *
         * A build with the speech path off has no row at all: the devices may be
         * there, and nothing above them would carry a take or an answer. */
        .name = KNOT_VOICE_TOOL_NAME,
        .summary = KNOT_VOICE_TOOL_SUMMARY,
        .schema = KNOT_VOICE_TOOL_SCHEMA,
        .caps = KNOT_CAP_MIC | KNOT_CAP_SPEAKER,
        .start = knot_voice_start,
        .poll = knot_voicetool_poll,
    },
#endif
    {
        /* A reminder is a row of the beat's own schedule in a shape a person
         * thinks in. It needs no device of its own: the hour is the board's
         * clock, the volume is its own, and the voice that speaks it is a row
         * the beat already knows how to run. A board with no clock refuses the
         * call, the same way a schedule with no hour does not fire. */
        .name = KNOT_REMIND_TOOL_NAME,
        .summary = KNOT_REMIND_TOOL_SUMMARY,
        .schema = KNOT_REMIND_TOOL_SCHEMA,
        .caps = 0,
        .start = knot_remind_start,
    },
    {
        /* A skill is a directory on the board's own flash, so the roster is there
         * whether the card is or not. */
        .name = KNOT_SKILL_TOOL_NAME,
        .summary = KNOT_SKILL_TOOL_SUMMARY,
        .schema = KNOT_SKILL_TOOL_SCHEMA,
        .caps = 0,
        .start = knot_skill_start,
    },
    {
        /* The camera. One row, one still frame: the picture is written to the
         * volume and described by a vision model, and the description is what
         * the main model reads. A build without the option never observes the
         * capability, so this row is not offered and its buffers are not
         * linked. */
        .name = KNOT_VISION_TOOL_NAME,
        .summary = KNOT_VISION_TOOL_SUMMARY,
        .schema = KNOT_VISION_TOOL_SCHEMA,
        .caps = KNOT_CAP_CAMERA,
        .start = knot_vision_start,
        .poll = knot_vision_look_poll,
    },
    {
        /* The board's address book, on the card. Who is who is knowledge the
         * board keeps as data rather than a skill: the name and the address are
         * facts, and the type decides how mail to them is written. A board with
         * no card has no list. */
        .name = KNOT_CONTACT_TOOL_NAME,
        .summary = KNOT_CONTACT_TOOL_SUMMARY,
        .schema = KNOT_CONTACT_TOOL_SCHEMA,
        .caps = KNOT_CAP_CARD,
        .start = knot_contact_start,
    },
    {
        /* The wire and nothing else. The account travels in the call for the
         * same reason a station's token does, and the transport is what the row
         * cannot do without: a build with no network has no mail. */
        .name = KNOT_AGENTMAIL_TOOL_NAME,
        .summary = KNOT_AGENTMAIL_TOOL_SUMMARY,
        .schema = KNOT_AGENTMAIL_TOOL_SCHEMA,
        .caps = KNOT_CAP_NET,
        .start = knot_agentmailtool_start,
        .poll = knot_agentmailtool_poll,
    },
    {
        /* No capability gate and no account of its own: the call carries the
         * site, so the row is the same on a board that joined nothing and on one
         * that joined three, and a call that omits them is answered in words. */
        .name = KNOT_STATION_TOOL_NAME,
        .summary = KNOT_STATION_TOOL_SUMMARY,
        .schema = KNOT_STATION_TOOL_SCHEMA,
        .caps = 0,
        .start = knot_station_start,
        .poll = knot_station_poll,
    },
};

const knot_tool_t *knot_rows_shared(size_t *count)
{
    if (count)
        *count = sizeof ROWS / sizeof ROWS[0];
    return ROWS;
}
