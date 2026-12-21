#!/bin/bash
# Build ReadAlong as a NanoApps .nanoapp using a local NanoApps checkout.
# Usage: app/build_nanoapp.sh [NANOAPPS_DIR]
# Pass the P8 fork for Home playback, or the original SDK for local playback.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
NANOAPPS=${1:-${NANOAPPS:-/Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps}}
TARGET="$NANOAPPS/apps/readalong"
[ -f "$NANOAPPS/start" ] || { echo "NanoApps checkout not found: $NANOAPPS" >&2; exit 1; }
[ -f "$REPO/ui/ra_ui.c" ] || { echo "shared UI missing: $REPO/ui/ra_ui.c" >&2; exit 1; }
if [ -f "$NANOAPPS/sdk/hb_resume.h" ] && [ -f "$NANOAPPS/sdk/hb_background.h" ]; then
    echo "Audio support includes the P8 service and local playback"
else
    echo "Local playback only. For Home playback build with the P8 SDK."
fi
mkdir -p "$TARGET"
cp "$HERE/readalong.c" "$HERE/ra_keys.h" "$HERE/Info.plist" "$HERE/Makefile" "$TARGET/"
cp "$HERE/ra_key_nav.h" "$TARGET/"
cp "$HERE/ra_manifest.c" "$HERE/ra_manifest.h" "$TARGET/"
cp "$HERE/ra_chapter.c" "$HERE/ra_chapter.h" "$TARGET/"
cp "$HERE/ra_audio.c" "$HERE/ra_audio.h" "$HERE/ra_audio_out.c" "$HERE/ra_audio_out.h" "$HERE/ra_refill.h" "$TARGET/"
cp "$HERE/ra_refill.c" "$TARGET/"
cp "$HERE/ra_background.c" "$HERE/ra_background.h" "$TARGET/"
cp "$HERE/ra_tempo.c" "$HERE/ra_tempo.h" "$TARGET/"
cp "$HERE/minimp3_impl.c" "$REPO/third_party/minimp3.h" "$TARGET/"
cp "$REPO/ui/ra_ui.c" "$REPO/ui/ra_ui.h" "$TARGET/"
cp "$REPO/ui/ra_library.c" "$REPO/ui/ra_library.h" "$TARGET/" 2>/dev/null || true
cp "$REPO/ui/ra_theme.c" "$REPO/ui/ra_theme.h" "$TARGET/"
cp "$REPO/ui/ra_figure.c" "$REPO/ui/ra_figure.h" "$TARGET/"
cp "$REPO/ui/ra_inline.c" "$REPO/ui/ra_inline.h" "$REPO/ui/ra_inline_map.c" "$REPO/ui/ra_inline_map.h" "$TARGET/"
cp "$REPO/ui/ra_rich.c" "$REPO/ui/ra_rich.h" "$REPO/ui/ra_rich_map.c" "$REPO/ui/ra_rich_map.h" "$TARGET/"
cp "$REPO"/ui/fonts/*.c "$REPO/ui/fonts/ra_fonts.h" "$TARGET/"
cp "$REPO/ui/ra_widgets.c" "$REPO/ui/ra_widgets.h" "$TARGET/"
cp "$REPO/ui/ra_setpanel.c" "$REPO/ui/ra_setpanel.h" "$TARGET/"
cp "$REPO/ui/ra_transition.c" "$REPO/ui/ra_transition.h" "$TARGET/"
cp "$REPO/ui/ra_present.c" "$REPO/ui/ra_present.h" "$TARGET/"
cp "$REPO/ui/ra_shot.c" "$REPO/ui/ra_shot.h" "$TARGET/"
cp "$REPO/ui/ra_comp.c" "$REPO/ui/ra_comp.h" "$TARGET/"
cp "$REPO/ui/ra_depth.c" "$REPO/ui/ra_depth.h" "$REPO/ui/ra_depth_assets.c" "$REPO/ui/ra_depth_assets.h" "$TARGET/"
cp "$REPO/ui/ra_search.c" "$REPO/ui/ra_search.h" "$REPO/ui/ra_search_idx.c" "$REPO/ui/ra_search_idx.h" "$TARGET/"
cp "$REPO/ui/ra_orient.c" "$REPO/ui/ra_orient.h" "$TARGET/"
cp "$REPO/ui/ra_rotate.c" "$REPO/ui/ra_rotate.h" "$TARGET/"
cp "$REPO/ui/icons/ra_icons.c" "$REPO/ui/icons/ra_icons.h" "$TARGET/"
cp "$REPO/ui/ra_skin.c" "$REPO/ui/ra_skin.h" "$TARGET/"
cp "$REPO/ui/classic/ra_classic_assets.c" "$REPO/ui/classic/ra_classic_assets.h" "$TARGET/"
cp "$REPO/core/readalong.c" "$TARGET/readalong_core.c"
cp "$REPO/core/readalong.h" "$REPO/core/readalong_player.h" "$TARGET/"
# The commit goes into each screen capture's sidecar (docs/device-debugging.md).
RA_APP_SHA=$(git -C "$REPO" rev-parse --short=7 HEAD 2>/dev/null || echo unknown)
git -C "$REPO" diff --quiet HEAD -- 2>/dev/null || RA_APP_SHA="$RA_APP_SHA+dirty"
# JOBS=1 on a shared machine (default 2).
make -j"${JOBS:-2}" -C "$TARGET" clean
make -j"${JOBS:-2}" -C "$TARGET" all RA_APP_SHA="$RA_APP_SHA"
# Launch budget. The resident loads an app only when the OS heap's largest
# free block holds span (code + data + .bss) + alignment + 256 KB
# (hb_reloc_file.c HB_RELOC_HEAP_MARGIN, logged HEAVYNO when it refuses).
# The nano reports a 2 MiB largest block at launch (device traces rc1/rc2a:
# HEAPMAX 0x00200000), so a span above 1,834,992 bytes never launches there
# even though NanoEmu (4 MiB) runs it. Keep big buffers in the OS heap.
python3 - "$TARGET/build/readalong.hbapp" <<'PY'
import struct, sys
h = struct.unpack("<6I", open(sys.argv[1], "rb").read(24))
span, align = h[3], h[5]
limit = 2 * 1024 * 1024 - 256 * 1024 - align
print("Launch budget: span %d of %d bytes (%d to spare)" % (span, limit, limit - span))
if span > limit:
    sys.exit("app span %d exceeds the device launch budget %d: the resident refuses it (HEAVYNO)" % (span, limit))
PY
mkdir -p "$REPO/dist"
( cd "$NANOAPPS" && python3 ./start package readalong --output "$REPO/dist/ReadAlong.zip" )
echo "Built: $REPO/dist/ReadAlong.zip"
echo "Payload: $TARGET/build/readalong.hbapp"
