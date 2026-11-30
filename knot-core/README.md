---
title: knot-agent-core
date: 2026-10-30
status: active
---

# knot-agent-core

> **TL;DR** — The agent core for embedded systems: a cloud model as the intelligence, a
> non-blocking state machine as the loop, and internal flash as memory. Twelve headers, nine of
> them required, are all a new platform has to fill.

## What this is

An embedded system cannot hold a conversation, so this core does not try. It holds one turn
in RAM, keeps what it remembers in internal flash, and streams a prompt that may be larger
than the cache it reads from. The model does the thinking; the board does the living.

It is a core, not a product. `boards/k10` is the product built on it: the UNIHIKER K10
firmware, and the one place a hardware fact is allowed to live.

## Documentation

Eight pages, each written for a reader who does not read this tree: the author of the other end
of the wire, the person filling twelve headers before any of that code exists, someone holding a
card written by a build they do not have, anyone asking whether a behaviour is promised at
all, someone who needs a word to mean one thing, whoever writes what the board does between
turns, the one who writes a page on the glass, and the one who wants its card back as a disk.
Everything else is a header's own comment, or a module's own README beside its code —
[doc/](doc/README.md) is the index of those.

| Document | Contents |
| --- | --- |
| [Capabilities](doc/capabilities.md) | every promise the board makes, and what would catch it breaking |
| [App language](doc/app-language.md) | the three zones, the A/B gestures, the state language and the resource claims |
| [Ports](doc/port.md) | the twelve headers a platform implements, the order they are filled in, and the three ways a backend says no |
| [Storage](doc/storage.md) | the two media, the journal's record format, the card's tree |
| [Knot Link Protocol](doc/link.md) | the bytes that carry a session over the cable |
| [The beat](doc/beat.md) | the schedule the board runs between turns, and why it can never spend a request |
| [USB mode](doc/usb-mode.md) | one boot spent as a card reader, and the way back |
| [Glossary](doc/glossary.md) | one word, one meaning: the terms this tree uses, and the words that carry two |

A module whose design outlives its code states that design at the module's root: [memory](src/memory/README.md)
is the first. A page that names a file, a bound and a function in every sentence has to be
edited with the code it describes, and the place that happens without a second copy is the
module itself.

A fact has one owner, and this table is the index for the ones a header, a source file or an
instrument already states in the form its reader needs.

| Fact | Owner |
| --- | --- |
| a compile-time number, and which of the five kinds it is | `include/knot/config.h` |
| a provisioned key and its bound | `src/settings/schema.h` |
| the loop's seven states, and the one-step rule | `include/knot/loop.h`, `src/loop/loop.c` |
| the one state a person reads — work, input, output, the voice switch | `include/knot/state.h` |
| the prompt's segments and budget | `src/context/context.c`, `include/knot/prompt.h` |
| a tool's row and capability | `include/knot/tool.h` |
| a skill's limits and refusals | `include/knot/skill.h` |
| the panel's contract | `port/include/knot/display.h`, `src/canvas/canvas.h` |
| the voice path | `include/knot/audio.h` |
| what the image costs today | `board resources` on a running board |
| what the host suite can claim | `tests/`, `tests/python/` |
| how a release is cut | `boards/k10/version.txt`, `.github/workflows/check.yml` |

## The three modules

Read a second way, the tree is three modules, named the way the product line
does: the **core**, the **screen app**, and the **web app**. Both apps are faces
of the core - they depend on it, never the reverse.

| Module | What it is | Where it lives |
| --- | --- | --- |
| agent core | the agent itself: the loop, memory, tools, the speech path, the wire | every `src/` directory below except `app/`, `view/`, `canvas/`, `web/` |
| agent app | the screen: the page state machine, the panel's faces, the whiteboard | `src/app/`, `src/view/`, `src/canvas/`, and the board's `display.c` |
| agent webui | the web: the chat page's data plane and the pages served over HTTP | `src/web/`, `web/`, and the board's `web.c` / `board_settings.c` |

The webui's debug half - the ASR and TTS trace pages and the `/api/log` and
`/api/boot` endpoints - sits behind `CONFIG_KNOT_WEB_DEBUG` so a shipped board
leaves it out while the chat and settings pages stay. The module split and the
seam between the two faces and the kernel are described in
[architecture.md](doc/architecture.md).

## The modules

