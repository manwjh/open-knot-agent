---
title: Storage — the two media, the journal, and the card's tree
date: 2026-11-04
status: active
device: ESP32-S3 (UNIHIKER K10), 8 MB PSRAM
---

# Storage — the two media, the journal, and the card's tree

> **TL;DR** — Two filesystems behind one routing layer. Internal LittleFS (`knotfs` at
> `/flash`) holds the journal, `prompt/`, `skills/`, `notes/`, `memory/`, `beat/` and the boot
> logs; the TF card (FAT at `/sdcard`, optional at boot) holds `voice/`, `inbox/`, `session/`,
> `tmp/` and `photos/`. This page owns the one thing that outlives a firmware build: the record format,
> the directory tree, and what a boot and a close are allowed to touch.

## 1. Where it sits

| | Internal flash (`knotfs`) | TF card (FAT) |
| --- | --- | --- |
| partition / medium | `knotfs` LittleFS | removable TF |
| mount | `/flash` | `/sdcard` |
| journal | `journal.bin` (a sealed session's turns are released, never the file) | — |
| paths | `prompt/`, `skills/`, `notes/`, `memory/`, `beat/`, `logo.hex`, `boot*.log` | `voice/`, `inbox/`, `session/<epoch>/`, `tmp/`, `photos/` |
| boot without it | core does not start | boots with less: voice, inbox and the session export are off |
| format | LittleFS `format_if_mount_failed` on a bad mount | cable: `format sd`; never automatic on boot |
| clock | the flash controller's | a ladder, `KNOT_BOARD_SD_SPI_KHZ_MAX` down to `_MIN`, reported by `knot_sd_khz` |
| arrival | always | tried at boot, and on demand: there is no card-detect line, so a card put in afterwards is a `board op=card` away (which mounts it) |
| lending | never | can be lent out as a block device - card initialised, filesystem gone - for a caller that speaks sectors (a USB drive). One owner at a time: `knot_sd_mount` refuses while it is out |

NVS (`0x9000`, 24 KiB) is settings, not either filesystem: see `knot/settings.h`.

## 2. Routing

A path whose first segment is `voice`, `inbox`, `session`, `tmp` or `photos` lives on the TF card;
every other path lives on internal flash. The `fs` tool resolves paths by the same rule.

## 3. The invariant

**A journal record arrives whole or it does not arrive.**

```
record = type(u32) | len(u32) | crc32(u32) | payload[len]
```

The frame belongs to the medium, not to any one record type, so one scan proves the whole
file and no reader carries a torn-write story of its own (`src/memory/records.h`).

**Arriving includes being committed.** The filesystem that holds the journal keeps written
bytes in a cache and commits them on a sync or a close, and `journal.bin` is never closed:
the volume layer therefore commits after every append and after every truncation. Without
that step a record is on the volume in name only, and a session short enough to fit in one
cache block loses every record it wrote at the next reset.

Named files have one writer. A writer that needs whole-or-nothing across a power cut writes a
temporary name, flushes, then renames; the session archive is the caller that does, and its
files are the ones whose real name is proof they finished: `transcript.txt`, `summary.txt` and
`meta.txt` are each written as `.tmp` and renamed, and a transcript whose committed length
differs from what the writer streamed is deleted rather than left in place. A cut leaves a
session directory absent or whole, never one that reads as a session and stops half a sentence
in. The other named files are small enough that their writers replace them in place, and a
caller that needs one again can ask for it again; initialisation only creates names that are
absent and never overwrites one.

## 4. The journal's format

One append-only file on internal flash. Nothing is removed from it in place; what leaves the
prompt is folded into a node or archived to the card.

| Type | Value | Payload | Written by |
| --- | ---: | --- | --- |
| — | 1, 2, 4 | a turn, a condensation and a close, in an older shape | no longer written or read: skipped whole |
| `REC_OPEN` | 3 | `u32 epoch` | boot, and after every close |
| `REC_INDEX` | 5 | `u32 prev, u8 turns, per turn …, per token …` | every sixth turn, and when a node is written |
| `REC_TURN` | 6 | `u32 epoch, u16 qlen, q, a` | an answered turn written before type 15; still read, with the width estimated |
| `REC_TURN_WIRE` | 15 | `u32 epoch, u16 qlen, u16 wire, q, a` | every answered turn written by this build |
| `REC_SEED` | 11 | node header, text | a condensation when the window outgrows its budget |
| `REC_SEAL` | 12 | node header, text | a session that ended or was asked to |
| `REC_SEED_PATHED` | 13 | node header, `u8 name_len, name`, text | a condensation whose band file is on the card |
| `REC_SEAL_PATHED` | 14 | node header, `u8 name_len, name`, text | a seal whose band file is on the card |

**A type is added, never widened.** The journal outlives a firmware build, and an older
build meets an unknown type by skipping it whole; a widened payload would be read as a
differently shaped record. The numbers in use are therefore not contiguous: 1, 2, 4 and 7 to 10
belong to builds that wrote them, and 15 is the turn that carries its escaped width.

`wire` in `REC_TURN_WIRE` is the JSON-escaped length of the question and the answer together:
what the turn will cost the next prompt on the wire. The prompt budget charges that width rather
than the raw bytes, so a quotation mark is counted as the two bytes it becomes. A type 6 turn
has no width; the reader measures it once and charges the result, and a board upgraded across
the change budgets its old turns the same as its new ones.

A node carries a **14-byte header**, in the order a reader needs it:

| Offset | Field | Holds |
| ---: | --- | --- |
| 0 | `from` | journal offset where the band begins |
| 4 | `to` | journal offset one past where it ends |
| 8 | `epoch` | when the node was written, 0 for no clock |
| 12 | `len` | text length, which for a pathed node skips the name |

`from` and `to` are **journal offsets**: a turn's identity on the volume is where its bytes
live, so a band is a byte range. The chain is the order of the journal rather than a pointer
inside the node: the boot scan reads front to back and appends to its table as it goes, so the
node before this one is the entry that went in before it, and the count of turns a node folded
is the window's own counter rather than a stored field. `REC_SEED` moves the window's floor and
leaves the session running; `REC_SEAL` takes over every turn and ends the session. Both share
the header; only the reader's consequence differs.

The index is records in the same journal, not a second file:

```
u32 prev | u8 turns | per turn: u32 off, u16 len, u8 tokens | per token: u32 hash, u16 len
```

`prev` names the record before it, so a lookup walks the chain backwards from one offset
(`knot_log_index_tail`) and needs no other state. Records are batched over six turns — about
one sector — rather than written per turn, which keeps the flash from paying index writes for
every exchange. The batch is still an index page before it is written, so a lookup reads the
turns in it from RAM first: a fact said a minute ago is findable in the turn after it was
said, not only once six have accumulated. A hash only narrows; the bytes at the offset decide.

A batch that never filled lives in RAM only, so a reboot between two batches leaves its turns
in the journal and out of the chain. The boot that adopts the volume therefore indexes what the
unwritten batch held before the first append lands, and a run of turns longer than one batch
means index records are gone rather than unwritten - which the boot says out loud instead of
claiming coverage it does not have.

## 5. The card's tree

```text
/flash/
├── boot.log, boot.prev.log     the current boot's lines, and the one before
├── journal.bin                 the journal: one append-only file
├── logo.hex                    the boot mark, seeded from the built-in bitmap
├── prompt/                     policy (SOUL, AGENTS, USER) + derived (env, skills, tools)
├── skills/<name>/SKILL.md      one directory per skill
├── notes/                      the model's own place, named in the `fs` summary
├── memory/band-NNNN.txt        a folded band's transcript, read-only through `fs`
└── beat/                       the schedule, the point it last ran, and what it ran — the first two edited over the cable

/sdcard/
├── voice/rec/<day>/<HHMMSS>.wav
├── voice/rec/noclock/<uptime>.wav
├── voice/play/<name>
├── voice/events.txt            one clue per finished meeting or translation, newest at the end
├── voice/meet/state            the open meeting's folder, or nothing
├── voice/meet/<day>/<HHMMSS>/<HHMMSS>.txt
│                              one line of minutes per settled sentence, named
│                              for the clock; a long sentence continues in
│                              <HHMMSS>-2.txt and so on
├── voice/meet/<day>/<HHMMSS>/summary.txt
│                              the background summary: gist, topics, names,
│                              decisions, actions, open questions
├── voice/meet/index.txt        <when> <folder> <gist>, newest at the end
├── voice/meet/pending.txt      folders still owed a summary
├── voice/tr/<day>/<HHMMSS>.txt one translation session: the target, then each
│                              sentence and the translation that came back
├── voice/tr/noclock/<ms>.txt   the same, when the board had no wall clock
├── voice/tr/state              the resume state: the language pair and the
│                              transcript, so re-entering resumes the record
├── inbox/                      the tool's receipts, pruned to the newest eight
├── session/<epoch>/            one sealed session, as text
│   ├── transcript.txt          the turns, in the band's own `[date] q\na` shape
│   ├── summary.txt             the resume the next session starts from
│   └── meta.txt                format, epoch, sealed, turns, bytes, crc32
├── photos/                     every photograph the camera took
│   ├── <stamp>-<n>.jpg         one JPEG, named for the clock (`boot-<n>` when none)
│   ├── <stamp>-<n>.thumb.rgb565 the panel's copy: raw RGB565, panel width by
│   │                           eight text rows, no header
│   └── index.jsonl             one line per photograph: path, hour, description
└── tmp/                        scratch; the model may write and delete freely
```

Nothing else is defined. A path outside this tree belongs to the person or the model if they
create it; a boot neither removes it nor depends on it.

**Nothing is created without a named writer, and nothing is destroyed without being named.**
A folder nothing writes is not created: it would occupy the person's view, look like a
feature, and be wrong the first time they used it. That is why `init` and `wipe` are two
verbs rather than one call with a `force` flag — a `force` flag would put the destructive path
one boolean away from the boot path, and the boot path runs unattended on every power loss.

`knot_card_init` runs on every boot, creates only what is absent, and treats `EEXIST` as
success. No stamp file, no version marker: the tree is its own proof of completeness, and a
person who deletes `prompt/` gets it back, empty, at the next boot.

## 6. Lifecycle

### Boot

The journal is scanned whole before anything is appended: offsets, lengths, the newest node
header, the floor it moved to and the index tail are rebuilt from the volume. **A record is
real only if it reads whole and adds up**; the first one that does not is where a write was
interrupted, and the journal is truncated there before anything else is appended.

### Session end

The lifecycle belongs to [memory](../src/memory/README.md); what belongs here is what a seal leaves on the
volume. A seal writes its band to `memory/band-NNNN.txt` and then appends the node that names
it, so a node always points at a transcript that is already there. Release follows the name:
a session's turn records leave internal flash only when the node names a band file, because only
then does another copy exist. A seal with no band releases nothing and keeps its turns on flash.

The card gets a different copy, and it is an export rather than a second journal: the session's
turn records are rendered as text into `session/<epoch>/transcript.txt`, the resume becomes
`summary.txt`, and `meta.txt` says which session it is and carries the CRC32 of the transcript.
The directory is named for the epoch the session opened at; when the board had no clock and the
name is taken, the writer appends `-2`, `-3`, ... rather than overwrite the session before it.
Nothing is copied from the journal's frame format, so a card read on a laptop needs no reader
from this repository.

The export does not depend on the band: a band the volume refused still leaves a transcript a
person can take away, while the turns stay on flash because there is no band to release them
against. And it does not turn into a restore path - the card holds what a person takes away,
the journal holds what the board answers from.

A session may have written fold nodes before it sealed; those nodes are the only names their
band files have. Release therefore compacts the session rather than truncating it whole: the
turns and index records go, and the fold nodes and the seal are moved to the front of the slice.
The moved nodes keep their prose and their band names, and their `from`/`to` become zero because
the turns those offsets named are gone; a later turn landing in the old range is then not
mistaken for one the band already covers.

### Wiping

`wipe memory` clears the whole fact: `knot_log_reset()` truncates the journal,
`knot_log_bands_clear()` removes `memory/band-*.txt`, and `knot_log_archive_clear()` removes
every `session/` directory. A fresh session is opened after the truncation, because a clean
boot has one and the board is still answering; the next turn seals and exports as usual. A
person who asks the board to forget should not have to know which medium kept which half. A
removal that cannot finish names the directory it could not take and the wipe fails rather than
reporting a partial forget as done.

### Cable

| Verb | Effect |
| --- | --- |
| `wipe card` | Clear declared dirs on **both** mounts, re-seed policy on flash |
| `format sd` / `format tf` | FAT-format TF, recreate TF dirs (destructive) |

## 7. What it does not do

- **No in-place rewrite and no compaction.** A record is written once; reclaiming space is a
  task for whoever decides the journal is too large, not a background job.
- **No second journal.** Sessions and the index are records in the same file, sharing one
  append path, one checksum and one boot scan.
- **No automatic mount of a card inserted at runtime.** A board that boots without TF stays
  without one until `board op=card` mounts it; there is no card-detect line to act on.
- **No version stamp on the volume.** The record types are the version, and an unknown type is
  skipped whole. The archive's `meta.txt` carries `format 1` for the same reason: the reader is
  a person or a script, and neither can be asked to guess.
- **No retention.** The archive is a copy, not the only one: the band on flash holds the same
  transcript, so a full card is a card to empty rather than a reason to delete a session nobody
  chose to lose. `wipe memory` is the explicit verb that does. A card that fills is said in the
  log on the next seal.

## References

- [Port](port.md) — the `store.h` surface a new board fills.
- [Memory](../src/memory/README.md) — what a seal writes, and what the next session starts from.
