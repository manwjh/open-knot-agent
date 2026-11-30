#ifndef KNOT_MEMORY_H
#define KNOT_MEMORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "knot/config.h"
#include "knot/store.h"

/* Memory as one module: the write chain, the recall chain and the capacity that
 * keeps them apart. This header is everything the rest of the core is allowed to
 * know about it.
 *
 * The split is by decision, not by file. A record is appended by `log.c` and a
 * token is matched by `mem.c`, and the choices above them - how many turns a fold
 * absorbs, how much of the prompt the memory may claim, which of the turns a fold
 * covers, whether a resume is about what it replaces - are made here.
 *
 * What is not here is deliberate: no offset arithmetic, no record framing, no
 * band naming. Those are the module's own business, and a caller that knew them
 * would be a second place to change them. */

/* A turn the question named something in: where it lives and how long it is.
 * `kind` says what lives there, because a node is a document too: a question that
 * names a word only a summary ever used has to be answerable from the summary, and
 * a node has no question/answer split to render. */
enum { KNOT_HIT_TURN, KNOT_HIT_SEED };

typedef struct {
    long     off;
    uint16_t len;
    uint16_t head;   /* a node: where its prose starts, past the header and the
                      * name of the file its band was written to. A turn: 0,
                      * since its own header is read when its text is. */
    uint8_t  kind;
    uint32_t epoch;  /* when it was said or written down, 0 = no clock */
} knot_hit_t;

/* How many bytes of a prompt budget the memory may claim for what it remembers.
 * A share, but never less than one whole node: without the floor the smallest
 * legal budget would carry a line saying a memory exists instead of the memory.
 *
 * It is a function of the budget rather than of the board, because the same
 * board is asked to run at several budgets and a memory that only fits one of
 * them is a memory that lies at the others. */
uint32_t knot_memory_seed_share(uint32_t budget);

/* How many of the oldest turns one fold may absorb, leaving `keep` newest ones
 * in the window and staying inside `budget`.
 *
 * Oldest first, so the band leaves behind a whole stretch instead of a hole in
 * the middle. `avail` is how many turns the window holds; a fold never reaches
 * into the turns `keep` protects, and a turn that will not read ends the count
 * rather than skipping a gap in it. */
uint16_t knot_memory_absorb(uint16_t avail, uint16_t keep, uint32_t budget);

/* Where the band of the oldest `span` turns lives in the journal: the offset its
 * first byte and one past its last.
 *
 * `knot_memory_turn_at` counts back from the newest, and a band is written oldest
 * first, so the two ends are not the same index: reading one end alone would name
 * a band one turn wide at the wrong end of the stretch. Both are 0 when `span`
 * names no turns the window still holds. */
void knot_memory_band(uint16_t span, uint32_t *from, uint32_t *to);

/* Whether `resume` is about the `span` turns it is replacing.
 *
 * A seal empties the window, so a resume that says nothing deletes every turn the
 * seal was meant to carry - and emptiness is not only a zero length. A model
 * asked for standing facts sometimes answers with an acknowledgement instead,
 * which loses exactly as much and logs as a success. Both sides are hashed by the
 * same reader retrieval uses, so "not one word in common" is the same test that
 * decides whether a recollection is about a question. A turn longer than the
 * window read here can only make this stricter, and a refused seal keeps its
 * turns rather than losing them, so the bias is the safe one. */
bool knot_memory_resume_covers(const char *resume, uint16_t len, uint16_t span);

/* What a write asked of the volume came to. A refusal is not an error the board
 * reports to the person: an answer that was said is worth more than a record that
 * was not written, so every refusal here leaves the window as it was and says
 * which link broke. */
typedef enum {
    KNOT_WRITE_OK = 0,
    KNOT_WRITE_EMPTY,    /* nothing to write: the text was blank */
    KNOT_WRITE_REFUSED,  /* the volume would not take it */
    KNOT_WRITE_UNCOVERED /* a resume that says nothing about what it replaces */
} knot_write_t;

/* A band and the node that summarises it, written for the oldest `span` turns.
 *
 * The band lands first: a node that names a file which is not there would send a
 * reader looking for a copy that does not exist. When the volume refuses the band
 * the node is still written and names no file, because a refused write is not a
 * reason to lose a conversation - the prompt then simply says nothing about a
 * file. `file` receives the band's name when one landed, empty otherwise. */
knot_write_t knot_memory_fold(const char *text, uint16_t len, uint16_t span,
                              uint16_t wanted, char *file, size_t cap);

/* The seal that ends a session: the resume record, the band it covers, the card's
 * copy, and the release of the turns it just wrote down.
 *
 * A seal empties the window, so the resume is the only thing that crosses the
 * boundary; one that carries nothing deletes every turn it was meant to carry,
 * which is why `knot_memory_resume_covers` is checked here rather than by the
 * caller. The turns leave internal flash only when a band file holds them, and
 * the release is skipped when it does not: a seal with nowhere to point would
 * otherwise drop the only copy there is. Either way the next session opens here,
 * because its open record is what keeps those turns outside a later slice. */
