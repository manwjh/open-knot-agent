---
title: USB mode — one boot as a card reader
date: 2026-11-12
status: active
device: DFRobot UNIHIKER K10 (ESP32-S3-WROOM-1)
---

# USB mode — one boot as a card reader

> **TL;DR** — a long press of **B** in the settings card restarts the board into the provisioning
> image, which spends that boot as a USB disk instead of the serial cable. The disk is the **TF
> card, writable** — the PC's filesystem is the only one on it. One USB port, one personality at a
> time: a reset brings the cable back.

## 1. What ships

| | |
| --- | --- |
| Way in | Long **B** in the settings card: it writes the intent and restarts into the provisioning image |
| Way out | Press **A or B**: the board waits for the host's writes to settle, then restarts into the agent. RST works too (the intent was spent at boot) |
| The disk | The TF card, at its own capacity and speed, **writable** |
| The board's own volume | Not served: this mode is a reader, not an export |
| What the board does meanwhile | Nothing: no radio, no turn, no filesystem of its own on the card |
| Fallback | Hold BOOT through reset for the ROM downloader; nothing in firmware to rescue |

## 2. Why the card, and not a partition

A card reader is the feature the hardware asks for: the slot exists, the driver works, and the
user's files are already on it. Serving the card means the board hands over sectors and the host's
own filesystem does the rest — no FAT code in the firmware, no copy to keep in step, no capacity
limit but the card's.

The alternative — a FAT partition in internal flash — was rejected: it shows nothing the card does
not, it costs a shrunken `knotfs`, and it needs the PC to format it once.

## 3. One PHY, one personality

