---
title: App development & inheritance
date: 2026-11-22
status: draft
---

# Developing and inheriting an app

> **TL;DR** — an app is a page. Add one with a descriptor row in `APP_DEFS[]`
> plus one `app_*.c` and one `face_*.c`. Declare what the app may hold, and the
> resource registry schedules the microphone, the wire, the speaker and the
> panel between pages so a developer never writes the arbitration herself.

This page is the developer's contract for adding a page to the core, or for
extending a page that already exists. It names every field, every resource and
every step, and it ends with the tests that prove a page schedules its resources
correctly. Read it beside [`include/knot/app.h`](../include/knot/app.h) (the
public contract) and [`src/app/app_def.h`](../src/app/app_def.h) (the internal
descriptor).

## 1. What an app is

Three words name three different things, and the boundary is load-bearing:

| Word | What it is | Owner |
| --- | --- | --- |
| **app** | the logic of one screen: resources, lifecycle, keys, turns | `src/app/` |
| **face** | the pure drawing of one screen: pixels, nothing else | `src/view/` |
| **page** | the two together — the thing a person switches between | both |

One app is current at a time; it is the fact the board is busy with, not a
picture of that fact. An app **always** has a face of the same name (the app
`canvas` and the face `canvas`); a face does not always have an app (`settings`,
`usb`, `ble` and `setup` are faces — doors, not apps).

Only two apps run a turn — the agent (`tui`) and the canvas — because a turn is
a question and only those two ask one. Translate and meeting take the
microphone and the one wire, and give both back when the page does. The agenda
is passive: it declares the panel and holds nothing, and the beat keeps firing
behind it.

The app layer's whole dispatch is one generic state machine in
[`src/app/app.c`](../src/app/app.c) that operates on a table alone and never
branches on an app's name. Adding an app therefore never touches `app.c` — only
the table, and the two files the app brings.

## 2. The three parts of an app

An app is three pieces in three files:

1. **One descriptor row** in `APP_DEFS[]` ([`src/app/app.c`](../src/app/app.c)),
   of type `knot_app_def_t` ([`src/app/app_def.h`](../src/app/app_def.h)).
   It states the name, the badge, the resource declaration, and which callbacks
   the generic machine should call.
2. **One `app_*.c`** with those callbacks. A `NULL` callback is a step the app
   does not take; the machine skips it.
3. **One `face_*.c`** (`view_face_*.c` in [`src/view/`](../src/view/)) with the
   face of the same name, listed in `BUILTIN_FACES[]`
   ([`src/view/view.c`](../src/view/view.c)) and declared in
   [`src/view/face.h`](../src/view/face.h).

The public API a page answers is [`include/knot/app.h`](../include/knot/app.h).
A face is a `knot_face_t` ([`include/knot/face.h`](../include/knot/face.h)) —
four callbacks (`enter`, `draw`, `status`, `band`), owning no buffer, no task
and no pixel.

**The shared surface.** The four callbacks draw against one system language the
view engine owns — grid, font, ink, icons, chrome, the status helpers, the
process zone and the key machine. How much of it a face can reach depends on
where the face lives, and that line is the one load-bearing difference between
the two kinds of face:

| Shared surface | A built-in face (`src/view/`) | A registered face (board code) |
| --- | --- | --- |
| the grid and its geometry | open — `screen_cols`, `screen_main_*` | `screen_t` is opaque |
| the font and wide glyphs | `screen_text`, `screen_block` | not reachable |
| the ink palette (nine inks) | `screen_ink_t` | not reachable |
| the 16×16 icons | `screen_icon` | not reachable |
| the chrome (nav bar, status band) | drawn by the presenter; the face draws only the body and the status text | not drawn — the band face owns the whole panel |
| the status helpers | `view_status_text`, `view_status_wire` | none |
| the process zone (note / hear) | `view_note_line`, `view_note_live` | none |
| the key machine (A / B / PREV) | through the app's `key_a` / `key_b` | none — no app behind the face |
| the pixel band | optional, for a picture face | the whole surface |

A built-in face reaches the whole language. A registered face is a `band` face:
it fills pixels and nothing else, because the grid and the font are the view
engine's own (see [`include/knot/view.h`](../include/knot/view.h)). The agenda
face is the bridge: its `band` owns the main area's digits while the presenter
still draws its chrome ([`src/view/view.c`](../src/view/view.c), `paint_agenda`).

This seam is a decision, not an accident: a third-party screen joins with one
`knot_view_face_register` call and never opens a core file, at the cost of the
text language. Until a board's own face needs words, keep the grid private; a
new app that needs the language becomes a built-in face and joins
`BUILTIN_FACES[]` instead.

## 3. The resources

A resource is a bit. Ten exist ([`include/knot/app.h`](../include/knot/app.h)):

