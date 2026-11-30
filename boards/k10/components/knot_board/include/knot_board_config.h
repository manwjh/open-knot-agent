#ifndef KNOT_BOARD_CONFIG_K10_H
#define KNOT_BOARD_CONFIG_K10_H

/* What the DFRobot UNIHIKER K10 answers, for the questions the core asks in
 * `knot/board_config.h`.
 *
 * The K10 is an ESP32-S3-WROOM-1-N16R8: 16 MB flash, 8 MB octal PSRAM, a
 * 240x320 ILI9341, an XL9535 I2C expander, an ES7243E microphone ADC and an
 * NS4168 speaker amplifier on one I2S controller, an AHT20 temperature and
 * humidity sensor, a GC2145 camera, and a TF slot on the font chip's SPI bus.
 *
 * The TF card and the microphone do **not** share a pin. The schematic
 * (DFR0992-EN V1.0) puts the card on SPI3 - CS3 on IO40, MOSI3 on IO42, MISO3
 * on IO41, SCLK3 on the third of that group - beside a GT30L24A3W font chip
 * that takes the same three data lines and its own CS through a transistor. IO39 is `I2S_SDO`, the
 * codec's data out into the microphone input, and IO45 is `I2S_SDI` into the
 * speaker; neither is the card. An earlier note here claimed the CS shared
 * GPIO39 and that this build therefore never mounted SD, and it was wrong.
 *
 * Values only. The driver stays in platform/esp32s3; this file owns which pins
 * it lands on. */

/* The glass: 240x320 portrait, DFRobot orientation (USB-C at the top). The
 * view's character grid and the canvas's pixel space both lay out against
 * these. */
#define KNOT_BOARD_PANEL_WIDTH  240
#define KNOT_BOARD_PANEL_HEIGHT 320

/* The internal LittleFS (`knotfs`) and the FAT card in the self-ejecting slot. */
#define KNOT_BOARD_FLASH_PARTITION  "knotfs"
#define KNOT_BOARD_FLASH_MOUNT      "/flash"
#define KNOT_BOARD_SD_MOUNT         "/sdcard"

/* Schematics V1.0, sheet 9 ("TF Card & Font Chip") and sheet 1 (the module):
 * the card's DAT3/CS is net `CS3`, and `CS3` leaves the ESP32-S3 on IO40. */
#define KNOT_BOARD_SD_PIN_CS    40
#define KNOT_BOARD_SD_PIN_MOSI  42
#define KNOT_BOARD_SD_PIN_MISO  41
#define KNOT_BOARD_SD_PIN_SCLK  44
/* The card gets the controller the panel is not on. The panel claims host 2
 * (`KNOT_BOARD_LCD_SPI_HOST`), so the socket's four lines are routed through
 * host 1 - `SPI2_HOST`; these are `spi_host_device_t` values, where 1 and 2 are
 * SPI2 and SPI3 and neither number is the peripheral in the name. The card's
 * board nets carry a `3` suffix (`CS3`, `SCLK3`) because they sit beside the
 * font chip; that is a net name, not this number. */
#define KNOT_BOARD_SD_SPI_HOST  1
/* The ladder a mount walks: the top speed a card is offered, and the floor it is
 * not taken below. 20 MHz is the practical ceiling for these 10K-pulled-up
 * lines; four is the slowest that still carries a 48 kHz WAV without stalling. */
#define KNOT_BOARD_SD_SPI_KHZ_MAX 20000u
#define KNOT_BOARD_SD_SPI_KHZ_MIN 4000u
#define KNOT_BOARD_SD_ATTEMPTS  3u
#define KNOT_BOARD_SD_RETRY_MS  200u
#define KNOT_BOARD_SD_SETTLE_MS 50u

/* USB Serial/JTAG carries logs and flashing, not business frames. BLE handles
 * provisioning and TCP carries KnotLink. Set this to 1 for a cable rescue build. */
#define KNOT_BOARD_CABLE_LINK   0
#define KNOT_BOARD_CONSOLE_UART 0
#define KNOT_BOARD_CONSOLE_BAUD 115200

/* The port the link's second face listens on, once the station has an address. */
#define KNOT_BOARD_LINK_PORT    7373

/* The microphone as the PDM pair the core's ESP32 backend knows: on the K10
 * these are the I2S BCLK and DIN lines, and platform/esp32s3's I2S backend
 * reads them with the additional facts below. */
#define KNOT_BOARD_MIC_CLK_PIN  0
#define KNOT_BOARD_MIC_DATA_PIN 39

/* The speaker: DAC channel 0 is the value the shared ESP32 backend expects;
 * the K10 speaks through I2S DOUT 45 instead. */
#define KNOT_BOARD_SPEAKER_DAC_CHAN 0
#define KNOT_BOARD_SPEAKER_PIN      45

/* ---- K10-specific facts: read by platform/esp32s3 and the board's main/ ---- */

