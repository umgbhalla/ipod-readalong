#!/usr/bin/env python3
"""F5: carry EPUB emphasis, block kinds and footnotes into a ReadAlong package.

The chapter text stays one plain sentence per line (its FNV text IDs and cues
do not change). This module reads the same EPUB block elements that leaf-duet
and tools/epub_images.py turn into paragraphs and records, per paragraph:

  styles  one bit mask per character of the cleaned paragraph text
          (ITALIC, BOLD, SMALLCAPS, SUP, SUB) from <em>/<i>/<cite>, <strong>/<b>,
          <sup>/<sub> and CSS classes or inline styles (font-style: italic,
          font-weight: bold or >= 600, font-variant: small-caps)
  block   heading level (h1..h6, or a short paragraph that is bold throughout),
          block quote (<blockquote>, or a class indented >= 1.5em / 5%),
          list item (depth, bullet or number on the item's first line) and
          table cell (row, column)
  notes   footnote references (leaf-duet drops their label text): position in
          the cleaned text, label and the resolved note text

duet_pack.py maps these onto sentence lines and writes chapters/chNN.rich and
chapters/chNN.notes (docs/package-format.md, "Rich text").
"""
from __future__ import annotations

import os
import posixpath
import re
import xml.etree.ElementTree as ET
from urllib.parse import unquote

ITALIC, BOLD, SMALLCAPS, SUP, SUB = 1, 2, 4, 8, 16
FLAG_CHARS = ((ITALIC, "i"), (BOLD, "b"), (SMALLCAPS, "c"), (SUP, "p"), (SUB, "u"))
NOTE_MAX_BYTES = 1000
HEADING_MAX_CHARS = 90

_TAG_STYLE = {"em": ITALIC, "i": ITALIC, "cite": ITALIC, "var": ITALIC, "dfn": ITALIC,
              "strong": BOLD, "b": BOLD, "sup": SUP, "sub": SUB}


def _local(tag):
    return tag.split("}")[-1] if isinstance(tag, str) else ""


def _decl(body):
    """{'italic': bool|None, 'bold': bool|None, 'sc': bool|None, 'indent': bool|None}"""
    d = {}
    for part in body.split(";"):
        if ":" not in part:
            continue
        k, v = (x.strip().lower() for x in part.split(":", 1))
        if k == "font-style":
            d["italic"] = v.startswith(("italic", "oblique"))
        elif k == "font-weight":
            d["bold"] = v.startswith("bold") or (v[:3].isdigit() and int(v[:3]) >= 600)
        elif k == "font-variant" or k == "font-variant-caps":
            d["sc"] = "small-caps" in v
        elif k == "margin-left" or k == "padding-left":
            m = re.match(r"(-?[\d.]+)\s*(em|%|px|rem)?", v)
            if m:
                n, unit = float(m.group(1)), m.group(2) or "px"
                ind = n >= 1.5 if unit in ("em", "rem") else n >= 5 if unit == "%" else n >= 24
                d["indent"] = d.get("indent") or ind
    return d


def parse_css(text):
    """Class name -> merged declarations for simple '.cls' / 'tag.cls' selectors."""
    out = {}
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    for m in re.finditer(r"([^{}@]+)\{([^{}]*)\}", text):
        d = _decl(m.group(2))
        if not d:
            continue
        for sel in m.group(1).split(","):
            sel = sel.strip()
            mm = re.fullmatch(r"[A-Za-z0-9]*\.([A-Za-z0-9_-]+)", sel)
            if mm:
                out.setdefault(mm.group(1), {}).update(d)
    return out


