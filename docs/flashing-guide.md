# Flashing / updating NanoApps and ReadAlong on the iPod nano 7

This guide covers two different things that both get called "flashing":

1. **NanoApps firmware** — the custom RetailOS IPSW + disk resident
   (`Library/resident.hbapp`), installed through Finder/Apple Devices.
2. **ReadAlong app only** — replacing `Apps/ReadAlong.nanoapp`; no firmware
   flash and no RetailOS change.

If you only want the newest ReadAlong build, use **Part B**. Use **Part A** only
when you intentionally want to update the NanoApps firmware/runtime itself.

> **Safety first:** a firmware update is the riskiest operation here. Back up
> the iPod's disk first. Use **Check for Update** with the matching IPSW, not
> **Restore**, unless you accept wiping the iPod. Never use an IPSW built for the
> other hardware revision (2012 vs 2015). Do not run iTunes/Finder "Restore"
> while a third-party library tool is writing the device.

---

## Part A — Flash/update NanoApps firmware to the latest version

### A1. Identify the hardware revision

The firmware IPSW is specific to the nano 7 hardware revision:

- `2012` — original 2012 iPod nano 7 (`NanoApps-2012-Model.ipsw`)
- `2015` — 2015 revision (`NanoApps-2015-Model.ipsw`)

Check the model number on the back of the iPod or in Settings → General →
About, or use the revision you previously chose in `./start`. If you do not
know, do not guess; identify it first. The local `./start` setup prompts for
`[2012/2015]`.

### A2. Back up everything you care about

With the iPod mounted read-write (Connected mode, or while Finder shows it as a
disk), copy at minimum:

```sh
DEV=/Volumes/IPOD
BACKUP="$HOME/ipod-backup-$(date +%Y%m%d-%H%M%S)"
mkdir -p "$BACKUP"
COPYFILE_DISABLE=1 cp -Rp \
  "$DEV/Apps" "$DEV/Data" "$DEV/Library" \
  "$DEV/iPod_Control/iTunes" "$DEV/iPod_Control/Artwork" "$DEV/iPod_Control/Device" \
  "$BACKUP/" 2>/dev/null || true
# Optional: full disk image/copy of Music and any other folders you added
# COPYFILE_DISABLE=1 cp -Rp "$DEV/iPod_Control/Music" "$BACKUP/iPod_Control/" 2>/dev/null || true
```

- `Data/ReadAlong/` contains the books and listening state. Keep it.
- `Library/resident.hbapp` is the custom resident; record its hash:
  `shasum -a 256 "$DEV/Library/resident.hbapp" > "$BACKUP/resident.sha256"`.
- Remove macOS AppleDouble files (`._*`) from any folder you copy to the iPod;
  they can confuse the NanoApps catalog/artwork parsers.
- If the device is currently in use by `./start trace` or another SCSI tool,
  finish that and eject/remount cleanly before flashing.

### A3. Download the latest official NanoApps release

Get the latest release from:
`https://github.com/nfzerox/NanoApps/releases/latest`

Download:

- `NanoApps-2012-Model.ipsw` **or** `NanoApps-2015-Model.ipsw` (matching A1)
- `NanoApps-disk.zip`

Optional integrity check:

```sh
shasum -a 256 NanoApps-2012-Model.ipsw NanoApps-disk.zip
```

### A4. Flash the IPSW from Finder / Apple Devices / iTunes

1. Connect the iPod by USB and unlock it.
2. Open **Finder** on macOS (or **Apple Devices** / **iTunes** on Windows).
   Select the iPod in the sidebar.
3. Hold **Option** (Mac) or **Shift** (Windows) and click **Check for Update**.
4. Choose the downloaded `NanoApps-<revision>-Model.ipsw`.
5. Confirm the update and wait. The iPod will reboot and reconnect; do not
   unplug it during this step.
6. If Finder says the iPod was restored or asks to set it up, complete the
   on-device setup and reconnect it. (A **Restore** wipes user data; an update
   normally keeps the disk, but the backup from A2 is your safety net.)

If the update fails or the iPod does not reconnect, restore the backup/IPS W
only with the exact matching revision.

### A5. Install the matching `NanoApps-disk.zip`

1. Unzip `NanoApps-disk.zip`. It contains four top-level folders:
   `Apps/`, `Data/`, `iOS/`, and `Library/`.
2. Copy those folders to the **top level** of the mounted iPod volume
   (`/Volumes/IPOD/` on macOS). Merge with existing folders; do not delete
   `Data/ReadAlong/` (your books/state).
3. Make sure no `._*` files are copied:

```sh
find /Volumes/IPOD -name '._*' -delete
```

4. Eject cleanly, then reconnect or reboot the iPod. Homebrew apps should
   appear on the home screen. If they do not, tap Settings and go Home, or
   restart the iPod.

### A6. Local source build (optional, equivalent)

If you want the latest local NanoApps source instead of the release download:

```sh
cd /Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps
./start deps                 # install/check host + device build dependencies
./start firmware build --revision 2012   # or 2015; build only, never flashes
```

Output:

```text
build/firmware/NanoApps-<revision>-Model.ipsw
build/firmware/Library/resident.hbapp
```

Flash the generated IPSW with the Finder procedure in A4. To install the
matching disk payload/resident, run from the NanoApps tree:

```sh
./start install              # builds/stages the app catalog and resident; installs to the device
```

or, for only the resident:

```sh
./start install --resident-only
```

This source build does **not** include the ReadAlong-specific resident patch
(physical Play/Pause mailbox + stale-surface teardown) unless that patch is
applied to the source tree first. See Part C if you need that behavior.

---

## Part B — Install/update the latest ReadAlong `.nanoapp` (no firmware flash)

