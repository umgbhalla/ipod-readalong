#!/usr/bin/env python3
"""Add one book to ReadAlong from the Mac: build, check, preview, copy.

    tools/add_book --epub BOOK.epub --audio BOOK.m4b       # timed (G6 pipeline)
    tools/add_book --epub BOOK.epub --audio mp3-folder/    # folder of MP3 parts
    tools/add_book --epub BOOK.epub --voice                # Vocalizer edition (see --voice)
    tools/add_book check PACKAGE                           # checks + preview only
    tools/add_book serve                                   # local drop page

Everything lands under private/addbook/<book-id>/ (package/, preview/,
report.json). Copying to the iPod is a dry run unless --install is given.
An install writes only Data/ReadAlong/books/<book-id> on the mount: it backs
up any existing copy to the Mac, copies into a hidden temporary folder the
reader ignores, compares every byte, then renames it into place. It never
touches Library/ (resident.hbapp) or the app.
"""
from __future__ import annotations

import argparse
import datetime as _dt
import filecmp
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "host"))
import readalong_pack as hp  # noqa: E402

PLATFORM = Path(os.environ.get("NANOAPPS_PLATFORM", "/Users/zeus/hub/NanoApps-platform"))
WORK = Path(os.environ.get("ADDBOOK_WORK", ROOT / "private" / "addbook"))
MOCK = ROOT / "mock" / "build" / "readalong-mock"
AUDIO_EXT = {".m4b", ".m4a", ".mp3", ".aac", ".wav", ".flac", ".ogg", ".opus"}
TRANSCRIPT_EXT = {".json", ".srt"}
BOOKS_REL = Path("Data") / "ReadAlong" / "books"
VOICE_MAX_LINES, VOICE_MAX_BYTES, MAX_CHAPTERS = 768, 98304, 128
PREVIEW_PAGES = 3


class AddBookError(Exception):
    pass


def _log(msg, sink=None):
    (sink or (lambda m: print(m, file=sys.stderr, flush=True)))(msg)


def _natural(p: Path):
    return [int(t) if t.isdigit() else t.lower() for t in re.split(r"(\d+)", p.name)]


def be_nice():
    """Builds share the Mac with other agents: run at nice 15 or lower priority."""
    try:
        cur = os.nice(0)
        if cur < 15:
            os.nice(15 - cur)
    except OSError:
        pass


def derive_book_id(epub: Path, wanted: str | None) -> str:
    raw = wanted or epub.stem
    try:
        bid = hp.slugify_book_id(raw)
    except hp.PackError:
        bid = "book-" + hp.sha256_file(str(epub))[:12]
    return bid[:40].rstrip("-_") or "book"


# ---------------------------------------------------------------- audio input

def collect_audio(paths) -> list:
    """Audio parts in natural name order (part2 before part10), whether given
    as a folder or as separate files (a shell glob or a file picker sorts
    them as text: part1, part10, part2)."""
    files = []
    for p in map(Path, paths or []):
        if p.is_dir():
            files += sorted((q for q in p.rglob("*") if q.is_file() and q.suffix.lower() in AUDIO_EXT
                             and not q.name.startswith(".")), key=lambda q: (_natural(q.parent), _natural(q)))
        elif p.is_file():
            files.append(p)
        else:
            raise AddBookError(f"audio not found: {p}")
    for f in files:
        if f.suffix.lower() in (".m4p", ".aax", ".aa"):
            raise AddBookError(f"DRM-protected audio is not accepted: {f.name}")
        if f.suffix.lower() not in AUDIO_EXT:
            raise AddBookError(f"not an audio file: {f.name}")
    return sorted(files, key=lambda q: (_natural(q.parent), _natural(q)))