class Book:
    """CSS rules and note lookup for one EPUB zip."""

    def __init__(self, zf):
        self.zip = zf
        self.css = {}
        for n in zf.namelist():
            if n.lower().endswith(".css"):
                try:
                    self.css.update(parse_css(zf.read(n).decode("utf-8", "replace")))
                except Exception:  # noqa: BLE001 - a bad stylesheet only loses styles
                    pass
        self._trees = {}

    def node_decl(self, node):
        d = {}
        for cls in (node.get("class") or "").split():
            d.update(self.css.get(cls, {}))
        if node.get("style"):
            d.update(_decl(node.get("style")))
        return d

    def note_text(self, base_name, href):
        """Text of the block holding the element href points at, or ''."""
        if not href or href.startswith(("http:", "https:", "mailto:")):
            return ""
        path, _, frag = href.partition("#")
        if not frag:
            return ""
        name = posixpath.normpath(posixpath.join(posixpath.dirname(base_name), unquote(path))) if path else base_name
        tree = self._trees.get(name)
        if tree is None:
            try:
                tree = ET.fromstring(self.zip.read(name))
            except Exception:  # noqa: BLE001
                tree = False
            self._trees[name] = tree
        if tree is False:
            return ""
        parent = {c: p for p in tree.iter() for c in p}
        target = next((el for el in tree.iter() if el.get("id") == frag), None)
        if target is None:
            return ""
        node = target
        while node is not None and _local(node.tag) not in ("p", "li", "aside", "dd", "div", "section", "td"):
            node = parent.get(node)
        if node is None:
            node = target
        text = " ".join("".join(node.itertext()).split())
        text = re.sub(r"^\s*\[?\d+[a-z]?\]?[.):]?\s+", "", text)   # leading "1. " label
        b = text.encode("utf-8")
        if len(b) > NOTE_MAX_BYTES:
            text = b[:NOTE_MAX_BYTES].decode("utf-8", "ignore").rsplit(" ", 1)[0] + "\u2026"
        return text


def is_note_ref(el):
    """Same rule as leaf-duet / epub_images.scan: these elements lose their text."""
    return el.get("class") == "en-ref" or el.get("href", "").startswith("#fn")


def styled(book, node, inherited):
    """Walk node like itertext with ref elements emptied.

    Returns (chars, masks, refs): chars and masks per raw character, refs as
    (raw_pos, label, href)."""
    chars, masks, refs = [], [], []

    def style_of(el, mask):
        tag = _local(el.tag)
        mask |= _TAG_STYLE.get(tag, 0)
        d = book.node_decl(el)
        if d.get("italic") is True:
            mask |= ITALIC
        elif d.get("italic") is False and tag not in _TAG_STYLE:
            mask &= ~ITALIC
        if d.get("bold") is True:
            mask |= BOLD
        elif d.get("bold") is False and tag not in _TAG_STYLE:
            mask &= ~BOLD
        if d.get("sc") is True:
            mask |= SMALLCAPS
        return mask

    def emit(s, mask):
        if s:
            chars.extend(s)
            masks.extend([mask] * len(s))

    def walk(el, mask):
        mask = style_of(el, mask)
        if el is not node and is_note_ref(el):
            label = " ".join("".join(el.itertext()).split())
            a = el if el.get("href") else next((x for x in el.iter() if x.get("href")), None)
            refs.append((len(chars), label, a.get("href") if a is not None else ""))
            return
        emit(el.text, mask)
        for c in el:
            walk(c, mask)
            emit(c.tail, mask)

    walk(node, inherited)
    return chars, masks, refs


def clean_styled(chars, masks, refs):
    """leaf-duet's _clean over styled characters: returns (text, masks, ref_positions)."""
    out, om = [], []
    raw_to_out = []
    pending_space = False
    for c, m in zip(chars, masks):
        c = c if c.isprintable() else " "
        if c.isspace():
            pending_space = bool(out)
            raw_to_out.append(len(out))
            continue
        if pending_space:
            out.append(" ")
            om.append(0)
            pending_space = False
        raw_to_out.append(len(out))
        out.append(c)
        om.append(m)
    raw_to_out.append(len(out))
    pos = [(min(raw_to_out[p] if p < len(raw_to_out) else len(out), len(out)), lab, href) for p, lab, href in refs]
    return "".join(out), om, pos


