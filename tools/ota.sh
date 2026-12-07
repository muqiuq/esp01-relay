#!/usr/bin/env bash
# Build the OTA firmware image and optionally install it on a running device (POST /api/ota).
#
# Usage: tools/ota.sh                         build only -> dist/esp01-relay-<version>.bin
#        tools/ota.sh [--no-build] <host>     build (unless --no-build), copy to dist/ and upload
#   DEVICE_PASSWORD=...  web interface password (user "admin"), if one is set
#   ENV_NAME=...        PlatformIO environment (default esp01_1m, e.g. esp01_1m_http)
#   PIO=...             path to the PlatformIO CLI (auto-detected)
set -euo pipefail

ENV_NAME="${ENV_NAME:-esp01_1m}"
BUILD=1

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
    sed -n '2,8p' "$0" | sed 's/^# \{0,1\}//'
    exit 0
fi

if [[ "${1:-}" == "--no-build" ]]; then
    BUILD=0
    shift
fi

HOST="${1:-}"

cd "$(dirname "$0")/.."

PIO="${PIO:-$(command -v pio || true)}"
PIO="${PIO:-$HOME/.platformio/penv/bin/pio}"

if [[ $BUILD -eq 1 ]]; then
    "$PIO" run -e "$ENV_NAME"
fi

BIN=".pio/build/$ENV_NAME/firmware.bin"
if [[ ! -f "$BIN" ]]; then
    echo "Firmware not found: $BIN" >&2
    exit 1
fi

VERSION=$(sed -n 's/.*FIRMWARE_VERSION "\([^"]*\)".*/\1/p' src/version.h)
mkdir -p dist
OUT="dist/esp01-relay-${VERSION:-unknown}.bin"
cp "$BIN" "$OUT"
SIZE=$(wc -c <"$OUT" | tr -d ' ')
echo "Firmware image: $OUT ($SIZE bytes)"
# 1 MB flash, 1m64 layout: two images must fit into ~940 KB for OTA (docs/Development.md, flash budget).
LIMIT=${SIZE_LIMIT:-481280}
if (( SIZE > LIMIT )); then
    echo "Image is larger than $LIMIT bytes: OTA updates would no longer fit." >&2
    exit 1
fi

if [[ -z "$HOST" ]]; then
    exit 0
fi

AUTH=()
if [[ -n "${DEVICE_PASSWORD:-}" ]]; then
    AUTH=(-u "admin:$DEVICE_PASSWORD")
fi

echo "Uploading $BIN ($(wc -c <"$BIN" | tr -d ' ') bytes) to http://$HOST/ ..."
curl --fail-with-body --show-error --progress-bar ${AUTH[@]+"${AUTH[@]}"} \
    -F "firmware=@$BIN" "http://$HOST/api/ota"
echo

echo "Waiting for the device to come back ..."
for _ in $(seq 1 30); do
    sleep 3
    if STATUS=$(curl -fsS --max-time 3 ${AUTH[@]+"${AUTH[@]}"} "http://$HOST/api/status" 2>/dev/null); then
        VERSION=$(printf '%s' "$STATUS" | sed -n 's/.*"firmware":"\([^"]*\)".*/\1/p')
        echo "Device is back online, firmware ${VERSION:-unknown}."
        exit 0
    fi
done

echo "Device did not respond within 90 s - check it manually." >&2
exit 1
