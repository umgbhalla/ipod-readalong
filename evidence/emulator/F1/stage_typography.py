#!/usr/bin/env python3
"""Stage the Lantern fixture with typographic text for the F1 NanoEmu run.

    python3 evidence/emulator/F1/stage_typography.py OUT_DIR

Same sentences as mock selftest step 19: em/en dashes, curly quotes,
apostrophe, ellipsis, multiply, plus-minus, degree, e-acute, o-umlaut. Cue
text IDs are recomputed so every rewritten sentence stays narrated."""
import json
import shutil
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "host"))
import readalong_pack as rp  # noqa: E402

LINES = {
    "Every evening, just as the sun slipped behind the hills, Mara climbed the winding path to the old stone lighthouse.":
        "Every evening\u2014just as the sun slipped behind the hills\u2014Mara climbed the winding path to the old stone lighthouse.",
    "She carried a small brass lantern carefully in her right hand.":
        "She carried a small brass lantern, \u201cher father\u2019s,\u201d carefully in her right hand\u2026",
    "At the top of the tower, she trimmed the wick and lit the great lamp.":
        "At the top of the tower she trimmed the wick \u2013 2 \u00d7 3 turns, \u00b15\u00b0 \u2013 and lit the great lamp.",
    "Its warm golden beam swept slowly across the quiet harbor and the sleeping boats.":
        "Its warm golden beam swept across the quiet harbor of Caf\u00e9 S\u00f6der and the sleeping boats.",
}


def main():
    out = Path(sys.argv[1])
    if out.exists():
        shutil.rmtree(out)
    shutil.copytree(REPO / "fixture" / "dist" / "the-lantern-keeper", out)
    txt = out / "chapters" / "ch01.txt"
    cues = out / "chapters" / "ch01.cues"
    t = txt.read_text(encoding="utf-8")
    c = cues.read_text(encoding="utf-8")
    for old, new in LINES.items():
        assert old in t, old
        t = t.replace(old, new)
        c = c.replace(rp.make_text_id("ch01", old), rp.make_text_id("ch01", new))
    txt.write_text(t, encoding="utf-8")
    cues.write_text(c, encoding="utf-8")
    m = json.loads((out / "manifest.json").read_text(encoding="utf-8"))
    m["book"]["title"] = "The Keeper\u2019s Lantern"
    m["chapters"][0]["title"] = "Dusk \u2014 \u201cThe Point\u201d"
    (out / "manifest.json").write_text(json.dumps(m, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    s = rp.validate_package(str(out))
    print("staged %s: %d/%d narrated, glyphs %s, uncovered %s"
          % (out, s["narrated_sentences"], s["sentences"], s["glyphs"]["non_ascii"], s["glyphs"]["uncovered"]))


if __name__ == "__main__":
    main()