def join_audio(files: list, work: Path, log=None) -> Path:
    """One recording for the aligner. Parts are joined in natural name order."""
    if len(files) == 1:
        return files[0]
    work.mkdir(parents=True, exist_ok=True)
    listing = work / "parts.txt"
    listing.write_text("".join("file '%s'\n" % str(f.resolve()).replace("'", "'\\''") for f in files),
                       encoding="utf-8")
    same_mp3 = all(f.suffix.lower() == ".mp3" for f in files)
    out = work / ("joined.mp3" if same_mp3 else "joined.m4a")
    codec = ["-c", "copy"] if same_mp3 else ["-c:a", "aac", "-b:a", "64k"]
    _log(f"joining {len(files)} audio parts -> {out.name}", log)
    r = subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-y", "-f", "concat", "-safe", "0",
                        "-i", str(listing), "-vn", *codec, str(out)], capture_output=True, text=True)
    if r.returncode:
        raise AddBookError("ffmpeg could not join the audio parts: " + r.stderr.strip()[-400:])
    return out


# ---------------------------------------------------------------- builders

def build_timed(epub: Path, audio: Path, out: Path, book_id: str, transcript=None,
                model=None, language=None, log=None) -> dict:
    import align_audio
    _log("aligning with the G6 pipeline (tools/align_audio.py)", log)
    args = SimpleNamespace(epub=epub, audio=audio, out=out, book_id=book_id, language=language,
                           reference=None, transcript=transcript,
                           model=model or Path.home() / ".whisper-models/ggml-base.bin")
    if not transcript and not Path(args.model).is_file():
        raise AddBookError(f"whisper model not found: {args.model}")
    return align_audio.build(args)


def _clean_title(text: str, fallback: str) -> str:
    t = " ".join("".join(ch if ch.isprintable() else " " for ch in (text or "")).split()).replace("/", "-").replace(":", " -").strip(" .") or fallback
    while len(t.encode()) > 80:
        t = t[:-1]
    return t.rstrip() or fallback


def voice_chapters(book) -> list:
    """[(title, [lines with '' between paragraphs])], split to fit the reader."""
    out = []
    for n, ch in enumerate(book.chapters, 1):
        title = _clean_title(ch.title or ch.doc.heading, f"Chapter {n}")
        parts, cur, count, size = [], [], 0, 0
        for para in ch.doc.paragraphs:
            para = [s.strip() for s in para if s and s.strip() and "\0" not in s]
            if not para:
                continue
            psize = sum(len(s.encode()) + 1 for s in para) + 1
            if cur and (count + len(para) > VOICE_MAX_LINES or size + psize >= VOICE_MAX_BYTES - 64):
                parts.append(cur)
                cur, count, size = [], 0, 0
            while len(para) > VOICE_MAX_LINES:  # one huge paragraph
                parts.append(para[:VOICE_MAX_LINES])
                para = para[VOICE_MAX_LINES:]
            if cur:
                cur.append("")
            cur += para
            count += len(para)
            size += psize
        if cur:
            parts.append(cur)
        for k, lines in enumerate(parts, 1):
            out.append((title if len(parts) == 1 else f"{title} ({k})", lines))
    seen = {}
    unique = []
    for title, lines in out:
        seen[title] = seen.get(title, 0) + 1
        unique.append((title if seen[title] == 1 else f"{title} [{seen[title]}]", lines))
    return unique


