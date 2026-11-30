# Boards

> **TL;DR** — One directory per board, each an ESP-IDF project that requires the
> `knot_core` component and answers its facts. A board may add; it may not assume.

## What a board is

```
boards/<board>/
  CMakeLists.txt          project(); EXTRA_COMPONENT_DIRS points at ../../knot-core/components
                          and at this board's own components/
  components/knot_board/  the board's answers: one header, `knot_board_config.h`
  seeds/prompt/env.md     the board's half of the prompt: identity, panel, mounts, sound
  partitions.csv          the flash map
  sdkconfig.defaults      the target, and which capabilities this board has
  factory/                the NVS image a new board ships with
  main/                   boot order, console, the board's tool rows, its panel driver
  README.md               what this board owns, and how to flash it
```

`boards/k10/` is the board this tree ships: ESP32-S3, 16 MB flash, 8 MB
PSRAM, a 240×320 panel, I2S microphone and speaker, a camera, and a TF card.

## How a directory is named

`boards/<name>/` is named for the **hardware**, with the product it ships as stated in that
directory's README first line: `k10` is the DFRobot UNIHIKER K10 build, and its firmware
identifies itself as `knot-k10`.

The firmware's role is not part of the name. Every project here runs this agent, so a suffix
saying so would distinguish nothing — `agent` in all of them is `data2` in all of them. What
has to tell two directories apart is which device a person is holding.

The vendor's vocabulary stays in the build, where it is the only thing that matters: the panel
controller is `espressif/esp_lcd_ili9341` and the camera component is `espressif/esp32-camera`,
so a product name never has to appear in the core.

## The boundary

| The core gives | The board gives |
| --- | --- |
| the loop, context, model, tools, wire, memory | the panel driver |
| the twelve port headers | an implementation of each one it has |
| the ESP32 backend: net, store, time, place, log, io, tasks | nothing, unless the chip differs |
| the PDM microphone, DAC speaker and SPI card drivers | which pins they land on, and whether they exist at all |
| the shared tool rows, the prompt seeds | its own identity, its own tool rows |

**Two boards would write it the same way → the core. Two boards would write it differently →
the board.** A board that needs something the port does not express is asking the core to grow
a seam, not asking for a special case.

Four things travel from the board into the core, and no more:

1. **Facts** — `components/knot_board/include/knot_board_config.h`: the panel's size, partition
   labels, mount points, pins, rates. Values only, no code. The core includes it as
   `knot/board_config.h` and has no defaults, so a fact left out is a compile error at the line
   that needs it rather than a number inherited from the first board.
2. **Words** — `seeds/prompt/env.md`: the first half of the prompt's environment block. Its first
   line is the identity sentence, and `board op profile` answers that same line because it reads
   the assembled block. `knot-core/seeds/README.md` states the rules for it.
3. **Capabilities** — `sdkconfig.defaults`: `KNOT_DISPLAY`, `KNOT_MIC`, `KNOT_SPEAKER`,
   `KNOT_SD`, `KNOT_SPEECH` and `KNOT_CAMERA`. Turning one off compiles an absent backend that
   answers "not here"; the core above it does not know which backend it got, and the runtime
   answer is still -1.

   `KNOT_SPEECH` is the one that is a memory choice rather than a hardware one: the microphone
   and the speaker may be there, and the modules that carry a take to a service and an
   answer back may still not fit beside the TLS handshake. Off, each is replaced by its
   absent backend and the `voice` row is left out of the core's shared table — the one
   place a build chooses a row, because a tool whose backend can only fail is worse than a tool
   that is not offered. A turn is text alone.

   A board that cannot spare the room turns `KNOT_SPEECH` off, and turns the
   microphone and the speaker off with it. With nothing above them that records
   or plays, the drivers, the task and the arena the two share would sit idle.
   The K10 leaves the path on.
4. **Drivers the chip does not provide** — the panel. Its bus, its controller, its orientation
   and its buttons are this board's alone.

The core is linked as a component and the board's own sources are linked whole, because the
core calls the port from a library; `knot-core/doc/port.md` explains why that direction needs
whole-archive.

A board compiles against two include directories — `knot-core/include/` and
`knot-core/port/include/` — and the core registers the rest of its tree as private, so a board
file that reaches into `src/` or `platform/` does not build. The rows the core already writes
for every board (`tool`, `fs`, `voice`, `skill`, `look`, `contacts`, `agentmail`, `knot`) arrive through
`knot_tools_register_shared()`; the board's own table holds what only this board offers.

## Adding a board

1. Copy `boards/k10/` to `boards/<name>/`, then set `project(<name with underscores>)`
   in its `CMakeLists.txt` — the hyphen is a directory's, the underscore is C's.
2. Point `knot_core` at the same relative depth (`../../knot-core`).
3. Fill in `components/knot_board/include/knot_board_config.h`. The header in the core names
   every fact and asks for nothing that is not there; `idf.py build` says which one is missing.
4. Write `seeds/prompt/env.md`: the identity line, the panel, the mounts, the keys, the sound.
   It is the board's half of what the model is told, and the build refuses to run without it.
5. Write `sdkconfig.defaults`: the target chip, and `=n` for each capability this board does not
   have. A board with no screen and no card builds in a quarter less flash.
6. Write the panel driver in `main/` if the board has a screen; the button mapping goes with it.
7. Write `partitions.csv` for this flash size. The labels named in the board config have to
   match it.
8. Bring up whatever the core does not: an SPI bus the card hangs off, a BSP, an expander.
9. `make check` in `knot-core/` stays green: the boundary is checked by the build, not by
   review. Then `idf.py build`, flash the board and exercise the rows it offers.

A board that cannot start for a missing capability should report it, not refuse to build:
`knot_display_open`, `knot_mic_open` and `knot_speaker_open` returning -1 is how the core
learns to leave a tool row and a prompt line out.

## The tools follow the board

`knot-core/tools/` is shared by every board. The one they talk to is
`boards/$KNOT_BOARD`, `k10` by default:

```sh
KNOT_BOARD=k10 python3 knot-core/tools/device-flash.py layout
```