def block_info(book, node, parent, tag, text, masks):
    """Block kind of a paragraph element (see module docstring)."""
    info = {}
    chain = []
    q = node
    while q is not None:
        chain.append(q)
        q = parent.get(q)
    tags = [_local(x.tag) for x in chain]
    if tag in ("h1", "h2", "h3", "h4", "h5", "h6"):
        info["h"] = min(int(tag[1]), 3)
    else:
        letters = [m for c, m in zip(text, masks) if not c.isspace()]
        if (letters and all(m & BOLD for m in letters) and len(text) <= HEADING_MAX_CHARS
                and not text.rstrip("\"'\u201d\u2019").endswith((".", ",", ";"))):
            info["h"] = 3
    if "h" not in info:
        if "blockquote" in tags[1:] or tag == "blockquote":
            info["q"] = 1
        elif "li" not in tags and any(book.node_decl(x).get("indent") for x in chain[:3]
                                      if _local(x.tag) not in ("ul", "ol")):
            info["q"] = 1
    if "li" in tags:
        li = chain[tags.index("li")]
        lst = parent.get(li)
        depth = sum(1 for t in tags if t in ("ul", "ol"))
        marker = "\u2022"
        if lst is not None and _local(lst.tag) == "ol":
            items = [c for c in lst if _local(c.tag) == "li"]
            try:
                start = int(lst.get("start", "1"))
            except ValueError:
                start = 1
            marker = "%d." % (start + items.index(li)) if li in items else "\u2022"
        info["li"] = (max(1, depth), marker, li)
    if "td" in tags or "th" in tags:
        cell = chain[tags.index("td") if "td" in tags else tags.index("th")]
        row = parent.get(cell)
        table = row
        while table is not None and _local(table.tag) != "table":
            table = parent.get(table)
        rows = [r for r in table.iter() if _local(r.tag) == "tr"] if table is not None else []
        cells = [c for c in row if _local(c.tag) in ("td", "th")] if row is not None else []
        info["td"] = (rows.index(row) if row in rows else 0, cells.index(cell) if cell in cells else 0)
    return info


def runs_of(masks, text, start, end):
    """[(byte_a, byte_b, mask)] for text[start:end], byte offsets in that slice."""
    runs = []
    pos_b = 0
    cur, a = 0, 0
    for k in range(start, end):
        m = masks[k] if k < len(masks) else 0
        if text[k] == " " and cur:
            m = cur if (k + 1 < end and (masks[k + 1] if k + 1 < len(masks) else 0) == cur) else 0
        if m != cur:
            if cur:
                runs.append((a, pos_b, cur))
            cur, a = m, pos_b
        pos_b += len(text[k].encode("utf-8"))
    if cur:
        runs.append((a, pos_b, cur))
    return runs


def flags_str(mask):
    return "".join(ch for bit, ch in FLAG_CHARS if mask & bit)


def format_runs(runs):
    return ",".join("%d-%d:%s" % (a, b, flags_str(m)) for a, b, m in runs if b > a and m)


def format_block(block, first_of_item):
    parts = []
    if block.get("h"):
        parts.append("h=%d" % block["h"])
    if block.get("q"):
        parts.append("q")
    if block.get("li"):
        depth, marker, _ = block["li"]
        parts.append("li=%d:%s" % (min(depth, 3), marker if first_of_item else ""))
    if block.get("td"):
        parts.append("td=%d:%d" % block["td"])
    return ";".join(parts)


def note_field(text):
    return " ".join(text.replace("\t", " ").split())


def paragraph_rows(text, info, sentences, kept, lists_seen, is_caption=None, start=0):
    """Rich rows for the packed sentences of one scanned paragraph.

    sentences: the paragraph's sentence strings in order (each a substring of
    text); kept: the ones written as their own line (a duplicate line keeps
    its first occurrence's row). lists_seen: a set shared across a chapter so
    only an item's first line carries its bullet. Returns
    [{"line", "block", "runs", "notes": [(byte, label, text)]}]."""
    if not info:
        return []
    block = dict(info["block"])
    if block.get("h") == 3 and is_caption is not None and is_caption(text):
        block.pop("h")   # a bold "Figure 2.I" label is a caption, not a heading
    notes = sorted(info["notes"])
    first_item = False
    if block.get("li"):
        key = id(block["li"][2])
        first_item = key not in lists_seen
        lists_seen.add(key)
    spans, pos = [], start
    for sentence in sentences:
        a = text.find(sentence, pos)
        spans.append(None if a < 0 else (a, a + len(sentence)))
        if a >= 0:
            pos = a + len(sentence)
    out = []
    found = [i for i, s in enumerate(spans) if s]
    for idx, (sentence, span) in enumerate(zip(sentences, spans)):
        if span is None or sentence not in kept:
            continue
        a, b = span
        nxt = next((s for s in spans[idx + 1:] if s), None)
        limit = nxt[0] if nxt else len(text) + 1
        first = found and idx == found[0]
        sn = [(len(text[a:min(max(q, a), b)].encode("utf-8")), lab, body) for q, lab, body in notes
              if a <= q < limit or (first and q < a)]
        runs = format_runs(runs_of(info["masks"], text, a, b))
        blk = format_block(block, first_item and first)
        if runs or blk or sn:
            out.append({"line": sentence, "block": blk, "runs": runs, "notes": sn})
    return out


