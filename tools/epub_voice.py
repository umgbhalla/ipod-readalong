#!/usr/bin/env python3
"""epub_voice.py - build a text-only ReadAlong edition from any EPUB.

The iPod system voice (RC6 speech service, NanoApps-platform docs/platform/
P5-background.md) reads the book: no recording, no cues, no figures. This
script only prepares the sentence files; the package itself is written by
the platform's own builder, NanoApps-platform/tools/vocalizer_book.py, so the
two never disagree about the format ("narration": "vocalizer").

  python3 tools/epub_voice.py BOOK.epub OUT_PARENT/<book-id> \
      [--platform /Users/zeus/hub/NanoApps-platform] [--max-chapters 128]

Per chapter (one EPUB spine document the packer would narrate):
  * one sentence per line, a blank line between paragraphs (the packer's own
    EPUB reader and sentence splitter, host/readalong_pack.py);
  * a sentence repeated inside a chapter is joined to the line before it
    (the reader rejects duplicate sentence IDs in one chapter);
  * a chapter over 768 sentence lines or 98,303 bytes is cut into parts
    "Title (2)", "Title (3)" at paragraph breaks where possible;
  * titles are made printable, at most 95 UTF-8 bytes and unique.
"""
import argparse
import importlib.util
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "host"))
import readalong_pack as rp  # noqa: E402

MAX_LINES = 768
MAX_BYTES = 98303 - 1024          # headroom: the builder adds a newline per line
MAX_TITLE = 95


def load_builder(platform):
    path = Path(platform) / "tools" / "vocalizer_book.py"
    spec = importlib.util.spec_from_file_location("vocalizer_book", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.build


def clean_title(raw, used):
    t = " ".join((raw or "").replace("/", "-").replace("\\", "-").split())
    t = "".join(c for c in t if c.isprintable()) or "Chapter"
    while len(t.encode()) > MAX_TITLE - 6:
        t = t[:-1]
    base, n = t, 2
    while t.lower() in used:
        t = "%s (%d)" % (base, n)
        n += 1
    used.add(t.lower())
    return t


def chapter_lines(doc):
    """[[sentence, ...], ...] paragraphs with in-chapter duplicates joined."""
    seen, paras = set(), []
    for para in doc.paragraphs:
        out = []
        for s in para:
            s = " ".join(s.split())
            if not s:
                continue
            if s in seen and (out or paras):
                tgt = out if out else paras[-1]
                seen.discard(tgt[-1])
                tgt[-1] = tgt[-1] + " " + s
                while tgt[-1] in seen:            # still a duplicate: keep joining
                    tgt[-1] += " ."
                seen.add(tgt[-1])
                continue
            seen.add(s)
            out.append(s)
        if out:
            paras.append(out)
    return paras


def split_parts(paras):
    parts, cur, lines, size = [], [], 0, 0
    for para in paras:
        need = sum(len(s.encode()) + 1 for s in para) + 1
        if cur and (lines + len(para) > MAX_LINES or size + need > MAX_BYTES):
            parts.append(cur)
            cur, lines, size = [], 0, 0
        while len(para) > MAX_LINES or sum(len(s.encode()) + 1 for s in para) > MAX_BYTES:
            k = min(MAX_LINES, len(para))
            while k > 1 and sum(len(s.encode()) + 1 for s in para[:k]) > MAX_BYTES:
                k -= 1
            parts.append([para[:k]])
            para = para[k:]
        cur.append(para)
        lines += len(para)
        size += sum(len(s.encode()) + 1 for s in para) + 1
    if cur:
        parts.append(cur)
    return parts


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("epub")
    ap.add_argument("dest", type=Path, help="new directory named for the book ID (lowercase)")
    ap.add_argument("--platform", default="/Users/zeus/hub/NanoApps-platform")
    ap.add_argument("--max-chapters", type=int, default=128)
    ap.add_argument("--title")
    ap.add_argument("--author")
    a = ap.parse_args()

    book = rp.read_epub(a.epub)
    used, files = set(), []
    tmp = Path(tempfile.mkdtemp(prefix="epub-voice-"))
    for item in book.chapters:
        paras = chapter_lines(item.doc)
        if not paras:
            continue
        parts = split_parts(paras)
        for k, part in enumerate(parts):
            title = item.title or item.doc.heading or item.doc.title_tag
            title = clean_title(title if k == 0 else "%s (%d)" % (title, k + 1), used)
            body = "\n\n".join("\n".join(p) for p in part) + "\n"
            # The builder names a chapter after its file stem.
            path = tmp / ("%03d" % (len(files) + 1)) / (title + ".txt")
            path.parent.mkdir()
            path.write_text(body, encoding="utf-8")
            files.append(path)
    if len(files) > a.max_chapters:
        print("note: keeping the first %d of %d chapters" % (a.max_chapters, len(files)), file=sys.stderr)
        files = files[:a.max_chapters]
    build = load_builder(a.platform)
    title = clean_title(a.title or book.title or a.dest.name, set())
    author = clean_title(a.author or book.author or "Unknown", set())
    build(a.dest, title, author, files)
    n = sum(1 for f in files for line in f.read_text().splitlines() if line.strip())
    print("%s: %d chapters, %d sentence lines -> %s" % (title, len(files), n, a.dest))


if __name__ == "__main__":
    main()
