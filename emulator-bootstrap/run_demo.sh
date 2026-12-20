#!/bin/bash
# Emulator-only demo: boot NanoEmu + official NanoApps disk + our ReadAlong app.
# Never flashes or talks to a physical iPod.
#
#   emulator-bootstrap/run_demo.sh [PACKAGE_DIR]
#
# Env:
#   KIT=/path/to/NanoEmu/runs/retailos-working-v2
#   APP=/path/to/ReadAlong.zip or ReadAlong.nanoapp
#   SCREEN=none (headless + screenshot) | cocoa (opens the NanoEmu window)
#   MS=milliseconds before the emulator auto-stops in headless mode (default 100000)
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
KIT=${KIT:-/Users/zeus/hub/NanoEmu/runs/retailos-working-v2}
QEMU=${QEMU:-$KIT/NanoEmu-fixed.app/Contents/MacOS/qemu-system-arm}
BASE_DISK=${BASE_DISK:-$KIT/nanoapps-disk/Files}
APP=${APP:-$REPO/dist/ReadAlong.zip}
PACKAGE=${1:-${PACKAGE:-$REPO/fixture/dist/the-lantern-keeper}}
SCREEN=${SCREEN:-none}
MS=${MS:-110000}
OUT=${OUT:-$REPO/evidence/emulator}
mkdir -p "$OUT"
[ -x "$QEMU" ] || { echo "QEMU not found: $QEMU" >&2; exit 1; }
[ -d "$BASE_DISK/Apps" ] || { echo "Extract official NanoApps-disk.zip to $BASE_DISK first" >&2; exit 1; }
[ -e "$APP" ] || { echo "ReadAlong app not built: $APP (run app/build_nanoapp.sh)" >&2; exit 1; }
[ -f "$PACKAGE/manifest.json" ] || { echo "ReadAlong package not built: $PACKAGE" >&2; exit 1; }

STAGE="$KIT/nanoapps-emu/Files"
# Launching through `.autolaunch` races the Home transition on this captured
# snapshot (the NanoApps refresh timer fires mid-navigation and aborts). The
# demo driver therefore opens Home, swipes to the ReadAlong icon (page 7 in
# the official disk with our app added) and taps it.
STAGE_ARGS=(--base-disk "$BASE_DISK" --app "$APP" --package "$PACKAGE" --out "$STAGE" --no-autolaunch)
if [ "${MOCK_CLOCK:-1}" = "0" ]; then STAGE_ARGS+=(--no-mock); fi
if [ "${AUTOOPEN:-1}" = "0" ]; then STAGE_ARGS+=(--no-autoopen); fi
python3 "$HERE/stage_demo.py" "${STAGE_ARGS[@]}"

make -s -C "$HERE" >/dev/null
python3 "$HERE/build_blob.py" --out-dir "$KIT/nanoapps-bootstrap"
python3 "$HERE/patch_boot.py" --kit-boot "$KIT/boot.cjs" --out "$KIT/boot-nanoapps-bootstrap.cjs"

LOG="$OUT/emulator-run.log"
rm -f "$LOG"
(
  cd "$KIT"
  NANO7_FILES="$STAGE" NO_WEB=1 SCREEN="$SCREEN" HOST_AUDIO="${HOST_AUDIO:-0}" PCM="${PCM:-}" NANO7_RTC=snapshot ICOUNT=off MS="$MS" \
    node boot-nanoapps-bootstrap.cjs "$QEMU" "$KIT/NanoInspector-39A10023-SDRAM-32MiB.bin" "$KIT/Firmware.MSE" "$KIT/bootrom-vrom.bin"
) > "$LOG" 2>&1 &
PID=$!
trap 'kill "$PID" 2>/dev/null || true' EXIT
for i in $(seq 1 200); do
  RUN=$(sed -n 's/^Test directory: //p' "$LOG" 2>/dev/null | head -1 || true)
  if [ -n "${RUN:-}" ] && [ -S "$RUN/qmp.sock" ] && grep -q 'paused T05' "$LOG" 2>/dev/null; then break; fi
  sleep 0.25
done
[ -n "${RUN:-}" ] || { echo "Emulator did not start; see $LOG" >&2; tail -20 "$LOG" >&2; exit 1; }
echo "run: $RUN"

if [ "$SCREEN" = "none" ] || [ "${SCREEN%%[,]*}" = "none" ]; then
  PPM="$OUT/readalong-emulator.ppm"
  ( cd "$KIT" && node - "$RUN" "$PPM" <<'JS'
const path=require('path'); const {connect,sleep}=require(path.join(process.cwd(),'nano.cjs'));
(async()=>{
  const [run,shot]=process.argv.slice(2); const q=await connect(run);
  await sleep(800);
  await q.tap(139,110,180); await sleep(700);
  await q.tap(180,50,180); await sleep(6500);
  for(let i=1;i<=6;i++){ await q.swipe(210,216,25,216,350); await sleep(850); }
  await q.tap(180,215,180); await sleep(5000);
  await q.shot(shot);
  q.close();
})().catch(e=>{console.error(e);process.exit(1);});
JS
  )
  python3 - "$PPM" <<'PY'
import sys
from PIL import Image
p=sys.argv[1]; im=Image.open(p); png=p[:-4]+'.png'; im.save(png); print('screenshot:',png,im.size)
PY
  echo "log: $LOG"
else
  echo "NanoEmu window running. Tap English (US) -> Done; ReadAlong auto-launches after NanoApps registers."
  echo "log: $LOG (press Ctrl-C or close the window to stop)"
  wait "$PID"
fi