The ESP32-S3's USB-OTG and its USB-Serial-JTAG **share GPIO19/20 and one PHY, and only one of them
can work at a time** (Espressif's FAQ says so outright). Two consequences:

1. **No hot switch.** Choose at boot or not at all. Once it is a disk, the serial face is gone.
2. **The cable must be muted before the USB stack is installed.** `esp_log`'s default backend *is*
   the Serial/JTAG registers (`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`,
   [`sdkconfig.defaults`](../../boards/k10/sdkconfig.defaults)); while anything still writes
   there, a freshly handed-over PHY is being poked. The bootloader's few hundred milliseconds of
   output run before `app_main` and cannot be changed.

The cost, stated plainly: at boot a PC sees a serial port, then sees it vanish, then sees a disk.
A flicker to accept; Windows may raise one dialog about it.

## 4. The drive lives in the provisioning image

The drive and the agent do not share an image any more. The ask and the drive split cleanly:

```
agent image (sdkconfig.defaults)        CONFIG_KNOT_USB_STORAGE=n   ← no TinyUSB, no MSC
provisioning image (sdkconfig.defaults.ble)
    CONFIG_KNOT_USB_STORAGE=y + CONFIG_KNOT_SD=y                    ← the drive, beside BLE pairing
```

- A long **B** in the settings card writes the **boot intent** (`boot`/`intent = usb`) and names the
  provisioning slot in otadata (`esp_ota_set_boot_partition(ota_0)`), then restarts — the same
  image switch a long **A** makes, with a different intent. BLE pairing is the default (no intent
  key means "pair"), so the otadata-only switch that existed before the mailbox still reads as BLE.
- The provisioning boot spends both one-shots at once: `k10_boot_one_shot()` erases otadata, and
  `k10_boot_intent_read()` reads and erases the intent, then dispatches — `usb` runs the drive,
  anything else advertises BLE. Any reset after that point (a crash, a power cut, RST) defaults back
  to the factory (agent) image, so the board can never be stranded.
- The agent image therefore carries no USB mass-storage code at all: `KNOT_USB_STORAGE=n` links the
  absent backend for the drive's execution half, and `knot_board_usb_request` is the image switch
  (`boot_switch.c`), not the drive.

The intent is not a setting, and was not made one. Settings are persisted values; this is a
mailbox, spent at the read, so two sources of truth cannot drift apart — and the word is not taught
to the model, which has no business rebooting a board into a different personality.

## 5. The one-shot, and the way out

The way out is a press of **A or B**: the serve loop samples the keys (arming only after they are
all released, so the long press that asked for this boot is not read as a fresh "leave"), and on a
press it waits for the host's writes to settle before it restarts into the agent. RST works too —
the intent and otadata were already spent, so any reset lands back on the cable.

A press is not an instant cut. The host may be mid-write, and pulling the cable under a FAT update
is what corrupts a filesystem, so the board instead arms an eject: the panel shows an "Ejecting"
card, and the reset lands only after `tud_msc_write10_complete_cb` — the one MSC callback the
component leaves to the application — has gone a second without stamping a new write. A write still
in flight at the press finishes and stamps again, so the settle window cannot pass under it.

A board with no card refuses at the ask and stays on the cable. A reboot that ends in the same
place is worse than a sentence that says why.

## 6. The contract

`knot/board.h` carries the ask plus the drive's execution half, and the two are implemented by two
different layers:

```c
int  knot_board_usb_request(const char *v, char *out, size_t cap);  /* the image switch */
int  knot_board_usb_open(char *why, size_t cap);   /* 0 ready; prints nothing */
void knot_board_usb_serve(void);       /* does not return on success */
bool knot_board_usb_mounted(void);     /* the host has enumerated the drive */
bool knot_board_usb_ejecting(void);    /* A or B asked to leave; writes settling */
```

- `knot_board_usb_request` is the board's, in `boot_switch.c` (both images): it writes the intent
  and names the provisioning slot. The settings card's long B reaches it. A board with no
  provisioning slot answers "cannot".
- `open`/`serve`/`mounted`/`ejecting` are the drive, in `platform/esp32s3/usb_storage.c`, compiled
  only into the provisioning image (`KNOT_USB_STORAGE=y`). A build without the drive links
  `platform/absent/usb_storage.c`, whose answers are "cannot" — so no `app_main` carries an `#ifdef`
  and the boot never learns, at compile time, which image it is.

`knot_board_usb_mounted` is one of the two facts the USB card animates around: `tud_mounted()` —
true once the host has configured the device, false while the drive is still coming up. The other
is `knot_board_usb_ejecting`, true from the press of A or B until the settle window passes and the
board resets; the face reads both once a frame and draws the waiting, connected, or ejecting card.

`open` printing nothing is a rule, not a style: it runs after the mute, where one log line could
fall into the PHY that has just changed hands. A failure is a sentence the caller speaks once the
cable is back.

## 7. What the boot does

```text
settings card: long B
  └─ write boot/intent = usb, name ota_0 in otadata, restart after the turn is idle

provisioning boot:
  k10_boot_one_shot()          erase otadata        ← one-shot, back to factory on any reset
  k10_boot_intent_read()       read + erase intent  ← one-shot, same discipline
  intent == usb?
  ├─ no  → BLE pairing, as before
  └─ yes → knot_sd_hold()             (bus up, card initialised, no FAT)
           ├─ tinyusb_msc_install_driver()
           ├─ tinyusb_msc_new_storage_sdmmc(... MOUNT_USB)   ← the host owns it
           ├─ mute the cable    ← only now: everything above is still reportable
           ├─ tinyusb_driver_install()
           ├─ the panel shows the USB card (animated: waiting → connected)
           └─ serve loop samples A/B; a press arms the eject, waits for the
              writes to settle, then restarts into the agent
```

The panel runs the `usb` face, not the TUI: a "waiting for a PC" card with a breathing ellipsis
until the host enumerates, then a "connected" card with a sweeping transfer bar. The face reads
`knot_board_usb_mounted()` once a frame; nothing in it touches the card. A press of A or B flips it
to an "Ejecting" card — the face reads `knot_board_usb_ejecting()`, the second fact of the same
hand-over — and it stays there, breathing, until the serve loop's settle window passes and the
board resets.

Nothing of the agent boot runs on this path, so the card was never mounted by it: the PC is the
only writer, and that is a consequence of the boot order rather than a lock.

## 8. What this does not do

- **Write to the board's own volume.** This mode is a card reader; the firmware's own medium is not
  on the USB side at all.
- **Detect a card inserted after boot.** There is no card-detect line, so the card
  is sampled once, when the disk is raised. Insert it before the long B.
- **Survive the card being pulled.** A transfer fails, the host reports an I/O error, and the board
  carries on until reset — the honest answer a slot without a detect line can give.
- **Be fast.** The card is on 1-bit SPI (2–3 MB/s at best), and USB Full-Speed caps the cable at
  ~1.2 MB/s. A gigabyte takes fifteen minutes or so.
- **Refuse a host write that starts after the eject ask.** The settle window covers a write in
  flight at the press, and a host that keeps writing keeps stamping the window so the reset stays
  away; but a burst the host begins *after* a quiet second has already passed is the host's own
  timing. The eject is the firmware's half of a handshake the host also owns — "safe remove" in the
  OS is the host's, and the board still answers it through the same settle path.

## 9. Acceptance

| Case | Expected |
| --- | --- |
| No request | Today's behaviour exactly: `idf.py flash`, `monitor`, `provision.py` unchanged |
| Long B, card in | Panel line; the board restarts into the provisioning image; the card appears as a disk on the PC; writes land on the card |
| Long B, no card | The settings card refuses before the restart; the person stays in the agent |
| RST while the disk is up | Back on the cable; the intent and otadata are already spent |
| A or B while the disk is up | Panel shows "Ejecting"; once the writes settle, back in the agent (same restart as RST) |
| Power cut after long B | Next boot is the cable (both one-shots were spent at the provisioning boot's top) |
| BOOT + RST | ROM download mode |
| Card pulled mid-transfer | Host I/O error; board unaffected |

## 10. A configuration on the card

The card reader is also the way a board with no network and no cable is configured. A file named
`xknot.conf` at the card's root is read into the settings table on the next normal boot, then
removed:

```
# xknot.conf — the settings table's own keys
llm.base=https://api.example.com/v1
llm.key=sk-xxxxxxxx
asr.on=on
tools.base=https://api.example.com
tools.key=sk-xxxxxxxx
```

One `key=value` per line, a `#` line is a comment and blank lines pass. A value
is judged by its own rule and refused line by line; the rest still land. The
flow is the one already here: long B, drop the file on the card, RST. The
boot reads it in before the radio answers, so a `wifi.ssid` in the file is the
network the boot joins. The token sits on the card in the clear — the board is
the owner's — and the table still reads it back masked.

## 11. Where this stands

| Piece | State |
| --- | --- |
| `KNOT_USB_STORAGE` in Kconfig, `knot_absent` in both platform components | in tree |
| `platform/absent/usb_storage.c` (the drive's execution half, "cannot") | in tree |
| `platform/esp32s3/usb_storage.c` (the drive, provisioning image only) | in tree |
| `board.h`: the ask and the four execution calls | in tree |
| `boot_switch.c`: the boot intent mailbox, `knot_board_usb_request` | in tree |
| `sdkconfig.defaults`: `KNOT_USB_STORAGE=n`, `TINYUSB_MSC` off | in tree |
| `sdkconfig.defaults.ble`: `KNOT_USB_STORAGE=y`, `KNOT_SD=y`, `TINYUSB_MSC` on | in tree |
| The settings card's long B (`knot_board_usb_request`) | in tree |
| `platform/esp_common/sdcard.{c,h}`: `knot_sd_card()` for the driver | in tree |
| Provisioning boot branch, intent dispatch, `esp_tinyusb` dependency | in tree |

The volume's name is the card's FAT label, not something this firmware writes — the board only
hands over sectors. Renaming it is a host operation (`diskutil rename`), and it travels with the
card. A card the board formats itself still comes up as `NO NAME`; labelling it at format time is a
one-line change that has not been made, because verifying it means destroying a card.
