#ifndef KNOT_KNOT_H
#define KNOT_KNOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/config.h"
#include "knot/loop.h"
#include "knot/memory.h"

typedef struct {
    const char *url;
    const char *auth;
    const char *model;
    uint32_t    prompt_budget;    /* bytes; 0 takes the default */
    uint8_t     max_tool_rounds;  /* 0 takes the default */
} knot_cfg_t;

typedef struct {
    char     result[12];          /* none, ok, error or cancelled */
    char     error_code[16];
    char     error[160];
    uint32_t ended_at;            /* monotonic milliseconds */
    uint32_t total_ms;
    uint32_t first_byte_ms;
    uint32_t prompt_bytes;
    uint8_t  requests;
    uint8_t  rounds;
    uint8_t  tools;
} knot_agent_turn_t;

typedef struct {
    char     state[12];
    char     phase[24];
    char     mode[8];
    char     model[64];
    char     tool[32];
    char     error_code[16];
    char     error[160];
    bool     busy;
    uint32_t elapsed_ms;
    uint32_t retry_in_ms;
    uint32_t prompt_bytes;
    uint8_t  requests;
    uint8_t  rounds;
    uint8_t  tools;
    uint8_t  attempts;
    knot_agent_turn_t last;
    knot_memory_state_t journal;
} knot_agent_status_t;

int  knot_init(const knot_cfg_t *cfg);

/* Advance one state and return. Never blocks. */
void knot_step(void);

/* The boot's own turn: one small request whose answer is the agent's greeting.
 * It is text only and it warms the prefix the first real turn will use. */
bool knot_loop_greet(void);

/* True while the boot's greeting is the question in flight, so the panel does
 * not print the board's own ask as the person's. */
bool knot_loop_greeting(void);

/* The window as the next prompt will see it: turns still standing on their own,
 * and turns a summary has already taken over. A budget that is spent shows as a
 * small first number and a large second. A window cut by the index rather than
 * by the budget would look the same, which is why the index reports when it has
 * to drop a turn nobody summarized. */
size_t knot_window_turns(void);
size_t knot_window_covered(void);

/* The budget the prompt is actually held to, after the range clamp: a reading of
 * the ceiling a setting asked for is not the same as the one in force. */
uint32_t knot_prompt_budget(void);

/* Take a new budget while the board runs. The window reads it every turn, so a
 * value written over the cable governs the next prompt rather than the next
 * boot; a value outside the range is held to the right end, the same way the
 * boot-time config is. */
void knot_set_budget(uint32_t bytes);

/* The same for the tool round cap: `agent.rounds` is read at boot and again on
 * every write, and zero means the default rather than "no tools". */
void knot_set_tool_rounds(uint8_t rounds);

/* Re-read every setting into the running core. The settings page and the cable
 * both call it after a write, so a key typed on a phone governs the next turn
 * rather than the next boot. */
void knot_cfg_reload(void);

/* What the memory holds, joined with what the last prompt carried. The two
 * halves come from different modules - the chain from the memory, `in_view` from
 * the prompt that was assembled - so the board's reading is put together here
 * rather than in either one. */
void knot_memory_seed(knot_seed_state_t *out);

/* The whole loop on one line, for a reading and for a person watching a board:
 * the journal and whether it is refusing records, the turns written, the bands
 * they were folded into, the nodes that name those bands, and what the last
 * lookup paid to walk back over them.
 *
 * A loop read as separate facts is a loop nobody checks: a folder of three
 * hundred bands looks healthy in every line that describes one link, and the
 * link that is broken is the one between the folder and the release. One line,
 * in the order the loop runs. Answers the bytes written, not counting the
 * terminator. */
size_t knot_memory_cycle(char *out, size_t cap);

/* Ask for a session boundary at the end of the turn in flight. Refused when a
 * seal already failed or no question is being answered, because a seal costs a
 * round trip and asking again would spend one to fail the same way. False means
 * the model was told no. */
bool knot_seal_after_turn(void);

knot_state_t knot_state(void);
uint32_t     knot_step_count(void);

/* A turn is in flight, or a question is waiting for the loop to pick it up.
 * `knot_state()` alone reads idle in the gap between a question arriving and
 * the loop assembling it, and that gap is a turn a person is still waiting on.
 * The panel's status word reads this rather than the two fields it is made of,
 * and the app's busy lifecycle asks the same question. */
bool knot_turn_busy(void);

/* The person is owed an answer: a question held, in flight, or waiting out a
 * retry. A fold or a close with no question behind it is the board's own
 * housekeeping and is not owed, so a reader that wants "what the board owes
 * the person" asks this rather than `knot_turn_busy`. */
bool knot_turn_owed(void);

/* How long the turn in flight has been running, in milliseconds; 0 when no turn
 * is open. The panel's activity line reads this so a slow model is a number
 * rather than an empty screen. */
uint32_t knot_turn_elapsed_ms(void);

/* A bounded, read-only snapshot for status pages. The last turn is a person's
 * question, never a fold or a close; all timestamps use the board's monotonic
 * clock, so readers can compare them without a wall-clock fix. */
void knot_agent_status(knot_agent_status_t *out);

/* Minutes east of UTC, by the precedence the board follows: the setting, else
 * the board's own default (+08). The board carries no timezone table and no
 * place lookup, so this is the whole policy. */
int knot_local_offset(void);

/* Whether that offset came from the setting rather than the default. The local
 * hour is shown either way; the flag only marks the default so a reader can
 * say "zone not set" instead of presenting a guess as fact. */
bool knot_local_offset_known(void);

/* `epoch` in ISO 8601, as UTC or shifted by `offset_min` and suffixed with it.
 * Plain integer arithmetic: a board has no timezone table. The prompt, the
 * panel's status bar and a recording's name are all this one function, so the
 * cable, the glass and the card cannot disagree about an hour. */
size_t knot_time_iso(int64_t epoch, bool with_offset, int offset_min, char *out,
                     size_t cap);
/* `epoch` as a civil date, `YYYY-MM-DD`, shifted by `offset_min`. The day a turn
 * was written is what a model needs in order to weigh it: an hour is noise on a
 * board that answers while a person waits. Shares the calendar arithmetic with
 * `knot_time_iso`, so the two can never disagree about which day it is. */
size_t knot_time_date(int64_t epoch, int offset_min, char *out, size_t cap);

#endif