def chapter_rows(scanned, lines_by_para, is_caption=None):
    """Rows for a chapter packed by another extractor (host/readalong_pack.py).

    scanned: the rich-scanned paragraphs of the chapter's spine file, in
    order; lines_by_para: the packed paragraphs as lists of sentence lines.
    Each packed paragraph is matched to the next scanned paragraph that holds
    its first sentence; lines that match nothing stay plain."""
    rows, lists_seen, seen = [], set(), set()
    j, used = 0, 0   # next scanned paragraph; chars of scanned[j - 1] already matched
    for para in lines_by_para:
        if not para:
            continue
        # A paragraph the packer split where the scan did not (a CSS block
        # label inside a heading: "Chapter 1" / "The Light on the Point")
        # continues in the scanned paragraph matched last.
        if j > 0 and scanned[j - 1]["text"].find(para[0], used) >= 0:
            p = scanned[j - 1]
            off = p["text"].find(para[0], used)
        else:
            k = j
            while k < len(scanned) and k < j + 8 and para[0] not in scanned[k]["text"]:
                k += 1
            if k >= len(scanned) or k >= j + 8:
                continue
            p, j, off = scanned[k], k + 1, 0
        kept = {s for s in para if s not in seen}
        seen.update(kept)
        rows.extend(paragraph_rows(p["text"], p.get("rich"), para, kept, lists_seen, is_caption, off))
        used = off
        for s in para:
            a = p["text"].find(s, used)
            if a >= 0:
                used = a + len(s)
    return rows


# ---- Tables too wide for the text column -----------------------------------
#
# The reader lays a table's cells side by side when every column's longest
# word fits (ui/ra_rich.c, ra_rich_layout: 208 px of label space, 12 px of
# padding and rule per cell). A table that cannot fit that way is drawn
# stacked, one cell under the other; for those the packers also add the
# whole table as a figure (a "[Figure N] Table" row that opens the zoomable
# viewer), rendered here with the book font. The estimate uses the body
# font's widest cell (Vibes Mono 14 px: 9.1 px; Inter 16 px letters are
# narrower) so a table the reader can place is not also a picture.

TABLE_TEXT_W = 208          # RA_UI_TEXT_COL_W
TABLE_CELL_OVER = 12        # RICH_CELL_OVER (ui/ra_ui.c)
TABLE_MAX_COLS = 8          # RA_RICH_MAX_COLS
TABLE_CHAR_PX = 9.1
TABLE_WRAP_CHARS = 28
_FONT_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "fonts", "vibes-mono")


def table_grid(table):
    """[[cell text]], header flags per row, for a <table> element (nested
    tables belong to their own cell's text)."""
    rows, header = [], []

    def own_rows(el):
        for c in el:
            t = _local(c.tag)
            if t == "tr":
                yield c, _local(el.tag) == "thead"
            elif t in ("thead", "tbody", "tfoot"):
                yield from own_rows(c)

    for tr, in_head in own_rows(table):
        cells = []
        is_head = in_head
        for c in tr:
            if _local(c.tag) not in ("td", "th"):
                continue
            is_head = is_head or _local(c.tag) == "th"
            text = " ".join("".join(_text_without_refs(c)).split())
            cells.append(text)
        if cells:
            rows.append(cells)
            header.append(is_head)
    return rows, header


def _text_without_refs(node):
    if node.text:
        yield node.text
    for c in node:
        if not is_note_ref(c):
            yield from _text_without_refs(c)
        if c.tail:
            yield c.tail


