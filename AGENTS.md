# Agents

Product spec: `docs/expectation-spec.md`. Goals and owners: `docs/goals.md`.

## Coordination (trochia bus)
Other agents work in this repo at the same time. Keep coordination light:
- Work only in your own worktree on `<name>/work` (claude: ../ipod-readalong-claude, codex: ../ipod-readalong-codex). The worktree IS the isolation: no file claims.
- `trochia read` before starting a step. Post only what others need: `-k verify` after proving something, `-k done "<what> @ <sha>"` after merging, `-k ask` when blocked.
- Merge: `git rebase main`, run tests, `trochia merge <name> "<summary>"`. On conflict, rebase and resolve; that is cheaper than claiming.
- Heavy runs (NanoEmu/QEMU, big builds): `trochia run -- <cmd>`, one at a time machine-wide.

## How to work
- Build general solutions that work for any book, any screen, any gesture. No per-case hand fixes: if one sentence or one screen is wrong, fix the mechanism that produced it, or record it as a known limitation and move on.
- Every task has a reason tied to the north star (the iPod never chokes; the reader feels native). State it in the commit.
- Timebox: 45 minutes without a measurable result means stop, post what you learned, pick the simpler path.

## Build and test
- `make -C core test` · `python3 -m unittest discover -s host/tests -v`
- `make -C mock && make -C mock selftest PKG="$PWD/fixture/dist/the-lantern-keeper"`
- `NANOAPPS=/Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps app/build_nanoapp.sh`
- NanoEmu runs get the device heap by default: `emulator-bootstrap/patch_boot.py` takes real ballast
  at the loader's HEAPMAX query so the largest free OS heap block is 2 MiB, as on the nano
  (`HEAPMAX 0x00200000`; boot.log `HEAPBALLAST`). Allocations really fail as on the device.
  `RA_DEVICE_HEAP=0` restores NanoEmu's 4 MiB; never prove a memory-sensitive feature with it.
- Never flash firmware or write `Library/resident.hbapp`.

## No-choke gate

Run `tools/gate soak PACKAGE [PACKAGE ...]` on a merge candidate or new
book. On the shared machine substitute your package paths in this command.

```sh
trochia run -- nice -n 10 tools/gate soak fixture/dist/the-lantern-keeper
```

The command builds the headless player and plays each continuous recording
to the end. It uses shipped segments directly. Source-only packages need
ffmpeg for a temporary stream. The input stays unchanged.

Require PASS and exit 0. Check `lead_ms` (at least 400), `underruns` and
`starves` (zero), `worst_loop_us`, and `heap_bytes` (largest free block,
flat). Add `--speed 50` or `--speed 200` for another playback rate. This is
a host simulation. See [G7](docs/research/G7.md) for the assumptions and
separate on-device heap and audio checks.
