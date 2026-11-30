# memory

> **TL;DR** — Memory is one loop, not three features. A turn is written and indexed; the index
> is what a later question walks back along; a window that outgrows its budget is folded into a
> band and a node; the band is what lets the journal release those turns. Every link either
> holds or says so in one reading, `memory.cycle`.

This page is the design of `knot-core/src/memory/`. It is the owner of one fact: what this
module decides. The record format it writes belongs to [storage](../../doc/storage.md), the
globals a board may set belong to `src/settings/schema.h`, and each header states its own
contract in the form its caller needs.

## 1. What it owns

The memory owns everything that answers "what do we still have, and what does it cost".

A change belongs here when it is a decision about keeping something: how many turns a fold
takes, how much of a prompt the memory may claim, which turns a band covers, whether a resume
is about what it replaces, which hits a question has earned, what a seal releases and what a
seal must keep. A change does not belong here when it is about how a turn is answered — that is
`src/loop/`, — or about how a chosen turn is rendered into a prompt — that is `src/context/`.

The test is one question: **does the answer require reading a record?** If not, the answer is
arithmetic and it still belongs here, because it is arithmetic about what is kept.

## 2. The files

| File | What it decides |
| --- | --- |
| `log.c` | the write chain: the window in RAM, turn records, index batches, nodes, bands, release, archive |
| `mem.c` | the recall chain: the tokenizer, the backward walk, rarity, the recall text, node coverage |
| `plan.c` | the arithmetic: the budget share, the span of a fold, a band's byte range, resume coverage |
| `keep.c` | the writes in the order they are a promise: a turn, a fold, a seal |
| `admit.c` | the admission rule: what the walk found, minus what the prompt already says |
| `records.c` `records.h` | the frame every record carries, and the scan that proves a volume |
| `format.h` | little-endian accessors and the index record's layout, shared by writer and walker |
| `page.c` `page.h` | eight pages of cache in front of a volume that charges per call, not per byte |
| `crc.c` | the checksum the frame carries |
| `include/knot/memory.h` | the whole of what a caller may ask |

The split is by decision, not by file size. `plan.c` touches no record; `log.c` frames none of
its own numbers; `keep.c` holds only the order. That is what lets the arithmetic of a fold
change for a reason a record format does not.

## 3. The contract

`include/knot/memory.h` is the module's public surface. It has four kinds of verb.

| Asking about | Verbs |
| --- | --- |
| writing | `knot_memory_turn`, `knot_memory_fold`, `knot_memory_seal` |
| planning | `knot_memory_seed_share`, `knot_memory_absorb`, `knot_memory_band`, `knot_memory_resume_covers` |
| reading | `knot_memory_turns`, `knot_memory_epoch`, `knot_memory_nodes`, `knot_memory_floor`, `knot_memory_searched`, `knot_memory_seen_clear` |
| recalling | `knot_memory_lookup`, `knot_memory_admit` |

Two structs travel with them. `knot_hit_t` is one thing found — where it lives, how long it is,
whether it is a turn or a node. `knot_look_t` is one look's ceiling: how many turns may be
offered, how many index entries may be walked, how many milliseconds it may spend. The three
travel together because a caller that tuned one alone would move a walk's cost without moving
what it reaches.

What is deliberately absent is as much of the design as what is present: no offset arithmetic,
no record framing, no band naming, no accessor for "give me the bytes of turn *n*". A caller
that had those would be a second place to change them.

**The boundary is enforced, not described.** `make check` fails a build in which the loop names
a record-level symbol:

```make
@if grep -nE '\bknot_(log|mem)_[a-z_]+\(' src/loop/loop.c; then
	echo "the loop reaches past the memory's contract into its records"; ...
	exit 1; fi
```

A comment saying the loop does not reach in would be the first thing to drift; a failing target
is not.

