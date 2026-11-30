# UNIHIKER K10 — Board Support Package (hardware)

This is the hardware record for `boards/k10`. Protocol and application behaviour live
with the core and the board's main README.

Canonical board constants: `components/knot_board/include/knot_board_config.h`.

---

## 1. Board identity

| Item | Value |
|------|--------|
| Product | DFRobot **UNIHIKER K10** (SKU DFR0992) |
| Module | **ESP32-S3-WROOM-1-N16R8** (16 MiB flash, 8 MiB PSRAM) |
| Firmware | `boards/k10`, built on `knot-core` |
| Flash / monitor | Native USB Serial/JTAG (typically `/dev/cu.usbmodem*`) |

Sources used for the tables below: DFR0992 schematic V1.0, DFRobot CircuitPython port,
DFRobot Arduino framework (`variants/unihiker_k10/pins_arduino.h`, TFT_eSPI `User_Setup.h`,
`unihiker_k10.h`), and community ESP-IDF bring-ups of the same board. Entries that were not
confirmed at the bench connector are marked **unverified**.

---

## 2. Pin map

| Function | GPIO / bus | Notes |
|----------|------------|-------|
| I2C SDA | 47 | Shared with camera SCCB, on-board sensors, external I2C socket |
| I2C SCL | 48 | |
| I2S BCLK | 0 | Also a strapping pin; the board uses it for audio |
| I2S WS / LRCLK | 38 | |
| I2S MCLK | 3 | Required by the ES7243E |
| I2S DIN (mic) | 39 | `I2S_SDO` out of the ES7243E; **not** the card (its CS is IO40) |
| I2S DOUT (spk) | 45 | Into the NS4168 amplifier |
| LCD MOSI | 21 | ILI9341 240×320 on SPI2 |
| LCD SCK | 12 | |
| LCD DC | 13 | |
| LCD CS | 14 | |
| LCD RST | — (`-1`) | Pulled to 3V3 on the board; MCU does not drive reset |
| LCD MISO | — | **Not routed** — panel is write-only |
| Backlight | XL9535 **P00** | Active high; switched on only after panel init |
| User LED | XL9535 **P17** | Plain LED. DFRobot Arduino enum names it `eAmp_Gain`, but the net is **not** the amp |
| Camera reset | XL9535 **P01** | |
| Button A / B | XL9535 **P14** / **P02** | Active low |
| Speaker amp CTRL | — | Fixed level on the schematic — **no MCU control** |
| TF card | CS 40, MOSI 42, MISO 41, SCLK 44 | SPI3 beside the font chip |
| Camera data | D0..D7 = 8, 10, 11, 9, 18, 16, 15, 6 | GC2145 |
| Camera clocks / sync | XCLK 7, PCLK 17, VSYNC 4, HREF 5 | XCLK 16 MHz |

The expander API in `main/xl9535.h` owns the backlight, camera reset, user LED, and keys.

---

## 3. I2C devices (GPIO 47 / 48)

One master bus is shared by the expander, the mic ADC, sensors, and camera SCCB.

| Address | Part | Current use |
|---------|------|-------------|
| `0x20` | XL9535 (TCA9555-compatible) | Backlight, user LED, keys, camera reset |
| `0x10`–`0x17` | ES7243E stereo ADC | Address probed at boot |
| `0x19` | SC7A20H accelerometer | Not used |
| `0x29` | LTR-303ALS ambient light | Not used |
| `0x38` | AHT20 temperature / humidity | Temperature and humidity readings |

Published notes disagree on the ES7243E strap (`0x11` vs `0x15` both appear). Treat any fixed
address outside a boot probe as **unverified**.

---

## 4. Audio path

### 4.1 Topology

```text
 MEMS mics ──► ES7243E (I2C cfg + I2S DIN 39)
                      │
 ESP32-S3 I2S_NUM_0 ◄─┘   BCLK 0 / WS 38 / MCLK 3
        │
        └── I2S DOUT 45 ──► NS4168 ──► speaker
```

- One I2S controller runs both directions from a single clock domain.
- TX and RX are allocated together with one `i2s_new_channel()` call.
- The hardware playback rate is **24 kHz**; microphone capture is converted to the core's
  **16 kHz** stream.

