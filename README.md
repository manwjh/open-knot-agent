# open_muse_agent

> **TL;DR** - An agent core for embedded systems: a cloud model supplies the
> intelligence, a non-blocking state machine is the loop, and internal flash is
> the memory. One reference board - the DFRobot UNIHIKER K10, ESP32-S3 - proves
> the whole path on real hardware.

## What it looks like

| Boot | Clock at rest | Idle animation |
| --- | --- | --- |
| <img src="knot-core/doc/assets/splash-k10.png" width="240" alt="The K10 boot picture: the Momo mark, open_muse_agent, and the tagline"> | <img src="knot-core/doc/assets/clock-k10.png" width="240" alt="The K10 clock: Momo, the hour, the date and the next event"> | <img src="knot-core/doc/assets/clock-anim.gif" width="240" alt="The K10 clock animation: breathing, blinking, star twinkle and three orbiters"> |

The K10 rests as a clock, not a terminal: an original companion that breathes,
blinks and twinkles, the hour, the date and the nearest next thing, on an
OLED-black field. It is a visual language borrowed from the Muse Charm, not
Meta's artwork; the agent is one key away.

## What this is

An embedded system cannot hold a conversation, so this core does not try. It
holds one turn in RAM, keeps what it remembers in internal flash, and streams a
prompt that may be larger than the cache it reads from. The model does the
thinking; the board does the living.

The K10 rests as a clock: an original companion that breathes, blinks and
twinkles, the hour, the date and the nearest next thing, on an OLED-black
field. It is a visual language borrowed
from the Muse Charm, not Meta's artwork; the agent is one key away. Meta, Muse,
Muse Charm and Jolly are trademarks of Meta Platforms; this project is not
affiliated with Meta and ships no Meta artwork.

It is a core and a board, deliberately kept apart:

- **`knot-core/`** is the agent: the loop, context, model, memory, tools, the
  speech path and the wire. It depends on no board, and the build enforces that
  rather than trusting review: `make check` fails on an allocator call, on libm
  outside the canvas language, on a board name in `src/`, and on an include that
  reaches upward.
- **`boards/k10/`** is the product: one ESP-IDF project that requires the core
  as a component and answers the port with this hardware's facts. A second board
  is a port, not a fork.

## Layout

```
.
├── knot-core/                 the core: agent, port contract, chip backends, host demo
│   ├── include/knot/          the public headers a board and an app compile against
│   ├── port/include/          the interface a platform fills - values, not code paths
│   ├── platform/              the chip backends: esp32, esp32s3, esp_common, host
│   ├── src/                   the modules: loop, context, memory, tools, voice, view, web
│   ├── tests/                 the host suite behind `make check`, plus the Python checks
│   ├── tools/                 provisioning, status, flashing, the code generators
│   ├── seeds/                 the prompt and skill seeds that ship in the image
│   ├── web/                   the chat, settings and debug pages
│   └── doc/                   the design pages
├── boards/
│   ├── README.md              what a board owns, and how to add one
│   └── k10/                   the DFRobot UNIHIKER K10 build
└── ruff.toml                  the Python lint rules
```

## Verify it without hardware

```sh
cd knot-core
make check          # the host suite and the boundary scans: no board, no cable, no key
make lint           # the Python the tools and the checks are written in
make check-absent   # the speech path compiled out, and the absent backends still link
```

`make check` builds the core once and holds it to its own rules: no heap, no libm
outside the canvas language, no board named in `src/`, no include that reaches
upward from the region a core file is allowed to see. It is the same command CI
runs.

`make run` starts the host demo: the loop with its log on, a question arriving on
stdin, an OpenAI-compatible response replayed from `KNOT_FIXTURE`. It needs no
network and no key.

## Build the reference board

Requires ESP-IDF 5.3 or newer with the ESP32-S3 target. See
[`boards/k10/README.md`](boards/k10/README.md) for the pin map, the hardware
notes, the provisioning paths and the camera details.

```sh
. "$IDF_PATH/export.sh"
cd boards/k10
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/cu.usbmodem* flash monitor
```

Then provision it over the one cable and talk to it:

```sh
python3 ../../knot-core/tools/provision.py --port /dev/cu.usbmodem* get wifi.status
python3 ../../knot-core/tools/status.py --port /dev/cu.usbmodem*
python3 ../../knot-core/tools/chat.py --port /dev/cu.usbmodem*
```

The board can also join a network and serve a chat page to a phone; the Wi-Fi
hotspot, the BLE provisioning image and the serial provisioning script are all
described in the board README.

## The model and the speech services

The core is model-agnostic: any OpenAI-compatible chat endpoint can be the main
model, and the device holds the current turn, never the weights. The endpoints,
keys and voices are provisioned settings rather than compile constants, so a
board is pointed at a different service without a reflash.

The speech path speaks the `/v1/tools` contract: HTTP or WebSocket TTS, and a
binary PCM ASR stream. Any service that implements that contract works; the base
URL and the key are settings. The defaults in this tree point at a working
reference service so a first boot has something to talk to, and a different
account replaces them.

## Documents

| Page | Contents |
| --- | --- |
| [`knot-core/README.md`](knot-core/README.md) | what the core is, and the index of every design page |
| [`knot-core/doc/architecture.md`](knot-core/doc/architecture.md) | how the core is put together: four layers, the app, the seam and the port |
| [`knot-core/doc/port.md`](knot-core/doc/port.md) | the headers a platform implements, and the three ways a backend says no |
| [`knot-core/doc/capabilities.md`](knot-core/doc/capabilities.md) | every promise the board makes, and what would catch it breaking |
| [`knot-core/doc/glossary.md`](knot-core/doc/glossary.md) | one word, one meaning |
| [`boards/README.md`](boards/README.md) | what a board owns, and how to add one |
| [`boards/k10/README.md`](boards/k10/README.md) | the K10 build, hardware facts and provisioning |
| [`CHANGELOG.md`](CHANGELOG.md) | what changed in each release |

## License

Apache-2.0. See [`LICENSE`](LICENSE) and [`NOTICE`](NOTICE).

The two bitmap fonts under `knot-core/assets/font/` are third-party works under
the SIL Open Font License 1.1; their terms sit beside them as
`*.LICENSE.txt` and are not affected by the project's own license.

The DFRobot UNIHIKER K10 name and the K10 hardware documentation belong to
DFRobot; this repository is an independent firmware build for that board.

## Maintainer

Paul Wang - [@cpswang](https://x.com/cpswang)