One row per directory, with the owner of its design: a page when the design outlives the code,
a header or a source file when the code is its own specification.

| Module | What it is | Owner |
| --- | --- | --- |
| `src/knot_core.c` | the composition root: init, step, the getters | `src/knot_internal.h` |
| `src/loop/` | the state machine: seven states, one turn, the ways out | `include/knot/loop.h` |
| `src/app/` | the five pages a person can be on, the request that switches one, and the page that must not be left when the next one will not open | `include/knot/app.h` |
| `src/state/` | the one state a person reads: the page's work, the ear, the mouth's activity and the voice switch, composed once so every face, endpoint and LED reads the same words | `include/knot/state.h` |
| `src/context/` | the segment list, the budget, the clock, the place, the face | `src/context/context.c` |
| `src/model/` | the request body, tool-call extraction, and the words a failure is told in | `src/model/model.c` |
| `src/sse/` | the Server-Sent Events line reader: bytes in, `data:` payloads out, shared by the conversation model and the vision model | `src/sse/sse.h` |
| `src/transform/` | a request with no identity: words in, words out, no turn and no history | `include/knot/transform.h` |
| `src/json/` | a parser and writer that allocate nothing | `src/json/json.h` |
| `src/memory/` | journal, session records, node chain, index, retrieval, page cache, the record frame | [memory](src/memory/README.md), [storage](doc/storage.md) |
| `src/card/` | the TF card's boot: the declared tree, and the path rule that picks a mount | [storage](doc/storage.md) |
| `src/text/` | cutting text on a character edge rather than a byte count | `src/text/text.h` |
| `src/view/` | the panel: splash, faces, grid, font, band rendering | `port/include/knot/display.h` |
| `src/canvas/` | scene, the built-in and optional ThorVG raster backends, the drawing language, the board's one scene, published image surfaces, and chart expressions | `src/canvas/canvas.h` |
| `src/settings/` | the configuration table, the console rows, the remembered networks and a wipe | `src/settings/schema.h` |
| `src/wifi/` | the network policy: the provisioned pair, the ring of names that answered, and which one the radio is handed | `include/knot/wifi.h` |
| `src/tools/` | the registry, dispatch, rendering, capability filter, the rows the core provides and their bodies | `include/knot/tool.h` |
| `src/skills/` | the roster and its prompt segment | `include/knot/skill.h` |
| `src/agentmail/` | the board's mailbox, as the AgentMail standard spells it: one message out over SMTP (the dialogue, the headers, the base64 text and the attachment read from the volume as it is sent) and the mailbox read back over IMAP (a tagged dialogue, a listing and a fetched message) | `src/agentmail/agentmail.h`, [README](src/agentmail/README.md) |
| `src/prompt/` | the prompt files on flash, the firmware environment preface, and the boot that settles them | `include/knot/prompt.h` |
| `src/audio/` | continuous capture with PCM+VAD frames, WAV takes, playback states, and the half-duplex voice path | `include/knot/capture.h`, `include/knot/audio.h` |
| `src/vision/` | the eye: the `look` tool and the photo key — one shutter, one JPEG on the volume, the vision request that reads it, and the card's photograph index | [vision](src/vision/README.md) |
| `src/voice/` | the answer's mouth, and where a heard sentence goes between turns | [voice](src/voice/README.md) |
| `src/tts/` | speech on its own: one `/v1/tools/tts` request, 24 kHz PCM played as it arrives, with an optional copy at `/voice/play/tts.wav` | [tts](src/tts/README.md) |
| `src/asr/` | speech in, words out: binary 16 kHz PCM streamed to `/v1/tools/asr`, with a replaceable draft and settled sentences read back | [asr](src/asr/README.md) |
| `src/meeting/` | one continuous PCM take kept as lines under `/voice/meet/`, with no turn opened, and the background summary/index a later question reads it by | [meeting](src/meeting/README.md) |
| `src/translate/` | the translation app: the person's language is A, the other heard language is B, each translated into the other; leaving writes the exchanges to the card | `include/knot/translate.h` |
| `src/clue/` | the newest lines naming what a meeting or a translation left on the card, and the prompt segment that carries them | `include/knot/clue.h` |
| `src/beat/` | the schedule, when a row is due, and the one tool it runs | [beat](doc/beat.md) |
| `src/channel/` | the outside: the faces, one line buffer, the broadcast | [link](doc/link.md) |
| `src/bus/` | the frame bus: two fixed subscriber tables - whole values for a screen, encoded frames for a page - that a screen, a page and a log read every frame through | `include/knot/bus.h` |
| `src/web/` | the chat page's data plane: the frame ring, the cursor a page reads by, one waiting question; the page is `web/chat.html` | `include/knot/web.h` |
| `src/wire/` | the link protocol: frame codec, the session's vocabulary | [link](doc/link.md) |
| `port/include/knot/` | the twelve holes a board fills, the facts it answers, the camera it may have, and the port's own surface (`board.h`, `bootlog.h`) | [port](doc/port.md) |
| `platform/host/` | RAM or file stores, a fake transport, a terminal, and a microphone and speaker a suite arms | [port](doc/port.md) |
| `platform/esp32/` | mbedTLS, LittleFS, SNTP, an IP lookup, UART0, PDM, DAC, SPI card | [port](doc/port.md) |
| `platform/esp32s3/` | the same answers on the second chip: I2S audio, PSRAM placement, the camera bus, the card on its own controller | [port](doc/port.md) |
| `platform/esp_common/` | the TF card driver both chips share | [storage](doc/storage.md) |
| `platform/absent/` | the backends a board with no microphone, speaker, card, camera or audio path compiles instead, including the arena the first two share | [port](doc/port.md) |
| `components/knot_core/` | the core as an ESP-IDF component: what a board project requires | [port](doc/port.md) |
| `app/host-demo/` | what `make run` starts | `app/host-demo/main.c` |

