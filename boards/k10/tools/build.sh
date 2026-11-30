#!/usr/bin/env bash
# Build the knot-k10 agent image in one of its three web states.
#
#   tools/build.sh release   CONFIG_KNOT_WEB=y, CONFIG_KNOT_WEB_DEBUG=n  (default)
#   tools/build.sh debug     CONFIG_KNOT_WEB=y, CONFIG_KNOT_WEB_DEBUG=y
#   tools/build.sh noweb     CONFIG_KNOT_WEB=n
#
# The state is chosen with an overlay on sdkconfig.defaults - the same pattern
# sdkconfig.defaults.ble uses for the provisioning image. All three presets ship
# in git; sdkconfig itself is generated and gitignored, so nothing tracked is
# ever edited by hand.
#
# Switching state is a clean rebuild: the generated sdkconfig is removed first,
# because a symbol already written into sdkconfig (e.g. "# CONFIG_KNOT_WEB_DEBUG
# is not set") outranks the defaults and would otherwise swallow the overlay's
# value. A state switch is a config change, so the world rebuilds once.
#
# Any extra arguments are passed through to `idf.py` (e.g.
# `-p /dev/cu.usbmodem* flash`).

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

# The three states, as the overlays layered on sdkconfig.defaults.
STATE="${1:-release}"
shift || true
case "$STATE" in
    release) OVERLAYS="sdkconfig.defaults" ;;
    debug)   OVERLAYS="sdkconfig.defaults;sdkconfig.defaults.debug" ;;
    noweb)   OVERLAYS="sdkconfig.defaults;sdkconfig.defaults.noweb" ;;
    *) echo "unknown state: $STATE (want release|debug|noweb)" >&2; exit 2 ;;
esac

# Bring the IDF toolchain in if it is not already on PATH.
if ! command -v idf.py >/dev/null 2>&1; then
    for candidate in "${IDF_PATH:-}" "$HOME/esp/esp-idf-v53" "$HOME/esp-idf-v53"; do
        if [[ -n "$candidate" && -f "$candidate/export.sh" ]]; then
            # shellcheck disable=SC1090
            . "$candidate/export.sh" >/dev/null 2>&1
            break
        fi
    done
fi
if ! command -v idf.py >/dev/null 2>&1; then
    echo "idf.py not on PATH; source \"\$IDF_PATH/export.sh\" first or set IDF_PATH" >&2
    exit 1
fi

# Drop the generated config so the overlay's values are applied fresh, then
# build. -D (the CMake cache variable), not the env var, is what makes idf.py
# reconfigure when the overlay list changes.
rm -f sdkconfig
idf.py -D "SDKCONFIG_DEFAULTS=$OVERLAYS" build "$@"
