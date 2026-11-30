---
title: The port — twelve headers a board fills
date: 2026-11-02
status: active
device: ESP32-S3 (UNIHIKER K10), 8 MB PSRAM
---

# The port — twelve headers a board fills

> **TL;DR** — Twelve headers, no implementation: network, store, time, log, io, tasks,
> panel, the audio path's own buffers and the one socket a service answers on, and four a board
> may skip — microphone, speaker and camera; the card is an optional
> capability beside them. Absence is a value, not a `#ifdef`; the facts a board answers are
> values too (`knot/board_config.h`), never defaults.

## 1. Where it sits

The port is the bottom layer: `src/` includes it, `platform/` implements it, and it includes
nothing of its own but `<stdint.h>` and friends. That is the whole rule, and it is what lets the
same core run as an RTOS task, a `while` loop on a PC, and a bare-metal `main`.

It is one way: nothing in `src/` names a platform, a filesystem or a radio, and nothing in the
port names the core's state.

## 2. The invariant

**A missing capability is a value, not a compile-time branch.**

`knot_display_open()` returning -1, `knot_mic_open()` returning -1, and
`knot_store_open()` returning NULL are the whole story of a board without a panel,
without a microphone, or without a mountable flash volume. Each one removes a tool row and a
prompt line, and nothing above the port carries a `#ifdef` of its own.

A board that has no microphone at all also drops the driver from the image — `KNOT_MIC`,
`KNOT_SPEAKER`, `KNOT_SD`, `KNOT_CAMERA` and `KNOT_DISPLAY` choose the backend at build time.
That is a choice between two backends, not a branch in the code above them: the no-op backend
answers -1 (or, for the camera, `present` answers false), so the runtime story is the same as a
microphone that failed to open.

The second half of the invariant is the first compile test a new platform passes: **every header
names only C types and `knot_*` types.** A backend that needed `esp_err_t` in a signature would
have moved the platform into the contract.

## 3. Interface

| Header | Required |
| --- | --- |
| `net.h` | yes |
| `store.h` | yes |
| `time.h` | yes |
| `log.h` | yes |
| `io.h` | yes |
| `rtos.h` | yes |
| `display.h` | yes |
| `audio_mem.h` | yes: the audio path's whole blocks, from PSRAM where a board has it and internal RAM where it does not |
| `ws.h` | yes: one socket for a service that answers on one, which a board with no radio still stubs |
| `mic.h` | optional: a board with no microphone skips it |
| `speaker.h` | optional: skipped independently of `mic.h`, because capture and playback are separate tasks |
| `camera.h` | optional: a board with no sensor skips it; the core's `look` row is gated on the capability it reports |

The headers themselves carry the argument for each shape, in the comment above each call. They
are not restated here: a contract with two explanations has two answers.

These twelve describe what a board fills. Two more in the same directory run the other way:
`knot/board.h` is what the ESP32 port answers back to the board's own boot - the substrate up,
the radio joinable, the key-value medium, the heap account - and `knot/bootlog.h` is its ring of
boot lines on the volume. They are not holes a platform must fill; a platform whose boot has no
board under it simply never calls them.

Everything a board compiles against lives in `port/include/` and `include/`. The component
registers `src/` and `platform/` as private include directories, so a board file that reaches
into the core's own or a backend's internals fails to compile, and the boundary is what the
build enforces rather than what a reviewer remembers.

The card is the one capability declared outside `port/include/`, in `knot/card.h` beside the
directory tree it carries: a medium and its tree are one subject, and both answer from the same
backend. `knot_sd_mount`, `knot_sd_ready`, `knot_sd_root` and `knot_sd_format` are its shape,
and `knot_card_settle` closes a buffered write so a format or a wipe acts on a whole volume.

The record frame (`src/memory/records.h`) is the same trade in the other direction. Both backends
frame a record identically - type, length, checksum - so the frame has two implementations to
serve, and it stays behind the port where they can reach it: a board never writes a record, and
publishing the frame would add a contract no board calls. That a backend reads a private header
is the arrow working as stated; a board reading one is what the build forbids.

Two details in the shape are load-bearing enough to name at this level:

- **`net.h` splits starting from polling.** `knot_net_post()` returning `KNOT_NET_NO_CLOCK`,
  `NO_LINK`, `BAD_URL` or `BUSY` is a different diagnosis from a request that started and died
  (`END_EARLY`, `END_NO_ROOM`, `END_STALL`), and a failure that cannot say which it was is the
  one diagnosis nobody can act on.
- **`store.h` has no `open`/`close` lifecycle.** A volume is opened once at boot and addressed
  by offset; the filesystem is what makes an interrupted append recoverable, and the record
  checksum covers what the filesystem does not. Its three name-level calls - `rename`, `remove`
  and `each` - exist because a writer that commits by rename and a wipe that walks a directory
  cannot be spelled in journal offsets.

On ESP-IDF the port is a component of the board's own and is linked whole. The core calls it from
a static library, so a member nothing has referenced yet would be dropped before the core's own
object asks for it; whole-archive is what lets a call downward from a library work at all. The
core itself is a component too, and it names no board.

## 4. What a board answers

Twelve headers say what a board *does*. `knot/board_config.h` says what a board *is*: the panel's
size, the partition label and mount points, the pin numbers, the rates, the link port. It
declares no function and holds no default — it includes the board's own
`knot_board_config.h` and documents each fact.