Dependency runs one way: **app → platform → src → port**. With the tool bodies in `src/tools/`
there is nothing left in the middle: a core file includes `include/`, `src/` and `port/include/`
and nothing else, and `make check` asks the preprocessor which files each unit actually opens and
fails a build that reaches outside those three. That is what lets the core build on a PC, on
FreeRTOS and on bare metal without knowing which.

The same line has a second side: what a board may include is `include/` and `port/include/`, and
nothing else. The component registers `src/` and `platform/` as private, so a board file that
reaches into either fails to compile instead of being caught in review. The rows every board
needs — `tool`, `fs`, `voice`, `skill`, `look`, `contacts`, `agentmail` and `knot` — are written once,
in `src/tools/`, and the core offers them through `knot_tools_register_shared()` after the board's
table, so a board writes only the rows that are that board's. `src/view/font_data.c` is
dot-matrix data rather than code, and `tools/gen-view-font.py` is what writes it.

A board is a project here, not a folder of the core: it requires `knot_core` as one ESP-IDF
component, so the boundary is a link rather than a convention. The component names no board and
builds without one; the port it calls is compiled from the board's own sources, and that half is
linked whole because the core is a library calling into it.

## Build and run

```sh
make          # the host demo
make run      # the loop with its log on; a question arrives on stdin
make check    # L0: the health scan, the rows table, l0/check.py; no allocator, no libm
make check-absent  # the speech path's absent backends: the other half of the seam
make lint     # the Python half: ruff over the tools and the tester (needs ruff)
```

The host transport replays a stream written by hand to the shape an OpenAI-compatible
endpoint uses, so it proves the parser against our reading of that shape, not against a real
reply. The demo needs no network and no key from the person running it: it provisions itself
with a placeholder credential in a medium that lives in RAM, because the loop refuses a turn
while `llm.key` is empty — the refusal a real board gives after a factory reset.

A turn needs both halves: a response to replay, and a question to answer. The response comes
from `KNOT_FIXTURE`, one response per `---`-separated block, and each block is the endpoint's
body **verbatim** — so it is the SSE stream, not the JSON inside it:

```
data: {"choices":[{"delta":{"content":"50 bytes."}}]}

data: {"choices":[{"finish_reason":"stop"}]}

data: [DONE]
```

The question is the same frame the cable carries, so a terminal is enough:

```sh
KNOT_FIXTURE=reply.txt make run
{"t":"ask","v":"how much flash is left?"}
```

A tool call is the same stream with `delta.tool_calls` in it; a second `---` block is the
round that answers after the call has run. Without a fixture the transport refuses the request
and the log names the reason; a line that is not a frame is answered with `bad frame`.

