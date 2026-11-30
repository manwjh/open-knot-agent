#ifndef KNOT_INTERNAL_H
#define KNOT_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/config.h"
#include "knot/frame.h"
#include "knot/io.h"
#include "knot/knot.h"
#include "knot/log.h"
#include "knot/memory.h"
#include "knot/net.h"
#include "knot/rtos.h"
#include "knot/skill.h"
#include "knot/store.h"
#include "knot/time.h"
#include "knot/tool.h"

#include "sse/sse.h"

/* The core is a step function with no environment of its own. It takes no task,
 * no clock and no interrupt: the app decides how often `knot_step` runs, and the
 * loop owns the only clock a turn is measured against. It allocates nothing, so
 * every buffer is fixed at compile time and the stack is bounded by the deepest
 * state. It speaks no network of its own: `net.h` is a source callback and a
 * poll, and TLS, DNS and sockets are a platform's business. And no number has a
 * second answer - a constant lives in `config.h` or in the table that owns it.
 *
 * Nothing here includes a board: `src/` reaches `include/`, its own tree and
 * `port/include/`, and never `platform/esp32`, `platform/host` or `app/`.
 * `make check` asks the preprocessor which files a core unit actually opens and
 * fails a build that reaches outside those three. */

typedef struct {
    uint32_t hash;   /* FNV-1a of the bytes, ASCII folded to lower case */
    uint8_t  len;    /* how many bytes it covers, for checking a match */
} knot_tok_t;

/* One node of the memory: a band of the journal written down as prose, the range
 * it covers, and where its record lives. The header is all a prompt needs to
 * choose it; the text is read only for a node that is chosen.
 *
 * `head` is how many bytes of the payload come before the text. It is a field
 * rather than a constant because a node written by an earlier build has a
 * narrower header, and adopting one must not mean reading its header as prose. */
typedef struct {
    long     off;    /* payload offset of the record */
    uint16_t len;    /* payload length */
    uint16_t head;   /* bytes before the text */
    uint32_t epoch;  /* when the band was written down, 0 = no clock */
    uint32_t from;   /* journal offset where the band begins */
    uint32_t to;     /* one past where it ends */
} knot_seed_t;

typedef struct {
    char id[KNOT_ID_MAX];
    char name[KNOT_NAME_MAX];
    char args[KNOT_ARGS_MAX];
    uint16_t args_len;
    char result[KNOT_RESULT_MAX + 1];
    uint16_t result_len;
    bool started;
    /* The call did not answer. Read by the exchange builder, which sends a
     * sentence in place of an empty result: an empty tool message reads as a
     * tool that found nothing. */
    bool failed;
    bool truncated;
    /* The arguments did not fit their buffer, so what arrived is a prefix that
     * still parses and the call cannot be run. */
    bool args_cut;
} knot_call_t;

/* A turn and a condensation travel the same states; the mode says which one is
 * being built and where its answer goes. A close is the same request again,
 * with a resume instead of a summary as the place its answer lands. */
typedef enum {
    KNOT_MODE_TURN,
    KNOT_MODE_SUMMARY,
    KNOT_MODE_CLOSE
} knot_mode_t;

