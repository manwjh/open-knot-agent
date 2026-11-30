#ifndef KNOT_VOICETOOL_H
#define KNOT_VOICETOOL_H

#include "knot/op.h"
#include "knot/tool.h"

#include <stddef.h>

/* The voice path as one tool, because it is one directory and one subject: the
 * `rec` half is the microphone, the `play` half is the speaker.
 *
 * `status` reads both directions in one answer. `config` and `calibrate` tune
 * the microphone; they do not decide whether it is open. The microphone opens
 * because `hear`, the chat key or a meeting named where the words go. `play`,
 * `tone` and `stop` are the speaker's. `say` is the speaker's too, but its
 * words come from the call rather than from the answer: it is how a turn reads
 * a document out or repeats something it was told. `asr` is the microphone's
 * without a person present, a card file turned into text, and it is refused
 * while a turn owns the core because the words have to arrive as a question of
 * their own.
 *
 * The row is gated on the two capabilities together where the core states its
 * rows, so a board with either device offers the row and one with neither offers
 * nothing at all. */
#define KNOT_VOICE_TOOL_NAME    "voice"
#define KNOT_VOICE_TOOL_SUMMARY \
    "Hear and speak. say puts text on the speaker; volume sets the speaker level."

#define KNOT_VOICE_TOOL_SCHEMA \
    "{\"type\":\"object\",\"properties\":{" \
    "\"op\":{\"type\":\"string\"," \
    "\"enum\":[\"status\",\"config\",\"calibrate\",\"hear\"," \
    "\"speak\",\"say\",\"play\",\"tone\",\"ring\",\"volume\",\"asr\"," \
    "\"translate\",\"meeting_on\",\"meeting_off\",\"meeting\",\"stop\"]}," \
    "\"text\":{\"type\":\"string\",\"description\":\"say, ring or translate: " \
    "the words (ring says them after the tune)\"}," \
    "\"name\":{\"type\":\"string\",\"description\":\"ring: alarm, remind, " \
    "notify, warn or call\"}," \
    "\"to\":{\"type\":\"string\",\"description\":\"hear: turn/keep/path; " \
    "speak: on/off; translate: language (English default)\"}," \
    "\"path\":{\"type\":\"string\",\"description\":\"hear to=path: where lines " \
    "go; play or asr: a card file, or a name in /voice/play\"}," \
    "\"hz\":{\"type\":\"integer\",\"description\":\"tone: hertz, 100..4000\"}," \
    "\"ms\":{\"type\":\"integer\",\"description\":\"tone: ms, 100..10000\"}," \
    "\"volume\":{\"type\":\"integer\",\"description\":\"speaker level 0..100\"}," \
    "\"thr0\":{\"type\":\"integer\",\"description\":\"config: dBFS a take ends " \
    "under\"}," \
    "\"thr1\":{\"type\":\"integer\",\"description\":\"config: dBFS a take starts " \
    "over\"}," \
    "\"t0\":{\"type\":\"integer\",\"description\":\"config: ms under thr0 that end " \
    "a take\"}," \
    "\"t1\":{\"type\":\"integer\",\"description\":\"config: ms over thr1 that " \
    "start one\"}}," \
    "\"required\":[\"op\"]}"

/* Room for one answer, terminator included; the core's per-call cap is larger.
 * The status line carries both directions plus the speech switch, so it is
 * wider than the answer a call used to need. */
#define KNOT_VOICETOOL_TEXT_MAX 512u

knot_tool_rc_t knot_voice_start(const knot_args_t *args, void *ctx);

/* The step that carries a transcription the model asked for. The row gains a
 * poll for this one op: every other verb answers within the call, and `asr`
 * cannot, because the service is slower than a step. */
knot_tool_rc_t knot_voicetool_poll(void *ctx);

/* The verbs this tool answers, for `op_test`: every row marked `model` has to be
 * in the schema's enum, and every name in the enum has to be a row. */
const knot_op_t *knot_voicetool_ops(size_t *count);

#endif