def build_voice(epub: Path, out: Path, book_id: str, language=None, log=None) -> dict:
    """Vocalizer edition via NanoApps-platform tools/vocalizer_book.py."""
    sys.path.insert(0, str(PLATFORM / "tools"))
    try:
        import vocalizer_book
    except ImportError as exc:
        raise AddBookError(f"needs {PLATFORM}/tools/vocalizer_book.py ({exc})")
    if out.exists():
        raise AddBookError("choose a new output directory")
    book = hp.read_epub(str(epub))
    lang = (language or book.language or "en").lower().split("-")[0]
    if lang != "en":
        raise AddBookError(f"the Vocalizer speaks English only; EPUB says {book.language!r} "
                           "(pass --language en if that metadata is wrong)")
    chapters = voice_chapters(book)
    if not chapters:
        raise AddBookError("EPUB has no readable sentences")
    if len(chapters) > MAX_CHAPTERS:
        raise AddBookError(f"{len(chapters)} chapters after splitting; the reader holds {MAX_CHAPTERS}")
    title = _clean_title(book.title, book_id)
    author = _clean_title(book.author, "Unknown")
    _log(f"writing a Vocalizer edition: {len(chapters)} chapters", log)
    with tempfile.TemporaryDirectory() as td:
        files = []
        for i, (ctitle, lines) in enumerate(chapters, 1):
            d = Path(td) / f"{i:03d}"
            d.mkdir()
            f = d / f"{ctitle}.txt"
            f.write_text("\n".join(lines) + "\n", encoding="utf-8")
            files.append(f)
        out.parent.mkdir(parents=True, exist_ok=True)
        try:
            vocalizer_book.build(out, title, author, files)
        except ValueError as exc:
            raise AddBookError(f"vocalizer_book: {exc}")
    extracted = sum(len(c.doc.sentences) for c in book.chapters)
    published = sum(sum(1 for line in lines if line) for _, lines in chapters)
    return {"basis": "vocalizer", "score_pct": None, "sentences": extracted,
            "published_sentences": published, "chapters": len(chapters), "language": lang,
            "note": "spoken on the iPod by the firmware Vocalizer; no recording, so no timing score"}


# ---------------------------------------------------------------- checks

def check_voice(pkg: Path) -> dict:
    man_path = pkg / "manifest.json"
    if man_path.stat().st_size > 128 * 1024:
        raise AddBookError("manifest exceeds the reader's 128 KiB buffer")
    man = json.loads(man_path.read_text(encoding="utf-8"))
    if man.get("format") != "ipod-readalong" or man.get("narration") != "vocalizer":
        raise AddBookError("not a Vocalizer package")
    if man["book"]["id"] != pkg.name:
        raise AddBookError("folder name must equal the manifest book id")
    if "audio" in man:
        raise AddBookError("a Vocalizer edition must not declare audio")
    chs = man.get("chapters") or []
    if not 1 <= len(chs) <= MAX_CHAPTERS:
        raise AddBookError("expected 1 to 128 chapters")
    rows = 0
    for ch in chs:
        if set(ch) - {"id", "title", "text"}:
            raise AddBookError(f"{ch.get('id')}: cues, audio or figures in a Vocalizer chapter")
        data = (pkg / ch["text"]).read_bytes()
        lines = [l for l in data.decode("utf-8").splitlines() if l.strip()]
        if not 1 <= len(lines) <= VOICE_MAX_LINES or len(data) >= VOICE_MAX_BYTES or b"\0" in data:
            raise AddBookError(f"{ch['id']}: text does not fit the reader")
        rows += len(lines)
    return {"chapters": len(chs), "sentences": rows}


_MOCK_FRESH = False


def ensure_mock(log=None) -> Path:
    """Bring the mock reader up to date with this checkout. make rebuilds only
    what changed, so a binary older than its sources (one built before
    --browse existed, say) is never used for checks or previews."""
    global _MOCK_FRESH
    if not _MOCK_FRESH:
        _log("bringing the mock reader up to date (make -C mock, nice -n 15, -j1)", log)
        r = subprocess.run(["nice", "-n", "15", "make", "-s", "-j1", "-C", str(ROOT / "mock"), "all"],
                           capture_output=True, text=True)
        if r.returncode or not MOCK.is_file():
            raise AddBookError("mock build failed: " + r.stdout[-600:] + r.stderr[-600:])
        _MOCK_FRESH = True
    return MOCK


def reader_opens_vocalizer() -> bool:
    """True once this checkout's reader parses Vocalizer editions
    (manifest "narration": "vocalizer"). Until then such a book shows
    "Can't open" in the Library; it plays only in the separate
    ReadAlong-Vocalizer app of NanoApps-platform (P5, RC5/RC6)."""
    for src in list((ROOT / "core").glob("*.c")) + list((ROOT / "app").glob("*.c")):
        try:
            if '"vocalizer"' in src.read_text(encoding="utf-8", errors="replace"):
                return True
        except OSError:
            pass
    return False


