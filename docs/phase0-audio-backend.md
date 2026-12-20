# ReadAlong — Phase 0 Audio Backend Capability Report

Status: investigation only (read-only). **No hardware was connected, flashed, or
tested in this environment. Every "hardware" result below is NOT RUN.**
All firmware addresses below are from the RetailOS 39A10023 SDRAM capture
(`NanoInspector-39A10023-SDRAM-32MiB.bin`, VA 0x08000000 = file offset 0,
disassembled as Thumb). Hypotheses are labelled `[hypothesis]`.

## 1. Target, revisions and build contract

| Item | Value | Evidence |
| --- | --- | --- |
| Published NanoApps SDK | commit `e81e15083f7df77bf5779026d08d4b351f7cf5f1` (2026-12-11) | `git rev-parse HEAD`; release.txt `build-e81e15083f...` |
| Resident artifact | `Library/resident.hbapp`, 49,188 bytes, SHA-256 `a6b591c493f8...064320`, HRL1 header | `nanoapps-test.ev8RKy/app-manifest.json`, `Files/Library/resident.hbapp` |
| Resident HBVR version | `0x6b1bb1c1` (file offset `0xc01c`, covered by trailing FNV checksum) | bytes at resident offset 0xc01c |
| Target firmware | RetailOS 1.1.2, build 39A10023 | capture / NanoEmu fixture |
| Runtime ABI / firmware | `HB_RUNTIME_ABI = 2`, `HB_RUNTIME_FIRMWARE = 0x00010102` | `sdk/hb_runtime_compat.h:17-18` |
| Manifest | `HBNP` magic `0x504e4248`, format version 1, manifest ABI = `HB_RUNTIME_ABI`, firmware checked | `sdk/hb_app_catalog.h:21-23`, `sdk/hb_app_catalog.c:228-230` |
| App API table | `HB_APP_API_VERSION = 3` (trace/alloc/blit/make_surface/fb/get_touch/now_ms) | `sdk/hb_app_api.h:22-47` |
| Shared state | `HB_SHARED_MAGIC 0x48534248`, `HB_SHARED_VERSION 2` | `sdk/hb_shared.h:22-23` |
| Bundle / reloc | `HBAP` v1, pack `HBPK` v1, reloc `HRL1` (`0x314c5248`) | `sdk/hb_app_bundle.h:23-25`, `sdk/hb_reloc.h:20` |
| Display | 240x432 framebuffer, ARGB-8888 surface | `sdk/hb_sdk.h:543`, `apps/books/books.c:425` |
| Build target | Cortex-A8, Thumb, soft float, `-mfpu=neon`; `-Os -ffreestanding -nostdlib`, link base 0 (reloc app) | `sdk/hb_app.mk:156-176` |
| LVGL surface | `LV_SURFACE=1` → `RELOC=1`, `LVGL_ENABLE=1`, adds `hb_lv_surface.c` etc., entry `lv_app_main` | `sdk/hb_app.mk:116-133`; `sdk/hb_lv_surface.c` |
| Audio (SFX) path | `hb_audio.c` plays WAV effects through OS SFX player, not the music player | `sdk/hb_audio.c:22-28,111-177` |

Checkout state note: at inspection time the checkout also has untracked
`apps/readalong/` and an `lvgl` symlink from concurrent work; the ReadAlong
app is built separately as `ipod-readalong/dist/ReadAlong.zip` and is not part
of the published commit, the official disk ZIP, or `resident.hbapp`.

## 2. Capability matrix

SDK surface is exactly `hb_media_state`, `hb_media_has_session`,
`hb_media_set_paused`, `hb_media_toggle`, `hb_media_next`, `hb_media_prev`
(`sdk/hb_media.c`, declarations `sdk/hb_sdk.h:549-558`).

