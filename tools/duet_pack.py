#!/usr/bin/env python3
"""Pack a ReadAlong v1 book from leaf-duet's parity index instead of a new STT pass.

leaf-duet (`/Users/zeus/hub/leaf-duet/align.py`) already aligns the exact EPUB and
audiobook into `~/.local/share/leaf-duet/book.json`:

  sections[]   EPUB spine sections, each with a narrated start time `t` when read
  paragraphs[] printed paragraphs with page labels / figure links
  cues[]       8,261 ordered, non-overlapping timed captions; each has t/end (s),
               text, and an anchor `(p, word)` with kind match|near|aside|audio

This converter turns that parity index into the device format:

  * each narrated section becomes a chapter; paragraphs become sentence lines
  * a cue's anchor word selects the sentence containing it (the same anchor
    leaf-duet highlights); consecutive cues for the same sentence merge into
    one cue row
  * audio-only cues (p is None) become `unmatched` rows; moved/approximate cues
    stay text cues and are counted separately in alignment-report.json
  * no timings are invented: unmatched/near/audio classification is preserved
  * --reviewed-times can insert listener-checked intervals at unique
    caption joins or exact starts, correct an isolated aside inside one
    sentence, or move a shared sentence boundary (see docs/research/G6.md)

The Mac is used only to run this once during sync. The device reads the
resulting manifest.json + chapters/*.txt + chapters/*.cues with no Mac, no
leaf-duet and no whisper dependency at runtime.

Usage:
  duet_pack.py --duet-json ~/.local/share/leaf-duet/book.json --audio AUDIO.mp3 \
      --out PACKAGE_DIR --book-id thinking-in-systems \
      [--title ...] [--author ...] [--epub EPUB] [--copy-audio | --no-audio-copy]
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "host"))
import readalong_pack as hp  # noqa: E402
import stream_prep  # noqa: E402
import cover_prep  # noqa: E402

import duet_timing  # noqa: E402
import epub_images  # noqa: E402
import epub_rich  # noqa: E402

TOKEN = duet_timing.TOKEN
MAX_CHAPTERS = 128  # RA_MAX_CHAPTERS in core/readalong.h


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def split_with_words(text: str):
    """Return [(sentence, start_word, end_word_exclusive, total_words)] for a paragraph."""
    sentences = [s for s in hp.split_sentences(text) if s.strip()]
    counts = [len(TOKEN.findall(s)) for s in sentences]
    total = len(TOKEN.findall(text))
    if sum(counts) != total:
        # The sentence splitter and leaf-duet tokenizer disagreed (rare markup edge);
        # fall back to one sentence so no word index can point at a wrong sentence.
        return [(hp.clean_text(text), 0, max(1, total), max(1, total))]
    out, pos = [], 0
    for s, n in zip(sentences, counts):
        if n == 0:
            continue
        out.append((s, pos, pos + n, total))
        pos += n
    if not out:
        out = [(hp.clean_text(text), 0, max(1, total), max(1, total))]
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--duet-json", default=str(Path.home() / ".local/share/leaf-duet/book.json"))
    ap.add_argument("--audio", required=True)
    ap.add_argument("--reviewed-times", type=Path,
                    help="source-bound JSON intervals checked against the recording")
    ap.add_argument("--epub", default=None)
    ap.add_argument("--out", required=True)
    ap.add_argument("--book-id", required=True)
    ap.add_argument("--title", default=None)
    ap.add_argument("--author", default=None)
    ap.add_argument("--language", default="en")
    ap.add_argument("--audio-id", default="main")
    ap.add_argument("--audio-file-name", default=None)
    ap.add_argument("--copy-audio", dest="copy_audio", action="store_true", default=True)
    ap.add_argument("--no-audio-copy", dest="copy_audio", action="store_false")
    ap.add_argument("--stream", dest="stream", action="store_true", default=True,
                    help="transcode audio to segmented MP3 for the on-device player (default)")
    ap.add_argument("--no-stream", dest="stream", action="store_false",
                    help="do not build the segmented stream (legacy single-file package)")
    ap.add_argument("--stream-rate", type=int, default=22050)
    ap.add_argument("--stream-bitrate", type=int, default=48)
    ap.add_argument("--frames-per-segment", type=int, default=1280)
    ap.add_argument("--preroll-frames", type=int, default=4)
    ap.add_argument("--no-cover", dest="cover", action="store_false", default=True,
                    help="do not extract the EPUB cover image for Library covers")
    ap.add_argument("--no-figures", dest="figures", action="store_false", default=True,
                    help="do not extract figures (leaf-duet paragraph 'figure' links) from --epub")
    ap.add_argument("--no-rich", dest="rich", action="store_false", default=True,
                    help="do not write chapters/*.rich / *.notes (emphasis, headings, lists, footnotes)")
    ap.add_argument("--max-chapters", type=int, default=MAX_CHAPTERS,
                    help="limit the number of packed chapters (default and device limit: %(default)s)")
    args = ap.parse_args(argv)
    if not 1 <= args.max_chapters <= MAX_CHAPTERS:
        ap.error(f"--max-chapters must be between 1 and {MAX_CHAPTERS}")

    source = Path(args.duet_json).read_bytes()
    duet = json.loads(source)
    sections = duet["sections"]
    paragraphs = duet["paragraphs"]
    cues = duet["cues"]
    duration_ms = int(round(float(duet["duration"]) * 1000))
    audio = Path(args.audio)
    if not audio.is_file():
        raise SystemExit(f"audio not found: {audio}")
    if audio.suffix.lower() in (".m4p", ".aax", ".aa"):
        raise SystemExit("DRM-protected audio is not accepted")
    if not args.epub:
        args.epub = duet.get("epub")
    if not args.epub or not Path(args.epub).is_file():
        raise SystemExit("source EPUB required for package validation (use --epub)")
    audio_sha = sha256_file(audio)
    epub_sha = sha256_file(Path(args.epub))
    hashes = dict(audio_sha256=audio_sha, epub_sha256=epub_sha,
                  duet_sha256=hashlib.sha256(source).hexdigest())
    reviewed, approved, boundaries = {}, {}, {}
    if args.reviewed_times:
        try:
            reviewed, approved, boundaries = duet_timing.read_review(args.reviewed_times, hashes)
        except (OSError, ValueError) as exc:
            ap.error(f"invalid --reviewed-times: {exc}")
    out = Path(args.out)
    if args.reviewed_times and out.resolve() in args.reviewed_times.resolve().parents:
        ap.error("keep --reviewed-times outside the package being replaced")

    book_id = re.sub(r"[^a-z0-9]+", "-", args.book_id.lower()).strip("-")
    title = args.title or re.sub(r"\s*\(\d{4}\)\s*$", "", duet.get("title", book_id))
    author = args.author or "Unknown"
    audio_name = args.audio_file_name or audio.name
    audio_rel = f"audio/{audio_name}"

    # candidate narrated sections (leaf-duet sets `t` only for sections read aloud)
    per_section = {}
    for c in cues:
        if c.get("p") is not None:
            si = paragraphs[c["p"]]["section"]
            per_section.setdefault(si, []).append(c)
    narrated_sections = [i for i, s in enumerate(sections) if "t" in s and per_section.get(i)]
    chapters = []
    para_info = {}   # global paragraph index -> {ci, cid, sentences:[{tid,start,end}], words}
    duplicate_skipped = []
    # Images. Preferred: walk the EPUB with leaf-duet's own paragraph rules
    # (tools/epub_images.py), find every <img> and classify it: a display
    # figure (next to a "Figure N" label / caption, or too big for the text
    # column) gets a "[Figure N]" marker and the F2 viewer copies; an equation
    # or symbol gets an "[Image K]" line drawn in the text flow. Neither has a
    # cue, and para_info is untouched, so no cue can anchor on them.
    # Fallback (the walk does not reproduce leaf-duet's paragraphs): F2 as
    # before, from leaf-duet's paragraphs[i]["figure"] caption links.
    fig_zip = None
    fig_state = {"running": 0, "skipped": []}
    img_at = {}          # (para, "before"|"after"|"inside") -> [image record]
    scan_ok = False
    if args.figures and args.epub and Path(args.epub).is_file():
        import zipfile
        try:
            fig_zip = zipfile.ZipFile(args.epub)
        except (zipfile.BadZipFile, OSError) as exc:
            # Pack the text without figures rather than fail the book.
            print(f"warning: figures left out: cannot read --epub as a zip ({exc})", file=sys.stderr)
    if fig_zip is not None:
        try:
            scanned, images = epub_images.scan(args.epub, rich=args.rich)
            same = epub_images.check_paragraphs(scanned, paragraphs)
            scan_ok = same == len(paragraphs) == len(scanned)
            if not scan_ok:
                print(f"warning: EPUB walk differs from leaf-duet's paragraphs at #{same} "
                      f"({len(scanned)} vs {len(paragraphs)}): inline images left out, "
                      "figures from leaf-duet caption links only", file=sys.stderr)
        except Exception as exc:  # noqa: BLE001 - a malformed spine must not stop the text pack
            print(f"warning: EPUB image scan failed ({exc}): inline images left out", file=sys.stderr)
        if scan_ok:
            epub_images.classify(scanned, images, lambda s: hp.image_size(fig_zip.read(s)))
            for rec in images:
                if rec["kind"] == "skip":
                    fig_state["skipped"].append({"chapter": "-", "src": rec["src"], "reason": rec.get("reason", "")})
                    continue
                img_at.setdefault((rec["para"], rec["where"]), []).append(rec)
        elif not any(p.get("figure") for p in paragraphs):
            fig_zip = None
    inline_cache = {}
    rich_state = {"lists": set(), "rows": 0, "notes": 0, "missed": 0}

    def rich_rows(p, pieces, kept):
        """F5: chapters/chNN.rich rows for the kept sentences of paragraph p."""
        if not (scan_ok and args.rich) or p >= len(scanned) or scanned[p]["text"] != paragraphs[p]["text"]:
            return []
        rows = epub_rich.paragraph_rows(paragraphs[p]["text"], scanned[p].get("rich"), [s for s, *_ in pieces],
                                        kept, rich_state["lists"], hp.is_figure_label)
        rich_state["missed"] += sum(1 for s, *_ in pieces if s not in paragraphs[p]["text"])
        return rows

    def image_line(rec, cid, reserved, chapter_figs, chapter_inline, unique_sentences):
        """Prepare one scanned image; return its text line or None (skipped)."""
        try:
            data = rec["data"] if rec.get("data") is not None else fig_zip.read(rec["src"])
            if rec["kind"] == "inline":
                if len(chapter_inline) >= hp.INLINE_MAX_PER_CHAPTER:
                    raise hp.PackError("chapter limit")
                img = inline_cache.get(rec["src"])
                if img is None:
                    img = inline_cache[rec["src"]] = dict(hp.prepare_inline_image(data), src=rec["src"])
                k = len(chapter_inline) + 1
                line = hp.inline_marker_line(k)
                while hp.normalize_text(line) in reserved:
                    k += 1
                    line = hp.inline_marker_line(k)
                chapter_inline.append({"line": line, "image": img, "src": rec["src"]})
            else:
                if len(chapter_figs) >= hp.FIGURE_MAX_PER_CHAPTER:
                    raise hp.PackError("chapter limit")
                img = hp.prepare_figure_image(data, min_px=hp.INLINE_MIN_SRC_PX)
                fig_state["running"] += 1
                num, short = hp.figure_caption(rec.get("caption", ""), "", fig_state["running"])
                line = hp.figure_marker_line(num, short)
                k = 2
                while hp.normalize_text(line) in reserved:
                    line = hp.figure_marker_line(num, f"{short} ({k})".strip())
                    k += 1
                chapter_figs.append({"line": line, "image": img, "src": rec["src"]})
        except (KeyError, OSError, hp.PackError) as exc:
            fig_state["skipped"].append({"chapter": cid, "src": rec["src"], "reason": str(exc)})
            return None
        reserved.add(hp.normalize_text(line))
        unique_sentences.append(line)
        return line

    for order, si in enumerate(narrated_sections):
        cid = f"ch{order + 1:02d}"
        p_start = sections[si]["p"]
        p_end = sections[si + 1]["p"] if si + 1 < len(sections) else len(paragraphs)
        # Reserve all prose before naming an image. A literal "[Image 1]"
        # later in the chapter must keep its own text ID and cue.
        pieces_by_p = [split_with_words(paragraphs[p]["text"]) for p in range(p_start, p_end)]
        reserved = {hp.normalize_text(s) for pieces in pieces_by_p for s, *_ in pieces}
        seen = {}
        unique_sentences = []
        out_paras = []
        chapter_figs = []
        chapter_inline = []
        chapter_rich = []
        for p, pieces in enumerate(pieces_by_p, p_start):
            par = paragraphs[p]
            for rec in img_at.get((p, "before"), []):
                line = image_line(rec, cid, reserved, chapter_figs, chapter_inline, unique_sentences)
                if line:
                    out_paras.append([line])
            if fig_zip is not None and not scan_ok and par.get("figure"):
                if len(chapter_figs) >= hp.FIGURE_MAX_PER_CHAPTER:
                    fig_state["skipped"].append({"chapter": cid, "src": par["figure"], "reason": "chapter limit"})
                else:
                    try:
                        img = hp.prepare_figure_image(fig_zip.read(par["figure"]))
                        fig_state["running"] += 1
                        num, short = hp.figure_caption(par["text"], "", fig_state["running"])
                        line = hp.figure_marker_line(num, short)
                        k = 2
                        while hp.normalize_text(line) in reserved:
                            line = hp.figure_marker_line(num, f"{short} ({k})".strip())
                            k += 1
                        reserved.add(hp.normalize_text(line))
                        unique_sentences.append(line)
                        out_paras.append([line])
                        chapter_figs.append({"line": line, "image": img, "src": par["figure"]})
                    except (KeyError, OSError, hp.PackError) as exc:
                        fig_state["skipped"].append({"chapter": cid, "src": par["figure"], "reason": str(exc)})
            info_sentences, out_sent = [], []
            # images inside this paragraph go after the sentence holding the
            # last word before them (or first, when no word precedes them)
            inside = sorted(img_at.get((p, "inside"), []), key=lambda r: r["word"])
            while inside and inside[0]["word"] <= 0:
                line = image_line(inside.pop(0), cid, reserved, chapter_figs, chapter_inline, unique_sentences)
                if line:
                    out_sent.append(line)
            for sentence, w0, w1, total in pieces:
                norm = hp.normalize_text(sentence)
                if norm in seen:
                    tid = seen[norm]
                    duplicate_skipped.append({"chapter": cid, "paragraph": p, "text": sentence})
                else:
                    tid = hp.make_text_id(cid, sentence)
                    seen[norm] = tid
                    unique_sentences.append(sentence)
                    out_sent.append(sentence)
                info_sentences.append({"tid": tid, "start": w0, "end": w1})
                while inside and inside[0]["word"] <= w1:
                    line = image_line(inside.pop(0), cid, reserved, chapter_figs, chapter_inline, unique_sentences)
                    if line:
                        out_sent.append(line)
            for rec in inside:   # words beyond the tokenizer's count: end of paragraph
                line = image_line(rec, cid, reserved, chapter_figs, chapter_inline, unique_sentences)
                if line:
                    out_sent.append(line)
            chapter_rich.extend(rich_rows(p, pieces, set(out_sent)))
            para_info[p] = {"ci": order, "cid": cid, "sentences": info_sentences,
                            "words": len(TOKEN.findall(par["text"]))}
            if out_sent:
                out_paras.append(out_sent)
            for rec in img_at.get((p, "after"), []):
                line = image_line(rec, cid, reserved, chapter_figs, chapter_inline, unique_sentences)
                if line:
                    out_paras.append([line])
        chapters.append({
            "text": "\n\n".join("\n".join(p) for p in out_paras) + "\n",
            "order": order + 1, "section": si, "cid": cid, "title": sections[si]["name"],
            "source": sections[si].get("src", ""), "t": float(sections[si]["t"]),
            "sentences": unique_sentences, "rows": [], "kind_counts": {},
            "figures": chapter_figs, "inline": chapter_inline, "rich": chapter_rich,
        })

    # Build ordered highlight rows by walking leaf-duet cues.
    ordered = []
    for c in cues:
        st = int(round(float(c["t"]) * 1000))
        en = int(round(float(c["end"]) * 1000))
        if en <= st:
            continue
        p, word = c.get("p"), c.get("word")
        target = None
        if p is not None and word is not None and p in para_info:
            info = para_info[p]
            sents = info["sentences"]
            w = max(0, min(int(word), max(0, info["words"]) - 1))
            chosen = sents[-1]
            for s in sents:
                if s["start"] <= w < s["end"]:
                    chosen = s
                    break
            target = (info["ci"], chosen["tid"])
        key = ("T", target[0], target[1]) if target else ("U", None, None)
        if ordered and ordered[-1]["key"] == key and st <= ordered[-1]["end"]:
            ordered[-1]["end"] = max(ordered[-1]["end"], en)
            ordered[-1]["src_end"] = en
        else:
            ordered.append({"key": key, "ci": target[0] if target else None,
                            "text_id": target[1] if target else "-",
                            "kind": "text" if target else "unmatched",
                            "start": st, "end": en, "dkind": c.get("kind", "match")})
    # assign audio-only runs to the preceding text chapter (or the next/first)
    last_ci = None
    for r in ordered:
        if r["ci"] is not None:
            last_ci = r["ci"]
        else:
            r["ci"] = last_ci
    next_ci = None
    for r in reversed(ordered):
        if r["ci"] is not None:
            next_ci = r["ci"]
        else:
            r["ci"] = next_ci if next_ci is not None else 0
    for r in ordered:
        # if still None (no text cues at all)
        if r["ci"] is None:
            r["ci"] = 0

    # regroup rows per chapter; because leaf-duet anchors stay section-ordered,
    # sorted rows never cross chapter ranges. Report if that ever changes.
    for ci, ch in enumerate(chapters):
        rows = [r for r in ordered if r["ci"] == ci]
        rows.sort(key=lambda r: (r["start"], r["end"]))
        last_end = -1
        for r in rows:
            if r["start"] < last_end:
                # Cannot overlap in package format; clamp to previous end (no timing invented).
                r["start"] = last_end
            if r["end"] <= r["start"]:
                continue
            last_end = r["end"]
            ch["rows"].append(r)
        # first chapter includes the publisher intro audio-only run (already ci=0)
        # chapters without rows are dropped below
    # Use the same IDs for review and output if an empty section was dropped.
    nonempty = [i for i, ch in enumerate(chapters) if ch["rows"]]
    if len(nonempty) > args.max_chapters:
        ap.error(f"{len(nonempty)} chapters exceed the limit of {args.max_chapters}")
    if len(nonempty) != len(chapters):
        new_index = {old: i for i, old in enumerate(nonempty)}
        chapters = [chapters[i] for i in nonempty]
        para_info = {p: info for p, info in para_info.items() if info["ci"] in new_index}
        for info in para_info.values():
            info["ci"] = new_index[info["ci"]]
            info["cid"] = hp.chapter_id_for(info["ci"] + 1)
            for sentence in info["sentences"]:
                sentence["tid"] = info["cid"] + "-" + sentence["tid"].split("-", 1)[1]
        for i, ch in enumerate(chapters):
            ch["cid"] = hp.chapter_id_for(i + 1)
            for row in ch["rows"]:
                row["ci"] = i
                if row["kind"] == "text":
                    row["text_id"] = ch["cid"] + "-" + row["text_id"].split("-", 1)[1]
    try:
        evidence = duet_timing.scan(paragraphs, para_info, cues, chapters, reviewed)
        evidence.update(duet_timing.continuations(cues, para_info, chapters, approved))
        evidence["boundaries"] = duet_timing.move_boundaries(cues, chapters, boundaries)
    except ValueError as exc:
        ap.error(f"invalid --reviewed-times: {exc}")
    evidence["sources"] = hashes
    # Reject a stale or invalid review before replacing a working package.
    if out.exists():
        shutil.rmtree(out)
    (out / "chapters").mkdir(parents=True)
    final_chapters, manifest_chapters = [], []
    fig_total = 0
    fig_report = []
    inl_total, inl_state, inl_report = 0, {}, []
    for order, ch in enumerate(chapters):
        cid = ch["cid"]
        (out / f"chapters/{cid}.txt").write_text(ch["text"], encoding="utf-8")
        rows = ch["rows"]
        with open(out / f"chapters/{cid}.cues", "w", encoding="utf-8", newline="\n") as f:
            for r in rows:
                f.write(f"{r['text_id']}\t{r['start']}\t{r['end']}\t{r['kind']}\n")
        narrated = len({r["text_id"] for r in rows if r["kind"] == "text"})
        mc = {
            "id": cid, "order": order + 1, "title": ch["title"],
            "text": f"chapters/{cid}.txt", "cues": f"chapters/{cid}.cues",
            "audio_id": args.audio_id,
            "start_ms": min(r["start"] for r in rows), "end_ms": max(r["end"] for r in rows),
            "sentences": len(ch["sentences"]), "narrated_sentences": narrated,
        }
        if ch.get("figures"):
            frows = []
            for fg in ch["figures"]:
                fig_total += 1
                row = hp.write_figure_files(str(out), fig_total, fg["image"])
                row["text_id"] = hp.make_text_id(cid, fg["line"])
                frows.append(row)
                fig_report.append({"chapter": cid, "line": fg["line"], "source": fg["src"],
                                   "w": row["w"], "h": row["h"], "w2": row["w2"], "h2": row["h2"]})
            (out / f"chapters/{cid}.figs").write_text(hp.format_figs(frows), encoding="utf-8")
            mc["figures"] = f"chapters/{cid}.figs"
            mc["figure_count"] = len(frows)
        if ch.get("rich"):
            nr, nn = epub_rich.write_chapter(str(out), cid, mc["text"], ch["rich"], hp.make_text_id, mc)
            rich_state["rows"] += nr
            rich_state["notes"] += nn
        if ch.get("inline"):
            inl_total += hp.write_chapter_inline(str(out), cid, mc["text"], ch["inline"], inl_state, mc, inl_report)
        manifest_chapters.append(mc)
        final_chapters.append({**ch, "cid": cid, "rows": rows, "narrated": narrated})

    stream_meta = None
    if args.stream:
        stream_meta = stream_prep.prepare(
            audio, out / "audio", rate=args.stream_rate,
            bitrate_kbps=args.stream_bitrate,
            frames_per_segment=args.frames_per_segment,
            preroll_frames=args.preroll_frames)
    elif args.copy_audio:
        (out / "audio").mkdir(parents=True, exist_ok=True)
        shutil.copyfile(audio, out / audio_rel)
    audio_entry = {"id": args.audio_id, "sha256": audio_sha, "duration_ms": duration_ms}
    if stream_meta is not None:
        audio_entry["original_file"] = audio_name
        audio_entry["stream"] = stream_meta
    elif args.copy_audio:
        audio_entry["file"] = audio_rel
    book_entry = {"id": book_id, "title": title, "author": author, "language": args.language}
    cover_meta = None
    if args.cover:
        try:
            cover_meta = cover_prep.prepare_cover(Path(args.epub), out)
            book_entry["cover"] = cover_meta
        except Exception as exc:
            print(f"warning: cover not prepared: {exc}", file=sys.stderr)
    if fig_total:
        book_entry["figures"] = hp.figures_book_block(fig_total)
    if rich_state["rows"]:
        book_entry["rich"] = {"format": "ra-rich-1", "rows": rich_state["rows"], "notes": rich_state["notes"]}
    if inl_total:
        book_entry["inline_images"] = hp.inline_book_block(inl_total, len(inl_state.get("files", {})))
    for sk in fig_state["skipped"]:
        print(f"warning: figure skipped ({sk['chapter']} {sk['src']}): {sk['reason']}", file=sys.stderr)
    manifest = {
        "format": hp.PACKAGE_FORMAT, "version": hp.PACKAGE_VERSION,
        "book": book_entry,
        "audio": {"files": [audio_entry]},
        "chapters": manifest_chapters,
        "source": {"audio_sha256": audio_sha, "alignment": "leaf-duet"},
    }
    manifest["source"]["epub_sha256"] = epub_sha
    hp.write_search_index(str(out), manifest)
    (out / "manifest.json").write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    # validation + report
    summary = hp.validate_package(str(out))
    glyphs = summary["glyphs"]
    glyph_warn = hp.glyph_warning(glyphs)
    if glyph_warn:
        print(f"warning: {glyph_warn}", file=sys.stderr)
    all_rows = [r for ch in final_chapters for r in ch["rows"]]
    kind_counts = {}
    for r in all_rows:
        kind_counts[r["dkind"]] = kind_counts.get(r["dkind"], 0) + 1
    report = {
        "version": 1, "book_id": book_id, "source": "leaf-duet",
        "stream": stream_meta,
        "cover": cover_meta,
        "duet_stats": duet.get("stats", {}),
        "timing_evidence": evidence,
        "summary": {
            "leaf_duet_cues": len(cues), "merged_rows": len(all_rows),
            "text_rows": sum(1 for r in all_rows if r["kind"] == "text"),
            "unmatched_rows": sum(1 for r in all_rows if r["kind"] == "unmatched"),
            "chapters": len(final_chapters),
            # Figure marker lines are never narrated: not in the coverage
            # denominator (manifest 'sentences' still counts every text line).
            "sentences": sum(len(c["sentences"]) - len(c.get("figures") or []) - len(c.get("inline") or [])
                             for c in final_chapters),
            "figure_markers": fig_total,
            "inline_images": inl_total,
            "narrated_sentences": sum(c["narrated"] for c in final_chapters),
            "leaf_duet_kind_counts": kind_counts,
            "duplicate_sentences_skipped": len(duplicate_skipped),
        },
        "chapters": [{
            "id": c["cid"], "title": c["title"], "source": c["source"],
            "start_ms": m["start_ms"], "end_ms": m["end_ms"],
            "sentences": m["sentences"] - m.get("figure_count", 0) - m.get("inline_image_count", 0),
            "figure_markers": m.get("figure_count", 0),
            "inline_images": m.get("inline_image_count", 0),
            "narrated_sentences": m["narrated_sentences"],
            "rows": len(c["rows"]),
            "kind_counts": {k: sum(1 for r in c["rows"] if r["dkind"] == k) for k in sorted({r["dkind"] for r in c["rows"]})},
        } for c, m in zip(final_chapters, manifest_chapters)],
        "duplicate_sentences_skipped": duplicate_skipped,
        "glyphs": glyphs,
        "figures": {"count": fig_total, "figures": fig_report, "skipped": fig_state["skipped"]},
        "rich": {"rows": rich_state["rows"], "notes": rich_state["notes"], "unmapped_sentences": rich_state["missed"]},
        "inline_images": {"count": inl_total, "files": len(inl_state.get("files", {})),
                          "bytes": inl_state.get("bytes", 0), "images": inl_report},
    }
    (out / "alignment-report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"packed from leaf-duet: {book_id} -> {out}")
    print(f"  {len(final_chapters)} chapters, {report['summary']['narrated_sentences']}/{report['summary']['sentences']} sentences narrated, "
          f"{len(cues)} leaf-duet cues -> {len(all_rows)} rows ({report['summary']['text_rows']} text, {report['summary']['unmatched_rows']} unmatched)")
    print("  lane counts:", kind_counts)
    print(f"  rich: {rich_state['rows']} styled lines, {rich_state['notes']} footnotes, "
          f"{rich_state['missed']} sentences not found in their paragraph")
    print(f"  images: {fig_total} figures, {inl_total} inline images "
          f"({len(inl_state.get('files', {}))} files, {inl_state.get('bytes', 0)} bytes), "
          f"{len(fig_state['skipped'])} skipped")
    for c, m in zip(final_chapters, manifest_chapters):
        print(f"  {c['cid']} {c['title'][:48]:48} {m['start_ms']:>9}..{m['end_ms']:<9} ms  {m['narrated_sentences']:4}/{m['sentences'] - m.get('figure_count', 0) - m.get('inline_image_count', 0):<4} sentences  rows={len(c['rows'])}")


if __name__ == "__main__":
    try:
        main()
    except hp.PackError as exc:
        print(f"error: {exc}", file=sys.stderr)
        sys.exit(2)