### 4.2 Capture (ES7243E)

- 16-bit **stereo** I2S frames.
- Per block, the firmware keeps the louder of the two channels: a unit with a single mic
  leaves the other channel at flat zero; averaging would halve the live level.
- Without a successful codec initialisation, the ADC stays in reset and capture reads zeros.

### 4.3 Playback (NS4168)

- Playback is **mono 24 kHz** PCM.
- Mono is duplicated into both I2S slots; only **one** slot is wired to the speaker.
- Amp CTRL is hard-wired; there is no software mute / enable.

### 4.4 Sample-rate conversion

Capture, 24 kHz → 16 kHz, is exact 3:2 with no resampler state:

```text
out[2j]   = in[3j]
out[2j+1] = (in[3j+1] + in[3j+2]) / 2
```

Chunk lengths are multiples of three, so phase does not drift.

### 4.5 Microphone gain

| Setting | Behaviour |
|---------|-----------|
| Silicon default | ES7243E powers up at **+30 dB** — on this board that clips continuously (idle RMS ~25000–32767) |
| Firmware default | **0 dB** → speech peaks ~11000–14000 in the recorded bench setup |

Raising PGA to 6 dB was measured louder **and** noisier. Any digital normalisation is above the
raw capture meter and does not change the electrical gain.

---

## 5. Display (ILI9341)

| Item | Value |
|------|-------|
| Panel | ILI9341, **240×320**, SPI2 @ 40 MHz |
| Pins | SCLK 12, MOSI 21, DC 13, CS 14, RST `-1` |
| Direction | Write-only (no MISO) |
| Orientation | `esp_lcd_panel_mirror(false, true)`, inversion off → **`MADCTL = 0x88`** |
| Pixel format | RGB565, **high byte first** |
| Backlight | XL9535 P00, on only after `esp_lcd` init |

The orientation is DFRobot portrait: USB-C at top, A/B below the glass. The firmware writes
pixel bytes explicitly; a little-endian `int16_t` must not be copied blindly to the panel.

---

## 6. Power and GPIO constraints

| Feature | Hardware fact | Firmware consequence |
|---------|---------------|----------------------|
| NS4168 CTRL | Fixed schematic level | No MCU toggle; cannot soft-mute via GPIO |
| microSD CS | **GPIO40** (`CS3`), on SPI3 beside the font chip | Separate from microphone DIN on GPIO39 |
| Camera | SCCB on shared I2C; reset on XL9535 P01 | Uses the board's existing I2C master |
| Buttons A/B | XL9535 P14 / P02, active low | Board key map in `main/io` and the core's app policy |
| User LED | XL9535 P17 | Available through the expander driver |
| GPIO0 | I2S BCLK and a strapping pin | Exotic boot modes remain **unverified** |

---

## 7. Software map

| Peripheral / concern | Current files |
|----------------------|---------------|
| Board constants | `components/knot_board/include/knot_board_config.h` |
| Shared I2C bus | `main/board_i2c.c` / `.h` |
| XL9535 expander | `main/xl9535.c` / `.h` |
| ES7243E mic ADC | `../../knot-core/platform/esp32s3/mic.c` |
| I2S capture / playback | `../../knot-core/platform/esp32s3/audio_i2s.c`, `mic.c`, `speaker.c` |
| Sample-rate conversion | `../../knot-core/src/audio/rate.h` and the capture path |
| ILI9341 SPI panel | `main/display.c` |
| AHT20 sensor | `main/aht20.c` / `.h` |
| GC2145 camera | `main/camera.c` / `.h` |
| TF card | `../../knot-core/platform/esp_common/sdcard.c` |

---

## 8. Sources and caveats

1. Prefer the board configuration and driver code over prose when they disagree after a board spin.
2. ES7243E I2C address: trust the boot probe log, not a fixed wiki value.
3. “Amp gain” naming in DFRobot Arduino headers refers to the **user LED** net on P17 — not NS4168.
4. GPIO0 as BCLK is a strapping pin; cold-boot behaviour depends on the board’s pull network.
5. Protocol, session, and application JSON are out of scope for this BSP document.
