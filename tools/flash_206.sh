#!/usr/bin/env bash
# Flash a TamaPoke AMOLED-2.06 build and keep the pet save in NVS.
#
# Build first with arduino-cli --output-dir DIR. DIR holds the images of one
# unit, for example out/James (see README, "Optional: trainer name").
#
# The default mode writes only the app at 0x10000. When DIR/flashed.bin exists,
# esptool writes only the 4 KB sectors that differ from it. esptool then checks
# the MD5 of the whole app and rewrites it all if the check fails.
# DIR/flashed.bin is a copy of the app that was last written to the unit.
#
# --fresh writes the 16 MB merged image at 0x0. It erases NVS, so the unit
# starts with a new egg. Use it only for a new unit.
#
# After the flash, tools/set_time.py waits for the board to boot and sets
# its clock to the host time if the clock is off by more than 2 minutes.
# It needs python3 with pyserial. --no-time skips it.
#
# Needs esptool 5 (--diff-with). The default is the idf61 wrapper. Set ESPTOOL
# to the path of another esptool 5 to override it.
#
# Usage:
#   tools/flash_206.sh --port /dev/ttyACM0 --out out/James
#   tools/flash_206.sh --port /dev/ttyACM0 --out out/James --fresh
set -euo pipefail

PORT=""
OUT=""
FRESH=0
SET_TIME=1

while [[ $# -gt 0 ]]; do
  case "$1" in
    --port)  PORT="$2"; shift 2 ;;
    --out)   OUT="$2"; shift 2 ;;
    --fresh) FRESH=1; shift ;;
    --no-time) SET_TIME=0; shift ;;
    -h|--help) sed -n '2,24p' "$0"; exit 0 ;;
    *) echo "Unknown arg: $1" >&2; exit 1 ;;
  esac
done

[[ -n "$PORT" ]] || { echo "Pass --port /dev/ttyACM0" >&2; exit 1; }
[[ -n "$OUT" ]] || { echo "Pass --out DIR, the build output of one unit" >&2; exit 1; }

if [[ -n "${ESPTOOL:-}" ]]; then
  esptool=( "$ESPTOOL" )
elif command -v idf61 >/dev/null; then
  esptool=( idf61 esptool.py )
else
  echo "esptool 5 not found: install the idf61 wrapper or set ESPTOOL" >&2
  exit 1
fi

APP_OFF=0x10000
app="${OUT}/TamaPoke.ino.bin"
merged="${OUT}/TamaPoke.ino.merged.bin"
ref="${OUT}/flashed.bin"

[[ -f "$app" ]] || { echo "Missing $app: build first" >&2; exit 1; }

args=( --chip esp32s3 --port "$PORT" write-flash )
if [[ "$FRESH" -eq 1 ]]; then
  [[ -f "$merged" ]] || { echo "Missing $merged: build first" >&2; exit 1; }
  args+=( 0x0 "$merged" )
elif [[ -f "$ref" ]]; then
  # --diff-with takes every argument after it as a file name.
  args+=( "$APP_OFF" "$app" --diff-with "$ref" )
else
  args+=( "$APP_OFF" "$app" )
fi

echo "+ ${esptool[*]} ${args[*]}"
"${esptool[@]}" "${args[@]}"
cp -f "$app" "$ref"
echo "Done. ${ref} now matches the app on the unit."

if [[ "$SET_TIME" -eq 1 ]]; then
  python3 "$(dirname "$0")/set_time.py" --port "$PORT" --max-skew 120
fi
