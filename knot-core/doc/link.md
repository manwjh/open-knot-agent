---
title: Knot Link Protocol
date: 2026-11-02
status: active
device: ESP32-S3 (UNIHIKER K10), 8 MB PSRAM
---

# Knot Link Protocol

> **TL;DR** — One frame per line, and `\n` is the boundary: no frame carries
> a length or a magic number. Four fields (`t`, `k`, `id`, `v`) carry a session,
> the board's own log text rides the same UART unparsed, and the same frames travel
> over a socket without anything above the transport knowing which. A turn has one
> owner, and a frame is written whole or the connection dies with the half line.

## 1. Where it sits

```text
include/knot/frame.h             ← the four widths and the line limit
      ↑
src/wire/frame.c                 ← escape, compose, the limits lookups
src/wire/session.c               ← a turn on the wire: ask, cancel, close
      ↑
platform/esp32/io.c              ← UART0: frames and log text interleaved
platform/esp32/netlink.c         ← TCP 7373: frames only
tools/knotlink/{frame,link,port}.py ← the host end
```

The link is the only interface the board has at the frame level: there is no display keystroke path and
no file transfer that does not go through a tool. Everything a person can do — ask,
provision, call a tool, look at the panel, wipe the card — is a frame.

## 2. The invariant

**A line is a frame, and a frame is written whole.**

```
{"t":"<type>","k":"<channel>","id":"<chan>:<turn>","v":"<value>"}
```

| Rule | Why |
| --- | --- |
| `\n` is the whole delimiter | a reader that needs a length prefix would need a second implementation of what a line is |
| an over-long frame is dropped whole | a half line is never interpreted, so a parser cannot be fed half a value |
| a line that does not open with `{` is text | the board's log rides the same UART, and it is often the one line that explains a failure |
| a short write takes the connection down | the rest of the line followed by the next frame's first byte would mean neither |
| one turn, one owner | the core issues the `id`; an `ask` while a turn is open is refused `busy` |
| text is never parsed as a frame, and a frame never echoed as text | one rule, two directions |

## 3. Interface

### The frame

| Field | Meaning | Limit |
| --- | --- | --- |
| `t` | frame type | 16 B |
| `k` | channel the app opened | 32 B |
| `id` | turn identity, `<chan>:<turn>`, issued by the core | 32 B |
| `v` | the payload | 767 B (the `char v[768]` field includes the NUL) |

Line limit including `\n` is 1,024 B. Escapes are `\\`, `"`, `\n`, `\t`, `\r`;
other control characters are stripped on both ends. `k` and `id` are optional on the way
in, and a frame that omits `k` joins channel `c0`.

### Transport

The same frames travel three ways, and nothing above this section can tell which:

| Face | Carrier | What crosses it |
| --- | --- | --- |
| cable, when `KNOT_BOARD_CABLE_LINK=1` | UART0, 115200 | frames and the board's log text, interleaved |
| socket | TCP, port 7373 | frames only |
| page | HTTP, port 80 | frames only, polled by a browser the board serves |

The K10 defaults to `KNOT_BOARD_CABLE_LINK=0`: BLE provisions it and TCP carries
KnotLink, while USB Serial/JTAG remains available for logs and flashing. A
rescue build may restore the cable face by setting the macro to 1; the protocol
above the channel is identical either way.

The page is a board's, not the core's: a board with flash to spare embeds
`web/chat.html` and answers a few reads (`/api/rows?since=N`), and the rows it
returns are the same frames the cable carries. A question from the page is the
same turn an `ask` frame opens, through `knot_session_ask`; the HTTP server
decides nothing about a turn.

The enabled cable and socket faces feed one line buffer in the core, so a line
belongs to the face that opened it and the other is left unread until that line ends. The
page has no line of its own - it reads committed frames and asks in text. The socket face serves
one peer at a time: a second peer is accepted and closed at once rather than told
`busy` for every question it asked. A peer that attaches is sent the same `ready` the
cable was given at boot, on its own socket. The socket port opens when the Wi-Fi station has an
address and closes when it loses one.

### Session frames

`ask` goes up with `cancel` beside it, `delta` and `say` come down, and `state`
reports where the turn is.

| `t` | Direction | `v` | Meaning |
| --- | --- | --- | --- |
| `ask` | app → core | the question | opens a turn; the core answers with the assigned `id` on the first `state`; empty re-sends the words a failed turn kept |
| `cancel` | app → core | empty | ends the open turn; the answer is `err` carrying its `id` |
| `close` | app → core | empty | seals the session now, as a silence would; no reply |
| `delta` | core → app | a text fragment | append it; fragments arrive in order and may split a UTF-8 character |
| `drop` | core → app | empty | forget the fragments of this turn so far: the step that streamed them was not the answer |
| `say` | core → app | the whole answer, in chunks; an empty chunk ends it | replaces anything the deltas spelled; the answer is whole at the empty chunk |
| `state` | core → app | `<state> <step>` | one line per state entered; `execute` repeats while a tool runs |

