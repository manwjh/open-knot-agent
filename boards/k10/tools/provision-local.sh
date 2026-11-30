#!/usr/bin/env bash
# Put this bench's Wi-Fi into the board's settings and remembered list.
#
# The credentials live in ../wifi.local.env (gitignored), never in the firmware:
# the settings are NVS, and the cable is the same one a person would use by hand.
# Nothing here is compiled in, so a rebuild cannot leak the password and a wipe
# really does forget it.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ENV_FILE="${1:-$ROOT/wifi.local.env}"
PORT="${K10_PORT:-$(ls /dev/cu.usbmodem* 2>/dev/null | head -n1)}"

if [[ -z "$PORT" ]]; then
    echo "no K10 USB serial port found; set K10_PORT=/dev/cu.usbmodem..." >&2
    exit 1
fi
PROVISION="$ROOT/../../knot-core/tools/provision.py"

if [[ ! -f "$ENV_FILE" ]]; then
    echo "missing $ENV_FILE — copy wifi.local.env.example and fill it in" >&2
    exit 1
fi

# shellcheck disable=SC1090
source "$ENV_FILE"

if [[ -z "${K10_WIFI_SSID:-}" ]]; then
    echo "$ENV_FILE does not set K10_WIFI_SSID" >&2
    exit 1
fi
if [[ -z "${XKNOT_TOOLS_API_KEY:-}" ]]; then
    echo "$ENV_FILE does not set XKNOT_TOOLS_API_KEY" >&2
    exit 1
fi
if [[ -z "${LLM_API_KEY:-}" ]]; then
    echo "$ENV_FILE does not set LLM_API_KEY" >&2
    exit 1
fi

XKNOT_TOOLS_BASE_URL="${XKNOT_TOOLS_BASE_URL:-https://llmworld.net}"
XKNOT_TOOLS_BASE_URL="${XKNOT_TOOLS_BASE_URL%/}"
LLM_BASE_URL="${LLM_BASE_URL:-https://api.deepseek.com/v1/chat/completions}"
LLM_BASE_URL="${LLM_BASE_URL%/}"

echo "board: $PORT"
echo "network: $K10_WIFI_SSID"

# The K10's serial open resets the board, so each command gets a boot's worth of
# time and the script does not poll the status afterwards: every poll would be
# another reset. The writes are in NVS before the board reboots, and the station
# joins on its own.
python3 "$PROVISION" --port "$PORT" --timeout 10 set wifi.ssid "$K10_WIFI_SSID"
python3 "$PROVISION" --port "$PORT" --timeout 10 set wifi.pass "${K10_WIFI_PASS:-}"
python3 "$PROVISION" --port "$PORT" --timeout 10 ap add "$K10_WIFI_SSID" "${K10_WIFI_PASS:-}"
python3 "$PROVISION" --port "$PORT" --timeout 10 set tools.base "$XKNOT_TOOLS_BASE_URL"
python3 "$PROVISION" --port "$PORT" --timeout 10 set tools.key "$XKNOT_TOOLS_API_KEY"
python3 "$PROVISION" --port "$PORT" --timeout 10 set llm.base "$LLM_BASE_URL"
python3 "$PROVISION" --port "$PORT" --timeout 10 set llm.key "$LLM_API_KEY"
python3 "$PROVISION" --port "$PORT" --timeout 10 set agent.budget 23456

echo "Wi-Fi, chat account (llm) and XKnot /v1/tools credentials written; the board joins on its own."
echo "press B twice for the Wi-Fi card, or read it over the network:"
echo "  python3 $PROVISION --port <board-ip>:7373 get wifi.status"