knot_write_t knot_memory_seal(const char *resume, uint16_t len, uint16_t span,
                              uint16_t wanted, char *file, size_t cap);

/* One turn, appended whole. `false` means the volume refused it and the board is
 * answering without keeping what it answered. */
bool knot_memory_turn(const char *q, uint16_t qn, const char *a, uint16_t an);

/* The JSON-escaped width of a turn's text: what the prompt pays for that turn
 * on the wire, before the framing. A turn written by a build from before the
 * width was recorded is read back and counted, so an upgraded board budgets the
 * same as a fresh one. */
uint16_t knot_memory_turn_wire_at(uint16_t from_newest);

/* The same for a hit, turn or node: the text's escaped width, which is what a
 * budget must charge. 0 when the record cannot be read. */
uint16_t knot_memory_hit_wire(const knot_hit_t *hit);

/* How many turns the journal holds, and the current session's epoch. */
uint16_t knot_memory_turns(void);
uint32_t knot_memory_epoch(void);

/* How many nodes the chain holds: what the prompt has to say at all. */
uint16_t knot_memory_nodes(void);

/* The journal offset where the n-th newest turn's text begins, or 0 when it will
 * not read. A prompt that carries a turn verbatim passes its offset here as the
 * lookup's floor, so the walk stops where the window begins instead of offering
 * what is already in front of the model. */
long knot_memory_floor(uint16_t from_newest);

/* How many turns the last walk actually searched. Zero is the answer that tells
 * "the lookup was off" apart from "it looked and found nothing", and the prompt
 * says a different sentence for each. */
uint16_t knot_memory_searched(void);

/* Forget the last walk's reading. A caller that decides not to look clears it, so
 * "switched off" and "found nothing" stay different answers instead of collapsing
 * into one stale number. */
void knot_memory_seen_clear(void);

/* One look at what the journal holds: how many turns may be offered, how many
 * index entries may be walked, and the wall clock it may spend. The three travel
 * together because a caller that tuned one of them alone would be moving the walk's
 * cost without moving what it reaches. */
typedef struct {
    uint16_t max;       /* turns offered at most */
    uint32_t scan;      /* index entries walked at most */
    uint16_t budget_ms; /* clock ceiling for the walk */
} knot_look_t;

/* The turns behind `floor` whose text the question names something in, shaped
 * into `out` and charged against `room`.
 *
 * `shown_nodes` is how many nodes the prompt is already carrying: a turn those
 * nodes already say is not offered again, and that decision is made here because
 * it needs both the nodes and the hits. `*found` is where the offers start, so a
 * second look appends behind a first one instead of replacing it. Answers the
 * bytes the accepted hits cost, which is what the window is then sized against. */
uint32_t knot_memory_lookup(const char *q, uint16_t qn, long floor,
                            const knot_look_t *look, uint32_t room,
                            uint16_t shown_nodes, knot_hit_t *out, uint16_t *found);

/* The admission rule on its own, for a caller that already holds hits: the ones
 * the prompt is not carrying, in rank order, until `room` runs out. */
uint32_t knot_memory_admit(const knot_hit_t *hits, uint16_t from, uint16_t n,
                           uint32_t room, uint16_t shown_nodes,
                           knot_hit_t *out, uint16_t *found);

/* ---- bringing the memory up, and putting it down ---- */

/* The volume the journal lives on. The session that was left open is reopened
 * when a reboot left one, so the turns written before the cut stay outside the
 * next slice instead of being folded into it. */
int knot_memory_init(knot_store_t *flash);

/* The whole memory, gone: every turn, every node, every band on internal flash,
 * and every session archive on the card. A fresh session is opened afterwards,
 * because the board is still answering and a seal with no session open has no
 * range to export or release. The person is what a wipe answers to, so the
 * memory answers the same call the settings do - one verb, both media. */
int knot_memory_reset(void);

/* ---- reading a record back ---- */

/* One node: the band a stretch of the journal was written down as.
 *
 * `head` is where its prose starts, `from`/`to` the journal range it covers, and
 * `name` the file the band itself was written to - empty when the volume refused
 * the band and the node stands alone. `named` is how many bytes of `name` are
 * that file. False when the chain has no such node. */
typedef struct {
    long     off;
    uint16_t len;
    uint16_t head;
    uint32_t epoch;
    uint32_t from;
    uint32_t to;
    uint16_t named;
    char     name[KNOT_SESSION_NAME_MAX + 1];
} knot_node_t;

bool knot_memory_node_at(uint16_t from_newest, knot_node_t *out);