### Rows the app owns

`get`, `set` and `reset` are served by `src/settings/`, because the configuration
table is the product's; `wipe`, `format`, `ap`, `view`, `call`, `app` and `res`
are served by the same console, but their vocabulary belongs to the board. A build
without a handler for any of them still has a working link.

| `t` | Direction | `v` | Meaning |
| --- | --- | --- | --- |
| `get` | app → core | setting name | ask for one setting |
| `set` | app → core | `name=value` | write one setting |
| `cfg` | core → app | `k` names the setting, `v` its value | the answer to `get`, `set`, `reset`, `wipe` and `format`; a whole-table reset answers `k=reset`, `v=all`, a wipe `k=wipe`, a format `k=format` |
| `reset` | app → core | a setting name, or empty for the whole table | return settings to their defaults |
| `wipe` | app → core | `settings`, `memory`, `card` or `all` | destroy what the scope names |
| `format` | app → core | `sd` or `tf` | FAT-format the removable card and recreate its tree; internal flash is untouched |
| `ap` | app → core | empty, `add <ssid> [pass]`, or `forget <ssid>` | read or change the saved networks; `add` needs no join first |
| `cfg` | core → app | `k=ap`, `v` the answer | the list as names in try order, one per line, or what the change did |
| `view` | app → core | empty | the panel's text, as the board draws it |
| `view` | core → app | one row and its line break per chunk, then an empty chunk | the answer, in as many rows as the panel holds |
| `call` | app → core | `<tool> <args>`, the JSON object a model would send | run one of the board's tools outside a turn |
| `tool` | core → app | one chunk of the tool's words, then an empty chunk | the answer to `call` |
| `app` | app → core | empty | read which page is up and its lifecycle; never a change |
| `app` | core → app | `k` the app name, `v` `<name> <state> [pending <name>]` | the answer; `pending` names a switch the loop has not taken yet |
| `res` | app → core | empty | read what each app declares and what it holds now |
| `res` | core → app | one row per app, then an empty row | `v` is `<name> holds <held> of <decl>`, both masks in bit order |
| `ready` | core → app | version | the interface is up, so the board is listening |
| `meeting` | app → core | `status`/empty, `start`/`on`, `stop`/`off`, `toggle` | read or change the meeting; a start or stop is a request the loop takes on its next step |
| `meeting` | core → app | `on, <folder>`, `off`, or either with `, closing`/`, starting` | the state after the request; ask again to see the page settle |
| `mic` | core → app | `listening`, `recording <path>`, or `off` | the microphone changed state; never a reply |
| `play` | core → app | `playing <path>` or `stopped` | the speaker changed state; with `voice.save` on, the TTS answer is `/voice/play/tts.wav`, a path like any other, and is never the reply itself |

`meeting` `start` enters the meeting page and opens its folder. A fresh page
comes up idle, and a paused meeting resumes on entry; the status word is
`IDLE` until a start when there is nothing to resume. `stop` closes the folder
but leaves the page up, so the same key can start again, with the rows it drew
still readable. `toggle` is the single-press meaning. The page's A key opens
the ear (start or resume) and closes it (pause); B short is the same
pause/resume. A start is refused while the ended page's summary is still being
written, so the page is not cleared under it. Leaving the page pauses rather
than ends - the folder and its state file stay for the next entry - and only
`stop` closes the folder. The row is an answer to the request, not a promise
that the folder is already open or closed:
the loop owns the page, so a caller that needs that fact asks `meeting` again
(or reads `/api/app` from the page).

`mic` and `play` are the two session rows never asked for. Each is emitted once
per transition, from the loop, so neither can arrive mid-turn nor be lost while
the other direction is busy: the state is already in force when the frame leaves.
The level and thresholds `mic` does not carry are what `call voice {"op":"status"}`
is for — they change every 30 ms and the cable is not a telemetry channel. Each
frame is also logged, so a host that attached afterwards can still see it happened.

`cfg` with `k=prompt.boot` is the other unsolicited row: the prompt files' state,
sent at boot and to each socket peer rather than asked for. It is a `cfg` so a host
that does not know it still parses the line, and a request that names no key must
not take it for an answer.

## 4. Lifecycle

### A turn on the wire

A question, one tool call, the answer — copied from a run, not written by hand.
`decide` appears twice: once to choose the tool, once to judge what came back. Step
numbers are a counter, not a clock, and they may jump when a step did work without
changing state.

