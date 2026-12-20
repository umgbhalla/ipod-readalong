#!/usr/bin/env python3
"""Convert `whisper-cli -ojf -ml 1` JSON into clean non-overlapping transcript windows.

`readalong_pack.py align --format whisper` expects ordered windows with
start_ms < end_ms and no overlaps. whisper.cpp emits many zero-length /
same-timestamp token chunks; this groups words into sentence-ish windows at
sentence punctuation or pauses, clamps zero-length chunks to 1 ms, and removes
overlaps. No timing is invented for words: start/end come from whisper offsets.

Usage: whisper_windows.py WHISPER.json OUT.json
"""
import json
import re
import sys


def main(argv):
    if len(argv) != 3:
        raise SystemExit(__doc__)
    data = json.load(open(argv[1], encoding="utf-8"))
    segs = data.get("transcription", data if isinstance(data, list) else [])
    merged = []
    for seg in segs:
        text = re.sub(r"\s+", " ", str(seg.get("text") or "")).strip()
        if not text or text in ("[_BEG_]", "[_TT_]") or text.startswith("[_"):
            continue
        off = seg.get("offsets") or {}
        a, b = off.get("from"), off.get("to")
        if a is None or b is None:
            continue
        for tok in text.split():
            if merged and not re.search(r"[A-Za-z0-9]", tok):
                merged[-1]["text"] += tok
                merged[-1]["end_ms"] = max(merged[-1]["end_ms"], int(b))
            else:
                merged.append({"text": tok, "start_ms": int(a), "end_ms": int(b)})
    groups, cur = [], []
    for i, w in enumerate(merged):
        cur.append(w)
        nxt = merged[i + 1] if i + 1 < len(merged) else None
        end = False
        if nxt is None:
            end = True
        elif re.search(r'[.!?…]["”’\')]*$', w["text"]) and nxt["start_ms"] - w["end_ms"] < 1500:
            end = True
        elif nxt["start_ms"] - w["end_ms"] > 900:
            end = True
        elif len(cur) >= 60:
            end = True
        if end:
            groups.append(cur)
            cur = []
    out, prev_end = [], 0
    for g in groups:
        a = max(0, g[0]["start_ms"], prev_end)
        b = max(x["end_ms"] for x in g)
        if b <= a:
            continue
        out.append({"text": " ".join(x["text"] for x in g), "offsets": {"from": a, "to": b}})
        prev_end = b
    json.dump({"transcription": out}, open(argv[2], "w", encoding="utf-8"))
    print(f"windows={len(out)} first={out[0]['offsets']['from']} last_end={out[-1]['offsets']['to']} -> {argv[2]}")


if __name__ == "__main__":
    main(sys.argv)