typedef struct {
    knot_cfg_t cfg;
    knot_state_t state;
    uint32_t steps;

    /* Storage is open and the loop can carry a turn. Before this, the cable is
     * already being read for settings, so an `ask` has to be told so. */
    bool ready;

    knot_mode_t mode;
    uint16_t summary_span;    /* turns the condensation in flight absorbs */
    size_t condensed_at;      /* journal size when a condensation was last tried */

    char question[KNOT_Q_MAX];
    uint16_t question_len;
    bool has_question;
    bool question_held;       /* words a failed turn kept, waiting to be asked again */
    bool turn_pending;        /* words held under a boundary turn; no id minted yet */
    /* How many times this question has already been sent, and when the next
     * attempt is due. An attempt is the board's own patience, not the person's:
     * the words are theirs and are said again without them. */
    uint8_t attempts;
    uint32_t retry_at;
    char turn_id[KNOT_ID_MAX];

    char answer[KNOT_A_MAX];
    uint16_t answer_len;
    uint16_t round_start;     /* where the round's words begin in `answer` */
    uint32_t round_at;        /* when this round's request went out */
    /* The first byte of any answer this turn received, so a turn's first-token
     * delay is measurable from the clock the turn already owns. Zero means the
     * turn has not heard from the peer yet. */
    uint32_t first_byte_at;

    /* What the last request offered: a condensation, a forced answer and a board
     * with no rows carry no table, and a reading of that is cheaper than parsing
     * the body back out of a prefix. */
    bool offered_tools;

    knot_call_t calls[KNOT_CALLS_MAX];
    uint8_t n_calls;
    uint8_t cur_call;
    uint8_t rounds;
    /* Calls the stream named past the four this board carries. The model is told
     * on the next round, because a call it made and never sees answered is a
     * fact it will otherwise infer from silence. */
    uint8_t calls_dropped;

    /* The line being parsed. The bytes live in `knot_core.c`, which can put them
     * in external RAM: the stream is idle most of the time, and internal RAM is
     * what a handshake comes from. The reader owns only the three-state pointer
     * and count; the buffer itself is the caller's place. */
    knot_sse_reader_t sse;

    /* The endpoint stopped at its own length limit, so a tool call's
     * arguments may be cut. Every other reason a stream can end reads the
     * same way here: it said what it had to say. */
    bool cut_by_length;
    int net_status;
    bool net_done;
    /* Whether the stream reached its own end: `[DONE]`, or the chunk that names
     * a finish reason. A 200 whose body stopped before either is a connection
     * that died, not an answer, and committing it would write half a sentence -
     * or half a tool call - into the journal. */
    bool saw_done;
    bool saw_finish;

    knot_store_t *flash;
} knot_core_t;

extern knot_core_t knot_core;

/* context */
typedef struct knot_ctx knot_ctx_t;

/* The fixed preface of the system message. Source is seeds/prompt/env.md, embedded
 * at build time; requests read prompt/env.md on internal flash after settle. */
uint16_t    knot_env_len(void);
const char *knot_env_text(void);

/* Where the JSON tool table starts in a prompt/tools.md file (after the markdown
 * header, or at zero when the file is JSON alone). */
size_t      knot_tools_payload_skip(const char *file, size_t len);

/* One JSON array, no bytes after it except whitespace. */
bool        knot_tools_payload_valid(const char *file, size_t len);

/* A rendered table is one array the request may carry. */
bool        knot_tools_table_ok(const char *json, size_t len);

void     knot_ctx_reset(void);
bool     knot_ctx_lit(const char *lit);
bool     knot_ctx_mem(const char *bytes, size_t len);   /* data, escaped */
bool     knot_ctx_raw(const char *bytes, size_t len);   /* already escaped */
bool     knot_ctx_file(const char *name);               /* a part kept as a file */
bool     knot_ctx_owner(void);                          /* the person this board belongs to, or nothing */
bool     knot_ctx_ok(void);          /* every segment fit; the body is whole */
bool     knot_ctx_history(uint16_t depth);
void     knot_ctx_hits(const knot_hit_t *hits, uint16_t n);
bool     knot_ctx_excerpts(uint16_t span);
bool     knot_ctx_condense_ask(void);
/* The memory, newest first, oldest-first in the prompt: as many nodes as
 * `bytes` buys, then a line saying how many sit outside it. Answers how many it
 * carried, so a reading can say what the last prompt saw. */
uint16_t knot_ctx_seeds(uint32_t bytes);
uint16_t knot_ctx_seeds_seen(void);
uint16_t knot_ctx_history_count(uint32_t budget);
size_t   knot_ctx_fill(void *ctx, char *out, size_t cap);
uint32_t knot_ctx_bytes(void);

/* JSON-escape `len` bytes of src into out. Returns bytes written, or cap when
 * they do not fit; the caller decides what a truncation means. */
size_t knot_escape(char *out, size_t cap, const char *src, size_t len);

/* model */
void   knot_model_begin(bool offer_tools);

/* Begin a turn's request that offers exactly one tool by name - the canvas's
 * `screen` - rather than the whole shared table. The rest of the request is
 * the turn's own prompt and stream. */
void   knot_model_begin_only(const char *tool_name);

/* Begin a request that carries words of its own: no skills, no memory, no
 * journal, no tool table, and none of the board's idea of who it is talking to.
 * `messages` is one JSON array fragment, built the way `ctx_fill` builds one,
 * and `answer` is the buffer its delta text lands in. This is the whole of a
 * transform - the same transport and the same stream, with the identity left
 * out, which is what makes a translation or a fold of minutes better and
 * cheaper than a turn at both.
 *
 * False when the fragment is not one whole array. A request whose body is half
 * a message list would be answered as if it were whole. */