That is a boundary rather than a suggestion because of three rules:

- **No default value.** A fact left out fails at the line that needs it. A default would be
  inherited silently by the second board, which is how a pin ends up driving two devices.
- **No code.** Wiring is a value; an I2S PDM channel is the same code on every chip that has one.
  This is why the microphone, the speaker and the card drivers stay in `platform/esp32/` and only
  their pins and limits come from the board.
- **No board name.** The core never asks which board it is running on; it asks what the board
  answered.

The panel is the one fact with a byte in the core: `KNOT_BOARD_PANEL_WIDTH` and
`KNOT_BOARD_PANEL_HEIGHT` set the canvas's pixel space and the view's character grid, so a board
with a different glass changes two numbers and nothing above them.

Memory is the second: `KNOT_BOARD_EXT_RAM` answers whether the board has external RAM the core
may spend on buffers that are idle most of the time. It is a capability, not a size - the core
decides which buffers earn the room - and the board that answers 0 keeps them internal. The
attribute that places them, `KNOT_EXT_RAM_BSS`, is the board's too: PSRAM is a fact of the
board, and a `char` array does not know where it lives.

The board also writes the first half of the prompt's environment block, in
`boards/<board>/seeds/prompt/env.md`: its first line is the identity sentence, read from the
assembled block by `board op profile`, so the model's belief and the board's answer are the same
bytes. `embed-seeds.py` puts that half in front of `knot-core/seeds/prompt/env.md`, which carries
the mechanisms. `make check` fails a core seed that names a board, and a board project that
provides no hardware half.

On ESP-IDF the answers arrive as a component — `boards/<board>/components/knot_board`, an
include directory and nothing else, named by `knot_core` in `REQUIRES`. A board project that
does not provide it does not configure.

## 5. Lifecycle

The port has no init phase of its own; the core's boot calls each hole once, in an order the
boot depends on:

| Order | Call | A -1 means |
| --- | --- | --- |
| 1 | `knot_net_init()` | the TLS session could not take its buffers, so no turn can run |
| 2 | `knot_store_open()` | the volume did not mount; the core does not start |
| 3 | `knot_display_open()` | no panel: no `screen` row, no face, the splash is skipped |
| 4 | `knot_mic_open()` / `knot_speaker_open()` | no capture or no playback: that half of the `voice` row leaves and the prompt line goes with it |
| 5 | `knot_lock_init()` | never fails; before it, every lock call is a no-op |
| later | `knot_camera_open()` | the sensor did not answer; the `look` row stays offered and names the failure per call, because a camera that failed is a diagnosis, not an absence |

`knot_task_start` takes its stack in **bytes**, not the words vanilla FreeRTOS
counts, because that is the ESP-IDF kernel's unit and the unit every call site
states. A port on a word-counting kernel multiplies inside; the core never
carries the conversion. A core task may write the volume, and a flash operation
runs with the cache off, so a port should keep those stacks in internal RAM: a
PSRAM stack that reaches `fwrite` on LittleFS aborts in
`esp_task_stack_is_sane_cache_disabled`. The panel task is the one rank a port
may place elsewhere, because it draws and does not reach the store.

The camera is the one optional backend opened **after** boot, on the first look: waking the
sensor costs a frame and a JPEG encode, and a board that never looks should not pay for either.
`knot_camera_present()` is the build-time answer `knot_init` notes as `KNOT_CAP_CAMERA`;
`knot_camera_open()` is the runtime answer a failed probe gives.

`knot_net_init()` is first for a reason: it takes the TLS record buffers while the heap is still
one piece. A session built on demand asks for its largest runs at whatever moment a request
lands, and by then the card and the audio path have cut the heap up. That is the same reason the
`ram.status` row in `platform/esp32/board.c` measures the handshake as the heap floor.

## 6. Failure and refusal

There are only three conventions, and every backend obeys all three.

| Convention | Meaning | What the caller does |
| --- | --- | --- |
| `-1` from an `open` | this capability is absent on this board | removes the row, the prompt line, the task — once, at boot |
| `NULL` from `knot_store_open` | flash did not mount | the core refuses to start |
| a negative `on_done` | the transfer failed, with the reason | the turn names it on the cable and keeps the question |

A port never retries. Retrying belongs to the loop, which knows whether a person is waiting, and
to the tool that owns the work; a backend that quietly retried would spend a battery proving a
network is dead.

`knot_display_blit` returns rather than queues so a blit cannot overlap the next bus user.
The band is the unit the panel driver accepts.

## 7. What it does not do

- **No policy.** A port answers; it does not decide when, how often, or on whose behalf.
- **No framing.** `io.h` moves bytes; the frame is `src/wire/`, and a backend that parsed one
  would be a second protocol implementation.
- **No parsing.** `net.h` returns bytes; SSE, JSON and tool-call extraction are the core's, so
  the request format can be exercised on a host with a fake transport.
- **No retry, no backoff, no scheduling.**
- **No optional that is really required.** Microphone, speaker and camera are
  the three a board may skip, with the card beside them; a required
  header is not one a good platform talks its way out of.
- **No copy of the shared rows.** `tool`, `fs`, `voice`, `skill`, `look`, `contacts`, `agentmail` and
  `knot` are rows the core offers; a board's table names only the rows that are its own and asks
  for the rest with `knot_tools_register_shared()`.