| # | Capability | SDK availability | Firmware evidence found | Hardware status | Recommendation |
| --- | --- | --- | --- | --- | --- |
| a | Play / pause / toggle / next / prev | Yes (6 calls) | Pause = task op 3 (`0x824de54`, `[0x841bfb4]` task), resume = op 4 (`0x824de7c`), stop = op 7 (`0x83bf040`); worker `0x809ba18`, queue node 52 B (`0x840924c/0x840921a/0x8409206`) | NOT RUN | Use only via probe; note paused state is not truthfully reported (b) and next/prev may be identical (see below) |
| b | Playback state | `hb_media_state()` documented 0=playing,1=paused,2=stopped,-1=none | **Bug**: `A_SMP_STATE=0x82676cc` is smp vtable slot 0x88, a bool predicate `(slot0x84 == 1)`. It returns only 0/1, never 2. `os_state()` cases 2/0/default are unreachable; "paused"(1) comes only from the SDK's `s_cmd` override after `hb_media_set_paused(true)` and is lost as soon as OS state leaves 0. Raw 3-way state is available at smp vtable **slot 0x84** (`0x8267422`); predicates at +0x88/+0x8c/+0x90 (`==1/==2/==0`). Underlying player (vtable `0x087a1af0`) byte `+0x79` = 0 stopped, 1 playing, 2 paused (writers `0x81f8dae/0x81f8c16/0x81f8e90/0x81f8f5c/0x81f8fb8`); `+0x7a` is a second state byte (writers 1/2/0 at `0x81f74b6/0x81f6776/0x81f9786`), semantics unverified | NOT RUN | Probe must log smp slot 0x84, underlying +0x79/+0x7a, `[mp+0x64]`, and audible result; do not treat `hb_media_state()` as truth |
| c | Current track / file identity | None | No SDK getter and no verified firmware getter. Player singleton `0x8414f40` (`[0x088132f8]`, ctor `0x809b604`, 712 B, vtable `0x087a1af0`) holds playlist pointer `+0x70` (NULL in capture; stopped), output/decoder pointer `+0x64` (NULL in capture). Playlist predicates via `+0x204/+0x208/+0x20c` and getter `+0x214` read bytes of `[mp+0x70]`. `[hypothesis]` track metadata lives behind `[mp+0x70]`/manager `M`, field offsets unknown | NOT RUN | Treat identity as unavailable until probe compares state across two known tracks; on-device build must not claim follow |
| d | Authoritative elapsed position (ms) | None | Candidate internal getter: mp vtable **slot 0x1dc** = `0x81f7114`: if `[mp+0x64]==0` return 0; else return cached `[mp+0xe4]` or `0x81f9a4a()` (state dispatch on `[mp+0x64]`). `0x81f9056` computes progress from `[mp+0x90]`, timestamp object `[mp+0x9c]` (fields +0xc/+0x10) via `__aeabi_uldiv 0x842d93c`, compares with `[mp+0x64]+8` slot 0xa8, then advances. Units (ms vs samples) NOT verified | NOT RUN | Probe logs slot 0x1dc each 250 ms against wall clock while playing/paused/seeked; unit test is delta == 1.000x wall seconds |
| e | Duration | None | `[hypothesis]` `[mp+0x64]+8` vtable slot 0xa8 participates as track end bound in `0x81f9056`; no verified public getter. Slots +0x204/+0x208/+0x20c are playlist bool predicates (`0x84b32b6/0x84b3542/0x84b3534` testing byte `+5`/`+4`), **not** time getters. Slots +0x1e0/+0x1e4 (`0x81f8ff6`, `0x81f9044`) compute next/prev index, also not time | NOT RUN | Use manifest `duration_ms` as reference truth; probe can compare any candidate to known 30 s / 45 s tracks |
| f | Arbitrary seek | None | No seek builder in `hb_media.c`. Full media-task opcode space mapped (ops 0-37; 37 builders located, worker `0x809ba18`, table at `0x809bb60`); no opcode identified as set-position. Integer-arg ops with unverified meaning: op10→E slot 0x44, op13→E slot 0x48, op24→E slot 0xa8, op33→`0x80abf98` (E = engine singleton at `[0x08811280+8]`). Ops 36/37 are "call fn(cmd+4) with arg(cmd+8)" on the media thread. Ops 26/27 have builders but fall to default no-op | NOT RUN | Do not expose tap-to-seek on device; probe only exercises stock scrubber and reads back slot 0x1dc |
| g | Screen-off playback / wake event | None (no API) | `hb_wake_lock(bool)` (`sdk/hb_lv_surface.c:91-117`) only pokes power/idle singleton `0x0842ae80` event `0x084069d8(arg=4)` every 10 s to keep panel lit; it does not touch audio and exposes no wake callback. Stock RetailOS owns sleep/wake | NOT RUN | Probe: start playback, note position, let screen off ≥15 s, wake, compare position delta; no app-side wake hook assumed |
| h | Physical Play/Pause ownership | Read-only poll only | `hb_button.c:14-49` reads OS key cache `0x089A54A0 + idx*24` bit0 (PlayPause idx 6, Home 1, Power 9); no hook/claim API. Stock OS handles transport buttons; resident also polls Home/vol (`system/silver_resident/silver_resident.c:1642-1643`). Calling `hb_media_toggle()` on an observed press would be a second handler | NOT RUN | Do not intercept or toggle on physical Play/Pause; let stock OS own it and only observe state. Verify single toggle on hardware |
| i | Volume / Home | Poll only | Volume = GPIO `0x3CF00000 + port 5*0x20 + 4`, bits 0/1 active-low (`hb_button.c:28-47`); Home via key cache idx 1. No volume setter or Home hook in `hb_media`/`hb_button`; OS owns both | NOT RUN | Probe logs raw button reads and Home behaviour; no app volume control on device |