bool   knot_model_begin_prompt(const char *messages, size_t len, char *answer,
                               size_t cap);
size_t knot_model_tools_len(void);   /* bytes the tool table costs a request */
size_t knot_model_envelope_len(bool with_tools); /* the fixed frame, apart from messages and table */
size_t knot_model_offered_bytes(void); /* the table the last begin actually set */
const char *knot_model_tools(uint16_t *len);   /* the offered table, for a request */
const char *knot_model_tools_full(uint16_t *len); /* the whole table, for the import */
size_t knot_model_source(void *ctx, char *out, size_t cap);
void   knot_model_sse_feed(const char *bytes, size_t len);

/* wire */
void knot_wire_init(void);
void knot_wire_feed(const char *line, size_t len);
void knot_wire_emit(const char *t, const char *id, const char *v);
void knot_wire_emit_n(const char *t, const char *id, const char *v, size_t len);
void knot_wire_emit_state(const char *name);

/* A short sentence the rules did not know is on the wire, waiting for one
 * word back. The seal waits, and another ask is busy. `poll` is called from
 * idle, next to the transform it is waiting on. `drop` forgets the sentence
 * and does not open a turn: a stop while it is in flight is the person saying
 * they did not mean it. */
bool knot_wire_page_busy(void);
void knot_wire_page_poll(void);
void knot_wire_page_drop(void);

/* memory */
int      knot_log_init(knot_store_t *flash);
int      knot_log_reset(void);
int      knot_log_append(const char *q, uint16_t qn, const char *a, uint16_t an);
/* A node is written from a band: `from` and `to` are the journal offsets it
 * covers, `wanted` the length the condenser tried to write. The difference
 * between `len` and `wanted` is what the cap took, and it is recorded rather
 * than left in the log line: a memory that is full has to say so. */
int      knot_log_summary(const char *text, uint16_t len, uint16_t span,
                          uint32_t from, uint32_t to, uint16_t wanted,
                          const char *file);
int      knot_log_open_session(uint32_t epoch);
int      knot_log_close_session(const char *resume, uint16_t len,
                                uint32_t from, uint32_t to, uint16_t wanted,
                                const char *file);
/* Best-effort copy of the closed session's journal slice to TF `session/`. */
int      knot_log_archive_session(uint32_t epoch, const char *resume,
                                 uint16_t len);
int      knot_log_archive_clear(void);
int      knot_log_bands_clear(void);
/* After archive: drop this session's turns on flash; keep the seal and chain. */
int      knot_log_release_closed_session(void);
/* Writes a band as it stands to `name` on the volume, so a band has a whole
 * transcript beside the node that summarises it. Answers the bytes written or
 * -1; the name is carried into the node by the caller. */
long     knot_log_save_band(const char *name, uint16_t start, uint16_t count);
/* The name the next band is written under. Counts nodes, not seconds. */
size_t   knot_log_band_name(char *out, size_t cap);
/* How many bands the volume holds. The folder is the count: a name is only
 * written when it is free, so the names run dense from one. */
uint32_t knot_log_bands(void);
uint32_t knot_log_epoch(void);

/* The memory: how many nodes the chain holds, and the header of the n-th newest.
 * Both are answered from the table collected at boot, so choosing what to carry
 * costs no read. */
uint16_t knot_log_seeds(void);
int      knot_log_seed_at(uint16_t from_newest, knot_seed_t *out);
/* The file a node's band was written to, or 0 when it has none. */
size_t   knot_log_seed_name(uint16_t from_newest, char *out, size_t cap);
/* Bytes the last node lost to `KNOT_SUMMARY_MAX`, 0 when it fit. */
uint16_t knot_log_seed_dropped(void);
uint32_t knot_session_epoch(void);
size_t   knot_log_count(void);
int      knot_log_turn(size_t from_newest, long *off, uint16_t *len);
long     knot_log_read(long off, char *out, size_t cap);

/* The newest index record, or 0 before a turn has left one. The index is a chain
 * of its own records, each naming the one before it, so a lookup walks back over
 * a hundred bytes a turn instead of re-reading the conversation. */
long     knot_log_index_tail(void);

/* The newest page of that chain, which is the one still in RAM: the turns said
 * since the batch was last written. `bytes` is laid out as a record's payload -
 * a chain pointer no flush has filled in yet, a count, then the entries - so the
 * walk that reads the chain reads this the same way, and a fact said a minute
 * ago is findable before the batch fills. */