**The seam is closed.** `src/context/context.c` renders a turn and a node into the prompt
through the memory's own reading verbs — `knot_memory_turn_at`, `knot_memory_head_at`,
`knot_memory_node_at` and `knot_memory_read` — so a record's header is parsed in one module and
assembly only sees text and offsets. `knot_memory_turn_wire_at` and `knot_memory_hit_wire` are
the same seam for the budget: the escaped width a record will cost the wire is answered by the
module that wrote it, not re-derived by the caller.

## 4. The write chain

```text
        a turn is said
              │
              ▼
      ┌───────────────┐        the index batch fills (6 turns)
      │ REC_TURN_WIRE │────────────────────────────┐
      │ on the journal│                            │
      └───────────────┘                            ▼
              │                              ┌───────────┐
              │  the window outgrows         │ REC_INDEX │  each record names the one before
              ▼  its budget                  └───────────┘
      ┌───────────────┐                            │
      │ band file     │  memory/band-NNNN.txt      │
      │ on the volume │                            │
      └───────────────┘                            │
              │                                    │
              ▼                                    │
      ┌───────────────┐   names the band           │
      │ REC_SEED /    │────────────────────────────┤
      │ REC_SEAL      │                            │
      └───────────────┘                            │
              │                                    │
              ▼   the node is another copy          │
      ┌───────────────┐                            │
      │ release:      │  the session's turns leave │
      │ truncate      │  the volume                │
      └───────────────┘                            │
                                                   ▼
      a question is asked  ──────────────►  the walk goes back along REC_INDEX
                                                   │
                                                   ▼
                                            hits are spliced into the prompt
```

A turn is appended as one `REC_TURN` record — question, answer, and the wall clock when the
board has one. Its tokens go into the index batch in RAM; the batch becomes one `REC_INDEX`
record when six turns have accumulated, when a node is written, or when the session ends.

A fold writes the band first, then the node that names it. A seal does the same and then
releases. That order is the promise, and it is why the two live in one function each rather than
as three calls at the call site: a caller could reorder them by accident, and the only symptom
would be a memory that reads as kept and holds nothing.

Three facts make it a loop rather than a pipeline:

1. **A turn is not remembered until it has an index entry.** The batch is written before a node
   takes the window, so a turn folded into a band is still findable by its words.
2. **A band is not released until it has a copy.** `release` takes the session's turns away only
   when the seal it keeps names a band file; the file is the second copy that makes the release
   safe. The session's fold nodes are moved forward with the seal rather than dropped, because
   they are the only names their band files have.
3. **A node is not coverage until it says what the band said.** `knot_mem_covers` compares a
   node's prose against the turn it claims, because a node that answers with one character makes
   the claim without holding the fact — and that loss looks exactly like an honest "I do not
   know".

## 5. The recall chain

The question is read by the same tokenizer that read the turn: identifiers first, then adjacent
ideograph pairs, hashed with FNV-1a over lowercased bytes. Retrieval is literal — what a
question shares with an old turn byte for byte can be found, and what it means cannot, because
the board carries no embedding model and no libm to run one.

That shared reader is the whole of why a match is possible, and it is also why the two sides'
caps are shared rather than tuned apart. A token is a run of letters, digits, `_` and `-`, or a
pair of adjacent ideographs; a single letter is not a token, and a single digit is. A long text
keeps a spread of its tokens anchored at the end rather than losing its middle, because in
Chinese the object is what the sentence ends on and the object is what a person asks with.

The walk goes back along the index chain in two passes:

- **Pass one counts.** How many of the walked turns hold each of the question's tokens. That
  count is what makes a word's weight in a window.
- **Pass two scores.** Each turn's score is the summed rarity of the tokens it shares with the
  question. A word every turn holds says nothing about which turn is meant; a word one turn
  holds is the name of what was asked for.

Rarity also admits or refuses. A turn whose only overlap is words a quarter of the window holds
is a turn about the same topic, not the answer to it. A window shorter than the divisor has no
quarter to express, so its own minimum carries the rule instead.

