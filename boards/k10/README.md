# knot-k10

> **TL;DR** - The DFRobot UNIHIKER K10 build: ESP32-S3-WROOM-1-N16R8, 16 MB
> flash, 8 MB octal PSRAM, ILI9341 240x320, AHT20, GC2145 camera, ES7243E /
> NS4168 I2S audio, XL9535 expander. This is the first board the core ships on,
> and the board where `look` - one photo, one vision description - is proved
> against a real sensor.

## Overview

The project is one ESP-IDF application linked against `knot-core`. It carries
the core, the S3 backend, the ILI9341 panel, the XL9535 expander, the AHT20
sensor, the GC2145 camera and the I2S audio path. The board joins Wi-Fi, loads
its policy and its journal from internal flash, answers a turn from a configured
model, speaks the answer, and serves a chat page for a phone on the same network.

The hardware record - pin map, power, memory placement and the sources each fact
came from - is [`docs/k10-bsp.md`](docs/k10-bsp.md). This page is the build, the
keys, and what the firmware adds on top of the core.

## The clock at rest

![The K10 clock](../../knot-core/doc/assets/clock-k10.png)

The K10 boots into the clock, not the terminal: the splash mark gives way to the
companion, the hour in the top-right, the date under it, the nearest next event
and the two key hints. The clock runs at 20 fps for a small idle vocabulary -
breath, blink, star twinkle, three orbiters, a warm minute pulse - and drops
back to the quiet tempo on every other page. It is a full-bleed face - no navigation or status row -
and keeps four small facts in its top-left corner. `A` opens the invited chat,
`B` mutes or interrupts, and a long `A` is still home. A cable `app tui` asks for
the agent page directly; the agent, translate, meeting and canvas pages keep
their own chrome and their own B meanings.

The clock is inspired by the Muse Charm's visual language (OLED black, a centred
companion, ice blue, butter and blush); it is not affiliated with Meta and uses
no Meta artwork.

## Build and flash

```sh
. "$IDF_PATH/export.sh"
cd boards/k10
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/cu.usbmodem* flash monitor
```

ESP-IDF 5.3 or newer is required. The first build fetches `esp_lcd_ili9341`,
`thorvg`, `littlefs`, `esp_websocket_client`, `esp-sr`, `esp32-camera` and
`esp_tinyusb` from the component registry, then applies three local patches to
`thorvg` and `esp32-camera` at configure time. If the component cache or the pip
cache is not writable, point both at the build tree:

```sh
IDF_COMPONENT_CACHE_PATH="$PWD/build/component-cache" \
PIP_INDEX_URL=https://pypi.org/simple \
PIP_CACHE_DIR="$PWD/build/pip-cache" \
idf.py build
```

The web face has three build states, switched with one command. `sdkconfig` is
generated and gitignored, so switching state is a clean rebuild from a tracked
overlay:

```sh
tools/build.sh release   # chat page on, debug pages off   (default)
tools/build.sh debug     # chat page on, ASR/TTS traces + /api/log + /api/boot
tools/build.sh noweb     # no HTTP face; TCP KnotLink remains available
```

The presets live in `sdkconfig.defaults{,.debug,.noweb}`. Extra arguments are
passed through to `idf.py`, e.g. `tools/build.sh debug -p /dev/cu.usbmodem* flash`.

### The provisioning image

The agent image keeps Bluetooth off: the BLE controller's static internal RAM
would be resident in every boot. Wi-Fi provisioning over BLE is therefore a
separate, lean image that lives in the other app slot:

```sh
idf.py -B build-ble -D SDKCONFIG=sdkconfig.ble \
       -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.ble" build
tools/flash-dual.sh --full        # agent @ factory, provisioning @ ota_0
```

The provisioning image advertises as `knot-k10` and uses the official ESP BLE
Prov app with Security 1. Its proof of possession is derived from the chip's
base MAC and shown as a QR code on the panel, so a person never types it. The
same image can hand the TF card to a PC as a USB disk. The agent enters it from
the settings card: long A for BLE provisioning, long B for the disk. A reset
returns to the agent.

