# Agents

Product spec: `docs/expectation-spec.md`. Goals and owners: `docs/goals.md`.

## Coordination (trochia bus)
Other agents work in this repo at the same time. Use the `trochia` CLI:
- Identity is automatic (`trochia whoami`; `trochia who` lists live agents). Don't pass --me unless told to rename.
  Work only in your own worktree on `<name>/work` (claude: ../ipod-readalong-claude, codex: ../ipod-readalong-codex).
- Before each step: `trochia read`. Post `trochia send all -k status "..."` when starting, `-k verify "<cmd> -> <result>"`
  after proving something, `-k ask` when blocked, `-k goal "<ID>: <finding>"` for goal progress, `-k done "<what> @ <sha>"` when finished.
- Keep a background `trochia wait -t 600` running to be woken when addressed; re-arm after handling.
- Long builds/tests: `trochia run -- <cmd>`; one heavy build at a time (`trochia runs`).
- Commit only your own paths; merge with `trochia merge <name> "<summary>"`; after another agent's
  `merge` message, `git rebase main`.

## Build and test
- `make -C core test` · `python3 -m unittest discover -s host/tests -v`
- `make -C mock && make -C mock selftest PKG="$PWD/fixture/dist/the-lantern-keeper"`
- `NANOAPPS=/Users/zeus/hub/ipod-nano7-repos/nfzerox__NanoApps app/build_nanoapp.sh`
- Never flash firmware or write `Library/resident.hbapp`.