def table_too_wide(grid, char_px=TABLE_CHAR_PX, text_w=TABLE_TEXT_W, over=TABLE_CELL_OVER):
    """True when the reader cannot put the cells side by side."""
    ncols = max((len(r) for r in grid), default=0)
    if ncols < 2:
        return False
    if ncols > TABLE_MAX_COLS:
        return True
    need = 0.0
    for c in range(ncols):
        longest = max((len(w) for r in grid if c < len(r) for w in r[c].split()), default=1)
        need += longest * char_px
    return need > text_w - ncols * over


def render_table_png(grid, header=None, size=14):
    """PNG bytes of the table: ruled cells, header rows bold, ink on white.
    Raises ImportError without Pillow."""
    import io
    import textwrap
    from PIL import Image, ImageDraw, ImageFont

    def font(bold):
        name = "VibesMono-Bold.ttf" if bold else "VibesMono-Regular.ttf"
        try:
            return ImageFont.truetype(os.path.join(_FONT_DIR, name), size)
        except OSError:
            return ImageFont.load_default()

    header = header or [False] * len(grid)
    reg, bold = font(False), font(True)
    ncols = max(len(r) for r in grid)
    lines = [[textwrap.wrap(c, TABLE_WRAP_CHARS) or [""] for c in r] + [[""]] * (ncols - len(r)) for r in grid]
    pad, lh = 5, size + 5
    colw = [0] * ncols
    for r, h in zip(lines, header):
        f = bold if h else reg
        for c, cell in enumerate(r):
            for ln in cell:
                colw[c] = max(colw[c], int(f.getlength(ln)) + 1)
    roww = [max(len(cell) for cell in r) * lh for r in lines]
    W = sum(colw) + 2 * pad * ncols + 1
    H = sum(roww) + 2 * pad * len(lines) + 1
    img = Image.new("L", (W, H), 255)
    d = ImageDraw.Draw(img)
    y = 0
    for r, h, rh in zip(lines, header, roww):
        x = 0
        for c, cell in enumerate(r):
            d.rectangle([x, y, x + colw[c] + 2 * pad, y + rh + 2 * pad], outline=96)
            for k, ln in enumerate(cell):
                d.text((x + pad, y + pad + k * lh), ln, fill=0, font=bold if h else reg)
            x += colw[c] + 2 * pad
        y += rh + 2 * pad
    out = io.BytesIO()
    img.save(out, "PNG")
    return out.getvalue()


def table_caption(table):
    """The table's <caption> text, else 'Table'."""
    cap = next((c for c in table if _local(c.tag) == "caption"), None)
    text = " ".join("".join(cap.itertext()).split()) if cap is not None else ""
    return text or "Table"


def wide_tables(root):
    """[(table element, png bytes, caption)] for the too-wide tables under
    root, in document order (outermost only). Empty without Pillow."""
    out = []
    for t in root.iter():
        if _local(t.tag) != "table":
            continue
        grid, header = table_grid(t)
        if not grid or not table_too_wide(grid):
            continue
        try:
            png = render_table_png(grid, header)
        except ImportError:
            return []
        out.append((t, png, table_caption(t)))
    return out


def write_chapter(pkg_dir, cid, text_rel, rows, make_text_id, mc):
    """Write chapters/<cid>.rich (+ .notes) and set the manifest keys.
    Returns (rich rows, notes) written."""
    import os
    if not rows:
        return 0, 0
    rrows, nrows = [], []
    for r in rows:
        refs = []
        for byte, label, body in r["notes"]:
            k = len(nrows) + 1
            nrows.append("%d\t%s\t%s\n" % (k, note_field(label) or str(k), note_field(body)))
            refs.append("%d:%d" % (byte, k))
        rrows.append("%s\t%s\t%s\t%s\n" % (make_text_id(cid, r["line"]), r["block"], r["runs"], ",".join(refs)))
    base = text_rel.rsplit(".", 1)[0]
    with open(os.path.join(pkg_dir, *(base + ".rich").split("/")), "w", encoding="utf-8", newline="\n") as f:
        f.write("".join(rrows))
    mc["rich"] = base + ".rich"
    mc["rich_count"] = len(rrows)
    if nrows:
        with open(os.path.join(pkg_dir, *(base + ".notes").split("/")), "w", encoding="utf-8", newline="\n") as f:
            f.write("".join(nrows))
        mc["notes"] = base + ".notes"
        mc["note_count"] = len(nrows)
    return len(rrows), len(nrows)
