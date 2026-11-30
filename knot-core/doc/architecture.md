---
title: Architecture — how the core is put together
date: 2026-11-20
status: draft
---

# Architecture — how the core is put together

> **TL;DR** — A cloud model as the intelligence, a non-blocking state machine as
> the loop, and internal flash as memory. Four layers flow one way; a board joins
> through a set of headers it fills and a set of facts it answers.

## 1. What it is

The core is the portable agent that runs on an embedded board: it holds one turn
in RAM, keeps what it remembers in internal flash, and streams a prompt that may
be larger than the cache it reads from. The model does the thinking; the board
does the living. A board project — `boards/k10` — is the product built on
it.

This page states the shape of the system. Each number, name and list points at
its one owner, and a sentence here that needs one points at it. The owner table
is in the core [README](../README.md).

## 2. The four layers

Dependency runs one way:

```
app  →  platform  →  src  →  port
```

| Layer | What it is | Owner |
| --- | --- | --- |
| `app` | the firmware that composes the core for one board | `boards/`, `app/host-demo/` |
| `platform` | the implementation that fills the port for one chip family | `platform/` |
| `src` | the agent itself: the loop, memory, tools, the prompt | `src/` |
| `port` | the headers a board fills, and the facts a board answers | [port](port.md) |

A core file includes `include/`, `src/` and `port/include/`; a board file
includes `include/` and `port/include/`. The build checks each unit's includes
against this, so the boundary is a link rather than a convention. A board is a
project of its own: it requires `knot_core` as one component. Details: the core
[README](../README.md), [port](port.md).

## 3. The three logical modules

The four layers (§2) say where a dependency goes — who includes whom — which is the compile
boundary. An orthogonal division says which function belongs where, and it regroups the core into
three logical modules. They are not the same thing: `src/` is one layer yet spans two logical
modules (the kernel and the screen), so the module boundary is expressed by directory ownership
plus the include check, not by the four-layer arrows.

| Module | In a word | Where |
| --- | --- | --- |
| **agent core** | the kernel: loop / model / context / memory / tools / skills / the speech path / wire / frame bus / session | `src/` minus the two faces |
| **agent app** | screen interaction: the page state machine + the panel renderer + the whiteboard | `src/app/` + `src/view/` + `src/canvas/` + the board's `display.c` |
| **agent webui** | web interaction: the chat / settings pages + the detachable debug pages | `src/web/` (data plane) + the board's `web.c` / `board_settings.c` + `web/*.html` |

Dependency runs one way: the two "faces" (agent app, agent webui) call only the session surface
the kernel exposes — `knot_bus_stream_subscribe` (encoded frames, for a web ring),
`knot_bus_event_subscribe` (whole values, for a screen), `knot_session_ask`, `knot_session_cancel`.
The kernel includes no `app.h`, `view.h` or `web.h`; the one reverse glue is the assembly root
`knot_core.c` (`knot_init` boots in order, `knot_step` calls `knot_loop_advance`). So "swapping a
face" does not touch the kernel: a new screen face goes through `knot_view_face_register`, and a
new web page touches only the board-side HTTP face. The two faces and the seam
they share are the subject of this page; the module table in
[`README.md`](../README.md) names each directory's owner.

### `agent` is used on three levels

The naming is the easy trap: `agent` appears on three levels meaning three different things, told
apart by context.

| Spelling | Level | What it is |
| --- | --- | --- |
| `agent core` | module | the kernel |
| `agent app` | module | the whole screen-interaction block |
| `agent` (string name `tui`) | app instance | the conversation page inside agent app, one of its several apps |

### The apps inside agent app: agent and the others

"agent app" is a module name; inside the module there is another level called `app` (an
application / page). An app is one application a person switches between on the glass:
`src/app/app.c`'s state machine names them; each app has a same-named face (pure display), claims
resources, carries a lifecycle, and only agent and canvas run a turn (see "pages and faces" below).

- **agent** (string name `tui`, badge `AGENT`) is the conversation page — the door between the
  agent app module and the agent core kernel: a person speaks on this page, the kernel thinks on
  it.
- **the other apps** are everything else: `translate` (interpretation), `meeting` (meeting),
  `canvas` (whiteboard), and future ones such as `agenda` (clock / schedule). Each app brings a
  face and the future brings more; the face runtime table reserves 32 slots (`VIEW_FACE_SLOTS`)
  for that.

## 4. The two seams

A board joins the core through two surfaces, and both are values rather than
code paths.

**The port.** A set of headers a platform fills: required and optional, stated
in [port](port.md). Each one names only C types and `knot_*` types. A missing
capability answers with a value — an `open` that returns `-1` — and the row and
prompt line that depended on it leave, once, at boot. Optional modules are
replaced by an absent backend, so the loop's own code stays the same with or
without the path. Details: [port](port.md).

**The board facts.** `knot/board_config.h` names the values a board answers: the
panel size, the partition label, the mount points, the pins, the rates, the link
port. Each fact is answered by the board's own `knot_board_config.h`, and a fact
left without an answer fails at the line that needs it. The board also writes the
first half of the prompt's environment block, whose first line is the identity
sentence the model and `board op profile` read from the same bytes. Details:
[port](port.md).