VOICE_UNSUPPORTED = ("this reader cannot open Vocalizer editions yet (its Library shows "
                     "\"Can't open\"); the book plays only in the separate ReadAlong-Vocalizer app "
                     "(NanoApps-platform docs/platform/P5-reader.md)")


def check_pages(pkg: Path, log=None) -> dict:
    """Walk every page of every chapter in the C reader (mock book-pages)."""
    ensure_mock(log)
    _log("paging the whole book through the C reader (make -C mock book-pages)", log)
    r = subprocess.run(["nice", "-n", "15", "make", "-s", "-j1", "-C", str(ROOT / "mock"), "book-pages",
                        f"PKG={pkg.resolve()}"], capture_output=True, text=True)
    tail = (r.stdout + r.stderr).strip().splitlines()[-6:]
    if r.returncode:
        raise AddBookError("book-pages failed: " + " | ".join(tail))
    return {"ok": True, "tail": tail}


def _silent_mp3(path: Path, seconds: float):
    r = subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
                        "anullsrc=r=22050:cl=mono", "-t", f"{seconds:.3f}", "-b:a", "8k", str(path)],
                       capture_output=True, text=True)
    if r.returncode:
        raise AddBookError("ffmpeg could not write preview audio: " + r.stderr[-300:])


MIN_PREVIEW_ROWS = 12
FRONT_MATTER = re.compile(r"^\W*(copyright|all rights reserved|(table of )?contents\b|also by|other books|"
                          r"books by|by the same author|praise\b|advance praise|dedication|title page|"
                          r"half title|epigraph)", re.I)
_SENTENCE_END = re.compile(r"[.!?\u2026][\"'\u201d\u2019)\]]*$")


def _is_prose(lines: list) -> bool:
    """Running sentences, not a list: enough rows, long ones, most ending a
    sentence, and not headed like front matter (bibliography of other books,
    copyright, contents)."""
    if len(lines) < MIN_PREVIEW_ROWS:
        return False
    if FRONT_MATTER.match(lines[0].strip()):
        return False
    avg = sum(map(len, lines)) / len(lines)
    ended = sum(1 for l in lines if _SENTENCE_END.search(l.strip())) / len(lines)
    return avg >= 60 and ended >= 0.75


def _first_substantial(chapters: list) -> int:
    """Skip title pages, contents, copyright and lists of other books: the
    first chapter of prose. chapters: [list of sentence lines] per chapter."""
    for i, lines in enumerate(chapters):
        if _is_prose(lines):
            return i
    return max(range(len(chapters)), key=lambda i: len(chapters[i]))


SHADOW_STEP_MS = 1000