`idf.py flash` writes the app, the bootloader and the partition table; it does
**not** touch the `knotfs` volume, so a firmware update keeps the journal and the
prompt files. Flash the factory volume with
`python3 ../../knot-core/tools/device-flash.py knotfs flash`.

## Board facts

- flash partition `knotfs`, mounted `/flash`; TF card on SPI3 beside the font
  chip (CS 40, MOSI 42, MISO 41, SCLK 44), mounted `/sdcard` at boot, no
  card-detect line (a card put in later is `board op=card`)
- panel 240x320, ILI9341, SPI2: SCLK 12, MOSI 21, DC 13, CS 14, RST -1
- I2C 47/48; XL9535 0x20; AHT20 0x38; ES7243E 0x10..0x17; camera SCCB on the
  same bus; camera reset on XL9535 P01
- I2S BCLK 0, WS 38, DIN 39, DOUT 45, MCLK 3
- camera GC2145, 2 MP, 80 degree FOV, QVGA YUV422 capture cropped to 320x204,
  XCLK 16 MHz; pins 7 (XCLK), 17 (PCLK), 4 (VSYNC), 5 (HREF), D0..D7 =
  8, 10, 11, 9, 18, 16, 15, 6
- PSRAM 8 MB octal; the camera frame buffers and the canvas are the first users

### Canvas renderer

The K10 builds the canvas with ThorVG 1.1.2's software backend. Only the
whiteboard calls it; the terminal, splash, setup and other panel faces keep their
own renderer. Rectangles, ellipses, arbitrary polygons, polylines, cubic Bezier
paths and arrows share one editable scene log. An arrow's shaft and head share
one id, so edits and animation move them together. `animate`, `orbit`, `center`,
`align` and `place` work on both backends, and a refused script restores the
complete pre-call scene. A cached 240x288 ARGB8888 frame lives in PSRAM and is
converted to RGB565 one display band at a time. Bitmap text and published RGB565
images join the same ordered scene, so mixed content keeps its layering. An
oversized image or a ThorVG error falls back to the built-in band rasterizer.
SVG and Lottie loaders are off, and the engine runs with zero worker threads.

### Where the drivers came from

| Part | What it answers | Where the driver came from |
| --- | --- | --- |
| Panel | ILI9341 240x320, SPI2, BGR, mirror Y | `espressif/esp_lcd_ili9341` and the K10 bench bring-up |
| Expander | XL9535 @ 0x20: backlight P00, camera reset P01, LED P17, keys P14/P02 | K10 bench bring-up |
| Sensor | AHT20 @ 0x38: temperature and humidity | DFRobot's `unihiker_k10_sensor` |
| Camera | GC2145, SCCB on the board's I2C, reset on P01 | DFRobot's `who_camera.h` and `espressif/esp32-camera` |
| Microphone | ES7243E @ 0x10..0x17, I2S RX | K10 bench bring-up |
| Speaker | NS4168, I2S TX, fixed gain; `voice.volume` scales it in software | K10 bench bring-up |
| Card | TF on SPI3 beside the font chip | `knot-core/platform/esp_common/sdcard.c` |