```
→ {"t":"ask","k":"c0","v":"What is stored on the board?"}
← {"t":"state","id":"c0:0","v":"assemble 1"}
← {"t":"state","id":"c0:0","v":"request 2"}
← {"t":"state","id":"c0:0","v":"streaming 3"}
← {"t":"state","id":"c0:0","v":"decide 7"}
← {"t":"state","id":"c0:0","v":"execute 8"}
← {"t":"state","id":"c0:0","v":"execute 13"}
← {"t":"delta","id":"c0:0","v":"no facts stored yet\n"}
← {"t":"state","id":"c0:0","v":"assemble 14"}
← {"t":"state","id":"c0:0","v":"request 15"}
← {"t":"state","id":"c0:0","v":"streaming 16"}
← {"t":"delta","id":"c0:0","v":"No facts are"}
← {"t":"delta","id":"c0:0","v":"stored yet."}
← {"t":"state","id":"c0:0","v":"decide 18"}
← {"t":"state","id":"c0:0","v":"commit 19"}
← {"t":"say","id":"c0:0","v":"No facts are stored yet."}
← {"t":"say","id":"c0:0","v":""}
← {"t":"state","id":"c0:0","v":"idle 20"}
```

`execute` repeats while the tool runs: a tool that answers `RUNNING` costs one frame
per step, and the last one carries its output.

**`say` carries the answer, `idle` carries the promise.** The answer leaves in
chunks of at most 384 B and an empty chunk ends it, so a host knows the words are
whole without waiting for them to be written down: `say` leaves before the append,
`idle` after it. A stream cut before its end never carries the empty chunk: the turn
ends with `err` naming what stopped it, and nothing is written down, because a
sentence that stopped in the middle is not an answer the board can keep. A turn whose
window has outgrown the budget condenses the oldest turns first: that condensation is
itself an exchange, so it commits and returns the loop to `idle` with no `say` at all.
A reader that takes a bare `idle` for the end of the turn misses the answer, which
arrives later under the same turn id, and a reader that asks again before the turn's
own `idle` is refused `busy`.

**A fragment is provisional.** `delta` exists so an answer can be read while it is
still arriving, and the turn may yet decide that a fragment was not part of the
answer: a first step that called no tool is asked again with a nudge, and a socket
that dies mid-sentence is retried with the same words. `drop` says so — everything
streamed under this turn id so far is disowned, and the reader goes back to where
the fragments began. The committed `say` is still the only authoritative text; a
reader that ignores `drop` will print a discarded step and then, because it already
spoke, skip the answer.

### Cancel

`cancel` is honoured at a state boundary, not where the row is read, because a tool
mid-poll cannot be unwound: a stop during `execute` lands when that poll answers. A
stop with nothing open is silence rather than a refusal — a button pressed twice is
not a fault. The words are dropped, not held, so a bare `ask` afterwards does not
resume what was just stopped; a turn that failed keeps them, a turn that was stopped
does not.

### Close

`close` is the boundary a person names instead of waiting for silence to name it:
the core seals the session exactly as an idle timeout would, so the seal is itself
an exchange and ends at `idle`. It is silence rather than a refusal when a turn
holds the core — the records of a turn still running are not written yet — and when
the session holds nothing that would fold into a resume.

### Framing on the way out

`delta` values are sent in chunks of at most 384 B (`EMIT_CHUNK`), cut on a
character edge, so a receiver never holds a frame larger than the limit and never
receives a chunk that ends inside a multi-byte character. `say`, `view` and `tool`
close their stream with an empty chunk: a reader must not have to know how many
chunks an answer took, nor how many bytes forty CJK columns cost.

### Settings over the cable

Three rules make the cable the only provisioning route the board needs:

- **Secrets never echo.** `wifi.pass` and `llm.key` read back as `***`; an unset one
  reads back empty.
- **A write lands between turns.** `get` is served at any time; `set`, `reset`, `ap`
  and `format` answer `err` with `busy` while a turn is open, because that answer was
  given under the old settings.
- **A refusal says why.** `err` carries `<setting>: <reason>`.

`call` is the agent's own tools, asked for by a person: the board runs the tool it
would have run for a turn and streams the words back, so "the model says the file is
missing" can be reproduced without spending a turn on it. The name is the tool's
name and the arguments are the model's JSON, untranslated. A `call` while a turn is
open is `busy`; a tool that returns `RUNNING` is driven here — `poll` every 10 ms for
up to 25 seconds.

## 5. Failure and refusal