## 5. The loop

One call into the loop advances one state and returns. The seven states are
`idle`, `assemble`, `request`, `streaming`, `decide`, `execute` and `commit`.
The stack is bounded by the deepest state rather than the longest turn; a stop
is honoured at a state boundary; and the loop owns the only clock a turn is
measured against. The same code runs under an RTOS task, a `while` loop and a
bare-metal `main`. Details: `include/knot/loop.h`, `src/loop/loop.c`.

## 6. Tools

Each tool row carries a `caps` field naming the hardware behind it. A row is
offered when the board has at least one of the bits, and a partial board refuses
a call per call. Rows live in three tables, read as one in the order they
register: the board's own (`knot_tools_register`), the core's shared rows —
`tool`, `fs`, `voice`, `skill`, `look`, `contacts`, `agentmail`, `knot` — and the
sub-app's (`knot_tools_register_app`). A sub-app row — the canvas's `screen` —
never enters the agent's table: the agent neither offers nor pins it, and only
the app's own turn renders it by name. Details: `include/knot/tool.h`,
`src/tools/tools.c`, `src/tools/rows.c`.

## 7. Pages and faces

The glass shows one face at a time, and the logic behind it is one app — two
separate layers. A face is pure display: `view_face_t` (`src/view/face.h`) has
four callbacks and owns no buffer, no task, no pixel. An app is the logic:
`src/app/app.c` names them with one declarative table `APP_DEFS[]` (`knot_app_def_t`
in `src/app/app_def.h`) — `tui`, `translate`, `meeting`, `canvas` — one row each
for the resources, lifecycle and key callbacks, with the per-app logic in its own
`app_*.c`. Adding an app is one table row plus an `app_*.c` and a `face_*.c`;
`app.c` itself is left as the one app-agnostic state machine. Only the agent and
the canvas run a turn.

An app always has a face of the same name; a face need not be an app. `setup`,
`settings` and `usb` are faces only — doors, not apps. A page is the two joined,
the thing a person switches between: entering an app runs its logic, then calls
`knot_view_face(name)` to draw the same-named face. Details: `include/knot/app.h`,
`src/app/app_def.h`, `src/app/app.c`, `src/view/face.h`, `src/view/view.c`,
and `src/app/app.c`.

## 8. Memory and storage

Two media carry what the core keeps: internal flash holds the journal, and the
TF card holds the larger trees. Every turn appends to the journal as a framed
record; the window folds by bytes into a node and a band file; retrieval brings
back turns the window has lost, bounded by hits, scan and a clock. A session
seals on silence and writes the resume the next session starts from. Details:
[storage](storage.md), `src/memory/README.md`.

## 9. The wire

The Knot Link Protocol carries a session as one frame per line over the cable or
the socket. It is the whole interface: provisioning, diagnostics and questions
all travel on it. The page `web/chat.html` reads the same frames over HTTP; the
core offers `knot_bus_stream_subscribe` (encoded frames, for a page's ring),
`knot_bus_event_subscribe` (whole values, for a screen), `knot_session_ask` and
`knot_session_cancel`, and the board decides where they lead. Details:
[link](link.md).

## 10. Resources

The core's memory is fixed: the prompt, the history and a tool's answer all
stream. The number path is integer, with float confined to the canvas expression
evaluator. Each compile-time number belongs to one of five groups — provisioned,
diagnostics, shape, platform, contract — and the group decides who may change it
and what changing it costs. Details: `include/knot/config.h`.

## 11. The boundary is held by the build

`make check` verifies the seams: it asks the preprocessor which files each unit
opens, and the build fails on an include outside the core's set. It holds the
core to its own promises — the fixed memory, the integer path, the board facts
answered rather than defined — as build failures. Details: the core
[README](../README.md), `Makefile`.

## 12. Dual image and boot

One board carries two images, and the bootloader picks the slot by reading
`ota_data`: `factory` is the agent, `ota_0` is provisioning (BLE Wi-Fi setup).
The two split because the BLE controller's static occupancy is resident in every
boot and would crowd the internal RAM the agent already runs tight on; so the
agent image links no BLE, and the provisioning image carries it alone, with the
camera, the canvas and the other heavy modules off.

The switch is a one-shot flag held in `ota_data`:

```
agent asks to provision         → write otadata to name `ota_0` → restart
provisioning starts             → erase otadata at once → any reset from here
                                  defaults to factory
provisioning done or gives up   → erase otadata → restart to agent
```

One boot has one personality; the agent is the default, and the other two are
one-shot:

| Mode | Carrier | Switch | What the boot does |
| --- | --- | --- | --- |
| agent | `factory` | default | the whole agent |
| provisioning | `ota_0` | otadata names `ota_0` | BLE provisioning |
| USB disk | inside the agent image | NVS `usb/next` | one boot as a card reader |

The three share one restart discipline: the restart waits for the core to be
idle so the answer goes out first. Details: `boards/k10/main/boot_switch.c`,
[the board README](../../boards/k10/README.md), [usb-mode](usb-mode.md).
