---
title: The remind tool — the schedule in a person's words
date: 2026-11-23
status: active
device: ESP32-S3 (UNIHIKER K10), 8 MB PSRAM
---

# The remind tool — the schedule in a person's words

> **TL;DR** — `remind` is one tool that turns a person's hour into a row of the beat's schedule.
> `add` takes a gap, a local hour, or an hour every day and does the epoch arithmetic, the timezone
> offset and the file write the model should never do by hand; `list` reads the active reminders
> back; `cancel id` drops exactly one without disturbing the rows around it.

## 1. Why it is one tool

A reminder is a `voice` row of `/beat/schedule.txt`:

```text
once 1795482000 voice {"op":"ring","name":"remind","text":"meeting","id":"r1793840400"}
```

The beat already runs that row at its hour and reaps it when it is spent. What the beat does *not*
do is decide what that hour is: an `once` row wants an epoch second, a `daily` row wants a local
`HH:MM`, and the two cannot be written by the same rule. A model told "remind me in ten minutes"
had to query the clock, subtract the offset, and write the file itself - four calls that drift.

`remind` folds that into one domain. One tool, three verbs, no half-written rows:

| Verb | Field | What the model says | What the tool writes |
| --- | --- | --- | --- |
| `add` | `when "+10m"` | a gap | `once <now+600> voice …` |
| `add` | `at "2026-11-24 09:00"` | one local hour | `once <epoch> voice …` |
| `add` | `daily "09:00"` (+ `days`) | an hour every day | `daily 09:00 voice …` |
| `add` | `ring "alarm"` | the tune at the hour | `voice {"op":"ring","name":"alarm",…}` |
| `add` | `text "meeting"` | the words after the tune | `voice {…,"text":"meeting",…}` |
| `list` | — | read them back | the active reminders, by id |
| `cancel` | `id` | drop one | the row gone, anchors moved |

## 2. The tune names the event, the words follow

The row asks the voice tool's `ring` verb, not `say`. A ringtone is a short tune the board makes
out of its own sine table, so an alarm sounds on a board with no card and no file - the one sound
the schedule must not be able to lose. Five names, one event each:

| Ring | Event |
| --- | --- |
| `alarm` | an alarm: an urgent, repeated beep |
| `remind` | the default: a single struck bell |
| `notify` | a message, or the agent has something to say |
| `warn` | an error or a warning |
| `call` | a call request or the agent calling |

The words in `text`, when there are any, are said once the tune has rung, never over it. A
reminder with no `text` is the tune alone. The ring defaults to `remind`; a name outside the five
is refused at `add` rather than found missing at the hour.

The melodies are the same ones `tester/audio/gen_rings.py` synthesises as WAVs, so the preview a
person hears and the tune the board makes agree; the board's version has no overtones, which is
the price of no file to read.

## 3. The hour a person reads is the hour that fires

The one conversion the tool owns is the local hour into an epoch second. The forward half of the
calendar pair in `src/context/now.c` is written here as `days_from_civil`, so a board with no
timezone table turns `2026-11-24 09:00` into an epoch with `knot_local_offset()` alone. The
`daily` form needs no conversion at all - the beat reads that hour locally - so a reminder named
in local time stays local from the call to the firing.

Three refusals keep a reminder honest: no clock, no reminder (a board that does not know the hour
must not promise one); an hour already past is refused; and one of `when`, `at`, `daily` is
required, exactly one, so two hours are never reconciled by guesswork.

## 4. The id is the tool's, not the row's

The schedule's identity is a row *number*, and `state.txt` anchors each row by it. A reminder the
model might cancel cannot borrow that number - a row inserted above it moves the anchor. So the
tool writes its own id into the row's arguments:

```text
once 1795482000 voice {"op":"ring","name":"remind","text":"meeting","id":"r1793840400"}
```

`voice` reads the `name` and `text` and ignores the id, so the firing costs nothing. `list` reads
the id back from the beat's in-memory row; `cancel id` walks the file for the row that carries it.
Because the id rides *inside* the row, it survives a reload and a reboot and does not depend on
where the row sits.

## 5. `cancel` moves the anchors

Removing a row from the middle of the schedule would shift every later row's position, and the
`state.txt` anchors are indexed by position. `cancel` rewrites both files in one pass: the target
row leaves the schedule, and every anchor after it is rewritten one index down, so a later
`every`/`daily` row keeps the firing it has already recorded. The two writes happen together, then
`knot_beat_reload()` re-reads what was written - the same path a cable edit takes.

## 6. The bounds

- Eight rows is the schedule's cap; a ninth reminder is refused rather than silently dropped.
- The reminder text rides inside the schedule row's argument cap (`KNOT_BEAT_ARGS`), so a text
  that will not fit is refused rather than cut.
- The tool needs no device of its own - it is offered on every build. The firing it schedules
  needs the speaker and the wire, which are the `voice` row's problem, not the reminder's.
