NanoEmu run (retailos-stable @ 585303d, kit retailos-working-v2) of dist/ReadAlong.zip built
2026-12-21 with the pf_take finish fix. Command:
  python3 /Users/zeus/hub/NanoEmu/emulator/tools/readalong.py scenario.json \
    --repo /Users/zeus/hub/ipod-readalong-claude --app /Users/zeus/hub/ipod-readalong-claude/dist/ReadAlong.zip
Result: launch, library -> reader navigation and RASTART work (reader.png); out.wav is a
44-byte header only, so this checkout does not model SFX voices (the NANO7_SFX shim is on
NanoEmu branch codex/readalong-fidelity @ 20dbed4, not merged). RAPOS stays 0 and RAUND
underruns climb because no voice consumes samples: audio smoothness is NOT gradable here.
trace_check.txt is the (expected) FAIL report; RAPERF shows worst tick 28.6 ms, loop 46 ms.