### 2.1 Why `hb_media_state()` cannot distinguish paused/stopped (disassembly)

```
082676cc: ldr r1,[r0] ; ldr.w r1,[r1,#0x84] ; blx r1
082676d6: cmp r0,#1 ; beq 0x82676dc ; movs r0,#0 ; bx lr   ; 1 iff raw==1 else 0
```
SMP vtable `0x087af65c`: `+0x84 -> 0x8267422` (raw state), `+0x88 -> 0x82676cc`
(this bool), `+0x8c -> 0x82676b6` (`==2`), `+0x90 -> 0x82676de` (`==0`).
`hb_media.c:43-48` maps case 1→0, case 2→1, case 0→2, default→-1. Input is only
0/1, so the SDK yields 0 ("playing") or 2 ("stopped"); 1 ("paused") appears only
via the `s_cmd` override while the raw value stays 1, and is reset to -1 on any
change of the OS value (`hb_media.c:54`). `-1` is unreachable because
`sys_player()` lazily constructs the singleton (`0x83f3590`).
Raw state `0x8267422`: if `0x83aebfc()!=0`, calls manager `M=0x8423c4c`, tests
`0x8414af4` and returns 1 if `[M+0x324]` slot 0x38 (`0x8472fd8` = byte
`[obj+0x39c]`) is 0, else 2; if `0x83aebfc()==0` (byte==2) it returns mp slot
`+0x1e8` = byte `[mp+0x79]` (`0x81f71da`). Capture snapshot: `M=0x09986e7c`,
`[M+0x324]=0x09986944` (vtable `0x087ed424`), `byte[+0x39c]=2`, `mp=0x099b259c`,
`byte[mp+0x79]=byte[mp+0x7a]=0` → raw branch is the underlying byte.