typedef struct {
    const char *bytes;
    uint32_t    len;     /* header included, as a record would carry it */
    uint8_t     turns;
} knot_index_page_t;

void     knot_log_pending_index(knot_index_page_t *out);

/* One record by payload offset, in one read: the index walk is the only caller
 * and a read on this volume costs its latency, not its bytes, so a header read
 * of its own is half of every record's price. `buf` holds KNOT_REC_HDR bytes of
 * header in front of the payload; answers the payload length, or -1. */
long     knot_log_read_record_whole(long off, char *buf, size_t cap);

/* Whether an offset still holds a record of that length that the index may name:
 * a turn or a node. It is checked before it is offered, because the claim
 * outlives whatever the volume did since, and a prompt is not the place to find
 * out that the record moved. `kind` receives KNOT_HIT_TURN or KNOT_HIT_SEED,
 * `head` where a node's prose starts, and `epoch` the clock it carried. A node's
 * payload does not begin with a turn's header, so the record's type decides
 * which of the two it is. */
bool     knot_log_hit_at(long off, uint16_t len, knot_hit_t *hit);

/* Whether this offset is one of the nodes the sample table knows. The lookup
 * asks it for every index entry, so it is answered from the table and never
 * from the volume: what the walk needs is the distinction, not the record. */
bool     knot_log_is_seed(long off);

/* Bytes written and capacity, and whether the last record was refused: a board
 * that is refusing records answers and stops remembering. */
bool     knot_log_stats(uint32_t *used, uint32_t *total, bool *refused);

/* The header of the turn at that offset - 6 when it carries a clock, 2 when it
 * was written before turns did - and the clock itself through `epoch`, 0 when
 * there is none. 0 answers "not a turn", so one call both validates an offset
 * and says where its words begin. */
uint16_t knot_log_turn_head(long off, uint16_t len, uint32_t *epoch);

/* The JSON-escaped width of a turn's two halves, from the header that records
 * it, or 0 for a turn written before that header existed. */
uint16_t knot_log_turn_wire(long off, uint16_t len);

/* Hashes lifted from `text`, identifiers first and then adjacent ideograph
 * pairs, at most `max`, distinct. The same reader runs over the turn that is
 * written and the question that is asked, which is the whole of why a literal
 * match is possible at all. */
uint16_t knot_mem_tokens(const char *text, size_t len, knot_tok_t *out, uint16_t max);

/* The same reader over a turn's two halves, which are indexed as one list. */
uint16_t knot_mem_turn(const char *q, uint16_t qn, const char *a, uint16_t an,
                       knot_tok_t *out, uint16_t max);

/* Turns behind `floor_off` - the oldest turn the prompt still carries verbatim,
 * or -1 when it carries none - whose text contains a token of the question,
 * newest first, at most `max`, having read at most `scan` index entries. Each
 * returned turn is checked against its own record before it is offered. */
uint16_t knot_mem_lookup(const char *text, size_t len, long floor_off,
                         knot_hit_t *out, uint16_t max, uint32_t scan,
                         uint16_t budget_ms);

/* What the last lookup cost, so the board can be asked rather than guessed at:
 * entries walked, records read, bytes read, wall time, turns offered. A turn
 * that assembled without a lookup clears it first, because "switched off" and
 * "found nothing" are different answers and a stale reading collapses them into
 * one. */
void knot_mem_stats(knot_mem_cost_t *out);
void knot_mem_seen_clear(void);

/* How many of what the walk offered the prompt actually carried. The walk cannot
 * know: the turns it returns may already be in front of the model, and only the
 * assembly that compares them against the window and the carried bands can say
 * which survived. Without this the reading would count a quotation the prompt
 * never sent, which is exactly the case a duplicate is dropped in. */
void knot_mem_spliced(uint16_t n);

/* The same walk, answered as text instead of as offsets: what the model's own
 * query named, question and answer per turn, oldest first, cut to `cap`.
 *
 * The automatic lookup can only search with the words a person used, so a
 * question that says "that thing" searches for nothing. A model that has read
 * the context knows what "that thing" is, and this is how it says so.
 *
 * No `floor`: the prompt's own window is a reason to skip a turn when the turn
 * is about to be carried anyway, but a model asking on purpose wants the turn it
 * asked for even when it is already in front of it. */
