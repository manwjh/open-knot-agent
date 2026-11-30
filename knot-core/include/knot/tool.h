#ifndef KNOT_TOOL_H
#define KNOT_TOOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    KNOT_TOOL_DONE,
    KNOT_TOOL_RUNNING,
    KNOT_TOOL_FAILED
} knot_tool_rc_t;

/* The arguments object the model sent, verbatim. */
typedef struct {
    const char *json;
    size_t len;
} knot_args_t;

typedef knot_tool_rc_t (*knot_tool_start_t)(const knot_args_t *args, void *ctx);
typedef knot_tool_rc_t (*knot_tool_poll_t)(void *ctx);

enum {
    KNOT_CAP_NET  = 1u << 0,
    KNOT_CAP_CARD = 1u << 1,
    /* A panel this build can draw on. Nothing the core measures can see it: the
     * view is opened before `knot_init` runs, and only the app knows whether a
     * screen answered. */
    KNOT_CAP_PANEL = 1u << 2,
    /* A microphone the port opened. It is the one row whose readings do not
     * need the card, so the card is refused per call rather than by the gate. */
    KNOT_CAP_MIC = 1u << 3,
    /* A speaker the port opened. Separate from the microphone because the two
     * are separate devices on this board: a build that can hear and not speak,
     * or speak and not hear, offers what it has. */
    KNOT_CAP_SPEAKER = 1u << 4,
    /* A camera this build carries (`KNOT_CAMERA`). Noted by the core at init
     * from the port's `present`, so a board that turned the option off never
     * offers a row it could only refuse. */
    KNOT_CAP_CAMERA = 1u << 5
};

/* One row per tool, `static const` where it is written - the app's table or the
 * core's: the registry keeps the pointer, not a copy, and reads it on every
 * request thousands of turns after registration. `caps` names the devices that
 * make a row worth offering, and a row is offered when the board has at least one
 * of them; zero means the row needs no device. It is a promise rather than a
 * hint - a row whose capabilities are absent entirely is neither offered nor
 * findable, and what a partial board cannot serve it refuses per call.
 *
 * `start` returns at once and `poll` carries the wait, because no step may
 * block. */
typedef struct {
    const char *name;
    const char *summary;
    const char *schema;
    uint8_t caps;
    knot_tool_start_t start;
    knot_tool_poll_t poll;   /* NULL when the tool is synchronous */
} knot_tool_t;

/* The rows this app wrote, rendered in the order given. */
void knot_tools_register(const knot_tool_t *tools, size_t count);

/* The table is wider than one request can offer: only the core rows and the
 * ones this turn has pinned are rendered, and `tool` lists the rest. Answered
 * from the registry's byte count, not from a render. */
bool knot_tools_selecting(void);

/* Start a turn with no pins; pin a row the turn used or asked for, so the next
 * round carries it. The generation changes whenever the offered set does, which
 * is how a renderer knows its cached table is history. */
void knot_tools_select_reset(void);

/* A row the model asked for by name: carried next round even when the table is
 * wider than a request, including a shared row the offer had to drop. */
void knot_tools_select_pin(const char *name);

/* A row the turn used: only the app's own rows are pinned, because a shared row
 * is offered already and pinning it would fill the slots with the vocabulary. */
void knot_tools_select_pin_tail(const char *name);

uint16_t knot_tools_select_generation(void);

/* One offered row's schema, copied as the JSON text the table carries. 0 when
 * the row is not offered or the schema does not fit `cap`. */
size_t knot_tools_schema(const char *name, char *out, size_t cap);

/* The whole table, selection ignored: what `prompt/tools.md` carries for a
 * person to read. A request never uses this one. */
size_t knot_tools_render_full(char *out, size_t cap);

/* The rows the core provides - `tool`, `fs`, `voice`, `skill`, `look`,
 * `contacts`, `agentmail` and `knot` - appended after the app's own. Each is stated
 * with the capability it needs, so a build without a microphone or a camera
 * never offers the row that would only refuse: a board's table names what is
 * its own, and this call is what says the shared rows are in play at all. */
void knot_tools_register_shared(void);

/* The rows a sub-app owns for its own page (`screen` on the canvas), appended
 * last. The agent never offers these - the app's own turn renders them by name -
 * but the executor still finds them, so the app's model can call what its page
 * offered. */
void knot_tools_register_app(const knot_tool_t *tools, size_t count);

/* Capabilities this build observes; the registry renders only what they allow. */
uint8_t knot_caps_observed(void);

/* Add a capability the port found before `knot_init` ran. `knot_init` adds what
 * was noted to what it measures, so a fact known earlier is not lost. */
void knot_caps_note(uint8_t cap);

/* Write one formatted answer into a tool's own buffer and report `rc`. `used`
 * counts the bytes in the buffer, not the bytes the format wanted, so a call
 * whose answer was cut says so in the same field every other tool uses. */
knot_tool_rc_t knot_reply(char *out, size_t cap, size_t *used,
                          knot_tool_rc_t rc, const char *fmt, ...);

/* A tool calling this streams its output into the current sink. */
void knot_tool_emit(const char *bytes, size_t len);

/* One tool in flight outside a turn. A turn excludes the others by holding the
 * core, but two callers that both run between turns - a `call` from the cable and
 * a row of the schedule - have nothing between them but this flag: the sink is
 * one writer and every tool keeps its progress in its own statics, so two tools
 * at once is a state neither of them can survive.
 *
 * Claim answers false when the flag is already held, and release is the only way
 * to clear it; a caller that leaves without releasing has stopped every later
 * call. */
bool knot_tools_claim(void);
void knot_tools_release(void);

/* The arguments as they may be published: every value whose key names a
 * credential is replaced with `***`, the same way a `set llm.key` is never
 * echoed. A tool's arguments cross the cable twice — in the debug log line and
 * in whatever record a run keeps — so the redaction happens once, here, for
 * every tool, rather than in each tool that happens to take a token.
 *
 * The names are a policy, not a guess: `token`, `key`, `pass`, `passwd`,
 * `password`, `secret`, `auth`, `credential`, `authorization`, `api_key`,
 * `apikey`, `access_token` and `refresh_token`, compared without case and
 * matched whole (`key` redacts, `keyboard` does not). A tool that invents
 * another one adds it to that list, which is the single place to look when
 * asking what this board will and will not say out loud.
 *
 * Returns bytes written, truncated at cap; the text stays a valid object when a
 * value was replaced. */
size_t knot_tools_redact(const char *json, size_t len, char *out, size_t cap);

/* How many rows the last render managed to offer. A table that has grown past its
 * buffer is a capability the board quietly lost, so the count is readable from
 * outside the render rather than only inside it. */
unsigned knot_tools_offered(void);

/* Where that output goes, and what frame carries it. `turn` NULL makes it a
 * console call: the words leave as `tool` rows rather than `delta` on a turn,
 * because no turn is open and nothing is being asked of the model. The loop
 * points this at the call it is on before every start and poll; the console
 * points it at its own buffer. */
void knot_tools_sink(char *result, size_t cap, uint16_t *len, bool *truncated,
                     const char *turn);

#endif