Transport notes: `hb_media_next` (`0x8267524`) on the underlying branch first
tests mp `+0x200` (`+0x7a!=0`), `+0x1fc` (`+0x7a==2`), `+0x13c`, then calls mp
slot `+0x158` = `0x81f8c9c` with arg 3. `hb_media_prev` (`0x81f8c9c`) is the
same function and the same arg. `0x81f8c9c` ORs `0x80`, dispatches arg&0x7f
case 3 to skip routine `0x81f94f0`. **On this path next and prev are identical;
only the `M` branch (tbb at `0x8267544`) differs.** `[hypothesis]` next/prev
cannot be distinguished on the underlying path (verify on hardware).

### 2.2 Media-task opcode table (worker `0x809ba18`, cmd block 52 B)

`[cmd+0]=op`, `[cmd+4]`, `[cmd+8]` args; node ctor `0x840924c`, enqueue
`0x840921a`, kick `0x8409206`, thread `0x8080eae -> 0x809ba18`. Builders:
0x824da8c(op1), 0x824dab6(14), 0x824db26(26), 0x824db50(25), 0x824db7e(23),
0x824dbac(34), 0x824dbd4(22), 0x824dc50(20), 0x824dc74(8), 0x824dc9c(9),
0x824dcc0(30), 0x824dcea(11), 0x824dd12(28), 0x824dd3c(6), 0x824dd64(24),
0x824dd90(12), 0x824ddb8(33), 0x824dde0(13), 0x824de08(27), 0x824de2c(5),
0x824de54(3), 0x824de7c(4), 0x824dea0(0), 0x824deca(2), 0x824def2(10),
0x824df1c(21), 0x824df44(15), 0x802e4d0(16), 0x8035f60(18), 0x80444b0(17),
0x80a1f58(37), 0x80a1f98(36), 0x83a9bd0(31), 0x83bf040(7), 0x83c2570(35),
0x8413228(19); no separate builder located for op32.

* Transport: op3 pause(fade) -> `0x83a59f0`; op4 resume -> `0x80a1bf8`; op7
  stop(mode) -> `0x80a1ad0` (mode 0 -> E slot 0x34, 1 -> 0x24, 2 -> 0x28, 3 -> 0x38).
* State/UI/queue ops: 0/1/11 `0x83a59f0`; 2/5 volume-like float/50; 6
  `0x80a1c08`; 8/9/12/16/17/21/25/31/35 `0x80a18xx..0x80a1bxx`; 10/13 E slots
  0x44/0x48 (u32); 22/23 E slots 0x64/0x60; 24/25 E slots 0xa8/0xac; 14/15
  playlist-load structs; 28/29 `0x80a19b0`; 30 `0x80a1908`; 33 `0x80a1b36`;
  34 `0x80a18bc`/`0x80a1838`; 36/37 invoke `[cmd+4]` with `[cmd+8]`.
* No opcode was identified as seek/set-position. `[hypothesis]` the integer-arg
  ops 10/13/24/33 are transport/config, not seek — unverified.

## 3. Phase 0 hardware probe design (NOT RUN)

Minimal NanoApps LVGL-surface app (`pb_probe`), built with `LV_SURFACE=1`,
writes newline-delimited YAML to `/Data/ReadAlong/probe.log` (new file each
run) using `hb_fs`, and reads `now_ms` from `hb_app_api`. It must not call
`hb_media_toggle` on physical buttons. Logged once per 250 ms and on events:

```yaml
run: {probe: "pb_probe/1", fw: "39A10023", abi: 2, resident: "0x6b1bb1c1"}
event: {t_ms: 12345, kind: "tick|button|state|marker", tag: "playA|pause|stock_seek|next|screenoff|wake|volup|home"}
media:
  sdk_state: 0            # hb_media_state()
  has_session: true
  smp_raw_84: 1           # sys_player vtable +0x84 raw
  smp_pred_88_8c_90: [1,0,0]
  mp_state_79: 1          # underlying player byte +0x79
  mp_state_7a: 0          # underlying player byte +0x7a
  mp_has_out_64: true     # [mp+0x64] != 0
  mp_pos_1dc: 5120        # mp slot +0x1dc candidate position (raw u32)
  mp_e4_cache: 5120       # [mp+0xe4] raw
  mp_playlist_70: "0x099a1234"   # [mp+0x70] pointer or "0x0"
  ident_candidates: {pl_plus4: 1, pl_plus5: 0, pl_plus20: 0, item0_ptr: "0x0", m_39c: 2}
  wall_ms: 5123           # host-measured or api now_ms
buttons: {vol_up: false, vol_down: false, home: false, play_pause: false}
```