/* One I2C master: XL9535, ES7243E, AHT20, camera SCCB and the external socket. */
#define KNOT_BOARD_I2C_SDA 47
#define KNOT_BOARD_I2C_SCL 48

#define KNOT_BOARD_EXPANDER_ADDR 0x20
#define KNOT_BOARD_AHT20_ADDR    0x38
#define KNOT_BOARD_MIC_CODEC_ADDR_FIRST 0x10
#define KNOT_BOARD_MIC_CODEC_ADDR_LAST  0x17

/* ILI9341 on SPI2, write-only, RST tied to 3V3. */
#define KNOT_BOARD_LCD_SPI_HOST 2
#define KNOT_BOARD_LCD_MOSI     21
#define KNOT_BOARD_LCD_SCLK     12
#define KNOT_BOARD_LCD_DC       13
#define KNOT_BOARD_LCD_CS       14
#define KNOT_BOARD_LCD_RST      (-1)
#define KNOT_BOARD_LCD_H_RES    240
#define KNOT_BOARD_LCD_V_RES    320

/* I2S: one controller, both directions, ES7243E on RX and NS4168 on TX. */
#define KNOT_BOARD_I2S_BCLK 0
#define KNOT_BOARD_I2S_WS   38
#define KNOT_BOARD_I2S_DIN  39
#define KNOT_BOARD_I2S_DOUT 45
#define KNOT_BOARD_I2S_MCLK 3

/* XL9535 pins. */
#define KNOT_BOARD_EXP_BACKLIGHT  (1u << 0)
#define KNOT_BOARD_EXP_CAMERA_RST (1u << 1)
#define KNOT_BOARD_EXP_USER_LED   (1u << 15)
#define KNOT_BOARD_EXP_BUTTON_A   (1u << 12)   /* P1.4, not P0.14 */
#define KNOT_BOARD_EXP_BUTTON_B   (1u << 2)

/* The K10 camera is a GC2145 (2 MP), not the OV2640 the first notes assumed.
 * Pins come from the DFR0992 schematic and DFRobot's CircuitPython port; the
 * SCCB pair is the shared I2C bus above, and the reset line is XL9535 P01.
 * DFRobot's own K10 framework (`who_camera.h`) is the authority for the data
 * order: D4..D7 are 18, 16, 15, 6. The community CircuitPython table rotates
 * those three and produces a glitched, banded frame - the mistake this comment
 * exists to stop being reintroduced. The framework also drives a 16 MHz XCLK,
 * which is the rate this board uses. */
/* DFRobot's K10 framework drives 16 MHz, and the esp32-camera GC2145 driver
 * is tuned for it. Espressif's own esp-video component runs its YUV422 profile
 * at 10 MHz with a different register table; only the XCLK here leaves the
 * esp32-camera PLL short - the sensor then emits a 84 KB frame instead of
 * 153 KB and the camera task overflows. */
#define KNOT_BOARD_CAMERA_XCLK_HZ 16000000
#define KNOT_BOARD_CAMERA_XCLK   7
#define KNOT_BOARD_CAMERA_PCLK   17
#define KNOT_BOARD_CAMERA_VSYNC  4
#define KNOT_BOARD_CAMERA_HREF   5
#define KNOT_BOARD_CAMERA_D0     8
#define KNOT_BOARD_CAMERA_D1     10
#define KNOT_BOARD_CAMERA_D2     11
#define KNOT_BOARD_CAMERA_D3     9
#define KNOT_BOARD_CAMERA_D4     18
#define KNOT_BOARD_CAMERA_D5     16
#define KNOT_BOARD_CAMERA_D6     15
#define KNOT_BOARD_CAMERA_D7     6

#endif

/* Whether this board has external RAM the core may spend on idle buffers. The
 * question is separate from the attribute below: a board says it has the room,
 * and the core decides what earns it. The K10 has 8 MB of PSRAM and answers 1. */
#define KNOT_BOARD_EXT_RAM 1

/* Memory placement for a module whose buffers are large and idle most of the
 * time. The K10 has PSRAM, but its internal RAM is what the loop's flash-writing
 * stack and the TLS handshake come from; a camera request buffer belongs in the
 * external segment. A board without PSRAM leaves this empty and the buffers stay
 * internal, which is the same code with a different address. */
#if defined(__GNUC__)
#define KNOT_EXT_RAM_BSS __attribute__((section(".ext_ram.bss")))
#else
#define KNOT_EXT_RAM_BSS
#endif

/* One realtime event, and no override: the port's own ceiling is what a reader
 * can take. The two readers of this socket hold an 8,192-byte event buffer and
 * a speech read of 4 KB, so a larger store would hold a frame whole and then
 * have it cut by the module that asked for it - a megabyte of external RAM
 * spent on being thrown away, which is the one thing buffering must not do. */