/* Bytes the newest node lost to `KNOT_SUMMARY_MAX`, 0 when it fit. */
uint16_t knot_memory_dropped(void);

/* The n-th newest turn: where its payload lives and how long it is. False when
 * the journal has no such turn. */
bool knot_memory_turn_at(uint16_t from_newest, long *off, uint16_t *len);

/* How many bytes of header stand in front of the payload at `off` - 6 when it
 * carries a clock, 2 when it was written before turns did - and the clock itself
 * through `epoch`, 0 when there is none. 0 answers "not a turn", so one call both
 * validates an offset and says where its words begin. */
uint16_t knot_memory_head_at(long off, uint16_t len, uint32_t *epoch);

/* Payload bytes from `off`. Negative when the volume will not answer. */
long knot_memory_read(long off, char *out, size_t cap);

/* ---- what the memory holds, for a reading ---- */

typedef struct {
    uint16_t turns;      /* turns the window still holds */
    uint16_t nodes;      /* nodes the chain holds */
    uint16_t pending;    /* turns said since the index batch was written */
    uint16_t bytes;      /* text of the newest node */
    uint16_t dropped;    /* of that, what the cap took */
    uint32_t bands;      /* band files on the volume */
    uint32_t from;       /* where the newest band begins in the journal */
    uint32_t to;         /* one past where it ends */
    uint32_t used;       /* bytes the journal occupies */
    uint32_t total;      /* what the volume gives it */
    bool     journaled;  /* false when there is no journal to ask about */
    bool     refused;    /* the last record was refused */
} knot_memory_state_t;

void knot_memory_state(knot_memory_state_t *out);

/* Why the walk stopped. "Found nothing" is three different facts and they call
 * for three different fixes: `memory.scan` ran out, the clock ran out, or the
 * chain had no older record to offer. */
typedef enum {
    KNOT_MEM_STOP_SCAN = 0,   /* memory.scan ran out */
    KNOT_MEM_STOP_TIME,       /* the clock budget ran out */
    KNOT_MEM_STOP_END         /* the newest record was the last one */
} knot_mem_stop_t;

typedef struct {
    uint32_t walked;    /* index entries looked at, not turns */
    uint32_t read;      /* bytes of index the volume gave back */
    uint32_t records;   /* index records read */
    uint32_t ms;        /* wall time the walk and its checks took */
    uint32_t vol_ms;    /* of that, time inside the volume: latency, not our code */
    uint16_t turns;     /* turns walked, the window rarity was measured in */
    uint16_t hits;      /* turns and nodes offered to the prompt */
    uint16_t spliced;   /* of those, the ones the prompt was not already showing */
    uint16_t budget_ms; /* the clock ceiling this walk was given */
    uint8_t stop;       /* one of knot_mem_stop_t */
} knot_mem_cost_t;

/* What the last lookup cost: turns offered, index entries walked, index records
 * read, bytes read and the wall time it took. A verification run asks the board
 * instead of inferring, and a question with no match is told apart from a scan
 * that ran out of index before it ran out of range.
 *
 * `ms` is the one that governs `memory.scan`: the walk runs synchronously inside
 * assembly, so every millisecond here is a millisecond added to a turn. */
void knot_memory_seen(knot_mem_cost_t *out);

/* Where the journal stands against its volume, and whether its last record was
 * refused. `refused` is the answer that changes how everything else should be
 * read: while the volume refuses records the board still answers every question
 * and keeps none of them, so a fact said yesterday is not missing - it was never
 * written. False when there is no journal to ask about. */
bool knot_memory_journal(uint32_t *used, uint32_t *total, bool *refused);

/* The same walk, asked for by the model instead of by the prompt: the turns
 * whose words overlap `q`, question and answer per turn, newest first, written
 * into `out` and cut to `cap`. Answers 0 when nothing matched.
 *
 * The lookup the prompt does can only search with the words the person typed, so
 * a question that says "that thing over there" searches for nothing at all. The
 * model has read the conversation and knows what "that thing" is; this is how it
 * says so and gets a second, deeper look. `max` bounds the turns taken and `scan`
 * the index entries walked. */
size_t knot_memory_recall(const char *q, size_t qn, char *out, size_t cap,
                          uint16_t max, uint32_t scan, uint16_t budget_ms);

/* What the memory holds that the last prompt carried: how many nodes were in
 * view, the width of the newest against its cap, the journal range it covers,
 * and what the cap took. `nodes` of 0 means no node was written at all. */
typedef struct {
    uint16_t nodes;     /* nodes in the journal */
    uint16_t in_view;   /* of those, how many the last prompt carried */
    uint16_t bytes;     /* text of the newest node */
    uint16_t dropped;   /* bytes the newest node lost to the cap */
    uint32_t from;      /* where the newest band begins in the journal */
    uint32_t to;        /* one past where it ends */
} knot_seed_state_t;

#endif