size_t knot_mem_recall(const char *q, size_t qn, char *out, size_t cap,
                       uint16_t max, uint32_t scan, uint16_t budget_ms);

/* Whether a node's prose actually says something the turn it claims to cover
 * says. A band is a claim; a node that answers with one character makes the
 * claim without the words, and treating the band alone as coverage deletes the
 * only copy of the fact. */
bool knot_mem_covers(long off, uint16_t len, uint16_t head,
                     const knot_hit_t *hit);

/* tools */
void knot_tools_set_observed(uint8_t caps);
size_t knot_tools_render(char *out, size_t cap);
/* The table for a page that offers one tool: the canvas carries `screen` and
 * nothing else. `name` NULL renders the empty table. */
size_t knot_tools_render_named(const char *name, char *out, size_t cap);
const knot_tool_t *knot_tools_find(const char *name, size_t len);

/* The rows every board offers, in render order. Registered through
 * `knot_tools_register_shared`, which is the only caller. */
const knot_tool_t *knot_rows_shared(size_t *count);
size_t knot_tools_names(char *out, size_t cap);

/* skills: the roster the scanner fills, and the one segment it adds to the
 * prompt. The filesystem half lives in `src/skills/skilldir.c`, which is
 * the only place that opens a directory. */
void         knot_skills_reset(void);
bool         knot_skills_insert(const knot_skill_t *sk);  /* kept in name order */
void         knot_skills_skip(const char *name, knot_skill_rc_t rc);
bool         knot_ctx_skills(void);

/* loop */
void knot_loop_advance(void);

/* Stop the turn in flight. The words are dropped rather than held, because a
 * bare `ask` must not resume what was just stopped. */
void knot_loop_cancel(void);

/* Seal the session now, the way silence would: the resume is written, the window
 * emptied, and the next question is the first of the session that follows.
 * Refused while a turn holds the core, because a boundary taken mid-turn would
 * fold a half-built exchange into the resume. Silence when nothing is open. */
void knot_loop_close(void);

/* The same boundary, asked for by the model at the end of the turn it is in.
 * A tool runs inside a turn and the state machine owns the boundary, so the
 * request is honoured after the answer is written rather than inside the call.
 * Answers whether it was accepted; false means the seal already failed and
 * asking again would spend a request to fail the same way. */
bool knot_loop_seal_after_turn(void);

/* Nothing is owed and nothing was said: called when a core is built, so a
 * boundary is never measured from a turn that belonged to a previous one. */
void knot_loop_reset(void);

/* A new question has just been given its turn: any ceiling measured for the
 * previous one is over. Retries do not call this; they re-enter with the clock
 * the question was taken up with. */
void knot_loop_turn_begun(void);

/* The question just accepted carries the page's JPEG at `vision/inbox.jpg`.
 * The loop describes it before assembling the prompt. Call it after the turn
 * has been begun, on the loop's task. */
void knot_loop_attach_image(void);

/* A photograph the photo key just took is held here as the picture the next
 * question will carry. The loop promotes it to the turn's image when that
 * question begins, so a picture taken between turns survives the clear that
 * `knot_loop_turn_begun` applies to the previous turn's image. */
void knot_loop_photo_hold(const char *rel);

/* The photograph currently held, or "" when none is. The caller copies what it
 * needs before the next `knot_loop_photo_hold`: the buffer is the loop's and is
 * overwritten by that call. */
const char *knot_loop_photo_pending(void);

/* A turn's own state, taken when it actually begins. A boundary turn (a seal, a
 * fold) runs with no question behind it and a question that arrives under one is
 * held until the boundary is done: minting the turn where the words arrive would
 * reset the answer the boundary is streaming. */
void knot_wire_begin_turn(void);

/* The speech channel's question: text the board heard, not a frame. It takes a
 * turn only when the core is between turns; the caller is the ASR poll. */
bool knot_wire_ask_text(const char *text, size_t len);

/* A question that is already the page's own words: no page reading, no page
 * command to recognise. The canvas's handover goes through here, where the
 * sentence the agent carried in becomes the canvas's first question. */
bool knot_wire_ask_held(const char *text, size_t len);

/* One encoded frame into the chat page's ring. The transport stream's reader is
 * the caller; a host test that wants the ring without a core calls it directly. */
void knot_web_sink(const char *t, const char *id, const char *line, size_t len);

#endif