| Bit | Word | Kind | Meaning |
| --- | --- | --- | --- |
| `KNOT_RES_MIC` | `mic` | exclusive | the microphone |
| `KNOT_RES_ASR` | `asr` | exclusive | the recognizer |
| `KNOT_RES_WIRE` | `wire` | exclusive | the one network wire |
| `KNOT_RES_TURN` | `turn` | exclusive | the running turn |
| `KNOT_RES_SPEAKER` | `speaker` | exclusive | the spoken answer |
| `KNOT_RES_CARD` | `card` | **shared** | the TF card |
| `KNOT_RES_CAMERA` | `camera` | exclusive | the camera |
| `KNOT_RES_PANEL` | `panel` | **shared** | the glass |
| `KNOT_RES_JOURNAL` | `journal` | exclusive | the internal flash journal |
| `KNOT_RES_TOOLS` | `tools` | exclusive | the tool table |

Two kinds, and the difference is the whole arbitration:

- **Exclusive** — one owner. A second app that claims a held exclusive bit is
  refused, and `knot_app_why` names the owner.
- **Shared** (`card`, `panel`) — reference counted. Any number of apps hold
  them at once; each release decrements the count.

Three fields of the descriptor express the resource policy:

- **`decl`** — what the app *may* hold. A claim of a bit outside `decl` is
  refused (`"<app> does not declare <bits>"`), never silently granted.
- **`base`** — what the app holds *just by being the page*. The generic machine
  claims `base` when the page enters and releases it when the page leaves.
- **held** (runtime, read by `knot_app_held`) — what the app holds now.

The claim itself ([`knot_res_claim`](../include/knot/app.h)) is **atomic**: every
conflict is found before the first bit is taken, so a refused claim leaves the
registry exactly as it found it. The registry refuses a bit another app holds;
it never takes a bit away. Release is idempotent and clipped to what the app
holds.

## 4. The descriptor contract

`knot_app_def_t` ([`src/app/app_def.h`](../src/app/app_def.h)) — one field at a
time:

