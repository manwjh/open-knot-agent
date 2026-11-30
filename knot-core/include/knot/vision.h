#ifndef KNOT_VISION_H
#define KNOT_VISION_H

#include <stdbool.h>
#include <stddef.h>

#include "knot/tool.h"

/* The eye, as one module: take a picture and read it. There is no "camera"
 * module and no "recognition" module - a picture is taken so it can be read,
 * and the two are one seam from the shutter to the words.
 *
 * Two faces, one shutter. The `look` tool is what the model calls: one shutter,
 * one vision request, the classification as the tool's answer. The photo key is
 * the board's own: a double press takes one picture and shows it in the
 * conversation, and that is all - no turn, no classification. The picture waits
 * on the card until the person asks the next question, and that question opens
 * a turn whose image is the photograph; only a turn the agent answered files
 * the picture in the card's index and the journal, so a photograph that was
 * never used is never a fact.
 * Both faces call the one shutter, so the button and the tool write a JPEG to
 * the TF card under `photos/` the same way.
 *
 * A picture the agent used is a fact remembered: when its turn answers, the
 * picture's description is filed in the card's index and in the journal as a
 * turn of its own (`knot_vision_photo_remember`), so a later `recall` finds
 * "what the board saw" apart from what the conversation said, and the path in
 * that turn hands the original back to `look photo=...`.
 *
 * The picture itself is one JPEG on the card, streamed into the request a
 * slice at a time and base64-encoded on the way out; neither the file nor its
 * encoded form is ever held whole, which is what makes a frame larger than the
 * remaining heap possible. The answer comes back as text, so the model that
 * called reads a description rather than an image - the board never carries a
 * picture into a prompt, and a text-only model is still served.
 *
 * A build without `KNOT_CAMERA` compiles `none.c` in place of this file: the
 * row is still written once, but its capability is never observed and the
 * registry never offers it. */

/* ---- the look tool -------------------------------------------------------- */

#define KNOT_VISION_TOOL_NAME "look"

/* The row's words are paid for on every request, so they are one sentence each:
 * what it does, and when a call is worth a round trip. */
#define KNOT_VISION_TOOL_SUMMARY \
    "Take one photo with the camera, keep it on the TF card, and have a vision " \
    "model classify it. Use when the answer depends on something visible."

/* `photo` names a file the card already holds, which is how a later turn looks
 * at the photograph again without waking the sensor. A bare `look` takes one:
 * capture to the card, insert, then classify. */
#define KNOT_VISION_TOOL_SCHEMA \
    "{\"type\":\"object\",\"properties\":{" \
    "\"photo\":{\"type\":\"string\",\"description\":\"a photograph already " \
    "on the card (photos/...), instead of taking a new one\"}}}"

/* One call, two stages: the shutter and the classification open in `start`, and
 * `poll` drives the request to its end - the loop does not block on either. */
knot_tool_rc_t knot_vision_start(const knot_args_t *args, void *ctx);
knot_tool_rc_t knot_vision_look_poll(void *ctx);
knot_tool_rc_t knot_vision_poll(void *ctx);

/* Describe a JPEG that is already on the volume (`vision/inbox.jpg`, written by
 * a page). No shutter: the camera is not opened. `question` NULL asks for a
 * description. The request is the same shape `look` sends, and `knot_vision_poll`
 * drives it. Unlike a tool call, this does not emit a `tool` row — the caller
 * reads `knot_vision_text` when the poll says it is done. */
knot_tool_rc_t knot_vision_open(const char *path, const char *question);
const char *knot_vision_text(void);

/* Drop a description this module started for a page, after the loop has
 * cancelled the socket. A `look` that is already on the wire is left alone. */
void knot_vision_abandon(void);

/* ---- the photo key and the card's photographs ----------------------------- */

/* The photo key: one press of A twice, one picture, and the picture becomes a
 * row of the conversation - and nothing else. The board takes the JPEG, shows
 * it, and offers the person the quick actions in `knot_vision_options` (a
 * numbered menu); it opens no turn and spends no vision request yet. The
 * picture waits for the next question the person asks - a bare option number,
 * or their own words - which is the turn whose image it becomes.
 *
 * The shutter belongs to the terminal's key layer but the work does not: the
 * paint task cannot block for a sensor, and a turn is the loop's. So the key
 * records an ask here, the loop serves it between turns, and the terminal is
 * told when there is a picture to draw. Nothing in this module is the model's;
 * it is the board's own way of putting something in front of the agent.
 *
 * Every photograph lives on the TF card, under `photos/`, because a card is the
 * one medium a person can take out and read on a PC. The JPEG is what the
 * vision model reads; the terminal draws a thumbnail from the frame the sensor
 * already has in RAM, so the conversation costs no decode.
 *
 * A card that is not there is the answer, not a fallback: a picture taken into
 * internal flash would be a photograph the board cannot hand over, and the
 * person is told to put the card in. */

#define KNOT_VISION_PHOTO_DIR   "photos"
#define KNOT_VISION_PHOTO_INDEX "photos/index.jsonl"

/* What the `look` tool asks the vision model. The question asks for one small
 * JSON object so the board can classify the frame in a single vision call and
 * file the right thing afterwards: a card's fields, a scene's short description,
 * or nothing for a frame that shows nothing. The board parses it with
 * `knot_vision_photo_classify`; a model that answers in prose anyway is read as
 * a snapshot. */