A node is a place a word can be found and never evidence of how common it is: it repeats the
words of the turns it stands in for by design, so counting it would make every fact a session
closed on look ordinary.

The walk is bounded by a clock as well as by a count, because the volume charges per record and
not per byte: one more record is tens of milliseconds whether it holds one turn or six. A
ceiling in entries alone turns into an unbounded wait as the journal grows. The candidates found
so far are charged against that same clock before another record is read, so a walk never spends
its budget finding hits it then drops unverified.

There are two callers and one walk:

- **The prompt** looks up with the words the person typed, skipping turns the window already
  shows, so a fact said once is carried into a later turn without being repeated.
- **The model** calls `board recall` once it has read the context, which is how a question that
  says "that thing" still finds the thing.

`admit.c` sits between the walk and the prompt and owns one rule: a fact already in front of the
model is not offered again. Coverage is decided by the words rather than by the band, because a
band trusted over its own prose deletes the only copy of a fact as a duplicate of a node that
says nothing. Accepted hits are charged before the window is sized, so the tail that does not
fit is never assembled at all.

## 6. The window and its bounds

The window is the run of turns the prompt may carry, walked back from the newest to a floor and
cut by bytes. It is chosen by bytes rather than by count, so what actually binds is capacity.

| What | Where it lives | What happens at the limit |
| --- | --- | --- |
| turns | the journal, released per session | the volume refuses; the board answers and keeps nothing, and the reading says `REFUSING` |
| index | one chain of `REC_INDEX` records | bounded by `memory.scan` entries and by a clock, not by bytes |
| nodes | the journal; `KNOT_SEED_SLOTS` headers in view | the table drops the oldest header; the node itself stays and is still counted |
| bands | `memory/band-NNNN.txt` | names are dense from one, and the search halves the range instead of walking it |

The band folder is the one place the loop can quietly starve: a seal that cannot name a band
cannot release its session, so the journal stops shrinking and the refusal eventually arrives
with no earlier symptom. A name probe costs the width of the folder, because LittleFS answers
one by walking its directory — so probing the gap one number at a time is quadratic in the band
count. The names are dense from one, so the highest of them is also the count and is found by
halving the range in about ten asks.

The four numbers are the whole of capacity, and they fail in different ways. A reading that
described one link at a time would call the folder healthy right up to the moment the release
stopped.

## 7. The session

A turn is answered inside a session, and a session is the run of turns between an open record
and a seal.

```text
open ──► turn ──► turn ──► fold ──► turn ──► … ──► seal ──► open
         │        │        │                       │
         └────────┴────────┴── window (RAM) ───────┘
 └──────────────────── journal (flash) ────────────────────┘
```

Three units, three lifetimes: a **turn** is one question and its answer; a **session** is a run
of turns, and it outlives a restart; the **journal** is every session the volume has kept, and
it outlives the firmware. The window belongs to the session, the node chain outlives it, and the
record format outlives both.

**Boot reads before it writes.** The newest open record names the session in force, the newest
node names the window's floor, and the index tail is rebuilt from the volume. A record that does
not read whole is where a write was interrupted, and the journal is trimmed there — so the
session a boot recovers is the session that was actually written, not the one that was intended.

**The journal is the record; every other structure is a view.** Emptying the window — by a
restart or by a seal — loses no answered turn, because the journal still holds it. A view that
hits its own bound says so in a reading instead of dropping something silently.

**Membership is earned at commit.** A turn that fails, is cancelled or is stopped was never in
the session, and nothing about it is written down. Commit order is what makes the two readings
agree: the answer leaves before the record is appended, and the return to idle comes after it —
so a host that has the words can stop listening, and a board at idle has already written them.

**Only a seal ends a session.** A restart is not a boundary: the boot adopts the open session
and rebuilds its window from the same records. The session's identity is the epoch, the wall
clock at the open. When the clock has no fix the epoch is absent, and an absent epoch cannot
name a session, so a board that never reached a time server opens one at each boot — the earlier
turns stay in the journal and stay reachable through the index, but they are not the open
window.

