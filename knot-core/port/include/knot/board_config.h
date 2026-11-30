#ifndef KNOT_BOARD_CONFIG_H
#define KNOT_BOARD_CONFIG_H

/* The facts a board has and the core cannot: which partition the firmware's own
 * volume lives in, which cable carries frames and logs, which pins the
 * microphone, the speaker and the card are soldered to, and which port the
 * link's second face listens on.
 *
 * A board answers by putting a `knot_board_config.h` on the build's include
 * path; its project names the directory, this header includes it. Nothing here
 * has a default. A fact left out is a compile error at the line that needs it,
 * rather than a number inherited from the first board, which is how a pin ends
 * up driving two devices at once.
 *
 * The drivers stay in the core: a value differs between boards, an I2S PDM
 * channel does not. What differs about a driver's shape - no microphone, no
 * card - is a build option (`KNOT_MIC`, `KNOT_SD`), not a file to copy. */

#include "knot_board_config.h"

/* KNOT_BOARD_PANEL_WIDTH, KNOT_BOARD_PANEL_HEIGHT
 *   The glass, in pixels. The canvas's unit space and the view's character grid
 *   are both laid out against these, so a board with a different panel needs no
 *   change above this line. The prompt's hardware block states the same numbers
 *   in words, because a model choosing a size wants the shape, not the macro.
 *
 * KNOT_BOARD_FLASH_PARTITION, KNOT_BOARD_FLASH_MOUNT
 *   The firmware's own volume: a LittleFS partition on the chip's flash, plus
 *   the path it is mounted at before anything reads it.
 *
 * KNOT_BOARD_SD_MOUNT, KNOT_BOARD_SD_PIN_CS, KNOT_BOARD_SD_PIN_MOSI,
 * KNOT_BOARD_SD_PIN_MISO, KNOT_BOARD_SD_PIN_SCLK, KNOT_BOARD_SD_SPI_HOST
 *   The card: the path it is mounted at, the four lines the socket uses, and
 *   which SPI controller they hang off. All four are the board's because the
 *   ESP-IDF sdspi driver does not bring the bus up: it attaches a device to a
 *   bus somebody else already initialised, and a backend that skipped that step
 *   would be talking on whatever pins the controller happened to default to. The host number is a
 *   board fact and not a default, because the controller a card shares with a
 *   panel is a bus somebody else already owns. It is a `spi_host_device_t`
 *   (SPI2_HOST is 1, SPI3_HOST is 2), not the peripheral number in the name: a mount that asked for the
 *   panel's controller by accident answers ESP_ERR_INVALID_STATE and reads as a
 *   card that is not there. The three pins are the board's to bring up.
 *
 * KNOT_BOARD_SD_SPI_KHZ_MAX, KNOT_BOARD_SD_SPI_KHZ_MIN, KNOT_BOARD_SD_ATTEMPTS,
 * KNOT_BOARD_SD_RETRY_MS, KNOT_BOARD_SD_SETTLE_MS
 *   How the card is approached. A mount offers the top clock and steps down to
 *   the floor, so the same image serves a fast card and a long cable without a
 *   setting; the clock it settled on is readable as `knot_sd_khz`. These are the
 *   board's because what they cover is the board: a card that fails a cold boot
 *   at one clock and answers at a lower one, or a bus that shares its lines with
 *   a panel still holding them.
 *
 * KNOT_BOARD_CABLE_LINK
 *   Whether the serial cable carries business frames as well as logs. A board
 *   that provisions over BLE and serves KnotLink over TCP answers 0: the cable
 *   stays available for logs, flashing and rescue without blocking stream output.
 *   A board that needs the cable as a control face answers 1.
 *
 * KNOT_BOARD_CONSOLE_UART, KNOT_BOARD_CONSOLE_BAUD
 *   The serial console: a UART number and the rate a person's terminal is
 *   opened at. It carries logs regardless of KNOT_BOARD_CABLE_LINK.
 *
 * KNOT_BOARD_MIC_CLK_PIN, KNOT_BOARD_MIC_DATA_PIN
 *   The microphone as its two PDM lines: the clock an output, the data an
 *   input.
 *
 * KNOT_BOARD_SPEAKER_DAC_CHAN
 *   The speaker as the DAC channel the board wires to it.
 *
 * KNOT_BOARD_LINK_PORT
 *   The port the link's second face listens on, once the station has an address.
 *   A fact of the build rather than of the network: the client that connects has
 *   to know the number.
 *
 * KNOT_BOARD_EXT_RAM
 *   Whether this board has external RAM the core may spend on buffers that are
 *   idle most of the time. A capability rather than a size: the core decides
 *   which buffers earn the room, and a board that answers 0 keeps them internal.
 *   `KNOT_EXT_RAM_BSS` is the attribute that places them, and a board without
 *   PSRAM leaves it empty. */

#endif
