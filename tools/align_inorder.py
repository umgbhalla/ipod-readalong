#!/usr/bin/env python3
"""Strictly in-order sentence alignment for long single-file audiobooks.

`host/readalong_pack.py align` uses a global DP that is excellent on
chapter-sized inputs, but on a 6.4-hour single MP3 it can match late sentences
of chapter N after early sentences of chapter N+1, producing overlapping
chapter time ranges. This helper uses the host packer's EPUB extraction and
text IDs, then greedily walks sentences and transcript windows in order:

  * one transcript window is consumed at most once;
  * skipped windows become `narration_unmatched` (never forced onto text);
  * unmatched EPUB sentences are listed in `unmatched_epub` and get no cue;
  * identical normalized sentences in a chapter are deduped and only their
    first occurrence is emitted (pair with `pack --dedupe-sentences`).

Input transcript: normalized non-overlapping windows from
tools/whisper_windows.py ({"transcription":[{"text","offsets":{"from","to"}}]}).

Usage:
  align_inorder.py --epub BOOK.epub --transcript windows.json --out ALIGNMENT.json
                   [--duration-ms N] [--threshold 0.60] [--window 70] [--no-dedupe]
"""
import argparse
import difflib
import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "host"))
import readalong_pack as hp  # noqa: E402


def norm_words(s):
    return re.findall(r"[a-z0-9]+", hp.normalize_text(s).replace("’", "'"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--epub", required=True)
    ap.add_argument("--transcript", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--duration-ms", type=int)
    ap.add_argument("--threshold", type=float, default=0.60)
    ap.add_argument("--window", type=int, default=70)
    ap.add_argument("--dedupe", dest="dedupe", action="store_true", default=True)
    ap.add_argument("--no-dedupe", dest="dedupe", action="store_false")
    args = ap.parse_args()

    book = hp.read_epub(args.epub)
    data = json.loads(Path(args.transcript).read_text(encoding="utf-8"))
    segs = data.get("transcription", data if isinstance(data, list) else [])
    cands = []
    for s in segs:
        off = s.get("offsets") or {}
        a, b = off.get("from"), off.get("to")
        if a is None or b is None:
            a, b = s.get("start_ms"), s.get("end_ms")
        if a is None or b is None:
            continue
        a, b = max(0, int(a)), int(b)
        if args.duration_ms:
            a, b = min(a, args.duration_ms), min(b, args.duration_ms)
        if b > a and str(s.get("text", "")).strip():
            cands.append({"text": str(s["text"]).strip(), "start_ms": a, "end_ms": b, "unmatched": False})
    if not cands:
        raise SystemExit("no transcript windows")
    cwords = [norm_words(c["text"]) for c in cands]

    chapters = []
    flat = []
    for ci, item in enumerate(book.chapters):
        cid = hp.chapter_id_for(ci + 1)
        seen, sentences, tids, duplicate_texts = set(), [], [], []
        for s in item.doc.sentences:
            n = hp.normalize_text(s)
            if args.dedupe and n in seen:
                duplicate_texts.append(s)
                continue
            seen.add(n)
            sentences.append(s)
            tids.append(hp.make_text_id(cid, s))
            flat.append((ci, sentences[-1], tids[-1], norm_words(s)))
        chapters.append({"ci": ci, "id": cid, "source": item.source, "title": item.title or cid,
                         "sentences": sentences, "text_ids": tids, "duplicate_texts": duplicate_texts,
                         "cues": [], "unmatched": []})

    matched, skipped, unmatched_epub = [], set(), []
    cursor = 0
    for ci, text, tid, ew in flat:
        best_j, best_r = None, 0.0
        for j in range(cursor, min(len(cands), cursor + args.window)):
            cw = cwords[j]
            if not cw:
                continue
            sm = difflib.SequenceMatcher(None, ew, cw)
            if sm.real_quick_ratio() < max(args.threshold, best_r) or sm.quick_ratio() < max(args.threshold, best_r):
                continue
            r = sm.ratio()
            if r > best_r:
                best_j, best_r = j, r
        if best_j is not None and best_r >= args.threshold:
            for j in range(cursor, best_j):
                skipped.add(j)
            matched.append({"ci": ci, "text_id": tid, "start_ms": cands[best_j]["start_ms"],
                            "end_ms": cands[best_j]["end_ms"], "ratio": round(best_r, 3)})
            cursor = best_j + 1
        else:
            unmatched_epub.append({"chapter": chapters[ci]["id"], "text": text})
    for j in range(cursor, len(cands)):
        skipped.add(j)

    # events in strict audio order
    events = [{"kind": "text", "ci": m["ci"], "start_ms": m["start_ms"], "end_ms": m["end_ms"],
               "text_id": m["text_id"], "ratio": m["ratio"]} for m in matched]
    for j in sorted(skipped):
        c = cands[j]
        if c["end_ms"] > c["start_ms"]:
            events.append({"kind": "unmatched", "start_ms": c["start_ms"], "end_ms": c["end_ms"], "text": c["text"]})
    events.sort(key=lambda e: (e["start_ms"], e["end_ms"]))
    # guard overlaps (should not occur with non-overlapping windows)
    clean, last_end = [], 0
    for e in events:
        st, en = max(e["start_ms"], last_end), e["end_ms"]
        if en <= st:
            continue
        e["start_ms"], e["end_ms"] = st, en
        clean.append(e)
        last_end = en
    text_events = [e for e in clean if e["kind"] == "text"]
    for e in clean:
        if e["kind"] == "unmatched":
            prev = [t for t in text_events if t["end_ms"] <= e["start_ms"] + 1]
            nxt = [t for t in text_events if t["start_ms"] >= e["end_ms"] - 1]
            e["ci"] = prev[-1]["ci"] if prev else (nxt[0]["ci"] if nxt else 0)

    out_chapters = []
    seen_cues = set()
    for ch in chapters:
        ci = ch["ci"]
        cues, un = [], []
        for e in sorted([x for x in clean if x.get("ci") == ci], key=lambda x: x["start_ms"]):
            if e["kind"] == "text":
                key = (ci, e["text_id"])
                if key in seen_cues:
                    continue
                seen_cues.add(key)
                cues.append({"text_id": e["text_id"], "start_ms": e["start_ms"], "end_ms": e["end_ms"]})
            else:
                un.append({"start_ms": e["start_ms"], "end_ms": e["end_ms"]})
        ue = [u["text"] for u in unmatched_epub if u["chapter"] == ch["id"]]
        out_chapters.append({"source": ch["source"], "title": ch["title"], "cues": cues,
                             "narration_unmatched": un, "unmatched_epub": ue})
    report = {"version": 1, "chapters": out_chapters, "unmatched_epub": unmatched_epub,
              "duplicate_sentences_skipped": [{"chapter": c["id"], "text": s} for c in chapters for s in c["duplicate_texts"]]}
    Path(args.out).write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    n_cues = sum(len(c["cues"]) for c in out_chapters)
    n_un = sum(len(c["narration_unmatched"]) for c in out_chapters)
    print(f"in-order aligned {n_cues}/{len(flat)} sentences, {len(unmatched_epub)} EPUB unmatched, {n_un} unmatched narration windows -> {args.out}")
    for c, ch in zip(out_chapters, chapters):
        cs = c["cues"] + c["narration_unmatched"]
        if cs:
            print(f"  {ch['id']} {ch['title'][:44]:44} cues={len(c['cues']):4} unmatched_narr={len(c['narration_unmatched']):3} range={min(x['start_ms'] for x in cs)}..{max(x['end_ms'] for x in cs)}")


if __name__ == "__main__":
    main()