Test steps (each with a human-readable marker line and screenshot if possible):

1. **Identity**: put two DRM-free tracks with distinct titles and durations
   (30.0 s, 45.0 s) plus a `.txt` file in `/Data/Books/` (confirms `hb_fs`
   still works). Play track A in stock Music, open probe, log 5 s. Switch to
   track B via stock UI, log 5 s. Record which candidate fields change; a
   verified identity requires repeatable, track-specific values.
2. **Position/state after stock seek and sleep/wake**: while playing, log 10 s;
   pause 5 s (position must freeze and state must read 2); resume; use the
   stock scrubber to seek to ~50% and observe whether `mp_pos_1dc` jumps;
   allow screen-off ≥15 s, wake, confirm whether position kept advancing while
   dark and whether playback continued. Compute `d(pos)/d(wall)` per interval.
3. **Seek + readback**: attempt stock seek to known time, then compare
   `mp_pos_1dc` and audible content. There is no SDK/proven firmware seek call
   to test in the app; do not call unverified addresses on hardware.
4. **Screen-off / buttons / volume / Home**: with probe running, press physical
   Play/Pause once (expect exactly one toggle from stock OS; probe only logs
   `state` and `button` lines). Press Vol+/Vol− (OS volume changes; probe logs
   GPIO-derived bits). Press Home (stock Home appears). Reopen probe to confirm
   log survives.

**HARDWARE RESULTS: NOT RUN.** All rows above are a plan, not evidence.

## 4. Blocker decision tree

```
Probe readback of position (delta matches wall clock, freezes on pause,
resets on track change) AND identity verified?
├─ No  -> Mock-backend reader on macOS (simulated clock per audio id);
│         on-device build shows "follow unavailable". Report blocker.
│         Separate Linux prototype only if needed to validate sync/UI logic.
└─ Yes -> Seek verified on hardware (stock or verified call)?
          ├─ Yes -> Full follow + tap-to-seek possible (future phase).
          └─ No  -> One-way follow-mode only (highlight follows playback;
                    taps/chapter jumps disabled or mapped to bookmarks).
```

Current evidence: the published SDK has no track identity, no elapsed/duration
getter, no seek, and its state getter is a bool predicate. Therefore the
shippable-on-emulator implementation uses a **mock backend** (file-driven
clock), and the **on-device build must display "follow unavailable"** until a
hardware probe verifies identity, position and state. No hardware verification
is claimed here.

## 5. Emulator notes (summary; details in `docs/emulator-notes.md`)