**A fold moves the floor; a seal empties the window.** That difference is the whole distinction
between remembering more compactly and starting over.

### The fold

Assembly folds before it answers: it takes the oldest turns as a band, asks the model for a
condensation, and replaces that band with a node.

A fold is its own exchange — a system message, the band's transcript and one instruction — and
it is not a turn: no question from the person, no tools, nothing spoken to the cable. A node and
a band file are written together, because a node is an index into the transcript rather than a
replacement for it. What a fold buys is a cheaper window, never a shorter journal, and the turns
it covers stay indexed, so a question about a folded band can still bring it back.

A fold that leaves no room for even one turn is the one case where the boundary and the fold
coincide: the session ends rather than continuing empty.

### The seal

A session ends on silence, on a person's `close`, on the model's own request, or on a fold with
nothing left to keep. All four take the same path: the remaining window is condensed into a
resume, and one seal record ends the session and opens the next.

A seal is an exchange that does not speak — it folds every turn still in the window, so its
answer becomes the resume rather than a reply. Three guards keep it from costing more than it
returns:

- **Nothing to seal is silence.** A second `close`, or a `close` while a turn holds the core, is
  not a fault; sealing mid-turn would fold a half-built exchange.
- **A window too wide to condense is not sealed.** A seal must fold everything, so a band that
  cannot fit one request is refused rather than half-taken.
- **A failed seal waits for new material.** The silence that asked for it is still there, so a
  blind retry would spend a request on the same failure for every question.

The resume is checked for relevance before it becomes a boundary. A resume that says nothing
about the band it replaces would delete those turns rather than summarise them, and the seal is
refused while the turns stay reachable. Emptiness is not the only failure: a model asked for
standing facts sometimes answers with an acknowledgement, which loses exactly as much and would
otherwise log as a success. Both sides are hashed by the same reader retrieval uses, so "not one
word in common" is the test that already decides whether a recollection is about a question.

### What survives

| Copy | Answers |
| --- | --- |
| the band file on flash | what was actually said, in full |
| the seal node and the chain before it | what the session was about, and where the rest is |
| the card export, when there is a card | the same session as text a person can take away |

The export is rendered from the turn records, not copied from the journal: `session/<epoch>/`
holds `transcript.txt`, `summary.txt` and `meta.txt`, each written under a `.tmp` name and
renamed. It runs after the seal and before the release, so the records it reads are still on
flash, and it does not depend on the band: a band the volume refused still leaves a transcript
on the card. What it is not is a second memory - the board never reads it back, and it answers
from the journal and the band - so a board without a card is smaller rather than incomplete.
The turns leave internal flash only when the node names the band file, because only then does a
copy exist that the release cannot take away. A seal with no band keeps its turns on flash and
says so: a transcript nobody can read is still better than a transcript nobody kept.

A release compacts rather than truncates. The session's turns and index records go; the fold
nodes and the seal are moved to the front of the slice, keeping their prose and their band
names. Their `from`/`to` are zeroed because the turns those offsets named are gone — a later
turn landing in the old byte range must not look as if an old node already carried it. The band
files stay, and every node that named one still names it, so a session's earlier folds are
reachable after the session ends rather than orphaned.

The next session starts from the node chain with the seal as its newest node. It carries the
newest nodes the budget affords, oldest first, each dated when the clock had a fix and each
naming its band when it has one — a node is a reason to go and read the rest, not a substitute
for it. What does not cross is as deliberate as what does: the window, the counters, the turn
identities.

## 8. Records

The frame, the type numbers, the node header and the index layout are owned by
[storage](../../doc/storage.md), because a record written by one build is read by another. The
card's archive is text and does not share the framing: it is an export, not a second journal.

Two rules from the format bind this module's code:

