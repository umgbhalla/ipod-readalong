#!/usr/bin/env python3
"""Generate a small, fully original ReadAlong v1 test package for the mock UI.

The repository fixture (fixture/dist/the-lantern-keeper, built by
fixture/make_fixture.py) is the primary demo package. This script is a
secondary source of truth for development and stress tests: it needs no audio
and no third-party modules, and writes a valid package per docs/package-format.md
(manifest.json, chapters/chNN.txt, chapters/chNN.cues) with:

  * several chapters and enough sentences per chapter to cross page boundaries
  * paragraph breaks (blank lines)
  * one deliberately un-narrated sentence (no `text` cue -> tapping shows
    "Not narrated" and must not seek)
  * explicit `gap` and `unmatched` cue rows

Usage:
  python3 mock/tools/make_test_package.py --out "${TMPDIR:-/tmp}/readalong-mock-pkg"
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path

BOOK_ID = "paper-lantern-test"
BOOK_TITLE = "The Paper Lantern"
AUTHOR = "ReadAlong Mock Tests"
LANG = "en"


def normalize(text: str) -> str:
    """docs/package-format.md: trim, collapse ASCII whitespace, lowercase ASCII."""
    out = []
    pending = False
    started = False
    for ch in text:
        if ch in " \t\n\v\f\r":
            if started:
                pending = True
            continue
        if pending:
            out.append(" ")
            pending = False
        if "A" <= ch <= "Z":
            ch = chr(ord(ch) + 32)
        out.append(ch)
        started = True
    return "".join(out)


def fnv1a32(data: bytes) -> int:
    h = 2166136261
    for b in data:
        h ^= b
        h = (h * 16777619) & 0xFFFFFFFF
    return h


def text_id(chapter_id: str, sentence: str) -> str:
    return f"{chapter_id}-{fnv1a32(normalize(sentence).encode('utf-8')):08x}"


# Original, generic prose written for this test package. A blank line between
# entries is a paragraph break (empty string in the list).
CHAPTERS = [
    {
        "id": "ch01",
        "title": "First Light on the Water",
        "lines": [
            "The harbor woke slowly, one bell at a time.",
            "Mist still lay across the wooden piers, and the water was perfectly still.",
            "A small boy carried a folded paper lantern down the hill, holding it as carefully as a sleeping bird.",
            "",
            "He had promised his grandmother that he would hang it above the ferry sign.",
            "The lantern was not valuable, but he loved it.",
            "Its ribs were thin and pale, and its sides were brushed with warm amber ink.",
            "At the bottom of the hill, the ferry sign leaned a little to the left.",
            "He stopped beneath it and listened to the water.",
            "",
            "A gull landed on the rail and watched him climb the three narrow steps.",
            "The morning was quiet enough that he could hear his own breath.",
            "He tied the lantern string with a knot his grandmother had taught him.",
            "Then he stepped back to look, and wondered if anyone would notice.",
            "",
            "One by one the harbor lights went out, and the little lantern seemed to wake.",
            "It glowed gently against the gray, a small steady note in a wide and sleepy sky.",
            "From the ferry office a door opened, and someone called out that the first crossing would leave on time.",
            "The boy smiled, tucked his cold hands into his pockets, and stayed to watch the boat come in.",
        ],
    },
    {
        "id": "ch02",
        "title": "The Long Afternoon \u2014 A Keeper\u2019s Notes",
        "lines": [
            "By noon the fog had lifted.",
            "The town square was full of carts, bicycles, and the smell of fresh bread.",
            "The boy sat on the library steps with a borrowed map spread across his knees.",
            "",
            "He traced the coast road with one finger and wondered where it went.",
            "An old sailor who was resting nearby noticed the map and laughed quietly.",
            "He said every road by the sea runs out of land and has to decide what to do next.",
            "The boy thought about that for a while, watching the fountain.",
            "",
            "Later he walked to the end of the stone jetty.",
            "The planks were warm and the tide was turning.",
            "Small waves folded over each other beneath him, carrying scraps of sunlight toward the beach.",
            "This sentence is never narrated; it exists so the reader can test the Not narrated tap path without seeking.",
            "He opened his notebook and wrote down three things he wanted to remember from the day.",
            "",
            "The first was the sound of the bell, the second was the color of the lantern at dawn.",
            "The third he left unfinished, because some things are easier to keep when they are not yet named.",
        ],
    },
    {
        "id": "ch03",
        "title": "Evening Notes",
        "lines": [
            "When the streetlights came on, the square emptied quickly.",
            "The air grew cool and clean, and the boy walked home along the seawall.",
            "",
            "At the top of the hill he turned around for one last look at the harbor \u2014 \u201cStay a while,\u201d the evening seemed to say.",
            "The paper lantern was still there, a single amber point above the ferry sign.",
            "He was glad he had stayed.",
        ],
    },
]


def build(out_dir: Path) -> None:
    chapters_dir = out_dir / "chapters"
    chapters_dir.mkdir(parents=True, exist_ok=True)

    # First pass: sentence ids per chapter (so cues can reference them).
    per_chapter = []
    for ch in CHAPTERS:
        sents = []
        for line in ch["lines"]:
            if line == "":
                sents.append(None)  # paragraph break marker
            else:
                sents.append({"text": line, "id": text_id(ch["id"], line)})
        real = [s for s in sents if s is not None]
        per_chapter.append((ch, sents, real))

    cue_plan = []
    t = 0
    for ci, (ch, sents, real) in enumerate(per_chapter):
        start = t
        rows = []
        if ci == 0:
            rows.append(("-", t, t + 400, "unmatched"))  # narrator preamble
            t += 400
        for si, s in enumerate(real):
            if ch["id"] == "ch02" and si == 11:
                # Never narrated: leave time uncovered (implicit gap) or an
                # explicit unmatched cue so time still passes.
                rows.append(("-", t, t + 2200, "unmatched"))
                t += 2200
                continue
            dur = 3000 + (si % 4) * 450
            rows.append((s["id"], t, t + dur, "text"))
            t += dur
            if si == 1:
                rows.append(("-", t, t + 500, "gap"))
                t += 500
        end = t
        cue_plan.append((ch, real, rows, start, end))
        t += 600  # inter-chapter silence

    duration_ms = t
    manifest = {
        "format": "ipod-readalong",
        "version": 1,
        "book": {
            "id": BOOK_ID,
            "title": BOOK_TITLE,
            "author": AUTHOR,
            "language": LANG,
        },
        "audio": {
            "files": [
                {"id": "main", "duration_ms": duration_ms}
            ]
        },
        "chapters": [],
        "source": {"alignment": "manual"},
    }

    for i, (ch, real, rows, start, end) in enumerate(cue_plan):
        # text file
        with open(chapters_dir / f"{ch['id']}.txt", "w", encoding="utf-8", newline="\n") as f:
            for line in ch["lines"]:
                f.write(line + "\n")
        # cue table
        with open(chapters_dir / f"{ch['id']}.cues", "w", encoding="utf-8", newline="\n") as f:
            for tid, a, b, kind in rows:
                f.write(f"{tid}\t{a}\t{b}\t{kind}\n")
        narrated = sum(1 for r in rows if r[3] == "text")
        manifest["chapters"].append({
            "id": ch["id"],
            "order": i + 1,
            "title": ch["title"],
            "text": f"chapters/{ch['id']}.txt",
            "cues": f"chapters/{ch['id']}.cues",
            "audio_id": "main",
            "start_ms": start,
            "end_ms": end,
            "sentences": len(real),
            "narrated_sentences": narrated,
        })

    with open(out_dir / "manifest.json", "w", encoding="utf-8", newline="\n") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")

    print(f"wrote test package: {out_dir}")
    print(f"  chapters={len(manifest['chapters'])} duration_ms={duration_ms} "
          f"audio/decode-less MOCK package")
    for c in manifest["chapters"]:
        print(f"  {c['id']}: '{c['title']}' sentences={c['sentences']} "
              f"narrated={c['narrated_sentences']} range=[{c['start_ms']},{c['end_ms']})")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", default=os.path.join(os.environ.get("TMPDIR", "/tmp"), "readalong-mock-pkg"),
                    help="output package folder (default: $TMPDIR/readalong-mock-pkg)")
    args = ap.parse_args()
    build(Path(args.out))


if __name__ == "__main__":
    main()
