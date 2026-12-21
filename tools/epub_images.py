#!/usr/bin/env python3
"""Locate EPUB images in leaf-duet's paragraph stream and classify them.

leaf-duet (align.py) turns an EPUB into a flat list of paragraphs but keeps
only the images that are followed by a caption-class paragraph. Books such as
Hamming's *The Art of Doing Science and Engineering* have no caption class:
their figure labels are plain paragraphs ("Figure 9.I") and most images are
display equations or symbols set as JPEGs. This module walks the EPUB with
exactly the same rules as leaf-duet's `epub()` (same spine order, same block
tags, same text cleaning), so paragraph indices match the alignment input one
for one, and records where every `<img>` stands:

  where = "inside"  the image sits inside paragraph `para`, after `word` words
  where = "after"   the image follows paragraph `para` (between blocks)
  where = "before"  the image precedes paragraph `para` (start of a file)

Classification (shared with host/readalong_pack.py, `classify_image`):
  figure  a block image next to a short "Figure N" paragraph (its caption), or
          a block image too tall for the text column (FIGURE_MIN_H)
  inline  everything else that is decodable: display equations, symbols and
          small pictures between or inside text paragraphs

Nothing here touches cue timings: the packer only inserts lines that have no
cue (see docs/package-format.md, "Inline images").
"""
from __future__ import annotations

import posixpath
import re
import sys
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path
from urllib.parse import unquote

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "host"))
import readalong_pack as hp  # noqa: E402
import epub_rich  # noqa: E402

TOKEN = re.compile(r"[^\W_]+(?:['\u2019][^\W_]+)*")
BLOCKS = ("p", "h1", "h2", "h3", "h4", "h5", "h6", "figcaption", "li", "dt", "dd", "td", "th")


def _clean(text):
    return " ".join("".join(c if c.isprintable() else " " for c in text).split())


def _words(text):
    return TOKEN.findall(text)


def _text_before(node, target):
    """Text of node's subtree that precedes target (document order)."""
    out = []

    def walk(n):
        if n is target:
            return True
        if n.text:
            out.append(n.text)
        for c in n:
            if walk(c):
                return True
            if c.tail:
                out.append(c.tail)
        return False

    walk(node)
    return "".join(out)


def _own_mask(rbook, el, mask):
    """Style bits an ancestor element applies to everything inside it."""
    tag = el.tag.split("}")[-1]
    mask |= epub_rich._TAG_STYLE.get(tag, 0)
    d = rbook.node_decl(el)
    if d.get("italic") is not None:
        mask = (mask | epub_rich.ITALIC) if d["italic"] else (mask & ~epub_rich.ITALIC)
    if d.get("bold") is not None:
        mask = (mask | epub_rich.BOLD) if d["bold"] else (mask & ~epub_rich.BOLD)
    if d.get("sc"):
        mask |= epub_rich.SMALLCAPS
    return mask


def scan(epub_path, rich=False, tables_too=True):
    """Return (paragraphs, images) in leaf-duet's order.

    paragraphs: [{"text", "section", "src"}] exactly as leaf-duet builds them.
    With rich=True each paragraph also gets "rich" (tools/epub_rich.py):
    {"masks", "block", "notes": [(pos, label, text)]}, or None when the
    styled walk does not reproduce the paragraph text exactly.
    images: [{"src", "para", "where", "word", "section"}] in reading order;
    src is the resolved zip member. A table too wide for the reader's
    side-by-side cells (epub_rich.wide_tables) is a figure record of its own
    before the table's first paragraph: src "<file>#table-N", the rendered
    PNG in "data", kind "figure" and caption already set (classify keeps
    it)."""
    paragraphs, images = [], []
    n_sections = 0
    with zipfile.ZipFile(epub_path) as book:
        rbook = epub_rich.Book(book) if rich else None
        root = ET.fromstring(book.read("META-INF/container.xml")).find(".//{*}rootfile").get("full-path")
        opf = ET.fromstring(book.read(root))
        manifest = {item.get("id"): item.get("href") for item in opf.findall(".//{*}item")}
        for item in opf.findall(".//{*}itemref"):
            href = unquote(manifest[item.get("idref")])
            name = posixpath.normpath(posixpath.join(posixpath.dirname(root), href))
            body = ET.fromstring(book.read(name)).find(".//{*}body")
            if body is None:
                continue
            start = len(paragraphs)
            parent = {c: p for p in body.iter() for c in p}
            node_para = {}
            pending = []   # images seen before the first paragraph of this file
            item_images = []
            tables = [] if not tables_too else [
                {"src": "%s#table-%d" % (name, k + 1), "section": n_sections, "data": png, "kind": "figure",
                 "caption": cap, "caption_para": None, "table": t}
                for k, (t, png, cap) in enumerate(epub_rich.wide_tables(body))]
            for node in body.iter():
                tag = node.tag.split("}")[-1]
                if tag == "img" and node.get("src"):
                    src = posixpath.normpath(posixpath.join(posixpath.dirname(name), unquote(node.get("src"))))
                    q, host = node, None
                    while q in parent:
                        q = parent[q]
                        if q in node_para:
                            host = q
                            break
                    rec = {"src": src, "section": n_sections}
                    if host is not None:
                        k = node_para[host]
                        before = _clean(_text_before(host, node))
                        rec.update(para=k, where="inside", word=len(_words(before)))
                    elif len(paragraphs) > start:
                        rec.update(para=len(paragraphs) - 1, where="after", word=None)
                    else:
                        rec.update(para=None, where="before", word=None)
                        pending.append(rec)
                    item_images.append(rec)
                    continue
                if tag not in BLOCKS:
                    continue
                if tag in ("li", "td", "th", "dd", "figcaption") and node.find(".//{*}p") is not None:
                    continue
                styled = None
                if rbook is not None:
                    try:
                        q, inherited = parent.get(node), []
                        while q is not None:
                            inherited.append(q)
                            q = parent.get(q)
                        mask = 0
                        for anc in reversed(inherited):
                            mask = _own_mask(rbook, anc, mask)
                        styled = epub_rich.clean_styled(*epub_rich.styled(rbook, node, mask))
                    except Exception:  # noqa: BLE001 - styles are optional
                        styled = None
                for ref in node.iter():
                    if ref.get("class") == "en-ref" or ref.get("href", "").startswith("#fn"):
                        ref.text = ""
                        del ref[:]
                text = _clean("".join(node.itertext()))
                if not _words(text):
                    continue
                node_para[node] = len(paragraphs)
                if tables:
                    # the first paragraph inside a pending table (earlier
                    # tables without a paragraph are dropped)
                    chain, q = set(), node
                    while q is not None:
                        chain.add(id(q))
                        q = parent.get(q)
                    j = next((k for k, t in enumerate(tables) if id(t["table"]) in chain), None)
                    if j is not None:
                        rec = tables[j]
                        del tables[:j + 1]
                        del rec["table"]
                        rec.update(para=len(paragraphs), where="before", word=None)
                        item_images.append(rec)
                paragraphs.append({"text": text, "section": n_sections, "src": href, "file": name,
                                   "caption_class": (node.get("class") or "").lower().startswith("caption")})
                if rbook is not None:
                    info = None
                    if styled is not None and styled[0] == text:
                        stext, masks, refs = styled
                        info = {"masks": masks,
                                "block": epub_rich.block_info(rbook, node, parent, tag, text, masks),
                                "notes": [(p, lab, rbook.note_text(name, h)) for p, lab, h in refs]}
                    paragraphs[-1]["rich"] = info
                for rec in pending:
                    rec["para"] = len(paragraphs) - 1
                pending = []
            if len(paragraphs) > start:
                n_sections += 1
                images.extend(item_images)
            # a file without paragraphs is no leaf-duet section: its images
            # (covers, title art) have no place in the text and are dropped
    return paragraphs, images


