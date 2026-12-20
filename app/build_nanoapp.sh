#!/bin/bash
# Build ReadAlong as a NanoApps .nanoapp using a local NanoApps checkout.
# Usage: app/build_nanoapp.sh [NANOAPPS_DIR]
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
NANOAPPS=${1:-${NANOAPPS:-/Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps}}
TARGET="$NANOAPPS/apps/readalong"
[ -f "$NANOAPPS/start" ] || { echo "NanoApps checkout not found: $NANOAPPS" >&2; exit 1; }
[ -f "$REPO/ui/ra_ui.c" ] || { echo "shared UI missing: $REPO/ui/ra_ui.c" >&2; exit 1; }
mkdir -p "$TARGET"
cp "$HERE/readalong.c" "$HERE/Info.plist" "$HERE/Makefile" "$TARGET/"
cp "$REPO/ui/ra_ui.c" "$REPO/ui/ra_ui.h" "$TARGET/"
cp "$REPO/core/readalong.c" "$TARGET/readalong_core.c"
cp "$REPO/core/readalong.h" "$REPO/core/readalong_player.h" "$TARGET/"
make -C "$TARGET" clean all
mkdir -p "$REPO/dist"
( cd "$NANOAPPS" && python3 ./start package readalong --output "$REPO/dist/ReadAlong.zip" )
echo "Built: $REPO/dist/ReadAlong.zip"
echo "Payload: $TARGET/build/readalong.hbapp"