| Field | Type | Meaning |
| --- | --- | --- |
| `name` | `const char *` | the canonical word; the face's name and the cable's word |
| `label` | `const char *` | the nav bar's badge (`AGENT`, `TRANSLATE`, …) |
| `decl` | `unsigned` | the bits this app may claim |
| `base` | `unsigned` | the bits the page holds by being up |
| `runs_turn` | `bool` | leaving this app cancels a turn in flight |
| `prewarm` | `bool` | warms the mic sensor while the page is up |
| `leave_first` | `bool` | free the mic **before** the entering app takes it |
| `enter_first` | `bool` | take the mic **before** the leaving app frees it |
| `running` | `bool (*)(void)` | true while the app's service runs; `base` is claimed only then. `NULL` = running whenever the page is up |
| `leave` | `int (*)(void)` | exit the page; 0 gone, 1 closing (the poll finishes it) |
| `enter` | `int (*)(void)` | enter the page; 0 in, -1 refused |
| `poll` | `bool (*)(void)` | one step of the page's own work; true = mid-transition |
| `state` | `knot_app_state_t (*)(void)` | the lifecycle; `NULL` = always off |
| `key_a` / `key_b` | `void (*)(void)` | A short is the ear (open, then close, the page's voice input) / B short is the page's control |
| `stop` | `void (*)(void)` | B long — stop without leaving |
| `post` | `void (*)(void)` | the app's own visual step after the face switch |
| `boot` | `bool (*)(void)` | true = the service survived power and it is the page |

**`leave_first` / `enter_first`** order the microphone hand-off. The microphone
is one wire shared by the chat, the translate page and the meeting, and the
order of the leave and the enter decides who sees it free. The agent leaves
first (its chat closes, freeing the wire, before a meeting opens after it); the
meeting enters first (its folder takes the wire before a translate stop runs,
so the stop sees the meeting already on and leaves the wire alone). A plain
page has neither flag and switches in the default order.

**`running`** separates the page from its service. The meeting page can be idle:
entering it opens no folder and holds nothing; the `base` (mic + asr) is claimed
only once the folder opens, and released by the poll once the folder is gone.

## 5. Adding a new app

A new page is six edits, in order:

1. **Write `src/app/app_*.c`** — the callbacks the descriptor names. Copy the
   shape of the nearest neighbour: `app_agenda.c` is the minimal passive app,
   `app_agent.c` the turn-running app.
2. **Declare the callbacks** in [`src/app/app_def.h`](../src/app/app_def.h), one
   prototype per non-`NULL` callback.
3. **Add the station** — a `ST_*` enum value and a `APP_DEFS[]` row in
   [`src/app/app.c`](../src/app/app.c), and bump `ST_COUNT`. State `decl`
   (only what it may hold) and `base` (only what the page itself needs).
4. **Write `src/view/view_face_*.c`** — the face, then declare it in
   [`src/view/face.h`](../src/view/face.h) and list it in `BUILTIN_FACES[]` in
   [`src/view/view.c`](../src/view/view.c) (and bump `VIEW_FACE_COUNT`).
5. **Name the page** for the voice path — add its words to `PAGE_WORDS[]` in
   [`src/app/pagecmd.c`](../src/app/pagecmd.c) so a person can say "open the …".
6. **Add the tests** (see §8) and run `make check`.

The name is the join between all three files: the descriptor's `name`, the
face's name, and the cable's word are one string.

## 6. Inheriting an app

The core has no class inheritance; "inherit" here means **reuse the contract a
page already proves**. Three ways, each with a rule:

- **Copy a resource pattern.** A new page that owns the microphone copies
  translate's `decl`/`base` pair and its `leave`/`enter` shape. A new passive
  page copies the agenda: `decl = KNOT_RES_PANEL`, `base = 0`, no turn. The
  pattern is the declaration, not the name — the registry refuses nothing
  simply because two pages look alike.
- **Extend an existing page.** Changing a page's policy is one row: give it a
  new `base` bit, a `running` guard, or a `key_b` handler. The generic machine
  does not change; only the row and the `app_*.c` do. A face that shows more
  than one thing draws them on the one surface - the way the agenda pairs its
  big clock with the schedule - rather than asking the B key to walk views.
- **Add a face without an app.** A door (`settings`, `usb`, `ble`) is a face
  only. Register it with `knot_view_face_register` from board code and it joins
  the table the keys walk, with no `APP_DEFS[]` row and no resource at all —
  this is the seam a third-party screen uses without opening a core file (see
  [`tests/face_register_test.c`](../tests/face_register_test.c)).

The one rule every inherited page must keep: **an app's `decl` is its ceiling.**
A copied page that claims beyond what it declares is refused and named, the same
as a new one. Inherit the pattern, not the permissions.

## 7. The page lifecycle

Every page answers one of six states
([`knot_app_state`](../include/knot/app.h)): `off`, `starting`, `on`, `busy`,
`stopping`, `fault`. The state names whether the service is running, not what
kind of work it is in flight; each page's status row says that in its own word.
The `state` callback returns it; `NULL` means always `off`.

That status word is the page's own — `IDLE`/`LISTEN`/`THINK`/`EXEC` on the agent,
`LISTEN`/`READY`/`BUSY` on translate, `IDLE`/`ON`/`CLOSING` on the meeting. The
pages that run a turn read the composed snapshot
[`knot_state_read`](../include/knot/state.h) — `work` is the word, `input` and
`output` are the ear and the mouth the navigation row draws — rather than
assembling `knot_play_view` or a `knot_chat_on` flag itself. A page opens and
closes the microphone through [`knot_voice_listen`](../src/voice/voice.h), which
carries the half-duplex rule (opening the ear stops the answer that is sounding).
The page's other words — pause, closing — stay its own.

The loop owns three resources at runtime, outside the page table, and claims
them against the current app's `decl` ([`src/loop/loop.c`](../src/loop/loop.c)):

- **`TURN`** — taken on the first leave of idle, given back on the return. Tool
  rounds leave and return to `ASSEMBLE` without visiting idle, so the take runs
  once per turn. The canvas runs a turn but declares no `TURN`, so its take
  stays zero.
- **`WIRE`** — taken when `knot_net_post` starts a request, given back in
  `on_done` and `reset_exchange` (a cancelled socket may never reach `on_done`).
- **`SPEAKER`** — edge-detected on `knot_voice_busy()` every step: taken while
  the speech transport carries an utterance, given back when it drains.

`knot_loop_reset` releases any lingering turn and speaker claim.

## 8. Testing

L0 tests run on the host, no board, no cable, no key. One suite per module, each
a `tests/*_test.c` linked whole against the core and driven by `probe()`. The
harness is the one in [`tests/app_test.c`](../tests/app_test.c): a `boot()` that
opens the store and settings on a temp dir, and `app_settle()`/`meeting_start()`
that run the loop's poll until a switch or a start lands.

The resource scheduling has one authoritative suite —
[`tests/res_test.c`](../tests/res_test.c) — and two runtime ones:

| Suite | What it proves |
| --- | --- |
| `res_test.c` | the registry: declaration read-back, exclusive claim/release and the owner-naming refusal, the atomicity of a mixed claim, the reference count of the shared bits, the unknown-name answers, the bit-text, and the `base` scheduling across page switches (including the meeting's `running` guard) |
| `turn_test.c` | the loop claims `TURN` and `WIRE` around a request and gives them back |
| `voice_queue_test.c` | the loop claims `SPEAKER` on the busy edge and gives it back on the quiet edge |

A new app adds its own `tests/app_*_test.c` (or a function in `app_test.c`) for
its callbacks, and relies on `res_test.c` for the bits it declares. The rule for
any suite: **release everything you claimed** at the end of each test, so one
test's hold never leaks into the next.
