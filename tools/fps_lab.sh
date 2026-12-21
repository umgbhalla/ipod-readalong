#!/bin/bash
# Calibrated NanoEmu motion baseline (emulator only; never installs on a device).
# Builds ReadAlong with RA_TR_PROFILE=1, runs tools/fps_lab.py (two Session 1
# replays with the LCD audit and 8 ms finger samples) and prints one table.
# Start it only through the bus, one QEMU machine-wide:
#   trochia run -- tools/fps_lab.sh [--app ZIP] [--out DIR] [--keep-frames] [--runs AB]
set -euo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
OUT="$REPO/build/fps-lab/$(git -C "$REPO" rev-parse --short HEAD)"
APP=""
ARGS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --app) APP=$2; shift 2 ;;
        --out) OUT=$2; shift 2 ;;
        *) ARGS+=("$1"); shift ;;
    esac
done
if [ -z "$APP" ]; then
    # dist/ReadAlong.zip is tracked: put the release package back afterwards.
    CLEAN=0
    git -C "$REPO" diff --quiet -- dist/ReadAlong.zip 2>/dev/null && CLEAN=1
    RA_TR_PROFILE=1 RA_JOBS=1 nice -n 15 "$REPO/app/build_nanoapp.sh" >"${TMPDIR:-/tmp}/fps_lab_build.log" 2>&1 \
        || { tail -20 "${TMPDIR:-/tmp}/fps_lab_build.log"; exit 1; }
    mkdir -p "$OUT"
    cp "$REPO/dist/ReadAlong.zip" "$OUT/ReadAlong-profile.zip"
    APP="$OUT/ReadAlong-profile.zip"
    [ "$CLEAN" = 1 ] && git -C "$REPO" checkout -q -- dist/ReadAlong.zip
fi
exec nice -n 15 python3 "$REPO/tools/fps_lab.py" --app "$APP" --out "$OUT" ${ARGS[@]+"${ARGS[@]}"}