def layout_shadow(voice_pkg: Path, dest: Path) -> Path:
    """Timed copy of every chapter of a Vocalizer edition, for the page walk
    and the layout preview only (the C reader needs a clock): 1 s of silence
    per sentence, the same chapter texts byte for byte."""
    man = json.loads((voice_pkg / "manifest.json").read_text(encoding="utf-8"))
    dest.mkdir(parents=True)
    (dest / "chapters").mkdir()
    (dest / "audio").mkdir()
    t, out_ch = 0, []
    for order, ch in enumerate(man["chapters"], 1):
        text = (voice_pkg / ch["text"]).read_text(encoding="utf-8")
        # A Vocalizer chapter may repeat a sentence; a timed one may not (text
        # IDs are hashes of the line). Mark each repeat with trailing no-break
        # spaces: invisible, and the layout stays that of the real text.
        seen, lines = {}, []
        for line in text.splitlines():
            if line.strip():
                n = seen[line] = seen.get(line, 0) + 1
                line += "\u00a0" * (n - 1)
            lines.append(line)
        (dest / ch["text"]).write_text("\n".join(lines) + "\n", encoding="utf-8")
        start, rows = t, []
        for line in lines:
            if line.strip():
                rows.append(f"{hp.make_text_id(ch['id'], line)}\t{t}\t{t + SHADOW_STEP_MS - 100}\ttext")
                t += SHADOW_STEP_MS
        cues = f"chapters/{ch['id']}.cues"
        (dest / cues).write_text("\n".join(rows) + "\n", encoding="utf-8")
        out_ch.append({"id": ch["id"], "order": order, "title": ch["title"], "text": ch["text"],
                       "cues": cues, "audio_id": "main", "start_ms": start, "end_ms": t - 100,
                       "sentences": len(rows), "narrated_sentences": len(rows)})
    audio = dest / "audio" / "silence.mp3"
    _silent_mp3(audio, t / 1000 + 1)
    dur = hp.probe_duration_ms(str(audio)) or t + 1000
    sha = hp.sha256_file(str(audio))
    manifest = {"format": "ipod-readalong", "version": 1, "book": dict(man["book"], id=dest.name),
                "audio": {"files": [{"id": "main", "file": "audio/silence.mp3", "sha256": sha,
                                     "duration_ms": dur}]},
                "chapters": out_ch,
                "source": {"epub_sha256": "0" * 64, "audio_sha256": sha, "alignment": "manual"}}
    (dest / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return dest


def render_preview(pkg: Path, out_dir: Path, pages: int = PREVIEW_PAGES, theme: str = "light",
                   log=None) -> list:
    """Screenshot the first pages of prose exactly as the C reader lays them
    out: page 1 of the first substantial chapter, then the pages after it,
    going on into the next chapters when that one is shorter. Every shot is a
    different page (the reader clamps --browse at the chapter end, so a
    repeat means the chapter is over)."""
    ensure_mock(log)
    out_dir.mkdir(parents=True, exist_ok=True)
    for old in out_dir.glob("page*.*"):
        old.unlink()
    man = json.loads((pkg / "manifest.json").read_text(encoding="utf-8"))
    firsts, texts = [], []
    for ch in man["chapters"]:
        rows = [r.split("\t") for r in (pkg / ch["cues"]).read_text(encoding="utf-8").splitlines()]
        rows = [r for r in rows if len(r) >= 4 and r[3] == "text"]
        firsts.append(rows[0] if rows else None)
        texts.append([l for l in (pkg / ch["text"]).read_text(encoding="utf-8").splitlines() if l.strip()])
    pick = _first_substantial(texts)
    order = [i for i in range(pick, len(firsts)) if firsts[i]] or [pick]
    shots, seen = [], set()
    with tempfile.TemporaryDirectory() as td:
        state = Path(td) / "state.pos"

        def shoot(ci: int, k: int) -> bytes:
            ch, first = man["chapters"][ci], firsts[ci]
            if first:
                # Open the chapter at its start, as a reader turning to it
                # does: a saved position past the start (the first cue of a
                # chapter that opens with a gap) shows the one-shot
                # "Resumed" pill, which covers the last lines of page 1.
                state.write_text(f"book={man['book']['id']}\nchapter={ch['id']}\ntext={first[0]}\n"
                                 f"audio={ch['audio_id']}\nmedia_ms={ch['start_ms']}\n", encoding="utf-8")
            bmp = Path(td) / "shot.bmp"
            bmp.unlink(missing_ok=True)
            r = subprocess.run(["nice", "-n", "15", str(MOCK), "--headless", "--paused",
                                "--theme", theme, "--state", str(state),
                                "--package", str(pkg), "--screenshot", str(bmp), "--browse", str(k)],
                               capture_output=True, text=True, timeout=120)
            if r.returncode or not bmp.is_file():
                raise AddBookError("preview render failed: " + (r.stderr or r.stdout)[-400:])
            if "Resumed pill shown" in r.stdout:
                raise AddBookError(f"preview of {ch['id']} shows the Resumed pill over the page")
            return bmp.read_bytes()

        for ci in order:
            k = 0
            while len(shots) < pages:
                data = shoot(ci, k)
                if data in seen:
                    break  # clamped at the end of this chapter: go on to the next
                seen.add(data)
                bmp = Path(td) / f"p{len(shots)}.bmp"
                bmp.write_bytes(data)
                png = out_dir / f"page{len(shots) + 1}.png"
                c = subprocess.run(["sips", "-s", "format", "png", str(bmp), "--out", str(png)],
                                   capture_output=True, text=True)
                if c.returncode:
                    png = png.with_suffix(".bmp")
                    shutil.copyfile(bmp, png)
                shots.append(png)
                k += 1
            if len(shots) >= pages:
                break
    _log(f"rendered {len(shots)} preview pages -> {out_dir}", log)
    return shots


def check_package(pkg: Path, preview_dir: Path | None, pages_check=True, log=None) -> dict:
    man = json.loads((pkg / "manifest.json").read_text(encoding="utf-8"))
    voice = man.get("narration") == "vocalizer"
    res = {"kind": "vocalizer" if voice else "timed"}
    if voice:
        res["checks"] = check_voice(pkg)
    else:
        summ = hp.validate_reader_package(str(pkg))
        res["checks"] = {"chapters": len(summ["chapters"]),
                         "sentences": sum(c["sentences"] for c in summ["chapters"])}
    res["warnings"] = []
    res["glyphs"] = hp.package_glyphs(str(pkg), man)
    gw = hp.glyph_warning(res["glyphs"])
    if gw:
        res["warnings"].append(gw)
    if voice and not reader_opens_vocalizer():
        res["warnings"].append(VOICE_UNSUPPORTED)
    target = pkg
    tmp = None
    if voice:
        tmp = tempfile.TemporaryDirectory()
        target = layout_shadow(pkg, Path(tmp.name) / (pkg.name[:31] + "-layout"))
        hp.validate_reader_package(str(target))
        res["preview_note"] = ("layout preview through the timed reader (every chapter, same text); "
                               "the Vocalizer reader uses the same text layout")
    try:
        if pages_check:
            res["pages"] = check_pages(target, log)
        if preview_dir is not None:
            res["preview"] = [str(p) for p in render_preview(target, preview_dir, log=log)]
    finally:
        if tmp:
            tmp.cleanup()
    return res


# ---------------------------------------------------------------- install

def _tree_files(root: Path) -> list:
    return sorted(p.relative_to(root) for p in root.rglob("*") if p.is_file())


def _same_tree(a: Path, b: Path) -> bool:
    fa, fb = _tree_files(a), _tree_files(b)
    return fa == fb and all(filecmp.cmp(a / f, b / f, shallow=False) for f in fa)


def _du(root: Path) -> int:
    return sum((root / f).stat().st_size for f in _tree_files(root))


def install_plan(pkg: Path, mount: Path, backup_root: Path) -> dict:
    man = json.loads((pkg / "manifest.json").read_text(encoding="utf-8"))
    book_id = man["book"]["id"]
    if pkg.name != book_id or not re.fullmatch(r"[a-z0-9][a-z0-9_-]{0,63}", book_id):
        raise AddBookError(f"package folder {pkg.name!r} must equal its book id {book_id!r}")
    mount = mount.resolve() if mount.exists() else mount
    books = mount / BOOKS_REL
    dest = books / book_id
    for p in (dest, books / f".addbook-{book_id}.tmp"):
        rel = p.relative_to(mount)
        if rel.parts[:3] != BOOKS_REL.parts or "Library" in rel.parts or "resident.hbapp" in str(p):
            raise AddBookError(f"refusing to write outside {BOOKS_REL}: {p}")
    size = _du(pkg)
    plan = {"book_id": book_id, "mount": str(mount), "dest": str(dest), "bytes": size,
            "files": len(_tree_files(pkg)), "mounted": (mount / "Data").is_dir(),
            "replaces_existing": dest.is_dir(), "identical": False, "actions": []}
    if man.get("narration") == "vocalizer" and not reader_opens_vocalizer():
        plan["warning"] = VOICE_UNSUPPORTED
    if not plan["mounted"]:
        plan["problem"] = f"{mount} is not a mounted iPod (no Data/ folder)"
        return plan
    if dest.is_dir() and _same_tree(pkg, dest):
        plan["identical"] = True
        plan["actions"].append("nothing to do: the iPod already holds this exact package")
        return plan
    free = shutil.disk_usage(mount).free
    plan["free_bytes"] = free
    if free < size + (1 << 20):
        plan["problem"] = f"needs {size} bytes, {free} free on {mount}"
    stamp = _dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    plan["stamp"] = stamp
    plan["backup"] = str(backup_root / f"{book_id}-{stamp}") if dest.is_dir() else None
    if plan["backup"]:
        plan["actions"].append(f"back up {dest} -> {plan['backup']} (Mac) and compare")
    plan["actions"] += [f"copy {plan['files']} files ({size} bytes) -> {books}/.addbook-{book_id}.tmp",
                        "compare every copied byte with the package",
                        (f"rename old {book_id} aside, rename tmp -> {book_id}, delete the old copy"
                         if dest.is_dir() else f"rename tmp -> {book_id}")]
    return plan


def _copy_tree(src: Path, dst: Path):
    """Plain data copy (no xattrs, so no AppleDouble ._ files on FAT)."""
    for rel in _tree_files(src):
        (dst / rel).parent.mkdir(parents=True, exist_ok=True)
        with open(src / rel, "rb") as fi, open(dst / rel, "wb") as fo:
            shutil.copyfileobj(fi, fo, 1 << 20)
            fo.flush()
            os.fsync(fo.fileno())


def install(pkg: Path, mount: Path, backup_root: Path, dry_run=True, log=None) -> dict:
    plan = install_plan(pkg, mount, backup_root)
    plan["dry_run"] = dry_run
    if dry_run or plan.get("problem") or plan["identical"]:
        return plan
    book_id, dest = plan["book_id"], Path(plan["dest"])
    books = dest.parent
    tmp, old = books / f".addbook-{book_id}.tmp", books / f".addbook-{book_id}.old-{plan['stamp']}"
    if plan["backup"]:
        backup = Path(plan["backup"])
        _log(f"backing up {dest} -> {backup}", log)
        _copy_tree(dest, backup)
        if not _same_tree(dest, backup):
            raise AddBookError("backup does not match the iPod copy; nothing changed on the iPod")
    if tmp.exists():
        shutil.rmtree(tmp)
    _log(f"copying -> {tmp}", log)
    _copy_tree(pkg, tmp)
    if not _same_tree(pkg, tmp):
        shutil.rmtree(tmp, ignore_errors=True)
        raise AddBookError("copy on the iPod does not match the package; removed the temporary copy")
    _log("compared every byte: ok", log)
    if dest.exists():
        dest.rename(old)
    try:
        tmp.rename(dest)
    except OSError:
        if old.exists():
            old.rename(dest)
        raise
    if old.exists():
        shutil.rmtree(old)
    if not _same_tree(pkg, dest):
        raise AddBookError(f"final copy at {dest} does not match; restore from {plan['backup']}")
    os.sync() if hasattr(os, "sync") else None
    plan["installed"] = True
    _log(f"installed {book_id} -> {dest}", log)
    return plan


# ---------------------------------------------------------------- one command

def add_book(epub: Path, audio=None, transcript=None, voice=False, book_id=None, language=None,
             model=None, work_root: Path = WORK, replace=False, ipod: Path = Path("/Volumes/IPOD"),
             do_install=False, preview=True, pages_check=True, log=None) -> dict:
    be_nice()
    epub = Path(epub)
    if not epub.is_file() or epub.suffix.lower() != ".epub":
        raise AddBookError(f"not an EPUB: {epub}")
    audio_files = collect_audio(audio)
    if voice and audio_files:
        raise AddBookError("choose either an audiobook or --voice, not both")
    bid = derive_book_id(epub, book_id)
    if not audio_files and not voice:
        if not reader_opens_vocalizer():
            raise AddBookError("no audiobook given (--audio). A Vocalizer edition is not the default: "
                               + VOICE_UNSUPPORTED + ". Pass --voice to build one for that app anyway.")
        voice = True
    if voice and not book_id:
        bid = bid[:34].rstrip("-_") + "-voice"  # its own id: progress stays apart from a recording
    home = work_root / bid
    pkg = home / bid
    if pkg.exists():
        if not replace:
            raise AddBookError(f"{pkg} exists; pass --replace or another --book-id")
        shutil.rmtree(home)
    home.mkdir(parents=True, exist_ok=True)
    if voice:
        quality = build_voice(epub, pkg, bid, language, log)
    else:
        rec = join_audio(audio_files, home / "audio-work", log)
        quality = build_timed(epub, rec, pkg, bid, transcript, model, language, log)
        shutil.rmtree(home / "audio-work", ignore_errors=True)
    checks = check_package(pkg, home / "preview" if preview else None, pages_check, log)
    report = {"book_id": bid, "package": str(pkg), "mode": "vocalizer" if voice else "timed",
              "score": quality, "checks": checks, "warnings": checks.get("warnings", [])}
    report["install"] = install(pkg, ipod, work_root / "backups", dry_run=not do_install, log=log)
    (home / "report.json").write_text(json.dumps(report, indent=2, default=str) + "\n", encoding="utf-8")
    report["report"] = str(home / "report.json")
    return report


def summary_line(rep: dict) -> str:
    q = rep["score"]
    if q.get("score_pct") is not None:
        s = f"score {q['score_pct']}% ({q.get('basis')})"
    else:
        s = f"Vocalizer edition, {q.get('published_sentences')} sentences"
    inst = rep["install"]
    if inst.get("problem"):
        i = "not copied: " + inst["problem"]
    elif inst.get("identical"):
        i = "already on the iPod"
    elif inst.get("installed"):
        i = f"copied to {inst['dest']}"
    else:
        i = f"dry run: would copy to {inst['dest']} (pass --install)"
    w = rep.get("warnings") or []
    return f"{rep['book_id']}: {s}; {i}" + "".join(f"\n  warning: {x}" for x in w)


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    if argv and argv[0] == "serve":
        import add_book_web
        return add_book_web.main(argv[1:])
    if argv and argv[0] == "check":
        p = argparse.ArgumentParser(prog="add_book check")
        p.add_argument("package", type=Path)
        p.add_argument("--preview-dir", type=Path)
        p.add_argument("--no-pages", action="store_true")
        a = p.parse_args(argv[1:])
        be_nice()
        try:
            res = check_package(a.package.resolve(), a.preview_dir, not a.no_pages)
        except (AddBookError, hp.PackError) as exc:
            print(f"add_book: {exc}", file=sys.stderr)
            return 1
        print(json.dumps(res, indent=2))
        return 0
    p = argparse.ArgumentParser(prog="add_book", description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--epub", required=True, type=Path)
    p.add_argument("--audio", nargs="+", help="m4b/m4a/mp3 file(s) or a folder of parts")
    p.add_argument("--transcript", type=Path, help="timed words/Whisper JSON/SRT instead of local ASR")
    p.add_argument("--model", type=Path, help="whisper.cpp model (default ~/.whisper-models/ggml-base.bin)")
    p.add_argument("--voice", action="store_true",
                   help="Vocalizer edition (no audio; plays only in a reader with Vocalizer support)")
    p.add_argument("--book-id")
    p.add_argument("--language")
    p.add_argument("--work", type=Path, default=WORK, help=f"output root (default {WORK})")
    p.add_argument("--replace", action="store_true", help="rebuild over an earlier result")
    p.add_argument("--ipod", type=Path, default=Path("/Volumes/IPOD"))
    p.add_argument("--install", action="store_true", help="really copy (default: dry run)")
    p.add_argument("--no-preview", action="store_true")
    p.add_argument("--no-pages", action="store_true", help="skip the whole-book C reader walk")
    a = p.parse_args(argv)
    try:
        rep = add_book(a.epub, a.audio, a.transcript, a.voice, a.book_id, a.language, a.model,
                       a.work, a.replace, a.ipod, a.install, not a.no_preview, not a.no_pages)
    except (AddBookError, hp.PackError, OSError) as exc:
        print(f"add_book: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(rep, indent=2, default=str))
    print(summary_line(rep), file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