Kit: `/Users/zeus/hub/NanoEmu/runs/retailos-working-v2` (`./run-window.sh` or
`node boot.cjs <qemu> <capture> <Firmware.MSE> <bootrom-vrom.bin>`). Stock
assisted boot reaches Home. The capture contains stale NanoApps resident hooks
(Home triple-click at file offset 0x241750 branches into resident heap code;
keeping them via `boot-nanoapps-probe.cjs` rebooted the guest); the fixed
launcher restores the stock 10-byte entry. Emulator-only bring-up
(`ipod-readalong/emulator-bootstrap` + kit `boot-nanoapps-bootstrap.cjs`, blob
base 0x9F00000 entry 0x390): the bootstrap also hooks touch-post
`0x084a27f6`, forwards the first post-FS touch, then calls
`try_load(5)`/`initialize(0)` to run `NanoAppsInitialize`. Verified in NanoEmu
(emulator-only): trace ring logged `APPCAT 0x2e` (46 app registrations),
NanoApps Home pages appeared, stock Books opened, and the staged ReadAlong
`.nanoapp` with fixture package + `.mock_clock` opened from Home page 7
(`ipod-readalong/evidence/emulator/readalong-emulator.png`; shows "The Lantern
Keeper", "The Light on the Point", highlighted sentence, progress 1/4, MOCK
badge, "Demo clock: no device audio sync"). `.autolaunch` with `hb.readalong`
aborts in this captured snapshot at Home transition (fault PC `0x0802d6bc`,
guest reboot) — emulator-snapshot limitation, manual tap after Home settles
works. The 129 old `nano7-run-*` directories were cleaned (~38 GB freed,
15→53 GB free) and are not part of the repo. Limits: fresh data volume per
run, NAND/FTL/cold boot out of scope, iTunes media database shows "No Music"
(real track playback unverified on emulator; synthetic I2S/CoreAudio path
works); the ReadAlong demo uses a mock clock, not device audio sync. **No
hardware was connected or tested.**

## 6. References

| Ref | File / address | Line / note |
| --- | --- | --- |
| SDK API | `sdk/hb_media.c` | 11-26 addresses; 39-49 os_state; 51-57 state; 65-74 pause; 76-79 toggle; 81-95 next/prev |
| SDK decls | `sdk/hb_sdk.h` | 549-558 media; 336-344 wake lock |
| Compat | `sdk/hb_runtime_compat.h` | 17-18 ABI 2 / firmware 0x00010102 |
| Manifest/API/shared | `sdk/hb_app_catalog.h:21-23`, `sdk/hb_app_api.h:22-47`, `sdk/hb_shared.h:22-23` | HBNP v1, API v3, shared v2 |
| Build | `sdk/hb_app.mk` | 116-133 LV_SURFACE; 151-162 Cortex-A8 Thumb soft float |
| Buttons | `sdk/hb_button.c` | 14-49 key cache 0x089A54A0 / GPIO 0x3CF00000 |
| Wake lock | `sdk/hb_lv_surface.c` | 91-117 0x0842ae80 / 0x084069d8 event 4 |
| SFX audio | `sdk/hb_audio.c` | 22-28, 111-177; 123-151 MIPI/reboot warning |
| Remote UI | `apps/remote/remote.c` | 21-30 state text; 42-58 handlers |
| Books | `apps/books/books.c` | 72-91 dir scan; 380-382 read |
| FW: smp | vtable `0x087af65c`; getter `0x083f3590`; ctor `0x0826772c`; raw `0x08267422`; bool `0x082676cc`; next `0x08267524` | capture disassembly |
| FW: mp | getter `0x08414f40`; ptr `0x088132f8`; ctor `0x0809b604`; vtable `0x087a1af0` | slots +0x158, +0x1dc, +0x1e0..+0x234 |
| FW: task | getter `0x0841bfb4`; ptr `0x08813320`; ctor `0x080670cc`; worker `0x0809ba18`; thread `0x08080eae` | builders `0x824da8c..0x824df44` |
| FW: manager M | getter `0x08423c4c`; ctor `0x080144b0`; vtable `0x08799f28`; `[M+0x324]` vtable `0x087ed424` slot 0x38 `0x08472fd8` | capture: M=0x09986e7c, A=0x09986944, byte[A+0x39c]=2 |
| FW: engine E | `[0x08811280+8]`; helpers `0x80a162c..0x80a1c08` | E slots 0x24/0x28/0x34/0x38/0x44/0x48/0x60/0x64/0xa8/0xac |
| Published disk | `NanoEmu/runs/retailos-working-v2/nanoapps-test.ev8RKy/` | `release.txt`, `app-manifest.json`, `Files/Library/resident.hbapp` |
| Emulator | `NanoEmu/docs/research/audio-path.md`, `interfaces-feasibility.md` | I2S/DMA/codec model; host audio status |