This is the normal app update path. It only replaces
`/Volumes/IPOD/Apps/ReadAlong.nanoapp/`; `Data/ReadAlong/` and the resident are
untouched.

### B1. Build the app ZIP

```sh
cd /Users/zeus/hub/ipod-readalong
PATH=/opt/homebrew/bin:$PATH ./app/build_nanoapp.sh
```

Output: `dist/ReadAlong.zip` containing `ReadAlong.nanoapp/{manifest.napp,
app.hbapp, icon.bin}`.

Verify the manifest checksum before copying (the resident rejects a corrupt
`app.hbapp` with a checksum error):

```sh
python3 - <<'PY'
import hashlib, struct, sys, zipfile
sys.path.insert(0, '/Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps/tools')
from wrap_resident_slot import fnv1a32
z = zipfile.ZipFile('dist/ReadAlong.zip')
a = z.read('ReadAlong.nanoapp/app.hbapp')
m = z.read('ReadAlong.nanoapp/manifest.napp')
h = struct.unpack_from('<9I', m, 0)
print('app bytes', len(a), 'manifest FNV ok', h[7] == fnv1a32(a),
      'sha256', hashlib.sha256(a).hexdigest())
PY
```

### B2. Mount the iPod and replace the app folder

```sh
# Mounts/returns the iPod to Connected mode; adjust disk id if yours differs.
cd /Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps
./start remount
diskutil list | grep -i IPOD     # confirm the disk and partition, e.g. disk11s1

V=/Volumes/IPOD
cd /Users/zeus/hub/ipod-readalong
TMP=$(mktemp -d)
unzip -q dist/ReadAlong.zip -d "$TMP"
rm -rf "$V/Apps/ReadAlong.nanoapp"
cp -R "$TMP/ReadAlong.nanoapp" "$V/Apps/"
rm -rf "$TMP"
find "$V/Apps/ReadAlong.nanoapp" -name '._*' -delete
rm -f "$V/Apps/.autolaunch" "$V/Data/ReadAlong/.autoopen"
sync
```

Do **not** copy `.mock_clock` to the device; that enables the emulator demo
clock instead of real audio.

### B3. Unmount, remount, verify on-device bytes

```sh
diskutil unmountDisk disk11s1
sleep 1
diskutil mount disk11s1

python3 - <<'PY'
import hashlib, struct, sys
sys.path.insert(0, '/Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps/tools')
from wrap_resident_slot import fnv1a32
b = '/Volumes/IPOD/Apps/ReadAlong.nanoapp'
a = open(b + '/app.hbapp', 'rb').read()
m = open(b + '/manifest.napp', 'rb').read()
h = struct.unpack_from('<9I', m, 0)
print('installed app bytes', len(a), 'manifest FNV ok', h[7] == fnv1a32(a),
      'sha256', hashlib.sha256(a).hexdigest())
PY
```

If `manifest FNV ok` is `False`, recopy; the resident will refuse to launch the
app.

### B4. Eject and reboot

```sh
sync
diskutil eject /Volumes/IPOD
cd /Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps
./start reboot
```

`./start reboot` should report `4 apps registered` (or the current app count).
Open ReadAlong from the home screen; the Library should show the installed
books under `Data/ReadAlong/books/`.

---

## Part C — Optional: install the ReadAlong-patched resident

The ReadAlong build in this repo depends on a local patched resident for
physical Play/Pause interception and the stale-surface wedge fix. That resident
lives in a separate NanoApps tree:

```text
/Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps-n7airpods/
```

Build/package the resident (after applying/keeping the patch in
`system/silver_resident/silver_resident.c`):

```sh
cd /Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps-n7airpods
make -C system/silver_resident
python3 tools/wrap_resident_slot.py \
  system/silver_resident/build/silver_resident.hbapp \
  build/firmware/Library/resident.hbapp
```

Install it only after backing up the current resident:

```sh
V=/Volumes/IPOD
cp "$V/Library/resident.hbapp" "$HOME/resident.backup.$(date +%s).hbapp"
cp /Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps-n7airpods/build/firmware/Library/resident.hbapp \
   "$V/Library/resident.hbapp.tmp"
mv "$V/Library/resident.hbapp.tmp" "$V/Library/resident.hbapp"
sync
shasum -a 256 "$V/Library/resident.hbapp"
diskutil eject "$V"
./start reboot
```

Rollback: copy your backed-up `resident.backup.*.hbapp` back to
`/Volumes/IPOD/Library/resident.hbapp`, sync, eject, reboot.

> An official `NanoApps-disk.zip` (Part A) replaces `Library/resident.hbapp`
> with the release resident. Reinstall the patched resident only when you want
> ReadAlong's physical-key hook and wedge fix on top of the new firmware.

---

## Part D — Verification after either path

- Trace startup: `./start trace 120`; look for the app launch and no
  `HEAVYREF`/`HEAVYNO`.
- ReadAlong app: open Library → book; check top bar `‹ Library` / `Ch N of M`,
  page bar `‹ Prev` / `N / M` / `Next ›`, bottom `Playing/Paused`; test Play and
  page turns.
- Physical Play/Pause with the patched resident: trace should show `RAPHK` →
  `RAPHKAPP` → `RAPLAY`; no `XEXIT 8`/Now Playing and no wedge after Home.
- Books/state remain under `/Data/ReadAlong/books` and `/Data/ReadAlong/state`
  after an app-only update.

## Quick rollback

- **ReadAlong app:** restore previous `Apps/ReadAlong.nanoapp` folder, or delete
  it to remove ReadAlong; `Data/ReadAlong` is separate.
- **Resident:** restore the backed-up `Library/resident.hbapp`.
- **Full disk:** restore the Part A backup (`Apps`, `Data`, `Library`,
  `iPod_Control/...`) using Finder or `cp -R`.