- **A type is added, never widened.** A payload narrowed or widened under the same number would
  be read as a different shape, not as a version. `log.c` therefore defines its numbers with the
  reason beside each one.
- **A payload is never guessed.** A record that is whole but unknown is skipped whole. A turn
  whose length is outside what a turn can be is not a turn.

## 9. The one reading

`memory.cycle` answers the whole loop in one line, in the order it runs:

```text
journal 392 of 12517376 B keeping, 12 turns (2 pending index), 316 bands,
316 nodes (4 in view, newest 1024 B), last lookup 4 of 4 over 12 turns in 31 ms
```

| Field | Means |
| --- | --- |
| `journal U of T B keeping` | bytes written against capacity, and whether the last record was accepted |
| `N turns (M pending index)` | the window in RAM, and how many of them are not yet in the chain |
| `B bands` | files in `memory/` |
| `N nodes (K in view, newest X B)` | nodes in the journal against the headers the prompt carries |
| `last lookup A of B over C turns in D ms` | accepted of offered, the window rarity was measured in, and what it cost |

The line exists because the links are one fact. A folder of three hundred bands reads as healthy
in every per-chain line — the journal is keeping, the nodes are written, the lookups are fast —
while the link that carries the pressure is the one that has stopped: a seal that cannot name a
band cannot release its session, so the journal stops shrinking. The band count costs ten name
asks once per boot and nothing after.

## 10. Changing this module

Four invariants survive any change here, and a test that breaks one is a test that found
something:

1. **A reader and a writer of one format change together.** `format.h` exists so a field cannot
   move on one side alone; a lookup would silently stop finding anything, not fail.
2. **No view grows with the journal.** The window, the node table and the index tail are all
   bounded. A boot scan is the one thing that reads the whole volume.
3. **The clock bounds every walk.** A count bound alone is not a bound on what a person waits
   for, because the volume charges per record.
4. **A refused write is not a lost answer.** Every write path answers whether it landed, and the
   caller keeps answering either way.

## 11. What it does not do

- **No band reclamation by the memory.** A band is the only verbatim copy of the turns it
  covers, so deleting one is deleting memory. The folder grows until the journal's own pressure
  ends it, and the reading above is how that is seen before it hurts. `wipe memory` is the one
  caller that deletes a band, because that verb has decided the conversation is not kept.
- **No index compaction.** The chain is append-only; an entry is never rewritten.
- **No second tokenizer.** A change to `knot_mem_tokens` changes both what is written and what is
  looked up, or it breaks the only reason a literal match works.
- **No semantic recall.** One shared word is coverage and one shared word is a hit. A stub and a
  summary are told apart by whether they share a word, not by whether they agree.
- **No recall across a wipe.** A wiped journal takes its bands and the card's `session/`
  directories with it, so there is nothing left to recall and nothing left unnamed either.
- **No reentrancy.** The page cache, the last-lookup counters and the fold scratch are static.
  The module is called from one thread, inside assembly and inside a tool call, and never
  concurrently.
- **No timer that seals.** A schedule runs tools between turns, but nothing closes a session on
  its own. The boundary is noticed when the next question arrives, and `close` is how a person
  seals a board that will not be asked again.
- **No session identity on the wire.** The caller never learns which session it is talking to, so
  reconnecting is not resuming.
- **No second session and no queue.** One open session, one turn at a time.
- **No complete resume.** A bounded account, checked for relevance rather than for truth.
  Nothing bounded can replace the transcript, and the design does not pretend otherwise.

## References

- [Storage](../../doc/storage.md) — the record format, the two media, and the card's tree.
- [Knot Link Protocol](../../doc/link.md) — `ask`, `close`, `cancel`, and the states a seal walks
  through.
- [Glossary](../../doc/glossary.md) — `turn`, `fold`, `seal`, `node`, `band`, `window`, `resume`.
- `include/knot/memory.h` — the contract, and the reason for each verb's shape.