#define KNOT_VISION_PHOTO_QUESTION \
    "Classify the photo; reply with JSON only: a card or ID "                \
    "{\"type\":\"card\",\"text\":\"name|phone|org\"}, an ordinary scene "     \
    "{\"type\":\"snap\",\"text\":\"one sentence\"}, or an unusable frame "   \
    "{\"type\":\"bad\",\"text\":\"\"}."

/* How many names one search may answer with: a page of the card, not the card. */
#define KNOT_VISION_PHOTO_HITS 5u

/* What one photograph is, decided by a single vision call. */
typedef enum {
    KNOT_VISION_PHOTO_BAD = 0,   /* unclear, blank, or nothing worth keeping */
    KNOT_VISION_PHOTO_SNAP,      /* an ordinary scene: a short description */
    KNOT_VISION_PHOTO_CARD       /* a card or ID: fields were extracted */
} knot_vision_photo_kind_t;

/* One quick action a photograph can take, offered to the person after a
 * capture: `label` is the panel's row ("1) What is this"), `vision` the question
 * the vision model reads the picture with (NULL = the default description), and
 * `ask` the instruction the agent answers once the person chooses it. */
typedef struct knot_vision_option {
    const char *label;
    const char *vision;
    const char *ask;
} knot_vision_option_t;

/* The table of quick actions, and how many it holds. */
const knot_vision_option_t *knot_vision_options(unsigned *count);

/* A bare option number ("1", "2", ...) names one quick action and fills its
 * 1-based `number`. NULL when the words are the person's own, so the caller
 * passes them through unchanged. */
const knot_vision_option_t *knot_vision_option(const char *text, size_t len,
                                               unsigned *number);

/* Record the ask. Called on the paint task, so it copies nothing and blocks on
 * nothing; a second press before the first is served is the same ask. */
void knot_vision_photo_request(void);

/* The question the journal keeps for a photograph: `ask`, then the file. The
 * panel has already shown `ask` alone. `rel` is the card-relative path. Returns
 * the bytes written, or 0 when `rel` is not a photograph or the line does not
 * fit. */
size_t knot_vision_photo_record(const char *ask, const char *rel, char *out,
                                size_t cap);

/* Whether an ask is waiting for the loop. The key layer and a suite read this;
 * the loop is what takes it. */
bool knot_vision_photo_pending(void);

/* The one shutter both faces share: wake the sensor, write one JPEG to the card
 * under `photos/`. It does not file the path: a photograph is a fact only after
 * a turn the agent answered has used it. Returns the card-relative name, or
 * NULL with the refusal on the note row and in `knot_vision_photo_capture_note`.
 * This is the "take, keep" half of the one seam the `look` tool and the photo
 * key both run. */
const char *knot_vision_photo_capture(void);
const char *knot_vision_photo_capture_note(void);

/* Insert the frame `knot_vision_photo_capture` left into the conversation and
 * write the panel's raw RGB565 copy beside the JPEG. The photo key calls this
 * to show the picture; the `look` tool inserts it into the turn that is already
 * open. */
void knot_vision_photo_pin(const char *rel);

/* Serve a recorded ask. The loop calls this once a step; it runs the shared
 * capture, shows the thumbnail, and hands the photograph to the loop as the
 * picture the next question will carry. Refusals are said on the panel's note
 * row and in the log. */
void knot_vision_photo_poll(void);

/* The classified content of a frame is known: add it to the card's index. `rel`
 * is the card-relative path (`photos/....jpg`). Answers 0 when the card holds
 * the line afterwards; a missing card is -1 and is not an error worth a turn. */
int knot_vision_photo_index_add(const char *rel, const char *desc);

/* The visual memory: file one photograph's recognition in the journal as a turn
 * of its own, apart from the turn the conversation wrote. `q` is the photograph's
 * path, `a` is what the board says it is - a card's fields, a scene's sentence,
 * the agent's answer, or "invalid" - tagged with the kind so `recall` finds "what
 * the board saw"; the path in the question is how a later turn hands it back to
 * `look photo=...`. */
void knot_vision_photo_remember(const char *rel, knot_vision_photo_kind_t kind,
                                const char *text);

/* The newest photographs whose description (or path) holds `q`, newest first,
 * as lines a model reads:
 *
 *   photos/1763292312-1.jpg  2026-11-16T20:45:12Z  a desk with a red mug
 *
 * `q` NULL or empty lists the newest ones. Returns the bytes written, 0 when
 * nothing matched, -1 when the card is not there. */
size_t knot_vision_photo_find(const char *q, char *out, size_t cap);

/* Read the vision model's answer and split it into a kind and its prose. `raw`
 * is the model's text - the small JSON object `KNOT_VISION_PHOTO_QUESTION`
 * asked for. `text` receives the extracted fields or the description, cut to
 * `cap`. A model that answered in prose instead of JSON is read as a snapshot,
 * with the prose as its text; an answer that parses to nothing is
 * `KNOT_VISION_PHOTO_BAD`. */
knot_vision_photo_kind_t knot_vision_photo_classify(const char *raw, char *text,
                                                    size_t cap);

#endif