| Condition | Result |
| --- | --- |
| a frame past a field limit or the line limit | dropped whole, nothing interpreted |
| a line that is not a frame | passed through as text (the log) |
| a short write | the connection goes down with the half line; the socket port listens again on the next step |
| a socket peer that says nothing for ten minutes | closed |
| a second socket peer | accepted and closed at once |
| `ask` while a turn is open | `err … busy` |
| `ask` with nothing held | `err … empty question` |
| `close` while a turn holds the core, or with nothing to seal | silence |
| `format` outside `sd`/`tf` | `err … say sd or tf` |
| `err` | a malformed frame, an unknown type, a turn already open, a transport failure; carries the turn `id` when there is one, and the turn is dropped so nothing half-answered enters the journal |
| a turn a person stopped | `err` with `cancelled` |
| a tool past its deadline | not a turn failure: its result carries the note and the model reads it |
| a call naming a tool the board does not offer | not a turn failure: a `tool` row carries the refusal and the list, and the turn goes on |
| a call whose arguments were cut at the response limit | not a turn failure: a `tool` row carries the refusal, the model reads why, and the turn goes on |
| `ask` before the settings rows are served | `err … not ready` |
| the start of a request cannot be made | `err` names which of four problems it is: no clock, no link, a `llm.base` that will never become a request, a request already open |
| `view` on a board with no panel | `err … no panel` |
| `call` with an unknown tool | `no such tool`; a tool's own refusal stays in its `tool` chunk |
| `call` past its wait | `err <tool>: did not finish: the tool is still running` |
| `call` with arguments past `KNOT_ARGS_MAX` | `arguments too long`; the call is failed and the connection stays open |

The `not ready` case is about timing: a board serves its settings rows before it
opens its storage, so an `ask` in that window is refused. Holding it would mean
answering later with a journal that was not there when the question was asked, and
dropping it silently would leave the host waiting for a turn nobody started.

## 6. Code map

| File | Lines | Holds |
| --- | ---: | --- |
| `include/knot/frame.h` | 21 | the four widths, the line limit |
| `src/wire/frame.c` | 128 | the escape, the composition, the limit lookups |
| `src/wire/session.c` | 396 | `ask`, `cancel`, `close`, `state`, `delta`, `say`, `EMIT_CHUNK` |
| `platform/esp32/io.c` | 306 | UART0, the log interleave, the cable wait |
| `platform/esp32/netlink.c` | 244 | TCP 7373, one peer, the idle timeout, `prompt.boot` on attach |
| `src/settings/console.c` | 606 | `get`, `set`, `reset`, `wipe`, `format`, `ap`, `call`, `view`, `app`, `res` |
| `src/loop/loop.c` | 2,274 | which state emits which frame |
| `tools/knotlink/frame.py` | 166 | the escapes, the four limits, `encode` and `decode` |
| `tools/knotlink/link.py` | 423 | cutting a cable into rows, the session's start, `prompt.boot` |
| `tools/knotlink/port.py` | 318 | serial, socket and virtual transports, `7373` |

## 7. Numbers

| Limit | Value | Where |
| --- | ---: | --- |
| `t` / `k` / `id` / `v` | 15 / 31 / 31 / 767 B decoded (fields 16 / 32 / 32 / 768 B include the NUL) | `frame.h` |
| one line, `\n` included | 1,024 B | `frame.h` |
| one `delta` chunk | 384 B, cut on a character edge | `session.c` |
| socket port | 7373 | `knot_board_config.h` |
| socket idle timeout | 10 min | `netlink.c` |
| `call` polling | every 10 ms, up to 25 s | `console.c` |
| cable baud | 115200 | `knot_board_config.h` |

One `ask` costs one frame up and, in a turn with no tool call, six `state` frames,
two `say` frames and the `delta` frames the body's length decides.

## 8. What it does not do

- **No encryption.** The socket is the cable without the cable, for the same desk,
  and it carries what the USB port already carries in clear text.
- **No keep-alive.** Presence is what `ready` says once at boot; after that the link
  is quiet until a turn, and a host that wants to know the board is alive asks it
  something.
- **No length prefix, no magic number, no binary payload.** One line, four string
  fields, and escapes.
- **No second peer.** A socket peer is one at a time, by design: a turn has one
  owner and the core has one channel.
- **No queue of turns.** An `ask` while a turn is open is refused rather than
  queued: the person at the cable is the only caller, and a queue would answer a
  question asked about a state that no longer exists.
- **No telemetry.** A level that changes every 30 ms is a `call voice status`, not a
  frame type.
- **No host-side framing recovery.** A half line is dropped with its connection
  rather than concatenated with the next one.

## References

- `src/loop/loop.c` — the states these frames announce.
- `include/knot/config.h` — `get`, `set` and the settings table.
- `include/knot/audio.h` — the `mic` and `play` transitions.
- `include/knot/tool.h` — what `call` runs, and the deadline it drives.
