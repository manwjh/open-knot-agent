#!/usr/bin/env bash
# Flash both images of the dual-image switch: agent@factory + provisioning@ota_0.
#
# The bootloader and the partition table did not change for the radio fix, so a
# plain run only rewrites the two app slots. Pass --full to also rewrite the
# bootloader, the partition table and the initial (all-0xFF) otadata.
#
# The K10's USB-Serial-JTAG open resets the board, so a monitor started after
# the flash boots it again - the [prov] log worth reading is that second boot.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PORT="${K10_PORT:-$(ls /dev/cu.usbmodem* 2>/dev/null | head -n1)}"

# The firmware image is named by the board's CMake `project()`, not by a
# constant copied into this script: renaming the board must not leave a stale
# binary name behind to be grepped for.
APP_BIN="$(sed -nE 's/^[[:space:]]*project\(([A-Za-z0-9_]+)\).*/\1/p' "$ROOT/CMakeLists.txt" | head -n1).bin"
if [[ "$APP_BIN" == ".bin" ]]; then
    echo "could not read the board project name from $ROOT/CMakeLists.txt" >&2
    exit 1
fi

if [[ -z "$PORT" ]]; then
    echo "no K10 USB serial port found; set K10_PORT=/dev/cu.usbmodem..." >&2
    exit 1
fi

if ! command -v esptool.py >/dev/null 2>&1; then
    echo "esptool.py not on PATH; run \`. \"\$IDF_PATH/export.sh\"\` first" >&2
    exit 1
fi

FULL=0
MONITOR=0
for arg in "$@"; do
    case "$arg" in
        --full) FULL=1 ;;
        --monitor) MONITOR=1 ;;
        *) echo "unknown arg: $arg" >&2; exit 2 ;;
    esac
done

FLASH=(-b 460800 --before default_reset --after hard_reset write_flash)
APP_ARGS=(
    0x20000  "$ROOT/build/$APP_BIN"      # agent @ factory
    0x420000 "$ROOT/build-ble/$APP_BIN"  # provisioning @ ota_0
)

echo "board: $PORT"

if [[ $FULL -eq 1 ]]; then
    esptool.py --chip esp32s3 --port "$PORT" "${FLASH[@]}" \
        0x0      "$ROOT/build/bootloader/bootloader.bin" \
        0x8000   "$ROOT/build/partition_table/partition-table.bin" \
        0x10000  "$ROOT/build/ota_data_initial.bin" \
        "${APP_ARGS[@]}"
else
    esptool.py --chip esp32s3 --port "$PORT" "${FLASH[@]}" \
        "${APP_ARGS[@]}"
fi

if [[ $MONITOR -eq 1 ]]; then
    exec idf.py -B "$ROOT/build" -p "$PORT" monitor
fi

echo "flashed. To watch the provisioning boot's [prov] log:"
echo "  idf.py -B \"$ROOT/build\" -p \"$PORT\" monitor"