The facts were checked against the schematic (DFR0992-EN V1.0) and the bench
board; the pages that settled them are the DFRobot UNIHIKER K10 wiki
(<https://wiki.dfrobot.com/dfr0992-en/>), the K10 CircuitPython bring-up, and
DFRobot's own framework and webcam libraries, whose `who_camera.h` carries the
camera pin map.

## Keys

The board has two keys, on the XL9535, active low.

| Key | Expander | Role |
| --- | --- | --- |
| A (left) | P1.4 | **the ear key**: on every page a short press opens that page's voice input and the next short press closes it. On the agent and the clock it is the chat: open, then stop capture and confirm the joined input, with no VAD-only auto-submit. Translate gives A the same open/confirm meaning for its own input, the canvas engages its voice for one instruction, and on the meeting page a closed ear starts or resumes and an open one pauses - A never ends the meeting. A double press is one photo, only on the agent page; a long press (800 ms) is home from anywhere, running the current scene's exit first; on the agent page it opens the settings card, where a long A asks for Wi-Fi provisioning and a long B hands the card to a PC as the USB drive |
| B (right) | P0.2 | **the page key**: each app defines it. A short press (200 ms after release) is the page's interrupt or control - agent cancels its turn, or toggles the mouth when idle; on the clock it toggles the mouth when nothing is in flight and interrupts an invited turn otherwise; translate toggles spoken translations, setup closes the card, canvas closes the picture. On the meeting page it pauses an open take or resumes a paused one. A long press is the page's stop, with the page staying up - agent stops its turn and voice, translate closes the record, meeting ends the take (never while recording) and leaves the summary page, from which the next meeting starts once the summary has landed. A layer has no long press |

A click waits its key's double window before it acts - 300 ms for A, 200 ms for B -
because a second press may still turn it into a double. B never switches apps:
entering translate, meeting, the canvas or the setup card is a command (the
agent's tool or voice, the Web/API, `screen`, the provisioning), and the A long
press is the only key that comes back.

### The photo key

A double press of A on the agent page is one photograph: the board captures a
JPEG to the TF card under `photos/`, writes the panel's raw RGB565 copy beside
it, pins the picture at the top of the body, and shows a `take a photo, <path>`
row and a quick-action menu - `1) What is this`, `2) Extract card`, `3) Read
text`. The press only takes the picture: no turn opens and nothing is
classified. The photograph is temporary until the person picks an option or
says their own words, whose turn carries the picture; once that turn answers,
the photograph is filed in `photos/index.jsonl` and in the journal.

The picture is on the card, not in internal flash, so no card refuses the press
out loud. `board op=photos q=<words>` answers with the files whose description
matches, and `look {"photo":"photos/<stamp>-<n>.jpg","question":"..."}` reads
that file again without waking the sensor.

## The camera and `look`

The K10's sensor is a **GC2145** (2 MP, 80 degrees). It speaks SCCB on the
board's one I2C bus and has no hardware JPEG encoder. On this module the RGB565
request comes back as YUV422 bytes with an RGB565 label - the banded,
colour-blocked preview - so the driver asks for YUV422, converts it to RGB565
for the panel, and lets `frame2jpg` encode the same buffer for the model. The
full QVGA frame also has invalid tail rows; the board crops to 320x204.

Each photograph is a self-contained open/settle/capture/close transaction,
serialized by one static mutex. YUV capture uses one frame buffer in
when-empty mode. DMA fills a static 8 KB internal bounce; the captured frame is
copied to board-owned PSRAM and the driver is closed before conversion, preview
or file I/O, releasing its DMA channel until the next photograph.

The camera is a per-board choice:

```text
CONFIG_KNOT_CAMERA=y      # this board: link the sensor and offer `look`
```

Off, the core links `platform/absent/camera.c`, `KNOT_CAP_CAMERA` is never
noted, and the `look` row is not offered; no camera driver enters the image. On,
a turn can call `look` with a question and a detail level. The flow:

1. `look` pulses the camera reset (XL9535 P01 low, then high) and opens the
   sensor on first use.
2. Four frames are discarded at 200 ms each so exposure settles; the next is
   captured as YUV422, cropped to 320x204, converted to RGB565 for the panel and
   encoded to JPEG at quality 80.
3. The frame is published to the canvas as the image `camera`, written to
   `vision/last.jpg` on `/flash`, and copied under `photos/` when a card is
   mounted. The image stays in the canvas registry, so a later turn can compose
   it without taking another photo.
4. A streamed request goes to `llm.base` with `llm.model`, carrying the JPEG as
   a `data:` URL and the question as a text block.
5. The answer arrives as SSE; the joined description becomes the tool's answer,
   cut to one page on a character boundary.

A look reads the `llm` account - `llm.base`, `llm.model` and `llm.key` - so one
account describes the conversation and the photo alike; there is no separate
vision row. `vision.on` is the runtime switch, on by default:

```sh
python3 ../../knot-core/tools/provision.py --port /dev/cu.usbmodem* set vision.on off
python3 ../../knot-core/tools/provision.py --port /dev/cu.usbmodem* set llm.model <vision-model>
```

The sensor is fixed-focus and has no illuminator. A dim room reads as colour
noise and banding to any vision model; point it at a lit, textured scene for a
description worth acting on.

Because the camera shares the I2C pins with the expander and the sensors, the
driver does **not** install esp32-camera's legacy SCCB driver. The linker wraps
`SCCB_*` onto the board's new `i2c_master` bus (see `main/camera.c` and the
`--wrap` flags in `main/CMakeLists.txt`). Without that, IDF 5.3 refuses to link
the legacy and new I2C drivers together.

## Wi-Fi setup

When the station has no address, the board turns the radio around: it raises a
hotspot named `knot-XXXX` (open: no passphrase), serves a phone-sized page at
`192.168.44.1`, and shows the hotspot's name and address on the panel. The page
takes an SSID and password, and the board stores the pair in NVS and joins it.
The hotspot stays up through the join, so the phone can read a failure, and for
a while after an address arrives. Done, or ten minutes, closes it.

Two build options carry it:

```text
CONFIG_KNOT_WIFI_AP=y      # the hotspot, the page and the captive DNS
CONFIG_KNOT_VIEW_SETUP=y   # the panel face
```

Both are on in `sdkconfig.defaults`; the state machine is `main/wifi_ap.c`, the
page is `main/wifi_setup.html`. The BLE provisioning image is the other path,
for a board whose panel and keys are not reachable.

For a bench network and the two accounts over the cable, credentials stay out of
the firmware. Fill `K10_WIFI_SSID`, `K10_WIFI_PASS`, `XKNOT_TOOLS_API_KEY`
(and optionally `XKNOT_TOOLS_BASE_URL`), plus `LLM_API_KEY` (and optionally
`LLM_BASE_URL`) in the gitignored local file. The script writes the chat account
(`llm.base` / `llm.key`), the `/v1/tools` account (`tools.base` / `tools.key`)
and the prompt budget in NVS:

```sh
cp wifi.local.env.example wifi.local.env   # fill in, gitignored
K10_PORT=/dev/cu.usbmodem* tools/provision-local.sh
```

## The chat page

When the station has an address, the board serves a chat page of its own at
`http://<that address>/`. A phone on the same Wi-Fi opens it and talks to the
board; nothing is installed on the host and no program runs beside it. The
hotspot's setup page and the chat page take turns on port 80: the setup server
holds it for the whole setup session, and this one starts once that session has
closed.

The page is `../../knot-core/web/chat.html`, embedded into this board's flash.
It is plain HTML and one script - no font, icon or stylesheet fetched from
anywhere, because the only network in reach is the board itself.

```text
CONFIG_KNOT_WEB=y          # the HTTP face and the page
```

| Route | What it does |
| --- | --- |
| `GET /` | the page, from flash |
| `GET /api/state` | `version` and `busy`: what the first paint needs before its first read |
| `GET /api/rows?since=N` | the frames the board emitted after N, as the link's own JSON |
| `POST /api/ask` | the question, as text; 202 when it is queued, 409 while one waits |
| `POST /api/image` | one JPEG for the next question, body as received; 202 accepted, 400 when it is not a JPEG or does not arrive whole |
| `POST /api/translate/say` | one typed sentence for the translate page, as text; 202 when it is queued, 409 while one is in flight or the page is not up |
| `POST /api/cancel` | the stop the `cancel` frame is |

The transport is polling: 200 ms while a turn runs, a second when idle. The
page reads the link protocol rather than a second one: the rows are the same
`state`, `delta`, `drop`, `say` and `err` frames the cable carries, and a
question goes through `knot_session_ask`. The ring, the cursor and the question
queue live in `knot-core/src/web/`, so a second board with a page writes glue
rather than a second implementation. The ring and the HTTP task's stack are in
PSRAM; internal RAM is the loop's stack and the TLS handshake.

An uploaded image is stored by a short-lived worker on an internal stack. The
HTTP task cannot do it: LittleFS writes disable the flash cache, and ESP-IDF
refuses a flash operation from a PSRAM stack. The worker exists only while the
body arrives, so its 6 KiB is not part of a turn's margin.

One turn at a time is the board's rule and the page's: the composer closes while
an answer streams, and a second page sees the same turn rather than a copy of it.
The page is unencrypted on the LAN, which is what the socket on port 7373
already is; it is a desk-and-phone surface, not an internet one.

## Agentmail

The board sends mail and reads its mailbox; it does not serve mail. Reading is a
pull: `agentmail op=inbox` opens IMAP on `agentmail.imap` (993 over TLS, 143 in
the clear), names the newest messages' senders, dates and subjects, and leaves
the messages on the provider's server. `agentmail op=read n` takes a copy: the
bytes are appended to `inbox/agentmail-<time>-<n>.eml` as they arrive, and a
message that is one plain part also lands decoded as a `.txt`.

Sending is one row, `agentmail`, whose body is `knot-core/src/agentmail/`: SMTP
over the one TLS session, `AUTH LOGIN`, and the message as text/plain base64
with an optionally attached file read off the volume as the socket takes it.
The account is device configuration - `agentmail.host`, `agentmail.port`,
`agentmail.imap`, `agentmail.user` and `agentmail.pass` - so it does not travel
in a prompt and the password is masked on the cable like any other secret. A
call that names a server or an account wins for that send; the port decides the
encryption (465 implicit, 25 none, anything else STARTTLS) unless the call says
`tls`.

```json
{"to":"ops@example.com","subject":"report",
 "body":"...","attach":"photos/20261117-073000-00.jpg"}
```

The account behind that call is provisioned once, over the cable:

```sh
python3 ../../knot-core/tools/provision.py --port /dev/cu.usbmodem* \
        set agentmail.host mail.example.com
python3 ../../knot-core/tools/provision.py --port /dev/cu.usbmodem* \
        set agentmail.user me@example.com
python3 ../../knot-core/tools/provision.py --port /dev/cu.usbmodem* \
        set agentmail.pass 'app-password'
```

Two things decide whether a send leaves the board:

- **The certificate.** TLS verification is against `certs/taas-bundle.pem`. It
  holds the roots the board's services need: Amazon Root CA 1, Starfield G2,
  ISRG Root X1 and X2, and DigiCert Global Root G2. Any other server's root must
  be added to that file (or the bundle switched to Espressif's full one) or the
  handshake fails with nothing on the wire to explain it. `"tls":"none"` exists
  for a relay on the LAN and for nothing else.
- **The memory.** The connect and the handshake are the same ones a turn pays
  for, and they are serialized with it: no send runs beside a request. The
  message head is the headers only - the text is encoded straight out of the
  caller's bytes and the attachment straight off the card - so a send adds no
  buffer to internal RAM.

## Boundary

`components/knot_board/` is values only. The drivers stay in
`../../knot-core/platform/esp32s3/` (the chip backend) or in `main/` (the panel,
the camera and the board's own rows). No `knot-core/src/` file may know the K10
by name.

## Memory

Two placements are load-bearing here and neither is obvious from the call site:

- **The loop task's 12 KiB stack is a static array in internal `.bss`,** not a
  heap allocation and not PSRAM. The loop writes the journal and drains the boot
  log into LittleFS; a flash operation runs with the cache off, where a PSRAM
  stack is not addressable.
- **The last frame and the vision request buffers live in `.ext_ram.bss`,**
  i.e. PSRAM (`CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY`). They are large and
  idle between looks, and the internal RAM they would otherwise take is the
  loop's stack. The panel task is the one core task allowed a non-internal
  stack: it draws and never reaches the volume.

`knot_task_start` takes its stack size in **bytes** - ESP-IDF's `xTaskCreate`
unit, not vanilla FreeRTOS's words - and allocates core-task stacks with
`MALLOC_CAP_INTERNAL`. A future board that moves either policy should prove a
`voice` take and a `look` still run, because both write or read the volume.

## Reading `idf.py size` here

IRAM reads as a 16 KiB window at `0x4037_4000`, but IRAM is not capped there:
past that window the code continues into the pool DRAM shares. The number that
decides whether a change fits is **DIRAM** - the heap a TLS handshake stands on.
An `IRAM_ATTR` on one function spends the window first; a new static buffer is
the change to measure.

## References

- [`docs/k10-bsp.md`](docs/k10-bsp.md) - hardware record and sources
- `partitions.csv` - the flash layout
- `sdkconfig.defaults{,.ble,.debug,.noweb}` - the build overlays
- `https://wiki.dfrobot.com/dfr0992-en/` - the product wiki