| Variable | Effect |
| --- | --- |
| `KNOT_FIXTURE` | the response file every request replays, one response per `---` block |
| `KNOT_STEPS` | stop after this many steps; unset or `0` runs until killed |
| `KNOT_LOG` | which lines the host prints: 0 error, 1 warning (the default), 2 info, 3 debug |
| `KNOT_VERBOSE=1` | print the state line each step |
| `KNOT_FRAMES=1` | print the [link frames](doc/link.md) instead of the reader's view |
| `KNOT_FLASH_FILE` | point the fake volume at a file instead of the 64 KB RAM array |
| `KNOT_PERSIST=1` | keep a file volume's contents between runs instead of starting empty |

At `KNOT_LOG=2` every turn, fold and close ends with one line: requests (retries
and tool rounds included), rounds, steps, milliseconds, the first byte, the time
the assembly and the lookup took, and the bytes of the last prompt. It is the
reading the loop's own optimisation is judged by - a slow answer and a slow board
are different numbers on that line.

Prompt seeds live under `seeds/prompt/`; export runtime views with
`python3 tools/prompt-sync.py` (see [seeds/README.md](seeds/README.md)).
Board flash is split by region (code, NVS, volume): `../boards/k10/partitions.csv`
and `python3 tools/device-flash.py`.

The host fake volume is a RAM tree by default (`KNOT_FLASH_FILE` points at a file when set). The
journal is read through the 8-page cache; something too large for a turn is a file on the medium,
not a record.

## Over the link: the system's tools

One directory, one job. `tools/` holds the system's own tools: the link library (`knotlink/`),
shared helpers (`knotlib/`), and the CLIs that provision and service a board - see
[tools/README.md](tools/README.md). There is nothing to install beyond `python3` and `pyserial`
(ESP-IDF ships both); scripts add `tools/` to the import path so they run from any working
directory.

```sh
python3 tools/status.py                                      # what the board is doing
python3 tools/provision.py --port /dev/tty.usbserial-0001 set wifi.ssid HomeWifi
python3 tools/provision.py --port /dev/tty.usbserial-0001 ap  # the networks it will try, in order
python3 tools/chat.py --port /dev/tty.usbserial-0001         # a window: a question in, an answer streaming
python3 tools/chat.py --port 192.168.1.42:7373               # the same window, over the network
```

Every tool takes `--port` as either the cable or `host:port`, so nothing above is limited to
a USB connection: a board with an address serves the same frames on TCP port 7373. The socket
face is one peer and unencrypted, and it carries frames only - the board's log text stays on
the cable, which is where the lines that explain a failure are written.

The board-level black-box harness used to validate a product build is deliberately not part of
this repository: it needs a board, a model and a network, and it asks questions rather than
running a fixed script. What this tree does keep is the host suite (`tests/`) and the source
invariants under `tests/python/`.

A board on a desk has no shell: the serial link is the whole interface, which is why
`provision.py` can give a fresh board its network and its key without a build and without
a network.

The library is local and unpublished. A project of the same name on PyPI is unrelated, so
`pip install knotlink` fetches that one instead — there is no install step here.

## What runs on the board

`../boards/k10` joins a network, completes a TLS handshake, is provisioned over its own
serial cable, and answers a turn from a real model — including a tool call, whose output the
model reads before it speaks. The panel draws the splash and the `tui` face, with the canvas
over whichever face is up when the agent puts it there; the terminal's body can be drawn at
twice the cell for reading from further away. `translate` and `meeting` are
apps: entering the page enters that app, and neither one is a turn. See
[the board README](../boards/k10/README.md).

A board with a page carries the same turn to a browser: `web/chat.html` is embedded by the
board that serves it, and the page reads the link's own frames over HTTP. The core keeps no
HTTP and no page for itself - it offers `knot_bus_stream_subscribe` (the encoded frames a
page rings), `knot_bus_event_subscribe` (the whole values a screen draws), `knot_session_ask`
and `knot_session_cancel`, and the board decides where they lead.

A key is written after the core has already taken its configuration, so the credential has to
be readable at request time rather than fixed at boot: it is. Nothing secret is compiled in;
an empty `llm.key` sends no `Authorization` header, and a 401 says whether the board had one
at all.

## Outside this directory

The Knot Network Protocol has no specification yet, so there is no client for it: the board
answers over the serial link and reaches one model endpoint, and that is the whole reach.
This repository is Apache-2.0; see [`../LICENSE`](../LICENSE).
