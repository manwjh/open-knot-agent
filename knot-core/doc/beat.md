---
title: The beat — what runs between turns
date: 2026-11-05
status: active
device: ESP32-S3 (UNIHIKER K10), 8 MB PSRAM
---

# The beat — what runs between turns

> **TL;DR** — Once a minute, between turns, the board reads a schedule file and runs the tool a
> row names. It never opens a turn, so it can never spend a request or take the answer a person is
> waiting for. No wall clock, no beat; a backlog collapses into one firing; a firing is recorded
> before the tool runs, so a reboot cannot repeat it.

## 1. Where it sits

```text
src/beat/beat.c         the schedule, the last firings, and the one tool in flight
src/beat/beat_math.c    when a row is due, decided from numbers alone
src/beat/beat_parse.c   one line of the file into one row
src/loop/loop.c         the idle state, which is the only place the beat is polled
```

The beat is a third caller of the tool table. The other two are the model, inside a turn, and a
person, over the cable with `call`. It is the only one that has nobody waiting on it, and that is
what every rule below follows from.

## 2. The invariant

**The beat runs a tool and nothing else, and only while the core is free.**

- **No turn.** A scheduled row calls a tool. It never assembles a prompt, never asks the model,
  never writes a turn record. A schedule that could ask the model would be a board spending
  requests while nobody is in the room, and would need an answer to "who reads it".
- **One tool in flight.** The sink every tool writes through is one writer, and each tool keeps
  its progress in its own statics. So a claim in `tools.c` is held by whoever runs a tool outside
  a turn - the cable or the beat - and a turn excludes both by holding the core.
- **Between turns only.** The beat is polled from `idle`, and a question in hand keeps it out. A
  question that arrives while a beat tool is running waits for it, because a tool cannot be
  abandoned half-way.

## 3. The clock

The beat reads `knot_time_epoch`, the wall clock, and nothing else.

- **No fix, no beat.** A board that does not know the hour runs nothing. Running a nine o'clock
  brief at boot because that is when the power came back is a behaviour a person would have to
  learn to distrust.
- **One look a minute.** The clock is compared in whole minutes, not by adding sixty seconds to
  the last look, so a slow loop does not walk the beat further behind on every tick.
- **A clock that goes back is repaired.** A row whose last firing sits in the future is cleared
  and logged, rather than left silent until real time catches up with a firing that never
  happened.

## 4. When a row is due

`knot_beat_check` answers one of four verdicts, and the due point it decided on:

| Verdict | Meaning | What the beat does |
| --- | --- | --- |
| `NOTHING` | not due, or this point is already handled | nothing |
| `FIRE` | due, inside `KNOT_BEAT_GRACE_S` | records the point, then runs the tool |
| `MISSED` | due, and older than the tolerance | records the point, logs it, runs nothing |
| `REWOUND` | the last firing is ahead of the clock | clears the anchor |

Three properties come out of that one function:

- **A backlog is one firing.** The point offered is the newest one at or before now, never the
  oldest missed one, so three hours of a board being off is one run and not one hundred and
  eighty.
- **A calendar row does not drift.** A `daily` row is computed from the local date, so one late
  firing does not move every later one; an `every` row is measured from its last firing, because
  "thirty minutes from now" is what it says.
- **A point is settled once.** Whatever the verdict, the caller writes the point as the new
  anchor, which is what stops a missed firing from being retried for ever.

## 5. The file

`/beat/schedule.txt`, one schedule row per line, read whole at boot.

```text
# refresh the panel every half hour
every 30m board {"op":"state"}
# a brief at nine on weekdays
daily 09:00 mon-fri board {"op":"state"}
# one thing, once
once 1793840400 board {"op":"state"}
```

- `days` is `*`, one name, a range or a list. A word is taken as a day set only when the whole
  word reads as one, so a row that means "the tool called mon" is refused rather than guessed at.
- Times are the board's local hour as `time.utc_offset` gives it. A person writes the hour they
  will be looking at the panel.
- A line that does not parse costs that line and nothing else, and says which line it was. A row
  past the eighth is refused in order for the same reason: a schedule that half runs should say
  where it stopped.
- A row whose tool this build does not offer is a build difference, not corruption: it is kept,
  it fails once with a log line, and it is recorded as fired.

The file is read at boot and again on `board op reload`. That call answers the row count and the
first line the read refused, because a count alone cannot tell "nothing is scheduled" from "what
was written is not a row". Reload is refused while a row is running: the firing is measuring from
the row a reload would replace.

`/beat/state.txt` holds the last firing of each row, by position. It is a file and not a journal
record because the journal records what was said and a firing is something the board did on its
own; and a file is replaced whole, so a cut write costs the anchors and never a turn.

`/beat/history.txt` is the account of what the beat did, one line per event, appended and never
replaced: the epoch, a verb (`run`, `ok`, `fail`, `miss`), the tool, and for `ok` the first line
of the result. A row that ran while nobody was in the room still leaves a line a person or the
model can read back with `fs read beat/history.txt`, in the order the events happened.

### A once row leaves when it is spent

A `once` row that has fired - or been recorded as missed - is spent: it cannot run again, so the
next look removes it from `/beat/schedule.txt` and frees its slot for a later schedule. The
account of it stays in `history.txt`. The file is written back from the bytes that were read, so
a comment, a blank line and a weekday's spelling beside the removed row all survive. A repeating
`every` or `daily` row is never removed; only a `once` row has a point after which it is done.

## 6. What it does not do

- **No prompt and no answer.** A schedule row runs a tool. Asking the model on a schedule is a
  different feature with a different question - who reads the answer - and it is not this one.
- **No scheduled turn.** A row that woke the model to write a post or a mail, deciding at the
  point of firing instead of at the point of writing, is deliberately not this feature. It would
  spend requests with nobody in the room, grant the model unattended authority, and leave a
  result nobody is there to read - a "who reads the answer" question with no answer. A task whose
  content is settled when it is written is a `once`/`daily` row that names a tool with the words
  already in its arguments (a draft kept in `notes/` and read by the tool); only a task that must
  compose from the moment it fires needs the model, and that belongs on a host where a person
  watches the result, not on a board left alone.
- **No cron.** Three kinds cover a board on a desk, and `* * * * *` is neither writable over a
  serial cable nor readable back.
- **No second-per-minute precision, and no claim of one.** A schedule row fires within a minute
  plus the loop's own delay. A tolerance of `KNOT_BEAT_GRACE_S` is what makes that honest.
- **No watcher on the file.** An edit takes effect on `board op reload`, not the moment it lands:
  the reader is the loop, and a loop that re-read the volume every minute would spend a flash
  read on a file nobody changed.
- **No resume of a tool.** The point is recorded before the tool starts, so a reboot during a
  run loses that run and does not repeat it. A schedule that fires twice is a side effect done
  twice, and only the person could notice.
- **No daylight saving.** The offset is a fixed number. In a zone that shifts twice a year, a
  local hour moves twice a year with it and the offset has to be changed by hand.

## References

- [Memory](../src/memory/README.md) — turns, the seal, and what a restart keeps.
- [Glossary](glossary.md) — `beat`, `row`, `firing`, `grace`.
- `src/beat/beat.c`, `src/beat/beat_math.c`, `src/beat/beat_parse.c`.