def check_paragraphs(scanned, duet_paragraphs):
    """Number of leading paragraphs whose text matches leaf-duet's list."""
    n = 0
    for a, b in zip(scanned, duet_paragraphs):
        if a["text"] != b["text"]:
            break
        n += 1
    return n


def classify(paragraphs, images, image_size):
    """Classify each image record in place.

    image_size(src) -> (w, h) or raises (undecodable). Sets rec["kind"] to
    "figure", "inline" or "skip" and, for figures, rec["caption_para"] (index
    of the "Figure N" paragraph or None) and rec["caption"]."""
    claimed = set()

    def is_caption(k):
        return hp.is_figure_label(paragraphs[k]["text"]) or paragraphs[k].get("caption_class", False)

    for i, rec in enumerate(images):
        if rec.get("data") is not None and rec.get("kind"):
            continue   # a rendered table: already a figure
        try:
            rec["size"] = image_size(rec["src"])
        except Exception as exc:  # noqa: BLE001 - any decode failure skips it
            rec.update(kind="skip", reason="not decodable: %s" % exc)
            continue
        cap = None
        if rec["where"] != "inside":
            nxt = rec["para"] + 1 if rec["where"] == "after" else rec["para"]
            prv = rec["para"] if rec["where"] == "after" else rec["para"] - 1
            # another image between this one and the next paragraph takes the
            # following caption (leaf-duet links the last image before it)
            later = images[i + 1] if i + 1 < len(images) else None
            later_same_gap = (later is not None and later["where"] != "inside" and
                              (later["para"] + 1 if later["where"] == "after" else later["para"]) == nxt)
            if (not later_same_gap and 0 <= nxt < len(paragraphs)
                    and paragraphs[nxt]["section"] == rec["section"]
                    and is_caption(nxt) and nxt not in claimed):
                cap = nxt
            elif (0 <= prv < len(paragraphs) and paragraphs[prv]["section"] == rec["section"]
                  and is_caption(prv) and prv not in claimed):
                cap = prv
        kind = hp.classify_image(rec["size"][0], rec["size"][1], block=rec["where"] != "inside",
                                 captioned=cap is not None)
        rec["kind"] = kind
        if kind == "figure":
            rec["caption_para"] = cap
            rec["caption"] = paragraphs[cap]["text"] if cap is not None else ""
            if cap is not None:
                claimed.add(cap)
        elif kind == "skip":
            rec["reason"] = "decoration"
    return images


def _main(argv):
    import io
    from PIL import Image
    epub = argv[1]
    paras, imgs = scan(epub)
    z = zipfile.ZipFile(epub)
    classify(paras, imgs, lambda s: Image.open(io.BytesIO(z.read(s))).size)
    from collections import Counter
    print(len(paras), "paragraphs;", len(imgs), "images;", Counter(r["kind"] for r in imgs))
    for r in imgs:
        print(r["kind"], r["src"], r.get("size"), r["where"], r["para"], r.get("word"),
              repr(r.get("caption", ""))[:30])


if __name__ == "__main__":
    _main(sys.argv)
