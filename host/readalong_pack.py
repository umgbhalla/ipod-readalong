#!/usr/bin/env python3
"""readalong_pack.py - Mac-side aligner, packer, validator and inspector for
ReadAlong packages (docs/package-format.md, core/readalong.h).

Python 3 standard library only.

Subcommands
-----------
align     Align a transcript (whisper / storyteller / srt / words) to an EPUB
          and write ALIGNMENT.json. Never invents a timing: unmatched EPUB
          sentences are listed in ``unmatched_epub``; unmatched transcript
          windows become ``narration_unmatched`` spans.
pack      Build a package from ALIGNMENT.json or EPUB 3 Media Overlays
          (``--smil`` / ``--epub-overlays``).
validate  Enforce every rule in docs/package-format.md.
inspect   Human-readable summary of a (valid) package.

Text model (shared by align and pack)
-------------------------------------
* XHTML spine documents are read in OPF spine order (``linear="no"`` skipped).
  Scripts, styles, SVG/math, ruby annotations and headings are stripped from
  the narratable body; headings and ``<title>`` are used for chapter titles.
  With ``--heading-lines`` (pack and align; use it for both) headings are
  narratable lines of their own as well, as narrators read them and as
  leaf-duet's extraction (tools/duet_pack.py) keeps them, so the F5 rich
  sidecar can mark them h=1..3. It is opt-in because it changes the text
  lines, text IDs and alignment of every book packed without it.
* Remaining block elements (p, div, li, blockquote, td, ...) are paragraphs.
  Whitespace is collapsed, soft hyphens removed, HTML entities decoded.
* ``split_sentences`` splits each paragraph after ``.``/``!``/``?``/``...``/
  U+2026 (plus trailing closing quotes/brackets) when the next non-space
  character is uppercase, a digit, or an opening quote/bracket. A single
  period does not split after a known abbreviation (Mr., Mrs., Dr., St., ...),
  a single capital initial (J.) or dotted initials/acronyms (U.S., e.g.).
  A paragraph end is always a boundary.
* Sentence lines are normalized exactly as docs/package-format.md specifies
  (trim ASCII whitespace, collapse ASCII whitespace runs to one space,
  lowercase ASCII A-Z only) and hashed with FNV-1a-32 into
  ``text_id = <chapter_id>-<8 hex>``. Chapter ids are ``ch01``, ``ch02``, ...
  assigned by spine position among narratable chapters, so align and pack
  derive identical ids.

Transcript formats (--format; auto-detected when omitted)
--------------------------------------------------------
words (our simple format)
    ``{"words": [{"text"|"word": str, "start_ms": int, "end_ms": int}]}`` or
    a bare list of such word objects. ``startMs``/``endMs`` are also accepted.
    If no ``*_ms`` keys exist, numeric ``start``/``end`` are read as seconds.
    Words are chunked into sentence-like windows at sentence-final punctuation
    (abbreviation-aware), at pauses >= 800 ms, and at hard caps of 60 words or
    20 s.
storyteller (Storyteller / ghost-story style)
    Object with a ``sentences``, ``timeline``, ``transcript`` or ``segments``
    list, or a bare list of sentence objects; or an object with ``words``.
    A sentence object has ``text``/``sentence`` and ``start_ms``/``end_ms``
    (also ``startMs``/``endMs``, ``startTimeMs``/``endTimeMs``; ``offsets``
    {"from","to"} is milliseconds), or writes ``startTime``/``endTime``,
    ``start_time``/``end_time`` or ``start``/``end`` in SECONDS. Nested
    ``words``/``timeline`` word entries (``type: "word"``) are accepted and
    use the same key rules. The fixture's storyteller_sample.json
    (``transcript`` string + ``timeline`` of typed sentences/words in seconds)
    is supported directly.
whisper (whisper.cpp ``--output-json-full`` and OpenAI-whisper style)
    whisper.cpp: ``{"transcription": [{"offsets": {"from": ms, "to": ms},
    "timestamps": {"from": "hh:mm:ss,mmm", "to": ...}, "text": ..., "tokens":
    [{"text": ..., "offsets": {"from": ms, "to": ms}}]}]}``. ``offsets`` are
    milliseconds (whisper.cpp multiplies 10 ms ticks by 10); ``timestamps``
    strings are parsed as a fallback. Special tokens (``[_BEG_]``, ``<|...|>``)
    are dropped; sub-word tokens are merged into words (a token starting with
    whitespace begins a new word). Also accepts ``{"segments": [...]}`` or a
    bare list of OpenAI-style segments using ``start``/``end`` in seconds and
    optional ``words`` (``word``, ``start``, ``end`` seconds), or a top-level
    ``words`` list.
srt (SubRip)
    Cues separated by blank lines, ``HH:MM:SS,mmm --> HH:MM:SS,mmm``. Each cue
    is a transcript sentence window; word spans are interpolated within the
    cue by character length (cues carry no word timing).

Alignment algorithm
-------------------
1. Every transcript window and every EPUB sentence is tokenized to lowercase
   Unicode alphanumeric runs (``norm_words``; punctuation dropped,
   "don't" -> ["don", "t"]).
2. Pass 1: candidate (sentence, window) pairs come from the 10 most
   informative shared words (posting list length <= 25 in the transcript,
   IDF weighted). Each candidate is scored with
   ``difflib.SequenceMatcher(None, a, b, autojunk=False).ratio()``. A pair is
   accepted when ratio >= 0.55, at least half of the shorter side's tokens
   are matched, and at least one matched token is a content word (not a
   stopword) unless ratio >= 0.85. A Fenwick-tree longest-path DP picks the
   maximum-total-ratio set of pairs that is strictly increasing in both
   sentence and window order (so one sentence <-> one window).
3. Pass 2 fills gaps between matched anchors (and before the first / after
   the last anchor) by running the same DP with all pairs in the gap when
   len(sentences)*len(windows) <= 4000, else with a band of +/-12 windows
   around the diagonal (a single-sentence gap is compared with all windows).
4. Pass 3 absorbs an adjacent unused window into a matched sentence when
   concatenating windows raises the ratio by >= 0.05 (to at least 0.65),
   which recovers sentences that an ASR split across two segments.
5. Unmatched transcript windows are attributed to the preceding chapter with
   matches (windows before the first match go to the first matched chapter),
   merged when separated by <= 250 ms, and written as ``narration_unmatched``.
   Unmatched EPUB sentences are written as ``unmatched_epub``. Chapters with
   no matched sentences are kept with empty ``cues``.
6. If fewer than --min-match-ratio (default 15%) of EPUB sentences match, the
   transcript is treated as a wrong edition / wrong transcript and align
   fails without writing output.

ALIGNMENT.json schema (version 1)
---------------------------------
``{"version": 1, "chapters": [{"source": <spine zip path>, "title": str,
"cues": [{"text_id": str, "start_ms": int, "end_ms": int}],
"narration_unmatched": [{"start_ms": int, "end_ms": int}],
"unmatched_epub": [str, ...]}]}``  (chapters in EPUB spine order).

SMIL (EPUB 3 Media Overlays) mode
---------------------------------
Spine itemrefs -> manifest item ``media-overlay`` id -> ``application/smil+xml``
item. Each ``<par>`` needs ``<text src="doc.xhtml#id"/>`` and
``<audio src="..." clipBegin="..." clipEnd="..."/>``. Times accept
``hh:mm:ss.mmm``, ``mm:ss.mmm`` or plain seconds (``s.mmm``); clipBegin
defaults to 0, clipEnd is required. The referenced element's text must
resolve (exact, case/punctuation-insensitive, or fuzzy ratio >= 0.85) to
exactly one EPUB sentence; paragraphs holding several sentences are rejected
rather than splitting clip time by guesswork. Clips must be in increasing,
non-overlapping time order. All ``<audio>`` elements in the book must resolve
to one audio file; clip times are used as absolute times in ``--audio``
(a warning is printed if the basenames differ). Multiple audio files are
rejected with a clear message.
"""

from __future__ import annotations

import argparse
import difflib
import hashlib
import html
import json
import math
import os
import posixpath
import re
import shutil
import struct
import subprocess
import sys
import unicodedata
import urllib.parse
import zipfile
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from decimal import Decimal, InvalidOperation, ROUND_HALF_UP
from html.parser import HTMLParser
from xml.etree import ElementTree as ET

PACKAGE_FORMAT = "ipod-readalong"
PACKAGE_VERSION = 1
ALIGNMENT_VERSION = 1
ALIGNMENT_SOURCES = ("media-overlay", "storyteller", "whisper", "manual")

# Engine limits (core/readalong.h) - reported as warnings by pack, not format rules.
RA_MAX_SENTENCES = 768
RA_MAX_CUES = 1536

# Alignment tuning (documented in module docstring).
MATCH_THRESHOLD = 0.55
RARE_DF = 25
GLOBAL_TOP_CANDIDATES = 10
GAP_FULL_DP_LIMIT = 4000
GAP_BAND = 12
ABSORB_MIN_GAIN = 0.05
ABSORB_MIN_RATIO = 0.65
MERGE_UNMATCHED_GAP_MS = 250
PAUSE_SPLIT_MS = 800
MAX_WINDOW_WORDS = 60
MAX_WINDOW_MS = 20000
DEFAULT_MIN_MATCH_RATIO = 0.15
SMIL_FUZZY_THRESHOLD = 0.85

HEX64_RE = re.compile(r"^[0-9a-f]{64}$")


class PackError(Exception):
    """User-facing error; main() prints it to stderr and exits non-zero."""


# ---------------------------------------------------------------------------
# Text normalization, hashing, IDs
# ---------------------------------------------------------------------------

_ASCII_WS = " \t\n\v\f\r"
_ASCII_WS_RE = re.compile(r"[ \t\n\v\f\r]+")
_ASCII_LOWER_TABLE = str.maketrans(
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ", "abcdefghijklmnopqrstuvwxyz"
)
_WORD_RE = re.compile(r"[^\W_]+", re.UNICODE)


def normalize_text(text: str) -> str:
    """docs/package-format.md normalize: trim/collapse ASCII whitespace (to one
    space) and lowercase ASCII A-Z only. All other bytes are kept as-is."""
    return _ASCII_WS_RE.sub(" ", text.strip(_ASCII_WS)).translate(_ASCII_LOWER_TABLE)


def fnv1a32(data: bytes) -> int:
    h = 0x811C9DC5
    for byte in data:
        h ^= byte
        h = (h * 0x01000193) & 0xFFFFFFFF
    return h


def fnv1a32_hex(text: str) -> str:
    return "%08x" % fnv1a32(normalize_text(text).encode("utf-8"))


def make_text_id(chapter_id: str, line: str) -> str:
    return "%s-%s" % (chapter_id, fnv1a32_hex(line))


def chapter_id_for(order: int) -> str:
    """Chapter id from 1-based spine order: ch01, ch02, ..., ch100."""
    return "ch%02d" % order


def clean_text(text: str) -> str:
    """Collapse all Unicode whitespace runs to one ASCII space and strip;
    remove soft hyphens and BOMs."""
    text = text.replace("\u00ad", "").replace("\ufeff", "")
    return re.sub(r"\s+", " ", text).strip()


def norm_words(text: str) -> list:
    """Matching tokens: lowercase/casefolded Unicode alphanumeric runs."""
    return _WORD_RE.findall(text.casefold())


def slugify_book_id(raw: str) -> str:
    """Sanitize --book-id into a lowercase ASCII slug (<= 63 chars)."""
    s = unicodedata.normalize("NFKD", raw or "").encode("ascii", "ignore").decode("ascii")
    s = s.lower()
    s = re.sub(r"[^a-z0-9]+", "-", s).strip("-")
    s = re.sub(r"-{2,}", "-", s)
    s = s[:63].strip("-")
    if not s:
        raise PackError(
            "--book-id %r sanitizes to an empty slug; supply letters or digits" % (raw,)
        )
    return s


# ---------------------------------------------------------------------------
# Sentence splitting
# ---------------------------------------------------------------------------

_ABBREVIATIONS = frozenset(
    """
    mr mrs ms dr prof sr jr st vs mt ft capt col gen lt sgt maj hon rev
    fig figs vol vol vol chap ch ed eds approx dept univ inc ltd corp co
    jan feb mar apr jun jul aug sep sept oct nov dec
    mon tue tues wed thu thur thurs fri sat sun
    """.split()
)
# Dotted initials/acronyms like "U.S", "e.g", "i.e", "a.m" (without final period).
_DOTTED_INITIALS_RE = re.compile(r"^(?:[A-Za-z]\.)+[A-Za-z]$")
# Terminal punctuation run, optional closing quotes/brackets, followed by space.
_TERM_RE = re.compile(r"(?:[.!?]|…)+[\"'”’»)\]]*(?=\s)")
_SENTENCE_STARTERS = "\"'“”‘’«([{¡¿"


def _is_abbreviation_token(before: str, term: str) -> bool:
    """True if ``before`` + ``term`` should not end a sentence."""
    if set(term) != {"."}:
        return False
    if len(term) >= 3:  # ellipsis -> boundary candidate
        return False
    w = before.strip()
    if not w:
        return False
    if w.lower() in _ABBREVIATIONS:
        return True
    if len(w) == 1 and w.isupper():  # single capital initial: J.
        return True
    if _DOTTED_INITIALS_RE.match(w):  # U.S., e.g, i.e, a.m.
        return True
    return False


def split_sentences(text: str) -> list:
    """Split a paragraph of cleaned text into sentences.

    Rules (see module docstring): a run of . ! ? or U+2026, plus any trailing
    closing quotes/brackets, ends a sentence when followed by whitespace and
    then an uppercase letter, a digit or an opening quote/bracket. A single
    period is not a boundary after an abbreviation, a single capital initial,
    or dotted initials/acronyms. The closing punctuation/quotes stay with the
    sentence that ends. The final tail of the paragraph is always a sentence.
    """
    text = clean_text(text)
    if not text:
        return []
    sentences = []
    seg_start = 0
    for m in _TERM_RE.finditer(text):
        if m.start() < seg_start:
            continue
        matched = m.group(0)
        term = matched.rstrip("\"'”’»)]")
        k = m.start() - 1
        while k >= seg_start and not text[k].isspace():
            k -= 1
        before = text[k + 1 : m.start()]
        if _is_abbreviation_token(before, term):
            continue
        j = m.end()
        while j < len(text) and text[j].isspace():
            j += 1
        if j >= len(text):
            break
        nxt = text[j]
        if not (nxt.isupper() or nxt.isdigit() or nxt in _SENTENCE_STARTERS):
            continue
        sent = text[seg_start : m.end()].strip()
        if sent:
            sentences.append(sent)
        seg_start = j
    tail = text[seg_start:].strip()
    if tail:
        sentences.append(tail)
    return sentences


def _word_ends_sentence(word_text: str) -> bool:
    """Sentence-final punctuation at the end of a transcript word (for words-only
    chunking). Abbreviations/initials do not count."""
    t = word_text.strip().rstrip("\"'”’»)]}")
    if not t:
        return False
    if t[-1] in "!?…":
        return True
    if not t.endswith("."):
        return False
    if t.endswith(".."):
        return True
    core = t[:-1]
    if not core:
        return False
    if core.lower() in _ABBREVIATIONS:
        return False
    if len(core) == 1 and core.isupper():
        return False
    if _DOTTED_INITIALS_RE.match(core):
        return False
    return True


# ---------------------------------------------------------------------------
# XHTML extraction
# ---------------------------------------------------------------------------

HEADING_TAGS = frozenset({"h1", "h2", "h3", "h4", "h5", "h6"})
BLOCK_TAGS = frozenset(
    """
    address article aside blockquote body caption dd details div dl dt
    figcaption figure footer form h1 h2 h3 h4 h5 h6 header hr li main nav ol p
    pre section summary table tbody td tfoot th thead tr ul
    """.split()
)
SKIP_TAGS = frozenset(
    {"script", "style", "head", "svg", "math", "rt", "rp", "audio", "video", "noscript", "template"}
)
VOID_TAGS = frozenset(
    {"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "param", "source", "track", "wbr"}
)


@dataclass
class ExtractedDoc:
    title_tag: str
    heading: str
    paragraphs: list            # list[list[str]] sentences per paragraph
    id_texts: dict = field(default_factory=dict)  # element id -> cleaned text
    # F2: images in reading order. Each: {"para": insert before this paragraph
    # index, "src": raw src attribute, "alt": alt text, "caption": figcaption /
    # caption-class / "Figure N ..." block that follows, or ""}. Filled in by
    # read_epub with "path" (the resolved zip member).
    figures: list = field(default_factory=list)

    @property
    def sentences(self) -> list:
        return [s for para in self.paragraphs for s in para]


class _XhtmlExtractor(HTMLParser):
    """Collects paragraph text, <title>, first heading and id -> text map.

    Headings are used for titles; with heading_lines they are also
    narratable paragraphs of their own.
    Elements with an ``id`` record the text of their subtree (used by SMIL).
    """

    def __init__(self, heading_lines=False, block_classes=frozenset()):
        super().__init__(convert_charrefs=True)
        self.heading_lines = heading_lines
        # classes the book's CSS displays as blocks (css_block_classes): a
        # <small class="chapter-label"> inside an <h1> is a line of its own
        self.block_classes = block_classes
        self.title_parts = []
        self.in_title = False
        self.heading_parts = []
        self.heading_depth = 0
        self.heading_done = ""
        self.blocks = []
        self.buf = []
        self.skip_depth = 0
        self.stack = []  # [tag, id_or_None, parts_or_None]
        self.id_order = []
        self.id_records = {}
        self.figures = []         # {"block", "src", "alt", "in_figure"}
        self.block_caption = []   # parallel to blocks: flushed inside a caption element
        self.block_cont = []      # parallel to blocks: text after an image inside the same block
        self.img_split = False    # an image just split a text block
        self.ref_stack = []       # open footnote references: [tag, nested same tags]

    def _in_caption(self) -> bool:
        return any(len(rec) > 3 and rec[3] for rec in self.stack)

    def _flush_block(self):
        if self.buf:
            s = clean_text("".join(self.buf))
            self.buf = []
            if s:
                self.blocks.append(s)
                self.block_caption.append(self._in_caption())
                self.block_cont.append(self.img_split)
        self.img_split = False

    def _image(self, attr):
        """Record an <img> in the body (not inside a heading, title or skipped
        subtree such as <svg>): it ends the current text block."""
        if self.skip_depth > 0 or self.in_title or self.heading_depth > 0:
            return
        src = (attr.get("src") or "").strip()
        if not src or src.startswith("data:"):
            return
        # text before it in the same block: the image sits inside a sentence
        in_text = bool(clean_text("".join(self.buf)))
        self._flush_block()
        self._pad_ids()
        self.figures.append({
            "block": len(self.blocks),
            "src": src,
            "alt": clean_text(attr.get("alt") or ""),
            "in_figure": any(rec[0] == "figure" for rec in self.stack),
            "in_text": in_text,
        })
        self.img_split = in_text

    def _heading_break(self):
        """A line break inside a heading (a <br>, or a CSS block child such as
        the chapter label): the title text gets a space there."""
        if self.heading_depth > 0 and self.heading_parts and not self.heading_parts[-1][-1:].isspace():
            self.heading_parts.append(" ")

    def _pad_ids(self):
        for rec in self.stack:
            parts = rec[2]
            if parts is not None:
                if parts and not parts[-1][-1:].isspace():
                    parts.append(" ")

    def handle_starttag(self, tag, attrs):
        tag = tag.lower()
        attr = {}
        for k, v in attrs:
            attr[k.lower()] = v or ""
        if tag == "title":
            self.in_title = True
            return
        if tag in SKIP_TAGS:
            if tag in BLOCK_TAGS:
                self._flush_block()
                self._pad_ids()
            self.skip_depth += 1
            return
        if self.skip_depth > 0:
            if self.ref_stack and tag == self.ref_stack[-1][0]:
                self.ref_stack[-1][1] += 1
            return
        if attr.get("class") == "en-ref" or attr.get("href", "").startswith("#fn"):
            # A footnote reference (leaf-duet's rule, tools/epub_images.py):
            # its label is not part of the sentence; F5 draws it as a marker.
            self.skip_depth += 1
            self.ref_stack.append([tag, 0])
            return
        if tag == "br":
            self.buf.append(" ")
            self._pad_ids()
            self._heading_break()
            return
        css_block = tag not in BLOCK_TAGS and bool(self.block_classes) and any(
            c in self.block_classes for c in (attr.get("class") or "").split())
        if tag in BLOCK_TAGS or css_block:
            self._flush_block()
            self._pad_ids()
            self._heading_break()
        if tag in HEADING_TAGS:
            self.heading_depth += 1
        if tag == "img":
            self._image(attr)
        cls = " " + (attr.get("class") or "").lower() + " "
        rec = [tag, None, None, tag in ("figcaption", "caption") or "caption" in cls, css_block]
        eid = attr.get("id", "").strip()
        if eid and eid not in self.id_records:
            parts = []
            rec[1] = eid
            rec[2] = parts
            self.id_records[eid] = parts
            self.id_order.append(eid)
        if tag in VOID_TAGS:
            return
        if tag == "hr":
            self._flush_block()
            return
        self.stack.append(rec)

    def handle_startendtag(self, tag, attrs):
        tag = tag.lower()
        if tag == "br":
            if self.skip_depth == 0 and not self.in_title:
                self.buf.append(" ")
                self._pad_ids()
                self._heading_break()
            return
        if tag in BLOCK_TAGS and self.skip_depth == 0 and not self.in_title:
            self._flush_block()
            self._pad_ids()
            return
        if tag == "img":
            if not self.in_title:
                self._image(dict((k.lower(), v or "") for k, v in attrs))
            return
        if tag in ("input", "meta", "link", "hr", "col", "area", "base", "embed", "param", "source", "track", "wbr"):
            return
        # Non-void self-closing element with an id: record its inner text (none).
        if self.skip_depth == 0 and not self.in_title:
            eid = dict((k.lower(), v or "") for k, v in attrs).get("id", "").strip()
            if eid and eid not in self.id_records:
                self.id_records[eid] = []
                self.id_order.append(eid)

    def handle_data(self, data):
        if self.in_title:
            self.title_parts.append(data)
            return
        if self.skip_depth > 0:
            return
        if self.heading_depth > 0:
            if not self.heading_done:
                self.heading_parts.append(data)
            if self.heading_lines:
                self.buf.append(data)
        else:
            self.buf.append(data)
        for rec in self.stack:
            parts = rec[2]
            if parts is not None:
                parts.append(data)

    def handle_endtag(self, tag):
        tag = tag.lower()
        if self.ref_stack and tag == self.ref_stack[-1][0]:
            if self.ref_stack[-1][1]:
                self.ref_stack[-1][1] -= 1
            else:
                self.ref_stack.pop()
                self.skip_depth = max(0, self.skip_depth - 1)
            return
        if tag == "title":
            self.in_title = False
            return
        if tag in SKIP_TAGS:
            self.skip_depth = max(0, self.skip_depth - 1)
            if tag in BLOCK_TAGS:
                self._flush_block()
                self._pad_ids()
            return
        if self.skip_depth > 0:
            return
        if tag == "br":
            return
        idx = None
        for k in range(len(self.stack) - 1, -1, -1):
            if self.stack[k][0] == tag:
                idx = k
                break
        css_block = False
        if idx is not None:
            css_block = len(self.stack[idx]) > 4 and self.stack[idx][4]
            del self.stack[idx:]
            self._pad_ids()
        if css_block:
            self._flush_block()
            self._pad_ids()
            self._heading_break()
            return
        if tag in HEADING_TAGS:
            if self.heading_depth > 0:
                self.heading_depth -= 1
                if self.heading_depth == 0 and not self.heading_done:
                    h = clean_text("".join(self.heading_parts))
                    self.heading_parts = []
                    if h:
                        self.heading_done = h
            if self.heading_lines:
                self._flush_block()
                self._pad_ids()
            return
        if tag in BLOCK_TAGS:
            self._flush_block()
            self._pad_ids()

    def finish(self):
        self._flush_block()
        if self.heading_depth > 0 and not self.heading_done:
            h = clean_text("".join(self.heading_parts))
            if h:
                self.heading_done = h


def css_block_classes(css_text: str) -> frozenset:
    """Class names a stylesheet displays as blocks (display: block, list-item,
    flex, grid, table) through a selector whose last part is '.cls' or
    'tag.cls' ('h1 .label' too). Used so an inline element styled as a block
    (a chapter label above a title) breaks the line the way the book shows it."""
    out = set()
    text = re.sub(r"/\*.*?\*/", "", css_text, flags=re.S)
    for m in re.finditer(r"([^{}@;]+)\{([^{}]*)\}", text):
        disp = re.search(r"(?:^|;)\s*display\s*:\s*([a-z-]+)", m.group(2), re.I)
        if not disp or disp.group(1).lower() not in ("block", "list-item", "flex", "grid", "table", "flow-root"):
            continue
        for sel in m.group(1).split(","):
            last = re.split(r"[\s>+~]+", sel.strip())[-1] if sel.strip() else ""
            mm = re.fullmatch(r"[A-Za-z0-9]*\.([A-Za-z0-9_-]+)", last)
            if mm:
                out.add(mm.group(1))
    return frozenset(out)


def extract_xhtml(html_text: str, heading_lines: bool = False, block_classes=frozenset()) -> ExtractedDoc:
    parser = _XhtmlExtractor(heading_lines, block_classes)
    try:
        parser.feed(html_text)
        parser.close()
    except Exception as exc:  # HTMLParser is tolerant; guard anyway
        raise PackError("could not parse XHTML: %s" % exc)
    parser.finish()
    paragraphs = []
    para_of_block = []        # paragraph index a block starts (or would start)
    para_caption = []         # paragraph came from a caption element
    for bi, block in enumerate(parser.blocks):
        para_of_block.append(len(paragraphs))
        pieces = [clean_text(p) for p in split_sentences(block)]
        pieces = [p for p in pieces if p]
        # "Figure 3. How to read ..." splits after "Figure 3."; keep a bare
        # figure label on one line with the caption sentence that follows.
        if len(pieces) > 1 and re.fullmatch(r"(?:Figure|Fig\.?)\s*[0-9]+[A-Za-z]?[.:]?", pieces[0], re.I):
            pieces[0:2] = [pieces[0] + " " + pieces[1]]
        if pieces:
            paragraphs.append(pieces)
            para_caption.append(parser.block_caption[bi] if bi < len(parser.block_caption) else False)
    figures = []
    claimed = set()
    for k, f in enumerate(parser.figures):
        b = f["block"]
        pi = para_of_block[b] if b < len(para_of_block) else len(paragraphs)
        caption = ""
        block = not f.get("in_text")
        # the last of several images before one caption takes it
        nxt_img = parser.figures[k + 1] if k + 1 < len(parser.figures) else None
        shared_gap = nxt_img is not None and nxt_img["block"] == b
        if block and pi < len(paragraphs) and not shared_gap:
            nxt = " ".join(paragraphs[pi])
            if (f["in_figure"] and para_caption[pi]) or para_caption[pi] or _FIG_CAPTION_RE.match(nxt):
                caption = nxt
                claimed.add(pi)
        if block and not caption and 0 < pi <= len(paragraphs) and (pi - 1) not in claimed:
            prv = " ".join(paragraphs[pi - 1])
            if is_figure_label(prv):
                # a "Figure N" label set above the image
                caption = prv
                claimed.add(pi - 1)
        # text after an image inside a sentence continues the same paragraph
        cont = (not block and b < len(parser.block_cont) and parser.block_cont[b]
                and pi < len(paragraphs) and para_of_block[b] == pi)
        figures.append({"para": pi, "src": f["src"], "alt": f["alt"], "caption": caption,
                        "block": block, "cont": cont})
    id_texts = {}
    for eid in parser.id_order:
        id_texts[eid] = clean_text("".join(parser.id_records[eid]))
    return ExtractedDoc(
        title_tag=clean_text("".join(parser.title_parts)),
        heading=parser.heading_done,
        paragraphs=paragraphs,
        id_texts=id_texts,
        figures=figures,
    )


class _NavParser(HTMLParser):
    """Collects (href, text) of every <a href> in a nav document."""

    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.in_a = False
        self.href = ""
        self.parts = []
        self.links = []

    def handle_starttag(self, tag, attrs):
        if tag.lower() == "a":
            d = dict((k.lower(), v or "") for k, v in attrs)
            if d.get("href"):
                self.in_a = True
                self.href = d["href"]
                self.parts = []

    def handle_data(self, data):
        if self.in_a:
            self.parts.append(data)

    def handle_endtag(self, tag):
        if tag.lower() == "a" and self.in_a:
            label = clean_text("".join(self.parts))
            if label:
                self.links.append((self.href, label))
            self.in_a = False


# ---------------------------------------------------------------------------
# EPUB reading
# ---------------------------------------------------------------------------


def _local(tag) -> str:
    if not isinstance(tag, str):
        return ""
    return tag.rsplit("}", 1)[-1] if "}" in tag else tag


def _attr_local(elem, name):
    for k, v in elem.attrib.items():
        if k == name or _local(k) == name:
            return v
    return None


def _is_external(href: str) -> bool:
    return bool(re.match(r"^[A-Za-z][A-Za-z0-9+.-]*:", (href or "").strip()))


def _resolve_ref(base_dir: str, href: str, what: str = "reference") -> str:
    """Resolve an OPF/SMIL/nav href to a normalized zip-relative path."""
    href = html.unescape((href or "").strip())
    if not href:
        raise PackError("empty %s" % what)
    if _is_external(href):
        raise PackError("external %s is not supported: %r" % (what, href))
    href = href.split("#", 1)[0]
    href = urllib.parse.unquote(href.replace("\\", "/"))
    if not href:
        raise PackError("empty %s path" % what)
    if href.startswith("/"):
        p = posixpath.normpath(href.lstrip("/"))
    else:
        p = posixpath.normpath(posixpath.join(base_dir, href))
    if p in ("", ".", "..") or p.startswith("../") or p.startswith("/"):
        raise PackError("unsafe %s path: %r" % (what, href))
    return p


class ZipIndex:
    def __init__(self, path: str):
        self.path = path
        try:
            self._zf = zipfile.ZipFile(path)
        except (zipfile.BadZipFile, OSError) as exc:
            raise PackError("cannot open EPUB %s as a ZIP archive: %s" % (path, exc))
        self.names = set(self._zf.namelist())
        self.lower = {}
        for n in self._zf.namelist():
            self.lower.setdefault(n.lower(), n)

    def close(self):
        try:
            self._zf.close()
        except Exception:
            pass

    def _find(self, path: str):
        if path in self.names:
            return path
        return self.lower.get(path.lower())

    def read(self, path: str, what: str = "file") -> bytes:
        name = self._find(path)
        if name is None:
            raise PackError("EPUB %s: missing %s %r" % (os.path.basename(self.path), what, path))
        try:
            return self._zf.read(name)
        except Exception as exc:
            raise PackError("EPUB %s: cannot read %s %r: %s" % (os.path.basename(self.path), what, path, exc))


@dataclass
class EpubSpineItem:
    source: str
    title: str
    doc: ExtractedDoc
    media_overlay_id: str = None


@dataclass
class EpubBook:
    path: str
    title: str
    author: str
    language: str
    opf_dir: str
    manifest: dict
    spine: list        # all linear XHTML spine docs (EpubSpineItem)
    chapters: list     # narratable spine docs only (EpubSpineItem), spine order


def _parse_toc_labels(zipidx: ZipIndex, manifest: dict, opf_dir: str, spine_toc: str) -> dict:
    """doc path -> chapter label from EPUB3 nav document and/or NCX."""
    labels = {}
    # NCX first (EPUB2), nav overrides (EPUB3).
    ncx_item = None
    if spine_toc and spine_toc in manifest:
        ncx_item = manifest[spine_toc]
    else:
        for item in manifest.values():
            if (item.get("media_type") or "").lower() == "application/x-dtbncx+xml":
                ncx_item = item
                break
    if ncx_item is not None:
        try:
            ncx_path = _resolve_ref(opf_dir, ncx_item["href"], "NCX")
            root = ET.fromstring(zipidx.read(ncx_path, "NCX"))
            ncx_dir = posixpath.dirname(ncx_path)
            for el in root.iter():
                if _local(el.tag) != "navPoint":
                    continue
                label = ""
                src = None
                for child in el:
                    ln = _local(child.tag)
                    if ln == "navLabel":
                        for t in child:
                            if _local(t.tag) == "text":
                                label = clean_text("".join(t.itertext()))
                                break
                    elif ln == "content":
                        src = child.attrib.get("src")
                if label and src:
                    try:
                        doc = _resolve_ref(ncx_dir, src, "NCX content")
                    except PackError:
                        continue
                    labels.setdefault(doc, label)
        except (PackError, ET.ParseError):
            pass
    nav_item = None
    for item in manifest.values():
        props = (item.get("properties") or "").split()
        if "nav" in props:
            nav_item = item
            break
    if nav_item is not None:
        try:
            nav_path = _resolve_ref(opf_dir, nav_item["href"], "nav document")
            nav_text = zipidx.read(nav_path, "nav document").decode("utf-8-sig", errors="replace")
            p = _NavParser()
            p.feed(nav_text)
            p.close()
            nav_dir = posixpath.dirname(nav_path)
            for href, label in p.links:
                if _is_external(href):
                    continue
                try:
                    doc = _resolve_ref(nav_dir, href, "nav link")
                except PackError:
                    continue
                labels[doc] = label
        except PackError:
            pass
    return labels


def _add_wide_tables(doc, raw: bytes, src: str) -> None:
    """F5: a table too wide for the reader's side-by-side cells becomes a
    figure before its first paragraph (tools/epub_rich.wide_tables renders
    it; the cells stay narratable lines). Optional: any failure (no Pillow,
    XHTML that ElementTree cannot read) adds nothing."""
    try:
        tools = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools")
        if tools not in sys.path:
            sys.path.insert(0, tools)
        import xml.etree.ElementTree as _ET
        import epub_rich as _er  # noqa: E402
        root = _ET.fromstring(raw)
        tables = _er.wide_tables(root)
    except Exception:  # noqa: BLE001
        return
    start, added = 0, []
    for k, (table, png, caption) in enumerate(tables):
        grid, _ = _er.table_grid(table)
        first = next((c for r in grid for c in r if c), "")
        first_sents = [clean_text(s) for s in split_sentences(first) if clean_text(s)]
        if not first_sents:
            continue
        pi = next((i for i in range(start, len(doc.paragraphs)) if doc.paragraphs[i][:1] == first_sents[:1]), None)
        if pi is None:
            continue
        start = pi + 1
        added.append({"para": pi, "src": "%s#table-%d" % (src, k + 1), "alt": "", "caption": caption,
                      "block": True, "cont": False, "path": "%s#table-%d" % (src, k + 1), "data": png})
    if added:
        doc.figures = sorted(doc.figures + added, key=lambda f: f["para"])


def read_epub(path: str, heading_lines: bool = False) -> EpubBook:
    """Parse an EPUB: container.xml -> OPF -> spine XHTML docs in reading order.

    Returns narratable chapters (docs with at least one sentence line) with
    titles from <title>, first h1-h6 heading, nav/NCX label, or "Chapter N".
    """
    if not os.path.isfile(path):
        raise PackError("EPUB not found: %s" % path)
    zipidx = ZipIndex(path)
    try:
        container_bytes = zipidx.read("META-INF/container.xml", "container.xml")
        try:
            container = ET.fromstring(container_bytes)
        except ET.ParseError as exc:
            raise PackError("EPUB %s: invalid META-INF/container.xml: %s" % (path, exc))
        rootfiles = [el for el in container.iter() if _local(el.tag) == "rootfile"]
        if not rootfiles:
            raise PackError("EPUB %s: container.xml has no <rootfile>" % path)
        chosen = None
        for rf in rootfiles:
            if (rf.attrib.get("media-type") or "") == "application/oebps-package+xml":
                chosen = rf
                break
        if chosen is None:
            chosen = rootfiles[0]
        opf_path = chosen.attrib.get("full-path")
        if not opf_path:
            raise PackError("EPUB %s: rootfile has no full-path" % path)
        opf_path = posixpath.normpath(opf_path.replace("\\", "/").lstrip("/"))
        if opf_path.startswith("../") or opf_path == "..":
            raise PackError("EPUB %s: unsafe OPF path %r" % (path, opf_path))
        opf_bytes = zipidx.read(opf_path, "OPF package document")
        try:
            opf = ET.fromstring(opf_bytes)
        except ET.ParseError as exc:
            raise PackError("EPUB %s: invalid OPF %s: %s" % (path, opf_path, exc))
        opf_dir = posixpath.dirname(opf_path)

        # metadata
        book_title = ""
        creators = []
        language = ""
        metadata = None
        for child in opf:
            if _local(child.tag) == "metadata":
                metadata = child
                break
        if metadata is not None:
            for el in metadata.iter():
                ln = _local(el.tag)
                text = clean_text("".join(el.itertext()))
                if ln == "title" and text and not book_title:
                    book_title = text
                elif ln == "creator" and text:
                    creators.append(text)
                elif ln == "language" and text and not language:
                    language = text

        # manifest
        manifest = {}
        manifest_el = None
        spine_el = None
        for child in opf:
            ln = _local(child.tag)
            if ln == "manifest":
                manifest_el = child
            elif ln == "spine":
                spine_el = child
        if manifest_el is None:
            raise PackError("EPUB %s: OPF %s has no <manifest>" % (path, opf_path))
        for item in manifest_el:
            if _local(item.tag) != "item":
                continue
            iid = item.attrib.get("id")
            href = item.attrib.get("href")
            if not iid or not href:
                continue
            manifest[iid] = {
                "id": iid,
                "href": href,
                "media_type": (item.attrib.get("media-type") or "").strip(),
                "properties": item.attrib.get("properties") or "",
                "media_overlay": item.attrib.get("media-overlay"),
            }
        if spine_el is None:
            raise PackError("EPUB %s: OPF %s has no <spine>" % (path, opf_path))
        spine_toc = spine_el.attrib.get("toc") or ""
        block_classes = set()
        for it in manifest.values():
            if it["media_type"].lower() == "text/css" or it["href"].lower().endswith(".css"):
                try:
                    css = zipidx.read(_resolve_ref(opf_dir, it["href"], "stylesheet"), "stylesheet")
                    block_classes |= css_block_classes(css.decode("utf-8", "replace"))
                except PackError:
                    pass
        block_classes = frozenset(block_classes)
        toc_labels = _parse_toc_labels(zipidx, manifest, opf_dir, spine_toc)

        # spine
        spine_items = []
        chapters = []
        for ref in spine_el:
            if _local(ref.tag) != "itemref":
                continue
            if (ref.attrib.get("linear") or "").strip().lower() == "no":
                continue
            idref = ref.attrib.get("idref")
            if not idref or idref not in manifest:
                raise PackError("EPUB %s: spine references unknown manifest item %r" % (path, idref))
            item = manifest[idref]
            href = item["href"]
            mtype = item["media_type"].lower()
            ext = posixpath.splitext(href.split("#", 1)[0].split("?", 1)[0])[1].lower()
            if mtype not in ("application/xhtml+xml", "text/html") and ext not in (".xhtml", ".html", ".htm"):
                continue
            src = _resolve_ref(opf_dir, href, "spine document")
            raw = zipidx.read(src, "spine document")
            text = raw.decode("utf-8-sig", errors="replace")
            doc = extract_xhtml(text, heading_lines, block_classes)
            for fig in doc.figures:
                try:
                    fig["path"] = _resolve_ref(posixpath.dirname(src), fig["src"], "image")
                except PackError:
                    fig["path"] = None
            _add_wide_tables(doc, raw, src)
            title = ""
            if doc.title_tag and not (book_title and normalize_text(doc.title_tag) == normalize_text(book_title)):
                title = doc.title_tag
            if not title and doc.heading:
                title = doc.heading
            if not title:
                title = toc_labels.get(src, "")
            sp = EpubSpineItem(
                source=src,
                title=title,
                doc=doc,
                media_overlay_id=item.get("media_overlay") or ref.attrib.get("media-overlay"),
            )
            spine_items.append(sp)
            if doc.sentences:
                chapters.append(sp)
        # Titles with no heading/title/nav fallback: "Chapter N" (narratable order).
        for idx, ch in enumerate(chapters, 1):
            if not ch.title:
                ch.title = "Chapter %d" % idx
        return EpubBook(
            path=path,
            title=book_title,
            author=", ".join(creators),
            language=language,
            opf_dir=opf_dir,
            manifest=manifest,
            spine=spine_items,
            chapters=chapters,
        )
    finally:
        zipidx.close()


# ---------------------------------------------------------------------------
# Transcript loading -> timed words -> sentence-ish windows
# ---------------------------------------------------------------------------


@dataclass
class TimedWord:
    text: str
    start_ms: int
    end_ms: int


@dataclass
class RawEntry:
    text: str
    start_ms: int
    end_ms: int
    words: list = None  # list[TimedWord] or None


@dataclass
class Window:
    text: str
    words: list
    start_ms: int
    end_ms: int
    parts: list = field(default_factory=list, compare=False, repr=False)


def _as_number(v, what: str) -> float:
    if isinstance(v, bool) or not isinstance(v, (int, float)):
        raise PackError("%s: expected a number, got %s" % (what, type(v).__name__))
    f = float(v)
    if not math.isfinite(f):
        raise PackError("%s: non-finite number" % what)
    return f


def _ms_value(v, what: str) -> int:
    """Milliseconds key value (already in ms; integer-looking)."""
    _as_number(v, what)
    return int(Decimal(str(v)).to_integral_value(rounding=ROUND_HALF_UP))


def _sec_value(v, what: str) -> int:
    """Seconds key value -> milliseconds (rounded half up)."""
    _as_number(v, what)
    d = Decimal(str(v)) * 1000
    return int(d.to_integral_value(rounding=ROUND_HALF_UP))


def parse_media_time(value, what: str = "timestamp") -> int:
    """Parse 'hh:mm:ss.mmm' / 'mm:ss.mmm' / 'ss.mmm' (also comma decimals,
    optional 'npt=' prefix) into integer milliseconds. Plain numbers are
    treated as seconds."""
    if isinstance(value, bool):
        raise PackError("%s: invalid timestamp %r" % (what, value))
    if isinstance(value, (int, float)):
        return _sec_value(value, what)
    if not isinstance(value, str):
        raise PackError("%s: invalid timestamp %r" % (what, value))
    t = value.strip()
    if t.startswith("npt="):
        t = t[4:].strip()
    if not t:
        raise PackError("%s: empty timestamp" % what)
    if t.startswith("-"):
        raise PackError("%s: negative timestamp %r" % (what, value))
    try:
        if ":" in t:
            parts = t.split(":")
            if len(parts) not in (2, 3):
                raise ValueError("too many colons")
            if not all(re.fullmatch(r"[0-9]+", p) for p in parts[:-1]):
                raise ValueError("bad hour/minute")
            sec_part = parts[-1].replace(",", ".")
            if not re.fullmatch(r"[0-9]+(?:\.[0-9]+)?", sec_part):
                raise ValueError("bad seconds")
            m = int(parts[-2])
            h = int(parts[-3]) if len(parts) == 3 else 0
            sec = Decimal(sec_part)
            if m >= 60 or sec >= 60:
                raise ValueError("minute/second out of range")
            total_ms = (Decimal(h) * 3600 + Decimal(m) * 60 + sec) * 1000
        else:
            s = t.replace(",", ".")
            if s.endswith("s") and re.fullmatch(r"[0-9]+(?:\.[0-9]+)?s", s):
                s = s[:-1]
            if not re.fullmatch(r"[0-9]+(?:\.[0-9]+)?", s):
                raise ValueError("bad seconds")
            total_ms = Decimal(s) * 1000
    except (InvalidOperation, ValueError) as exc:
        raise PackError("%s: cannot parse timestamp %r (%s)" % (what, value, exc))
    return int(total_ms.to_integral_value(rounding=ROUND_HALF_UP))


def _get_times_ms(obj: dict, ctx: str, allow_offsets: bool = True, allow_timestamps: bool = True):
    """Extract (start_ms, end_ms) from a JSON object, or None if no known keys.

    Key rules (documented in module docstring):
      * *_ms / *Ms keys and whisper.cpp ``offsets`` {"from","to"} -> ms
      * whisper.cpp ``timestamps`` {"from","to"} strings -> parsed media time
      * numeric ``start``/``end``, ``start_time``/``end_time``,
        ``startTime``/``endTime`` -> seconds
    """
    ms_pairs = (
        ("start_ms", "end_ms"),
        ("startMs", "endMs"),
        ("startTimeMs", "endTimeMs"),
        ("start_time_ms", "end_time_ms"),
    )
    for k0, k1 in ms_pairs:
        if k0 in obj or k1 in obj:
            if k0 not in obj or k1 not in obj:
                raise PackError("%s: both %r and %r are required" % (ctx, k0, k1))
            return _ms_value(obj[k0], "%s %s" % (ctx, k0)), _ms_value(obj[k1], "%s %s" % (ctx, k1))
    if allow_offsets and isinstance(obj.get("offsets"), dict):
        off = obj["offsets"]
        if "from" in off or "to" in off:
            if "from" not in off or "to" not in off:
                raise PackError("%s: offsets needs both 'from' and 'to'" % ctx)
            return _ms_value(off["from"], "%s offsets.from" % ctx), _ms_value(off["to"], "%s offsets.to" % ctx)
    if allow_timestamps and isinstance(obj.get("timestamps"), dict):
        ts = obj["timestamps"]
        if "from" in ts or "to" in ts:
            if "from" not in ts or "to" not in ts:
                raise PackError("%s: timestamps needs both 'from' and 'to'" % ctx)
            return (
                parse_media_time(ts["from"], "%s timestamps.from" % ctx),
                parse_media_time(ts["to"], "%s timestamps.to" % ctx),
            )
    for k0, k1 in (("start", "end"), ("start_time", "end_time"), ("startTime", "endTime")):
        if k0 in obj or k1 in obj:
            if k0 not in obj or k1 not in obj:
                raise PackError("%s: both %r and %r are required" % (ctx, k0, k1))
            return _sec_value(obj[k0], "%s %s" % (ctx, k0)), _sec_value(obj[k1], "%s %s" % (ctx, k1))
    return None


def _parse_word_items(items, ctx: str) -> list:
    if not isinstance(items, list):
        raise PackError("%s: 'words' must be a list" % ctx)
    words = []
    for k, it in enumerate(items):
        wctx = "%s word #%d" % (ctx, k + 1)
        if not isinstance(it, dict):
            raise PackError("%s: expected an object" % wctx)
        text = it.get("text", it.get("word"))
        if not isinstance(text, str):
            raise PackError("%s: missing 'text' or 'word' string" % wctx)
        text = clean_text(text)
        if not text:
            continue
        times = _get_times_ms(it, wctx, allow_offsets=False, allow_timestamps=False)
        if times is None:
            raise PackError("%s: missing start_ms/end_ms (or start/end seconds)" % wctx)
        start, end = times
        if start < 0 or end < 0:
            raise PackError("%s: negative timestamp (%d..%d ms)" % (wctx, start, end))
        if end < start:
            raise PackError("%s: end_ms (%d) is before start_ms (%d)" % (wctx, end, start))
        words.append(TimedWord(text, start, end))
    return words


def _is_special_token(text: str) -> bool:
    return text.startswith("[_") or (text.startswith("<|") and text.endswith("|>"))


def _tokens_to_words(tokens, ctx: str, entry_start: int, entry_end: int):
    """Merge whisper.cpp tokens into word spans. Returns list[TimedWord] or None
    if no usable token timing exists (caller falls back to entry timing)."""
    merged = []  # [text, first_start, last_end]
    cur = None
    saw_any_timing = False
    for tok in tokens:
        if not isinstance(tok, dict):
            continue
        t = tok.get("text")
        if not isinstance(t, str) or not t:
            continue
        if _is_special_token(t):
            continue
        ts = None
        off = tok.get("offsets")
        if isinstance(off, dict) and "from" in off and "to" in off:
            try:
                ts = (_ms_value(off["from"], ctx), _ms_value(off["to"], ctx))
            except PackError:
                ts = None
        if ts is None and isinstance(tok.get("timestamps"), dict) and "from" in tok["timestamps"] and "to" in tok["timestamps"]:
            try:
                ts = (
                    parse_media_time(tok["timestamps"]["from"], ctx),
                    parse_media_time(tok["timestamps"]["to"], ctx),
                )
            except PackError:
                ts = None
        if ts is not None and (ts[0] < 0 or ts[1] < ts[0]):
            ts = None
        if t[:1].isspace() or cur is None:
            if cur is not None:
                merged.append(cur)
            cur = [t, None, None]
        cur[0] += t
        if ts is not None:
            saw_any_timing = True
            if cur[1] is None:
                cur[1] = ts
            cur[2] = ts
    if cur is not None:
        merged.append(cur)
    texts = [clean_text(m[0]) for m in merged]
    pairs = [(t, m[1], m[2]) for t, m in zip(texts, merged) if t]
    if not pairs:
        return None
    if saw_any_timing and all(p[1] is not None and p[2] is not None and p[1][0] >= 0 and p[2][1] > p[1][0] for p in pairs):
        words = [TimedWord(text, s[0], e[1]) for text, s, e in pairs]
        # clamp overlaps so the word stream is monotonic
        for a, b in zip(words, words[1:]):
            if b.start_ms < a.start_ms:
                return None
        return words
    if entry_end <= entry_start:
        return None
    weights = [max(1, len(norm_words(p[0]))) for p in pairs]
    spans = _allocate_spans(entry_start, entry_end, weights)
    return [TimedWord(text, a, b) for (text, _s, _e), (a, b) in zip(pairs, spans)]


def _allocate_spans(start: int, end: int, weights: list) -> list:
    """Partition [start, end) into len(weights) strictly increasing integer-ms
    spans proportional to weights. Raises PackError if the span is too short."""
    n = len(weights)
    if n == 0:
        return []
    dur = end - start
    if dur < n:
        raise PackError("time span %d..%d ms is too short to split into %d pieces" % (start, end, n))
    total = sum(weights)
    if total <= 0:
        weights = [1] * n
        total = n
    bounds = [start]
    cum = 0
    for k in range(1, n):
        cum += weights[k - 1]
        raw = start + int((dur * cum + total // 2) // total)
        lo = bounds[-1] + 1
        hi = end - (n - k)
        bounds.append(max(lo, min(raw, hi)))
    bounds.append(end)
    return list(zip(bounds[:-1], bounds[1:]))


# ---- whisper ----------------------------------------------------------------


def parse_whisper_json(data):
    entries = []
    if isinstance(data, dict):
        if isinstance(data.get("transcription"), list):
            segs = data["transcription"]
            container = "transcription"
        elif isinstance(data.get("segments"), list):
            segs = data["segments"]
            container = "segments"
        elif isinstance(data.get("words"), list):
            return [], _parse_word_items(data["words"], "whisper words")
        else:
            raise PackError("whisper JSON: expected 'transcription', 'segments' or 'words'")
    elif isinstance(data, list):
        segs = data
        container = "list"
    else:
        raise PackError("whisper JSON: expected an object or list of segments")
    for idx, seg in enumerate(segs):
        ctx = "whisper %s segment #%d" % (container, idx + 1)
        if not isinstance(seg, dict):
            raise PackError("%s: expected an object" % ctx)
        times = _get_times_ms(seg, ctx)
        if times is None:
            raise PackError("%s: missing timestamps (offsets/timestamps/start_ms or start/end)" % ctx)
        start, end = times
        text = clean_text(seg["text"]) if isinstance(seg.get("text"), str) else ""
        words = None
        if isinstance(seg.get("tokens"), list) and seg["tokens"]:
            if not text:
                text = clean_text(
                    "".join(
                        tk["text"]
                        for tk in seg["tokens"]
                        if isinstance(tk, dict) and isinstance(tk.get("text"), str) and not _is_special_token(tk["text"])
                    )
                )
            words = _tokens_to_words(seg["tokens"], ctx, start, end)
        if isinstance(seg.get("words"), list) and seg["words"]:
            words = _parse_word_items(seg["words"], ctx + " words")
        if not text and words:
            text = clean_text(" ".join(w.text for w in words))
        if not text:
            continue
        if start < 0 or end < 0:
            raise PackError("%s: negative timestamp (%d..%d ms)" % (ctx, start, end))
        if end <= start:
            raise PackError("%s: end_ms (%d) must be greater than start_ms (%d)" % (ctx, end, start))
        entries.append(RawEntry(text, start, end, words))
    return entries, []


# ---- storyteller ------------------------------------------------------------


def parse_storyteller_json(data):
    def sentence_entries(lst, ctx):
        out = []
        for idx, item in enumerate(lst):
            ictx = "%s sentence #%d" % (ctx, idx + 1)
            if not isinstance(item, dict):
                raise PackError("%s: expected an object" % ictx)
            itype = item.get("type")
            if isinstance(itype, str) and itype.lower() in ("word", "words"):
                continue
            text = item.get("text", item.get("sentence", item.get("content")))
            if not isinstance(text, str):
                raise PackError("%s: missing 'text' or 'sentence'" % ictx)
            times = _get_times_ms(item, ictx)
            if times is None:
                raise PackError("%s: missing timestamps (startTime/endTime, start_ms/end_ms, ...)" % ictx)
            start, end = times
            if start < 0 or end < 0:
                raise PackError("%s: negative timestamp (%d..%d ms)" % (ictx, start, end))
            if end <= start:
                raise PackError("%s: end time (%d ms) must be greater than start (%d ms)" % (ictx, end, start))
            sub = item.get("words")
            if not isinstance(sub, list):
                nested = item.get("timeline")
                if isinstance(nested, list) and any(
                    isinstance(x, dict) and str(x.get("type", "")).lower() == "word" for x in nested
                ):
                    sub = [x for x in nested if isinstance(x, dict) and str(x.get("type", "")).lower() == "word"]
                else:
                    sub = None
            wds = None
            if sub:
                try:
                    wds = _parse_word_items(sub, ictx + " words")
                except PackError:
                    wds = None
            out.append(RawEntry(text, start, end, wds))
        return out

    entries = []
    words = []
    if isinstance(data, list):
        entries = sentence_entries(data, "storyteller list")
    elif isinstance(data, dict):
        used_list = False
        for key in ("sentences", "timeline", "transcript", "segments"):
            val = data.get(key)
            if isinstance(val, list):
                entries = sentence_entries(val, "storyteller %r" % key)
                used_list = True
                break
        if not used_list:
            if isinstance(data.get("words"), list):
                words = _parse_word_items(data["words"], "storyteller words")
            elif "text" in data and ("startTime" in data or "start_ms" in data or "start" in data or "startMs" in data):
                entries = sentence_entries([data], "storyteller object")
            else:
                raise PackError(
                    "storyteller JSON: expected 'sentences'/'timeline'/'transcript'/'segments' list, 'words', or a sentence list"
                )
        elif not entries and isinstance(data.get("words"), list):
            words = _parse_word_items(data["words"], "storyteller words")
    else:
        raise PackError("storyteller JSON: expected an object or list")
    return entries, words


# ---- words ------------------------------------------------------------------


def parse_words_json(data):
    if isinstance(data, dict):
        if not isinstance(data.get("words"), list):
            raise PackError("words JSON: expected {'words': [...]} or a bare list of word objects")
        items = data["words"]
    elif isinstance(data, list):
        items = data
    else:
        raise PackError("words JSON: expected {'words': [...]} or a bare list of word objects")
    return _parse_word_items(items, "words JSON")


# ---- srt --------------------------------------------------------------------

_SRT_TIME_RE = re.compile(r"^\s*(\d{1,3}:\d{2}:\d{2}(?:[,.]\d{1,3})?|\d{1,2}:\d{2}(?:[,.]\d{1,3})?)\s*-->\s*(\d{1,3}:\d{2}:\d{2}(?:[,.]\d{1,3})?|\d{1,2}:\d{2}(?:[,.]\d{1,3})?)")


def parse_srt(text: str):
    text = text.replace("\ufeff", "").replace("\r\n", "\n").replace("\r", "\n")
    raw_blocks = re.split(r"\n[ \t]*\n+", text.strip()) if text.strip() else []
    entries = []
    for bi, block in enumerate(raw_blocks):
        lines = block.split("\n")
        ctx = "SRT cue #%d" % (bi + 1)
        tc_idx = None
        m = None
        for li, line in enumerate(lines[:2]):
            mm = _SRT_TIME_RE.match(line)
            if mm:
                tc_idx = li
                m = mm
                break
        if m is None:
            raise PackError("%s: missing timecode line ('HH:MM:SS,mmm --> HH:MM:SS,mmm')" % ctx)
        start = parse_media_time(m.group(1).replace(",", "."), ctx + " start")
        end = parse_media_time(m.group(2).replace(",", "."), ctx + " end")
        if end <= start:
            raise PackError("%s: end time (%d ms) must be greater than start (%d ms)" % (ctx, end, start))
        body_lines = lines[tc_idx + 1 :]
        raw_text = " ".join(body_lines)
        raw_text = re.sub(r"<[^>]+>", " ", raw_text)
        raw_text = html.unescape(raw_text)
        raw_text = clean_text(raw_text)
        if not raw_text:
            continue
        entries.append(RawEntry(raw_text, start, end, None))
    return entries, []


# ---- format dispatch --------------------------------------------------------


def _detect_transcript_format(path: str, text: str) -> str:
    ext = os.path.splitext(path)[1].lower()
    stripped = text.lstrip("\ufeff \t\r\n")
    try:
        data = json.loads(stripped)
    except json.JSONDecodeError:
        if ext == ".srt" or "-->" in text:
            return "srt"
        raise PackError("transcript %s: not valid JSON (and not an SRT file)" % path)
    if isinstance(data, dict):
        if "transcription" in data or "segments" in data:
            return "whisper"
        if any(k in data for k in ("sentences", "timeline")) or isinstance(data.get("transcript"), list):
            return "storyteller"
        if "words" in data:
            return "words"
        if "text" in data or "word" in data:
            return "storyteller"
        raise PackError("transcript %s: cannot auto-detect format; pass --format whisper|storyteller|srt|words" % path)
    if isinstance(data, list):
        if data and isinstance(data[0], dict) and "word" in data[0] and "text" not in data[0]:
            return "words"
        if data and isinstance(data[0], dict) and "text" in data[0] and "start_ms" in data[0] and "start" not in data[0] and "sentence" not in data[0]:
            return "words"
        return "storyteller"
    raise PackError("transcript %s: cannot auto-detect format; pass --format whisper|storyteller|srt|words" % path)


def load_transcript(path: str, fmt: str = None) -> list:
    """Load a transcript in any supported format and return normalized,
    non-overlapping, ordered Windows (raw; call normalize_windows next)."""
    if not os.path.isfile(path):
        raise PackError("transcript not found: %s" % path)
    try:
        with open(path, "rb") as f:
            raw = f.read()
        text = raw.decode("utf-8-sig")
    except UnicodeDecodeError as exc:
        raise PackError("transcript %s is not valid UTF-8: %s" % (path, exc))
    except OSError as exc:
        raise PackError("cannot read transcript %s: %s" % (path, exc))
    if fmt is None:
        fmt = _detect_transcript_format(path, text)
    if fmt == "srt":
        entries, words = parse_srt(text)
    else:
        try:
            data = json.loads(text)
        except json.JSONDecodeError as exc:
            raise PackError("transcript %s: invalid JSON: %s" % (path, exc))
        if fmt == "whisper":
            entries, words = parse_whisper_json(data)
        elif fmt == "storyteller":
            entries, words = parse_storyteller_json(data)
        elif fmt == "words":
            entries, words = [], parse_words_json(data)
        else:
            raise PackError("unknown transcript format %r" % fmt)
    windows = []
    for e in entries:
        windows.extend(_entry_to_windows(e))
    if not windows and words:
        windows = _stream_words_to_windows(words)
    if not windows:
        raise PackError("transcript %s contains no narratable words/sentences" % path)
    return windows


def _entry_to_windows(entry: RawEntry) -> list:
    text = clean_text(entry.text)
    if not text and entry.words:
        text = clean_text(" ".join(w.text for w in entry.words))
    if not text:
        return []
    if entry.start_ms < 0 or entry.end_ms < 0:
        raise PackError("transcript entry has negative timestamp (%d..%d ms): %r" % (entry.start_ms, entry.end_ms, text[:50]))
    if entry.end_ms <= entry.start_ms:
        raise PackError("transcript entry has end_ms <= start_ms (%d..%d ms): %r" % (entry.start_ms, entry.end_ms, text[:50]))
    pieces = [p for p in (clean_text(x) for x in split_sentences(text)) if p and norm_words(p)]
    if not pieces:
        return []
    if len(pieces) == 1:
        return [Window(pieces[0], norm_words(pieces[0]), entry.start_ms, entry.end_ms)]
    weights = [max(1, len(p)) for p in pieces]
    try:
        spans = _allocate_spans(entry.start_ms, entry.end_ms, weights)
    except PackError as exc:
        raise PackError("transcript entry %r: %s" % (text[:50], exc))
    return [Window(p, norm_words(p), a, b) for p, (a, b) in zip(pieces, spans)]


def _stream_words_to_windows(words: list) -> list:
    windows = []
    cur = []

    def emit(group):
        if not group:
            return
        text = clean_text(" ".join(w.text for w in group))
        nw = norm_words(text)
        if not nw:
            return
        start = group[0].start_ms
        end = max(w.end_ms for w in group)
        if start < 0 or end <= start:
            raise PackError(
                "transcript words around %d ms form a window with non-positive duration (end_ms=%d): %r"
                % (start, end, text[:50])
            )
        windows.append(Window(text, nw, start, end, group))

    prev_start = None
    for w in words:
        if prev_start is not None and w.start_ms < prev_start:
            raise PackError(
                "transcript words are out of order: word %r starts at %d ms, before the previous word start (%d ms)"
                % (w.text, w.start_ms, prev_start)
            )
        prev_start = w.start_ms
        if cur:
            cur_start = cur[0].start_ms
            cur_end = max(x.end_ms for x in cur)
            gap = w.start_ms - cur_end
            if (
                _word_ends_sentence(cur[-1].text)
                or gap >= PAUSE_SPLIT_MS
                or len(cur) >= MAX_WINDOW_WORDS
                or (w.end_ms - cur_start > MAX_WINDOW_MS and gap > 0)
            ):
                emit(cur)
                cur = []
        cur.append(w)
    emit(cur)
    return windows


def normalize_windows(windows: list, duration_ms: int = None):
    """Validate order/non-overlap; clamp ends to duration_ms. Returns
    (windows, number_of_clamped_ends)."""
    if not windows:
        raise PackError("transcript contains no timed words/sentences")
    clamped = 0
    prev = None
    for w in windows:
        if w.start_ms < 0 or w.end_ms < 0:
            raise PackError("transcript has a negative timestamp (%d..%d ms) near %r" % (w.start_ms, w.end_ms, w.text[:50]))
        if w.end_ms <= w.start_ms:
            raise PackError(
                "transcript window has end_ms <= start_ms (%d..%d ms) near %r" % (w.start_ms, w.end_ms, w.text[:50])
            )
        if duration_ms is not None:
            if w.start_ms >= duration_ms:
                raise PackError(
                    "transcript timestamp %d ms is at/after --duration-ms %d near %r"
                    % (w.start_ms, duration_ms, w.text[:50])
                )
            if w.end_ms > duration_ms:
                w.end_ms = duration_ms
                clamped += 1
        if prev is not None:
            if w.start_ms < prev.start_ms:
                raise PackError(
                    "transcript windows are out of order/backwards: window at %d ms follows window at %d ms"
                    % (w.start_ms, prev.start_ms)
                )
            if w.start_ms < prev.end_ms:
                if w.start_ms <= prev.start_ms:
                    raise PackError(
                        "transcript windows overlap at %d ms (two windows start at the same time)" % w.start_ms
                    )
                prev.end_ms = w.start_ms
        prev = w
    return windows, clamped


# ---------------------------------------------------------------------------
# Alignment
# ---------------------------------------------------------------------------

# Function words excluded from the "content token" guard. Two sentences that
# only share stopwords must reach ratio >= 0.85 to count as a match.
_STOPWORDS = frozenset(
    """
    a an the and or but nor so yet for of to in on at by with from into onto
    over under about as than then that this these those it its he she they
    them him her his hers their theirs we us our ours you your yours i me my
    mine is am are was were be been being have has had do does did done will
    would shall should can could may might must not no yes oh ah um uh well
    just very too also there here when where why how what which who whom
    whose if while because before after up down out off again further once
    all any both each few more most other some such only own same t s d ll
    re ve m don didn doesn isn wasn aren weren won couldn wouldn shouldn
    """.split()
)


@dataclass
class AlignSentence:
    index: int
    chapter_idx: int
    chapter_sentence_idx: int
    text: str
    words: list
    text_id: str


def _pair_score(a: list, b: list):
    """Fuzzy similarity of two normalized word lists, or None if rejected."""
    if not a or not b:
        return None
    sm = difflib.SequenceMatcher(None, a, b, autojunk=False)
    ratio = sm.ratio()
    if ratio < MATCH_THRESHOLD:
        return None
    matched = 0
    content = False
    for blk in sm.get_matching_blocks():
        if not blk.size:
            continue
        matched += blk.size
        if not content:
            for tok in a[blk.a : blk.a + blk.size]:
                if tok not in _STOPWORDS:
                    content = True
                    break
    if matched < 0.5 * min(len(a), len(b)):
        return None
    if not content and ratio < 0.85:
        return None
    return ratio


def _dp_from_candidates(ew: list, ww: list, cand_lists: list) -> list:
    """Max-total-ratio increasing matching of (sentence i, window j) pairs.

    cand_lists[i] is an iterable of candidate window indices for sentence i.
    Returns list of (i, j, ratio) sorted by i.
    """
    m = len(ww)
    scored = []
    for i, js in enumerate(cand_lists):
        row = []
        seen = set()
        for j in js:
            if j in seen or not (0 <= j < m):
                continue
            seen.add(j)
            s = _pair_score(ew[i], ww[j])
            if s is not None:
                row.append((j, s))
        row.sort()
        scored.append(row)
    # Fenwick tree over window index for maximum (total, entry_index).
    tree = [(0.0, None)] * (m + 1)
    entries = []  # (i, j, score, total, prev_entry)

    def query(idx):
        best = (0.0, None)
        while idx > 0:
            if tree[idx][0] > best[0]:
                best = tree[idx]
            idx -= idx & -idx
        return best

    def update(idx, val):
        while idx <= m:
            if val[0] > tree[idx][0]:
                tree[idx] = val
            idx += idx & -idx

    for i, row in enumerate(scored):
        pending = []
        for j, s in row:
            prev_total, prev_idx = query(j)  # windows 0..j-1
            total = prev_total + s
            eidx = len(entries)
            entries.append((i, j, s, total, prev_idx))
            pending.append((j + 1, (total, eidx)))
        for idx, val in pending:
            update(idx, val)
    best_total, best_idx = query(m)
    result = []
    while best_idx is not None:
        i, j, s, total, prev = entries[best_idx]
        result.append((i, j, s))
        best_idx = prev
    result.reverse()
    return result


def _global_candidates(ew: list, ww: list) -> list:
    m = len(ww)
    inv = defaultdict(list)
    for j, tokens in enumerate(ww):
        for tok in set(tokens):
            inv[tok].append(j)
    cands = []
    for i, tokens in enumerate(ew):
        weights = defaultdict(float)
        for tok in set(tokens):
            plist = inv.get(tok)
            if plist and len(plist) <= RARE_DF:
                w = math.log(1.0 + m / float(len(plist)))
                for j in plist:
                    weights[j] += w
        top = sorted(weights.items(), key=lambda kv: (-kv[1], kv[0]))[:GLOBAL_TOP_CANDIDATES]
        cands.append([j for j, _ in top])
    return cands


def _fill_gaps(ew: list, ww: list, anchors: list) -> list:
    """Second pass: align unmatched sentence runs against the unused windows
    between neighbouring anchors (see module docstring)."""
    anchors = sorted(anchors, key=lambda p: p[0])
    new_pairs = []
    last_i, last_j = -1, -1
    for ai, aj in [(p[0], p[1]) for p in anchors] + [(len(ew), len(ww))]:
        gi0, gi1 = last_i + 1, ai
        gj0, gj1 = last_j + 1, aj
        last_i, last_j = ai, aj
        if gi0 >= gi1 or gj0 >= gj1:
            continue
        es = ew[gi0:gi1]
        ws = ww[gj0:gj1]
        n, m = len(es), len(ws)
        if n == 1:
            cands = [list(range(m))]
        elif n * m <= GAP_FULL_DP_LIMIT:
            cands = [list(range(m)) for _ in range(n)]
        else:
            cands = []
            for i in range(n):
                center = int(round(i * (m - 1) / float(max(1, n - 1))))
                lo = max(0, center - GAP_BAND)
                hi = min(m, center + GAP_BAND + 1)
                cands.append(list(range(lo, hi)))
        for i, j, s in _dp_from_candidates(es, ws, cands):
            new_pairs.append((gi0 + i, gj0 + j, s))
    return new_pairs


def _absorb_split_windows(ew: list, ww: list, pairs: list) -> list:
    """Third pass: extend a matched sentence over adjacent unused windows when
    the combined windows match clearly better (ASR split a sentence)."""
    m = len(ww)
    for k, p in enumerate(pairs):
        i, js, je, sc = p
        prev_end = pairs[k - 1][2] if k > 0 else -1
        next_start = pairs[k + 1][1] if k + 1 < len(pairs) else m
        changed = True
        while changed and je + 1 < next_start:
            cand = [w for j in range(js, je + 2) for w in ww[j]]
            ns = _pair_score(ew[i], cand)
            if ns is not None and ns >= ABSORB_MIN_RATIO and ns >= sc + ABSORB_MIN_GAIN:
                je += 1
                sc = ns
                changed = True
            else:
                changed = False
        changed = True
        while changed and js - 1 > prev_end:
            cand = [w for j in range(js - 1, je + 1) for w in ww[j]]
            ns = _pair_score(ew[i], cand)
            if ns is not None and ns >= ABSORB_MIN_RATIO and ns >= sc + ABSORB_MIN_GAIN:
                js -= 1
                sc = ns
                changed = True
            else:
                changed = False
        p[1], p[2], p[3] = js, je, sc
    return pairs


def build_align_sentences(book: EpubBook) -> list:
    out = []
    for ci, ch in enumerate(book.chapters):
        cid = chapter_id_for(ci + 1)
        for si, sentence in enumerate(ch.doc.sentences):
            out.append(
                AlignSentence(
                    index=len(out),
                    chapter_idx=ci,
                    chapter_sentence_idx=si,
                    text=sentence,
                    words=norm_words(sentence),
                    text_id=make_text_id(cid, sentence),
                )
            )
    return out


def align_book(book: EpubBook, windows: list, min_match_ratio: float = DEFAULT_MIN_MATCH_RATIO):
    """Align normalized windows to EPUB chapters. Returns (alignment_dict, stats).
    Raises PackError if the transcript does not match the EPUB (wrong edition)
    or nothing can be matched."""
    E = build_align_sentences(book)
    W = windows
    if not E:
        raise PackError("EPUB has no narratable sentences")
    pairs = match_windows([e.words for e in E], [w.words for w in W])
    return alignment_from_pairs(book, E, W, pairs, min_match_ratio)


def match_windows(ew: list, ww: list) -> list:
    """Find ordered [sentence, first window, last window, similarity] matches."""

    pass1 = _dp_from_candidates(ew, ww, _global_candidates(ew, ww))
    gap_pairs = _fill_gaps(ew, ww, pass1)
    all_pairs = sorted(set(pass1) | set(gap_pairs), key=lambda p: (p[0], p[1]))
    pairs = _absorb_split_windows(ew, ww, [[i, j, j, s] for (i, j, s) in all_pairs])
    pairs.sort(key=lambda p: p[0])
    return pairs


def alignment_from_pairs(book, E, W, pairs, min_match_ratio=DEFAULT_MIN_MATCH_RATIO):
    """Build the same package input for an alignment with stricter checks."""
    total = len(E)
    matched = len(pairs)
    pct = (100.0 * matched / total) if total else 0.0
    if matched == 0 or (matched / float(total)) < min_match_ratio:
        raise PackError(
            "transcript does not match this EPUB: only %d of %d sentences matched (%.1f%%, minimum %.1f%%); "
            "wrong edition or wrong transcript? (use --min-match-ratio to override)"
            % (matched, total, pct, min_match_ratio * 100.0)
        )

    by_sentence = {p[0]: p for p in pairs}
    matched_windows = set()
    for p in pairs:
        for j in range(p[1], p[2] + 1):
            matched_windows.add(j)

    ch_bounds = {}  # chapter_idx -> (first_j, last_j)
    for p in pairs:
        ci = E[p[0]].chapter_idx
        if ci in ch_bounds:
            lo, hi = ch_bounds[ci]
            ch_bounds[ci] = (min(lo, p[1]), max(hi, p[2]))
        else:
            ch_bounds[ci] = (p[1], p[2])
    first_matched_ci = min(ch_bounds, key=lambda c: (ch_bounds[c][0], c)) if ch_bounds else 0

    # Unmatched transcript windows -> owning chapter.
    unmatched_idx = defaultdict(list)
    for j in range(len(W)):
        if j in matched_windows:
            continue
        owner = first_matched_ci
        for ci in sorted(ch_bounds):
            # A spoken aside inside a chapter belongs there as well. Using
            # the last anchor sends it back into the preceding chapter.
            if ch_bounds[ci][0] <= j:
                owner = ci
        unmatched_idx[owner].append(j)

    chapters_out = []
    chapters_without_cues = []
    unmatched_narration_total = 0
    for ci, ch in enumerate(book.chapters):
        cues = []
        unmatched_epub = []
        for e in E:
            if e.chapter_idx != ci:
                continue
            p = by_sentence.get(e.index)
            if p is None:
                unmatched_epub.append(e.text)
                continue
            cues.append({"text_id": e.text_id, "start_ms": W[p[1]].start_ms, "end_ms": W[p[2]].end_ms})
        cues.sort(key=lambda c: (c["start_ms"], c["end_ms"], c["text_id"]))
        for a, b in zip(cues, cues[1:]):
            if b["start_ms"] < a["end_ms"]:
                raise PackError(
                    "internal alignment error: overlapping cues in chapter %r (%d..%d and %d..%d)"
                    % (ch.source, a["start_ms"], a["end_ms"], b["start_ms"], b["end_ms"])
                )
        spans = []
        for j in sorted(unmatched_idx.get(ci, [])):
            w = W[j]
            if spans and w.start_ms >= spans[-1]["start_ms"] and (w.start_ms - spans[-1]["end_ms"]) <= MERGE_UNMATCHED_GAP_MS:
                spans[-1]["end_ms"] = max(spans[-1]["end_ms"], w.end_ms)
            else:
                spans.append({"start_ms": w.start_ms, "end_ms": w.end_ms})
        unmatched_narration_total += len(spans)
        if not cues:
            chapters_without_cues.append(ch.source)
        chapters_out.append(
            {
                "source": ch.source,
                "title": ch.title,
                "cues": cues,
                "narration_unmatched": spans,
                "unmatched_epub": unmatched_epub,
            }
        )
    alignment = {"version": ALIGNMENT_VERSION, "chapters": chapters_out}
    stats = {
        "sentences": total,
        "matched": matched,
        "unmatched_epub": total - matched,
        "unmatched_narration_spans": unmatched_narration_total,
        "windows": len(W),
        "chapters_without_cues": chapters_without_cues,
    }
    return alignment, stats


# ---------------------------------------------------------------------------
# ALIGNMENT.json loading / validation (used by pack)
# ---------------------------------------------------------------------------


def _require_int(v, what: str, minimum: int = None) -> int:
    if isinstance(v, bool) or not isinstance(v, int):
        raise PackError("%s: expected an integer, got %s" % (what, type(v).__name__))
    if minimum is not None and v < minimum:
        raise PackError("%s: must be >= %d, got %d" % (what, minimum, v))
    return v


def _norm_source(src: str) -> str:
    return posixpath.normpath(src.replace("\\", "/")).lstrip("/")


def _read_json(path: str, what: str):
    if not os.path.isfile(path):
        raise PackError("%s not found: %s" % (what, path))
    try:
        with open(path, "rb") as f:
            raw = f.read()
        return json.loads(raw.decode("utf-8-sig"))
    except UnicodeDecodeError as exc:
        raise PackError("%s %s is not valid UTF-8: %s" % (what, path, exc))
    except json.JSONDecodeError as exc:
        raise PackError("%s %s: invalid JSON: %s" % (what, path, exc))
    except OSError as exc:
        raise PackError("cannot read %s %s: %s" % (what, path, exc))


def load_alignment_file(path: str, *, allow_repeats=False) -> list:
    """Load and structurally validate ALIGNMENT.json. Checks ordering,
    non-overlap, backwards timestamps, duplicates and non-negative times.
    Returns a list of chapter dicts."""
    if not os.path.isfile(path):
        raise PackError("alignment file not found: %s" % path)
    data = _read_json(path, "alignment file")
    if not isinstance(data, dict):
        raise PackError("alignment %s: top-level JSON value must be an object" % path)
    version = data.get("version")
    if isinstance(version, bool) or version != ALIGNMENT_VERSION:
        raise PackError("alignment %s: unsupported or missing 'version' (expected %d, got %r)" % (path, ALIGNMENT_VERSION, version))
    chs = data.get("chapters")
    if not isinstance(chs, list):
        raise PackError("alignment %s: 'chapters' must be a list" % path)
    seen_sources = set()
    out = []
    for ci, ch in enumerate(chs):
        ctx = "alignment chapter #%d" % (ci + 1)
        if not isinstance(ch, dict):
            raise PackError("%s: expected an object" % ctx)
        source = ch.get("source")
        if not isinstance(source, str) or not source.strip():
            raise PackError("%s: missing 'source' string" % ctx)
        source = _norm_source(source)
        ctx = "alignment chapter %r" % source
        if source in seen_sources:
            raise PackError("%s: duplicate chapter source in alignment" % ctx)
        seen_sources.add(source)
        title = ch.get("title", "")
        if not isinstance(title, str):
            raise PackError("%s: 'title' must be a string" % ctx)
        for key in ("cues", "narration_unmatched", "unmatched_epub"):
            if key in ch and not isinstance(ch[key], list):
                raise PackError("%s: %r must be a list" % (ctx, key))
        cues_in = ch.get("cues", [])
        unm_in = ch.get("narration_unmatched", [])
        ue_in = ch.get("unmatched_epub", [])
        if not all(isinstance(s, str) for s in ue_in):
            raise PackError("%s: 'unmatched_epub' must be a list of strings" % ctx)
        cues = []
        prev = None
        for k, c in enumerate(cues_in):
            cctx = "%s cue #%d" % (ctx, k + 1)
            if not isinstance(c, dict):
                raise PackError("%s: expected an object" % cctx)
            tid = c.get("text_id")
            if not isinstance(tid, str) or not tid:
                raise PackError("%s: missing 'text_id' string" % cctx)
            ctxx = "%s (%s)" % (cctx, tid)
            s = _require_int(c.get("start_ms"), ctxx + " start_ms")
            e = _require_int(c.get("end_ms"), ctxx + " end_ms")
            if s < 0:
                raise PackError("%s: negative start_ms %d" % (ctxx, s))
            if e <= s:
                raise PackError("%s: backwards cue (end_ms %d <= start_ms %d)" % (ctxx, e, s))
            if prev is not None:
                if s < prev[0]:
                    raise PackError(
                        "%s: cues are out of order/backwards (start_ms %d follows cue %s at %d)"
                        % (ctxx, s, prev[2], prev[0])
                    )
                if s < prev[1]:
                    raise PackError(
                        "%s: overlapping cues (cue %s ends at %d ms, this cue starts at %d ms)"
                        % (ctxx, prev[2], prev[1], s)
                    )
            cues.append({"text_id": tid, "start_ms": s, "end_ms": e})
            prev = (s, e, tid)
        spans = []
        prev = None
        for k, u in enumerate(unm_in):
            uctx = "%s narration_unmatched #%d" % (ctx, k + 1)
            if not isinstance(u, dict):
                raise PackError("%s: expected an object" % uctx)
            s = _require_int(u.get("start_ms"), uctx + " start_ms")
            e = _require_int(u.get("end_ms"), uctx + " end_ms")
            if s < 0:
                raise PackError("%s: negative start_ms %d" % (uctx, s))
            if e <= s:
                raise PackError("%s: backwards span (end_ms %d <= start_ms %d)" % (uctx, e, s))
            if prev is not None:
                if s < prev[0]:
                    raise PackError(
                        "%s: narration_unmatched spans are out of order/backwards (start_ms %d follows %d)"
                        % (uctx, s, prev[0])
                    )
                if s < prev[1]:
                    raise PackError(
                        "%s: overlapping narration_unmatched spans (%d..%d ms and %d..%d ms)"
                        % (uctx, prev[0], prev[1], s, e)
                    )
            spans.append({"start_ms": s, "end_ms": e})
            prev = (s, e)
        # Cross-overlap between text cues and narration spans.
        rows = [("text", c["start_ms"], c["end_ms"], c["text_id"]) for c in cues] + [
            ("unmatched", u["start_ms"], u["end_ms"], "-") for u in spans
        ]
        rows.sort(key=lambda r: (r[1], r[2], 0 if r[0] == "text" else 1))
        for a, b in zip(rows, rows[1:]):
            if b[1] < a[2]:
                kind = "overlapping narration_unmatched spans" if (a[0] == "unmatched" and b[0] == "unmatched") else "overlapping cues"
                raise PackError(
                    "%s: %s (%s row %s at %d..%d ms overlaps %s row %s at %d..%d ms)"
                    % (ctx, kind, a[0], a[3], a[1], a[2], b[0], b[3], b[1], b[2])
                )
        seen_tids = set()
        for c in cues:
            if not allow_repeats and c["text_id"] in seen_tids:
                raise PackError(
                    "%s: duplicate text_id %r in alignment cues (a sentence may be mapped at most once)"
                    % (ctx, c["text_id"])
                )
            seen_tids.add(c["text_id"])
        out.append(
            {
                "source": source,
                "title": title,
                "cues": cues,
                "narration_unmatched": spans,
                "unmatched_epub": ue_in,
            }
        )
    return out


# ---------------------------------------------------------------------------
# SMIL (EPUB 3 Media Overlays)
# ---------------------------------------------------------------------------


def _map_smil_text(item: EpubSpineItem, frag: str, seen_sentences: set, pctx: str) -> int:
    """Map a SMIL <text src="doc#frag"> target to one EPUB sentence index."""
    doc = item.doc
    sentences = doc.sentences
    if frag:
        eid = urllib.parse.unquote(frag)
        if eid not in doc.id_texts:
            raise PackError("%s: text src fragment #%s not found in %r" % (pctx, frag, item.source))
        elem_text = doc.id_texts[eid]
        if not elem_text:
            raise PackError("%s: text element #%s in %r has no text" % (pctx, frag, item.source))
    else:
        elem_text = clean_text(" ".join(" ".join(p) for p in doc.paragraphs))
        if not elem_text:
            raise PackError("%s: text src without fragment and %r has no text" % (pctx, item.source))
    pieces = [clean_text(p) for p in split_sentences(elem_text)]
    pieces = [p for p in pieces if p]
    if len(pieces) != 1:
        raise PackError(
            "%s: text element #%s in %r contains %d sentences; expected exactly one sentence per <par> "
            "(clip time is not split by guessing)" % (pctx, frag or "(document)", item.source, len(pieces))
        )
    piece = pieces[0]
    norm_piece = normalize_text(piece)
    exact = [i for i, s in enumerate(sentences) if normalize_text(s) == norm_piece]
    if exact:
        avail = [i for i in exact if i not in seen_sentences]
        if not avail:
            raise PackError("%s: sentence already has a cue (duplicate SMIL mapping for #%s)" % (pctx, frag))
        if len(avail) > 1:
            raise PackError("%s: text #%s matches multiple identical sentences" % (pctx, frag))
        return avail[0]
    wp = norm_words(piece)
    cands = []
    for i, s in enumerate(sentences):
        if i in seen_sentences:
            continue
        sw = norm_words(s)
        if not sw or not wp:
            continue
        ratio = difflib.SequenceMatcher(None, wp, sw, autojunk=False).ratio()
        cands.append((ratio, i))
    if not cands:
        raise PackError("%s: cannot map text #%s (%r) to an EPUB sentence" % (pctx, frag, piece[:60]))
    cands.sort(key=lambda t: (-t[0], t[1]))
    best_ratio, best_i = cands[0]
    if best_ratio < SMIL_FUZZY_THRESHOLD:
        raise PackError(
            "%s: cannot map text #%s (%r) to an EPUB sentence (best fuzzy ratio %.2f < %.2f)"
            % (pctx, frag, piece[:60], best_ratio, SMIL_FUZZY_THRESHOLD)
        )
    if len(cands) > 1 and abs(cands[1][0] - best_ratio) < 1e-9:
        raise PackError("%s: ambiguous fuzzy match for text #%s (%r)" % (pctx, frag, piece[:60]))
    return best_i


def _find_child(el, local_name: str):
    for child in el:
        if _local(child.tag) == local_name:
            return child
    for child in el.iter():
        if child is not el and _local(child.tag) == local_name:
            return child
    return None


def parse_smil_overlays(book: EpubBook, zip_path: str):
    """Read EPUB3 Media Overlays for every narratable spine document.

    Returns (cues_by_source, audio_paths) where cues_by_source maps the spine
    doc path to [{text_id, start_ms, end_ms}, ...] in start_ms order and
    audio_paths is the list of distinct resolved SMIL audio paths (0 or 1;
    more than one is rejected).
    """
    zipidx = ZipIndex(zip_path)
    cues_by_source = {}
    audio_paths = []
    try:
        for ci, item in enumerate(book.chapters):
            cid = chapter_id_for(ci + 1)
            cues = []
            if not item.media_overlay_id:
                cues_by_source[item.source] = cues
                continue
            ov = book.manifest.get(item.media_overlay_id)
            if ov is None:
                raise PackError(
                    "spine document %r references missing media-overlay item %r"
                    % (item.source, item.media_overlay_id)
                )
            mtype = (ov.get("media_type") or "").lower()
            ext = posixpath.splitext(ov.get("href", ""))[1].lower()
            if mtype not in ("application/smil+xml", "application/smil") and ext != ".smil":
                raise PackError(
                    "media-overlay item %r (%r) is not a SMIL document (media-type %r)"
                    % (item.media_overlay_id, ov.get("href"), mtype)
                )
            smil_path = _resolve_ref(book.opf_dir, ov["href"], "media overlay")
            try:
                root = ET.fromstring(zipidx.read(smil_path, "SMIL media overlay"))
            except ET.ParseError as exc:
                raise PackError("SMIL %s: invalid XML: %s" % (smil_path, exc))
            smil_dir = posixpath.dirname(smil_path)
            pars = [el for el in root.iter() if _local(el.tag) == "par"]
            seen_sentences = set()
            prev = None
            for k, par in enumerate(pars):
                pctx = "SMIL %s par #%d" % (smil_path, k + 1)
                text_el = _find_child(par, "text")
                audio_el = _find_child(par, "audio")
                if text_el is None or audio_el is None:
                    raise PackError("%s: needs both a <text> and an <audio> child" % pctx)
                text_src = _attr_local(text_el, "src")
                audio_src = _attr_local(audio_el, "src")
                if not text_src:
                    raise PackError("%s: <text> has no src" % pctx)
                if not audio_src:
                    raise PackError("%s: <audio> has no src" % pctx)
                clip_begin = _attr_local(audio_el, "clipBegin")
                clip_end = _attr_local(audio_el, "clipEnd")
                if clip_end is None or str(clip_end).strip() == "":
                    raise PackError("%s: <audio> has no clipEnd (an end time cannot be invented)" % pctx)
                begin_ms = 0 if clip_begin is None or str(clip_begin).strip() == "" else parse_media_time(clip_begin, pctx + " clipBegin")
                end_ms = parse_media_time(clip_end, pctx + " clipEnd")
                if end_ms <= begin_ms:
                    raise PackError(
                        "%s: clipEnd (%d ms) must be greater than clipBegin (%d ms)" % (pctx, end_ms, begin_ms)
                    )
                audio_path = _resolve_ref(smil_dir, audio_src, "SMIL audio")
                if audio_path not in audio_paths:
                    audio_paths.append(audio_path)
                if _is_external(text_src.strip()):
                    raise PackError("%s: external text src is not supported: %r" % (pctx, text_src))
                if "#" in text_src:
                    doc_part, frag = text_src.split("#", 1)
                else:
                    doc_part, frag = text_src, ""
                if doc_part.strip() == "":
                    target_source = item.source
                else:
                    target_source = _resolve_ref(smil_dir, doc_part, "SMIL text")
                if target_source != item.source:
                    raise PackError(
                        "%s: text src %r references %r, not the spine document %r; "
                        "cross-document media overlays are not supported" % (pctx, text_src, target_source, item.source)
                    )
                sidx = _map_smil_text(item, frag, seen_sentences, pctx)
                seen_sentences.add(sidx)
                if prev is not None:
                    if begin_ms < prev[0]:
                        raise PackError(
                            "%s: SMIL clips are out of order/backwards (clipBegin %d ms follows clip at %d ms)"
                            % (pctx, begin_ms, prev[0])
                        )
                    if begin_ms < prev[1]:
                        raise PackError(
                            "%s: overlapping SMIL clips (%d..%d ms and %d..%d ms)"
                            % (pctx, prev[0], prev[1], begin_ms, end_ms)
                        )
                tid = make_text_id(cid, item.doc.sentences[sidx])
                cues.append({"text_id": tid, "start_ms": begin_ms, "end_ms": end_ms})
                prev = (begin_ms, end_ms)
            cues.sort(key=lambda c: (c["start_ms"], c["end_ms"], c["text_id"]))
            cues_by_source[item.source] = cues
    finally:
        zipidx.close()
    if len(audio_paths) > 1:
        raise PackError(
            "SMIL references multiple audio files (%s); only a single audio file is supported. "
            "Concatenate the audio first or use an alignment JSON." % ", ".join(audio_paths)
        )
    return cues_by_source, audio_paths


# ---------------------------------------------------------------------------
# Audio helpers
# ---------------------------------------------------------------------------


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def probe_duration_ms(audio_path: str):
    """Duration in ms via ffprobe, or None if ffprobe is missing/fails."""
    exe = shutil.which("ffprobe")
    if not exe:
        return None
    try:
        res = subprocess.run(
            [exe, "-v", "error", "-show_entries", "format=duration", "-of", "default=nw=1:nk=1", audio_path],
            capture_output=True,
            text=True,
            timeout=30,
        )
    except Exception:
        return None
    if res.returncode != 0:
        return None
    lines = [ln.strip() for ln in (res.stdout or "").splitlines() if ln.strip()]
    if not lines:
        return None
    try:
        sec = Decimal(lines[0])
    except InvalidOperation:
        return None
    if not sec.is_finite() or sec <= 0:
        return None
    return int((sec * 1000).to_integral_value(rounding=ROUND_HALF_UP))


def resolve_pack_duration(audio_path: str, explicit_ms) -> int:
    if explicit_ms is not None:
        if isinstance(explicit_ms, bool) or not isinstance(explicit_ms, int) or explicit_ms <= 0:
            raise PackError("--duration-ms must be a positive integer")
    probe = probe_duration_ms(audio_path)
    if explicit_ms is not None:
        if probe is not None and abs(probe - explicit_ms) > max(2000, int(probe * 0.02)):
            raise PackError(
                "audio duration from ffprobe (%d ms) disagrees with --duration-ms (%d ms); wrong audio file or wrong --duration-ms"
                % (probe, explicit_ms)
            )
        return explicit_ms
    if probe is not None:
        return probe
    raise PackError(
        "cannot determine audio duration: ffprobe is unavailable or failed on %r; pass --duration-ms"
        % audio_path
    )


# ---------------------------------------------------------------------------
# pack
# ---------------------------------------------------------------------------

_AUDIO_ID_RE = re.compile(r"^[A-Za-z0-9._-]{1,15}$")
_BAD_AUDIO_NAME_RE = re.compile(r"[\x00-\x1f\x7f/\\]")


def _validate_audio_name(name: str) -> str:
    if not isinstance(name, str) or not name or name in (".", ".."):
        raise PackError("--audio-file-name must be a plain file name")
    if _BAD_AUDIO_NAME_RE.search(name):
        raise PackError("--audio-file-name must be a plain file name without slashes or control characters: %r" % name)
    if name.startswith("."):
        raise PackError("--audio-file-name must not start with '.': %r" % name)
    return name


def _validate_audio_id(audio_id: str) -> str:
    if not isinstance(audio_id, str) or not _AUDIO_ID_RE.fullmatch(audio_id):
        raise PackError("--audio-id must be 1-15 characters of letters, digits, '.', '_' or '-' (got %r)" % (audio_id,))
    return audio_id


def load_chapter_map(path: str) -> dict:
    """--chapter-map JSON: object mapping source path (or basename) to a title
    string or {"title": str, "skip": bool}; or a list of
    {"source": path, "title": str, "skip": bool}."""
    if not path:
        return {}
    data = _read_json(path, "chapter map")
    out = {}
    if isinstance(data, dict):
        for k, v in data.items():
            if not isinstance(k, str) or not k.strip():
                raise PackError("chapter map: keys must be non-empty source paths")
            if isinstance(v, str):
                out[k] = {"title": v, "skip": False}
            elif isinstance(v, dict):
                title = v.get("title")
                skip = v.get("skip", False)
                if title is not None and not isinstance(title, str):
                    raise PackError("chapter map %r: 'title' must be a string" % k)
                if not isinstance(skip, bool):
                    raise PackError("chapter map %r: 'skip' must be true or false" % k)
                out[k] = {"title": title, "skip": skip}
            else:
                raise PackError("chapter map %r: expected a title string or {'title','skip'} object" % k)
    elif isinstance(data, list):
        for k, v in enumerate(data):
            if not isinstance(v, dict) or not isinstance(v.get("source"), str) or not v["source"].strip():
                raise PackError("chapter map[%d]: expected {'source': path, 'title': str, 'skip': bool}" % k)
            title = v.get("title")
            skip = v.get("skip", False)
            if title is not None and not isinstance(title, str):
                raise PackError("chapter map[%d]: 'title' must be a string" % k)
            if not isinstance(skip, bool):
                raise PackError("chapter map[%d]: 'skip' must be true or false" % k)
            out[v["source"]] = {"title": title, "skip": skip}
    else:
        raise PackError("chapter map: expected an object or a list of {'source', 'title', 'skip'}")
    return out



# ---------------------------------------------------------------------------
# Figures (F2): EPUB images -> raw RGB565 files + marker lines
# ---------------------------------------------------------------------------
#
# A figure becomes one marker line "[Figure N] short caption" in its own
# paragraph (no cue: it is never narrated), a row in chapters/chNN.figs and
# raw little-endian RGB565 pixels under images/. The device has no image
# decoders, so everything is pre-rendered here. See docs/package-format.md.

FIGURE_BOX_W = 240              # viewer body: full panel width ...
FIGURE_BOX_H = 352              # largest accepted base copy (older packs fitted 240 x 352)
FIGURE_FIT_H = 340              # viewer body between the 44 px top bar and 48 px bottom bar
FIGURE_ZOOM_MAX_BYTES = 262144  # optional sharper zoom source (fig-NNN-2x.bin)
FIGURE_ZOOM_MAX_W = 2 * FIGURE_BOX_W
FIGURE_ZOOM_MAX_H = 2 * FIGURE_BOX_H
FIGURE_MIN_SRC_PX = 24          # smaller images are decorations (rules, bullets)
FIGURE_MAX_PER_CHAPTER = 64     # device table size (app/readalong.c FIG_MAX)
FIGURE_CAPTION_CHARS = 40
# Figure numbers: "3", "3a", or a dotted chapter number such as "9.II" / "2.1"
# ("Figure 9. II" in the source is written "9.II").
FIGURE_MARKER_RE = re.compile(r"^\[Figure [0-9]+(?:[A-Za-z]|\.[0-9A-Za-z]+)?\](?: .*)?$")
_FIG_CAPTION_RE = re.compile(r"^(?:Figure|Fig\.?)\s*([0-9]+(?:\.\s?(?:[0-9]+|[IVXLivxl]+)\b|[A-Za-z]\b)?)\s*[.:\u2014\u2013-]?\s*(.*)$", re.I)


# Image classification (any EPUB). A "Figure N" label paragraph next to a
# block image makes it a display figure even without a caption class; other
# images become inline images (display equations, symbols) unless they are
# too tall for the text flow. See docs/package-format.md, "Inline images".
FIGURE_LABEL_RE = re.compile(r"^(?:Figure|Fig\.)\s+[\w.]+", re.I)
FIGURE_LABEL_MAX_CHARS = 160    # longer paragraphs are prose that mentions a figure
FIGURE_MIN_H = 150              # an uncaptioned block image this tall is a figure
INLINE_MIN_SRC_PX = 3           # smaller images are spacers


def is_figure_label(text: str) -> bool:
    """A short paragraph that starts with "Figure <number>" ("Figure 9.I",
    "Figure 9. II", "Fig. 3"): the caption of the image next to it."""
    t = clean_text(text or "")
    m = FIGURE_LABEL_RE.match(t)
    return bool(m) and len(t) <= FIGURE_LABEL_MAX_CHARS and any(c.isdigit() for c in m.group(0))


def classify_image(w: int, h: int, block: bool, captioned: bool) -> str:
    """'figure', 'inline' or 'skip' for a decodable w x h source image.

    block: the image stands between paragraphs (not inside one).
    captioned: a "Figure N" label paragraph is next to it."""
    if w < INLINE_MIN_SRC_PX or h < INLINE_MIN_SRC_PX:
        return "skip"
    if captioned and w >= FIGURE_MIN_SRC_PX and h >= FIGURE_MIN_SRC_PX:
        return "figure"
    if block and (h > FIGURE_MIN_H and w >= FIGURE_MIN_SRC_PX or w > INLINE_MAX_SRC_W):
        # too tall for the flow, or so wide that the column would shrink it
        # below legibility: the viewer can zoom it
        return "figure"
    if not block and h > FIGURE_MIN_H and w >= FIGURE_MIN_SRC_PX:
        return "figure"
    return "inline"


def image_size(data: bytes):
    """(w, h) of an encoded image; raises PackError when Pillow is missing
    or the data is not a raster image."""
    try:
        from PIL import Image
    except ImportError:
        raise PackError("figures need Pillow (pip install pillow), or pack with --no-figures")
    import io as _io
    try:
        with Image.open(_io.BytesIO(data)) as im:
            return im.size
    except Exception as exc:
        raise PackError("not a decodable raster image: %s" % exc)


def _rgb565le(im) -> bytes:
    """RGB image -> little-endian RGB565 bytes (r5 g6 b5)."""
    rgb = im.convert("RGB")
    data = rgb.tobytes()
    out = bytearray(len(data) // 3 * 2)
    j = 0
    for i in range(0, len(data), 3):
        r, g, b = data[i], data[i + 1], data[i + 2]
        v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
        out[j] = v & 0xFF
        out[j + 1] = v >> 8
        j += 2
    return bytes(out)


def prepare_figure_image(data: bytes, box_w: int = FIGURE_BOX_W, box_h: int = FIGURE_FIT_H,
                         min_px: int = FIGURE_MIN_SRC_PX) -> dict:
    """Decode an EPUB image and render the device copies.

    1x: fitted inside box_w x box_h keeping the aspect ratio, never upscaled.
    2x: only when the source has more detail than the 1x copy: up to twice the
        1x size (and at most the source size), capped at FIGURE_ZOOM_MAX_BYTES.
        The viewer loads it on demand when the reader zooms in and the heap
        allows; otherwise it scales the 1x copy.
    Transparent pixels are flattened onto white. Raises PackError when Pillow
    is missing or the data is not a decodable raster image."""
    try:
        from PIL import Image
    except ImportError:
        raise PackError("figures need Pillow (pip install pillow), or pack with --no-figures")
    import io as _io
    try:
        im = Image.open(_io.BytesIO(data))
        im.load()
    except Exception as exc:
        raise PackError("not a decodable raster image: %s" % exc)
    if im.mode in ("RGBA", "LA", "PA") or (im.mode == "P" and "transparency" in im.info):
        rgba = im.convert("RGBA")
        bg = Image.new("RGB", rgba.size, (255, 255, 255))
        bg.paste(rgba, mask=rgba.split()[-1])
        im = bg
    else:
        im = im.convert("RGB")
    sw, sh = im.size
    if sw < min_px or sh < min_px:
        raise PackError("image %dx%d is smaller than %d px (decoration)" % (sw, sh, min_px))
    f1 = min(1.0, box_w / sw, box_h / sh)
    w1 = max(1, min(box_w, int(round(sw * f1))))
    h1 = max(1, min(box_h, int(round(sh * f1))))
    px1 = _rgb565le(im if (w1, h1) == (sw, sh) else im.resize((w1, h1), Image.Resampling.LANCZOS))
    out = {"w": w1, "h": h1, "px": px1, "w2": 0, "h2": 0, "px2": None, "src_w": sw, "src_h": sh}
    if f1 < 1.0:
        f2 = min(2.0 * f1, 1.0, FIGURE_ZOOM_MAX_W / sw, FIGURE_ZOOM_MAX_H / sh)
        if sw * sh * f2 * f2 * 2 > FIGURE_ZOOM_MAX_BYTES:
            f2 = math.sqrt(FIGURE_ZOOM_MAX_BYTES / (2.0 * sw * sh))
        w2 = int(sw * f2)
        h2 = int(sh * f2)
        if w2 * h2 * 2 > FIGURE_ZOOM_MAX_BYTES:
            w2 -= 1
            h2 = int(sh * w2 / sw)
        if w2 >= int(w1 * 1.25) and h2 >= int(h1 * 1.25):
            out.update(w2=w2, h2=h2, px2=_rgb565le(im.resize((w2, h2), Image.Resampling.LANCZOS)))
    return out


def figure_caption(caption: str, alt: str, running: int):
    """(number, short caption) for a marker line. The number comes from a
    'Figure N' prefix of the caption (or alt text), else the running count."""
    num = None
    short = ""
    for txt in (caption or "", alt or ""):
        t = clean_text(txt)
        if not t:
            continue
        m = _FIG_CAPTION_RE.match(t)
        if m:
            if num is None:
                num = re.sub(r"\s+", "", m.group(1))
            t = m.group(2).strip()
        if t and not short:
            short = t
    if num is None:
        num = str(running)
    if short:
        first = split_sentences(short)
        short = clean_text(first[0]) if first else short
        if len(short) > FIGURE_CAPTION_CHARS:
            cut = short[:FIGURE_CAPTION_CHARS]
            sp = cut.rfind(" ")
            if sp >= FIGURE_CAPTION_CHARS // 2:
                cut = cut[:sp]
            short = cut.rstrip(" ,;:.-\u2014\u2013") + "\u2026"
        short = short.rstrip()
    return num, short


def figure_marker_line(num: str, short: str) -> str:
    return ("[Figure %s] %s" % (num, short)).strip() if short else "[Figure %s]" % num


def write_figure_files(pkg_dir: str, index: int, fig: dict) -> dict:
    """Write images/fig-NNN.bin (+ -2x) and return the .figs row fields."""
    img_dir = os.path.join(pkg_dir, "images")
    os.makedirs(img_dir, exist_ok=True)
    rel = "images/fig-%03d.bin" % index
    with open(os.path.join(pkg_dir, rel), "wb") as f:
        f.write(fig["px"])
    row = {"file": rel, "w": fig["w"], "h": fig["h"], "file2x": "", "w2": 0, "h2": 0}
    if fig.get("px2"):
        rel2 = "images/fig-%03d-2x.bin" % index
        with open(os.path.join(pkg_dir, rel2), "wb") as f:
            f.write(fig["px2"])
        row.update(file2x=rel2, w2=fig["w2"], h2=fig["h2"])
    return row


def format_figs(rows: list) -> str:
    out = []
    for r in rows:
        cols = [r["text_id"], r["file"], str(r["w"]), str(r["h"])]
        if r.get("file2x"):
            cols += [r["file2x"], str(r["w2"]), str(r["h2"])]
        out.append("\t".join(cols) + "\n")
    return "".join(out)


def figures_book_block(count: int) -> dict:
    return {"format": "rgb565le", "count": count, "max_w": FIGURE_BOX_W, "max_h": FIGURE_BOX_H,
            "zoom_max_bytes": FIGURE_ZOOM_MAX_BYTES}

# ---- Inline images (equations, symbols, small pictures in the text flow) ----
# An inline image becomes one marker line "[Image N]" (N counts per chapter,
# no cue: never narrated, never highlighted) placed where the image stood, a
# row in chapters/chNN.imgs and a packed ink-coverage bitmap under images/.
# The reader draws it as an image row in the page flow at its natural size.

INLINE_COL_W = 208              # text column the rows are fitted to
INLINE_MAX_H = 160              # cap: taller rows would crowd a 266 px page
INLINE_MAX_SRC_W = 364          # wider block images would shrink below 0.57x: a figure instead
INLINE_MAX_PER_CHAPTER = 128    # device table size (ui/ra_inline.h RA_INLINE_MAX)
INLINE_MARKER_RE = re.compile(r"^\[Image [0-9]+\]$")
INLINE_FORMAT = "ink-gray-packed"


def inline_marker_line(k: int) -> str:
    return "[Image %d]" % k


def inline_stride(w: int, bpp: int) -> int:
    return (w * bpp + 7) // 8


def prepare_inline_image(data: bytes, col_w: int = INLINE_COL_W, max_h: int = INLINE_MAX_H) -> dict:
    """Decode an EPUB image into a packed ink-coverage bitmap.

    The image is flattened onto white, converted to gray and scaled to its
    natural size (1:1) unless wider than col_w or taller than max_h. Each
    pixel stores ink coverage (0 = paper, max = full ink), so the reader can
    draw it in the theme's ink on the theme's paper (dark mode inverts it).
    4 bits per pixel; 1 bit when only paper and full ink remain. Rows are
    packed MSB first, each padded to a whole byte."""
    try:
        from PIL import Image
    except ImportError:
        raise PackError("inline images need Pillow (pip install pillow), or pack with --no-figures")
    import io as _io
    try:
        im = Image.open(_io.BytesIO(data))
        im.load()
    except Exception as exc:
        raise PackError("not a decodable raster image: %s" % exc)
    if im.mode in ("RGBA", "LA", "PA") or (im.mode == "P" and "transparency" in im.info):
        rgba = im.convert("RGBA")
        bg = Image.new("RGB", rgba.size, (255, 255, 255))
        bg.paste(rgba, mask=rgba.split()[-1])
        im = bg
    gray = im.convert("L")
    sw, sh = gray.size
    f = min(1.0, col_w / sw, max_h / sh)
    w = max(1, min(col_w, int(round(sw * f))))
    h = max(1, min(max_h, int(round(sh * f))))
    if (w, h) != (sw, sh):
        gray = gray.resize((w, h), Image.Resampling.LANCZOS)
    raw = gray.tobytes()
    # ink coverage, 0..15; light JPEG noise around the glyphs becomes paper
    levels = []
    for v in raw:
        ink = 255 - v
        levels.append(0 if ink < 24 else min(15, (ink * 15 + 127) // 255))
    bpp = 1 if all(q in (0, 15) for q in levels) else 4
    stride = inline_stride(w, bpp)
    out = bytearray(stride * h)
    for y in range(h):
        row = levels[y * w:(y + 1) * w]
        base = y * stride
        if bpp == 4:
            for x, q in enumerate(row):
                out[base + (x >> 1)] |= q << (4 if not (x & 1) else 0)
        else:
            for x, q in enumerate(row):
                if q:
                    out[base + (x >> 3)] |= 0x80 >> (x & 7)
    return {"w": w, "h": h, "bpp": bpp, "px": bytes(out), "src_w": sw, "src_h": sh}


def write_inline_files(pkg_dir: str, state: dict, img: dict) -> dict:
    """Write images/inl-NNNN.bin once per source image (state["files"] maps
    the source to its row) and return the .imgs row fields."""
    files = state.setdefault("files", {})
    key = img.get("src") or id(img)
    if key in files:
        return dict(files[key])
    n = len(files) + 1
    rel = "images/inl-%04d.bin" % n
    os.makedirs(os.path.join(pkg_dir, "images"), exist_ok=True)
    with open(os.path.join(pkg_dir, rel), "wb") as fh:
        fh.write(img["px"])
    row = {"file": rel, "w": img["w"], "h": img["h"], "bpp": img["bpp"]}
    files[key] = row
    state["bytes"] = state.get("bytes", 0) + len(img["px"])
    return dict(row)


def format_imgs(rows: list) -> str:
    return "".join("%s\t%s\t%d\t%d\t%d\n" % (r["text_id"], r["file"], r["w"], r["h"], r["bpp"]) for r in rows)


def inline_imgs_path(text_rel: str) -> str:
    """Readers find a chapter's inline index next to its text file."""
    return re.sub(r"\.txt$", "", text_rel) + ".imgs"


def inline_book_block(count: int, files: int) -> dict:
    return {"format": INLINE_FORMAT, "count": count, "files": files,
            "max_w": INLINE_COL_W, "max_h": INLINE_MAX_H}


def write_chapter_inline(pkg_dir: str, cid: str, text_rel: str, items: list, state: dict,
                         mc: dict, report: list) -> int:
    """Write one chapter's inline images (shared files deduplicated through
    state) and its .imgs index; set the manifest keys. Returns the count."""
    rows = []
    for it in items:
        row = write_inline_files(pkg_dir, state, it["image"])
        row["text_id"] = make_text_id(cid, it["line"])
        rows.append(row)
        report.append({"chapter": cid, "line": it["line"], "source": it.get("src"), "file": row["file"],
                       "w": row["w"], "h": row["h"], "bpp": row["bpp"]})
    rel = inline_imgs_path(text_rel)
    _write_text(os.path.join(pkg_dir, *rel.split("/")), format_imgs(rows))
    mc["inline_images"] = rel
    mc["inline_image_count"] = len(rows)
    return len(rows)


def _format_chapter_text(paragraphs: list) -> str:
    paras = []
    for para in paragraphs:
        lines = [clean_text(s) for s in para if clean_text(s)]
        if lines:
            paras.append("\n".join(lines))
    return "\n\n".join(paras) + "\n" if paras else ""


def _format_cues(rows: list) -> str:
    return "".join("%s\t%d\t%d\t%s\n" % (tid, s, e, kind) for (tid, s, e, kind) in rows)


def _write_text(path: str, text: str):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def _write_json(path: str, obj):
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(obj, f, ensure_ascii=False, indent=2)
        f.write("\n")


# ---- In-book search index (search.idx, docs/package-format.md) -------------
# Built offline so the Nano never scans the book's text. A sorted word table
# (ASCII-folded, lowercase a-z0-9 runs of at least 2 characters, cut to
# SEARCH_WORD_MAX) with one posting list of book-wide line ids per word. A
# line id is chapter_base[c] + the 0-based index of the line among the
# chapter's non-empty text lines (figure and image marker lines are counted
# but never indexed). Little-endian:
#   0  "RASX"   4  u16 version (1)   6  u16 chapters
#   8  u32 words   12 u32 lines (total)
#   16 u32 off_chapters: (chapters + 1) x u32 first line id (last = lines)
#   20 u32 off_blocks:   ceil(words / 16) x (u32 word offset, u32 posting
#                        offset), relative to off_words / off_postings
#   24 u32 off_words:    16 words per block, front-coded: u8 bytes shared
#                        with the previous word of the block (0 for the
#                        first), the rest of the word, NUL
#   28 u32 off_postings: per word in table order: varint (count << 1 |
#                        dense); dense: a ceil(lines / 8) byte bitmap (bit
#                        i & 7 of byte i >> 3), else count varint deltas
SEARCH_INDEX_FILE = "search.idx"
SEARCH_INDEX_FORMAT = "rasx1"
SEARCH_WORD_MIN = 2
SEARCH_WORD_MAX = 24
SEARCH_BLOCK = 16
SEARCH_INDEX_MAX_BYTES = 1024 * 1024
_SEARCH_WORD_RE = re.compile(r"[a-z0-9]+")
_SEARCH_MARKER_RE = re.compile(r"^\[(Figure|Image) [^\]]*\]")


def search_words(line: str) -> set:
    """Words of one text line as the index stores them: accents folded to
    ASCII, apostrophes dropped (don't -> dont), lowercase a-z0-9 runs."""
    t = unicodedata.normalize("NFKD", line)
    t = t.replace("'", "").replace("\u2019", "").replace("\u02bc", "")
    t = t.encode("ascii", "ignore").decode("ascii").lower()
    return {w[:SEARCH_WORD_MAX] for w in _SEARCH_WORD_RE.findall(t) if len(w) >= SEARCH_WORD_MIN}


def _varint(n: int) -> bytes:
    out = bytearray()
    while True:
        b = n & 0x7F
        n >>= 7
        if n:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def build_search_index(chapter_lines: list) -> bytes:
    """chapter_lines: per chapter, its non-empty text lines in file order."""
    postings = {}
    bases = []
    gid = 0
    for lines in chapter_lines:
        bases.append(gid)
        for line in lines:
            if not _SEARCH_MARKER_RE.match(line):
                for w in search_words(line):
                    postings.setdefault(w, []).append(gid)
            gid += 1
    bases.append(gid)
    nbits = (gid + 7) // 8
    words = sorted(postings, key=lambda w: w.encode("ascii"))
    blocks = bytearray()
    wbytes = bytearray()
    post = bytearray()
    prev = b""
    for k, w in enumerate(words):
        wb = w.encode("ascii")
        if k % SEARCH_BLOCK == 0:
            blocks += struct.pack("<II", len(wbytes), len(post))
            prev = b""
        shared = 0
        while shared < min(len(prev), len(wb), 255) and prev[shared] == wb[shared]:
            shared += 1
        wbytes += bytes([shared]) + wb[shared:] + b"\0"
        prev = wb
        ids = postings[w]
        deltas = bytearray()
        last = 0
        for i in ids:
            deltas += _varint(i - last)
            last = i
        if nbits < len(deltas):
            bm = bytearray(nbits)
            for i in ids:
                bm[i >> 3] |= 1 << (i & 7)
            post += _varint(len(ids) << 1 | 1) + bytes(bm)
        else:
            post += _varint(len(ids) << 1) + bytes(deltas)
    off_ch = 32
    off_blocks = off_ch + 4 * len(bases)
    off_words = off_blocks + len(blocks)
    off_post = off_words + len(wbytes)
    head = b"RASX" + struct.pack("<HHIIIIII", 1, len(chapter_lines), len(words), gid,
                                 off_ch, off_blocks, off_words, off_post)
    return head + struct.pack("<%dI" % len(bases), *bases) + bytes(blocks) + bytes(wbytes) + bytes(post)


def parse_search_index(data: bytes) -> dict:
    """Inverse of build_search_index (validation and tests)."""
    if len(data) < 32 or data[:4] != b"RASX":
        raise PackError("search.idx: bad magic")
    ver, nch, nw, nlines, off_ch, off_b, off_w, off_p = struct.unpack_from("<HHIIIIII", data, 4)
    if ver != 1:
        raise PackError("search.idx: unsupported version %d" % ver)
    nblocks = (nw + SEARCH_BLOCK - 1) // SEARCH_BLOCK
    if not (32 <= off_ch <= off_b <= off_w <= off_p <= len(data)) or off_ch + 4 * (nch + 1) != off_b \
            or off_b + 8 * nblocks != off_w:
        raise PackError("search.idx: bad section offsets")
    bases = list(struct.unpack_from("<%dI" % (nch + 1), data, off_ch))
    if bases[0] != 0 or bases[-1] != nlines or any(a > b for a, b in zip(bases, bases[1:])):
        raise PackError("search.idx: bad chapter line table")
    nbits = (nlines + 7) // 8
    words = {}
    order = []
    wp, pp = off_w, off_p

    def rd():
        nonlocal pp
        v = shift = 0
        while True:
            if pp >= len(data):
                raise PackError("search.idx: posting runs past the end")
            b = data[pp]
            pp += 1
            v |= (b & 0x7F) << shift
            shift += 7
            if not b & 0x80:
                return v
    prev = b""
    for k in range(nw):
        if k % SEARCH_BLOCK == 0:
            bw, bp = struct.unpack_from("<II", data, off_b + 8 * (k // SEARCH_BLOCK))
            if off_w + bw != wp or off_p + bp != pp:
                raise PackError("search.idx: block %d offsets do not match" % (k // SEARCH_BLOCK))
            prev = b""
        shared = data[wp]
        end = data.index(b"\0", wp + 1, off_p)
        wb = prev[:shared] + data[wp + 1:end]
        if shared > len(prev) or (order and wb <= order[-1]):
            raise PackError("search.idx: words not sorted")
        wp = end + 1
        prev = wb
        order.append(wb)
        h = rd()
        n, dense = h >> 1, h & 1
        ids = []
        if dense:
            if pp + nbits > len(data):
                raise PackError("search.idx: bitmap runs past the end")
            ids = [i for i in range(nlines) if data[pp + (i >> 3)] >> (i & 7) & 1]
            pp += nbits
            if len(ids) != n:
                raise PackError("search.idx: bitmap count mismatch")
        else:
            cur = 0
            for _ in range(n):
                cur += rd()
                if cur >= nlines:
                    raise PackError("search.idx: line id out of range")
                ids.append(cur)
        words[wb.decode("ascii")] = ids
    if wp != off_p or pp != len(data):
        raise PackError("search.idx: trailing bytes")
    return {"chapters": nch, "lines": nlines, "bases": bases, "words": words}


def _chapter_text_lines(pkg_dir: str, rel: str) -> list:
    with open(os.path.join(pkg_dir, rel), encoding="utf-8") as f:
        return [ln.strip() for ln in f.read().split("\n") if ln.strip()]


def write_search_index(pkg_dir: str, manifest: dict) -> dict:
    """Build search.idx from the package's chapter files and record it in
    manifest["book"]["search"] (the caller writes the manifest)."""
    chapters = sorted(manifest["chapters"], key=lambda c: c["order"])
    data = build_search_index([_chapter_text_lines(pkg_dir, c["text"]) for c in chapters])
    with open(os.path.join(pkg_dir, SEARCH_INDEX_FILE), "wb") as f:
        f.write(data)
    nw = struct.unpack_from("<I", data, 8)[0]
    block = {"file": SEARCH_INDEX_FILE, "format": SEARCH_INDEX_FORMAT, "bytes": len(data), "words": nw}
    manifest["book"]["search"] = block
    return block


def validate_search_index(pkg_dir: str, manifest: dict):
    """A book.search block must name a search.idx that matches the text."""
    block = manifest["book"].get("search")
    if block is None:
        return None
    if not isinstance(block, dict) or block.get("file") != SEARCH_INDEX_FILE \
            or block.get("format") != SEARCH_INDEX_FORMAT:
        raise PackError("book.search: expected {'file': %r, 'format': %r, ...}" % (SEARCH_INDEX_FILE, SEARCH_INDEX_FORMAT))
    path = os.path.join(pkg_dir, SEARCH_INDEX_FILE)
    if not os.path.isfile(path):
        raise PackError("book.search: %s is missing" % SEARCH_INDEX_FILE)
    with open(path, "rb") as f:
        data = f.read()
    if block.get("bytes") != len(data):
        raise PackError("book.search: bytes %r does not match the file (%d)" % (block.get("bytes"), len(data)))
    if len(data) > SEARCH_INDEX_MAX_BYTES:
        raise PackError("search.idx: larger than %d bytes" % SEARCH_INDEX_MAX_BYTES)
    idx = parse_search_index(data)
    chapters = sorted(manifest["chapters"], key=lambda c: c["order"])
    want = build_search_index([_chapter_text_lines(pkg_dir, c["text"]) for c in chapters])
    if want != data:
        raise PackError("search.idx: stale (does not match the chapter text); rebuild with 'readalong_pack.py index'")
    return {"bytes": len(data), "words": len(idx["words"]), "lines": idx["lines"]}


def cmd_index(args) -> int:
    manifest_path = os.path.join(args.dir, "manifest.json")
    manifest = _read_json(manifest_path, "manifest")
    block = write_search_index(args.dir, manifest)
    _write_json(manifest_path, manifest)
    print("search index: %s %d bytes, %d words" % (block["file"], block["bytes"], block["words"]))
    return 0


def insert_figure_markers(doc_figures, paragraphs, read_image, state: dict, warnings: list, cid: str,
                          inline: list = None):
    """Put one marker paragraph before each image's paragraph.

    Each image is classified (classify_image): a display figure gets a
    "[Figure N] caption" marker and the RGB565 viewer copies; when the caller
    passes an `inline` list, an equation/symbol image gets an "[Image K]" line
    instead (its packed bitmap is appended to `inline` as {"line", "image",
    "src"}). Without `inline` every image is a figure, as before.

    read_image(path) -> bytes (KeyError/OSError when missing). state carries
    the running figure number across chapters ("running") and the skip list.
    Returns (new_paragraphs, [{"line", "image"}]) in reading order."""
    out = [list(p) for p in paragraphs]
    figs = []
    used = set(normalize_text(s) for p in out for s in p)
    shift = 0
    for f in doc_figures:
        src = f.get("path")
        if not src:
            state["skipped"].append({"chapter": cid, "src": f.get("src"), "reason": "unsafe or external path"})
            continue
        try:
            data = f["data"] if f.get("data") is not None else read_image(src)
        except (KeyError, OSError, PackError):
            state["skipped"].append({"chapter": cid, "src": src, "reason": "image not in EPUB"})
            continue
        if state.get("no_pillow"):
            state["skipped"].append({"chapter": cid, "src": src, "reason": "Pillow is not installed"})
            continue
        kind = "figure"
        if inline is not None:
            try:
                w, h = image_size(data)
            except PackError as exc:
                reason = str(exc)
                if "Pillow" in reason:
                    state["no_pillow"] = True
                    reason = "Pillow is not installed"
                    warnings.append("figures left out: Pillow is not installed (pip install pillow); "
                                    "pass --no-figures to silence this")
                state["skipped"].append({"chapter": cid, "src": src, "reason": reason})
                continue
            captioned = bool(f.get("caption")) or is_figure_label(f.get("alt", ""))
            kind = "figure" if f.get("data") is not None else classify_image(w, h, block=f.get("block", True), captioned=captioned)
        if kind == "skip":
            state["skipped"].append({"chapter": cid, "src": src, "reason": "decoration"})
            continue
        at = min(len(out), max(0, int(f.get("para", 0)) + shift))
        if kind == "inline":
            if len(inline) >= INLINE_MAX_PER_CHAPTER:
                state["skipped"].append({"chapter": cid, "src": src, "reason": "more than %d inline images in chapter" % INLINE_MAX_PER_CHAPTER})
                continue
            try:
                img = prepare_inline_image(data)
            except PackError as exc:
                state["skipped"].append({"chapter": cid, "src": src, "reason": str(exc)})
                continue
            k = len(inline) + 1
            line = inline_marker_line(k)
            while normalize_text(line) in used:
                k += 1
                line = inline_marker_line(k)
            used.add(normalize_text(line))
            if not f.get("block", True) and at > 0:
                # inside a sentence: the row stays in that paragraph, and the
                # text after the image continues it
                out[at - 1].append(line)
                if f.get("cont") and at < len(out):
                    out[at - 1].extend(out.pop(at))
                    shift -= 1
            else:
                out.insert(at, [line])
                shift += 1
            inline.append({"line": line, "image": dict(img, src=src), "src": src})
            continue
        if len(figs) >= FIGURE_MAX_PER_CHAPTER:
            state["skipped"].append({"chapter": cid, "src": f.get("src"), "reason": "more than %d figures in chapter" % FIGURE_MAX_PER_CHAPTER})
            continue
        try:
            img = prepare_figure_image(data, min_px=INLINE_MIN_SRC_PX if inline is not None else FIGURE_MIN_SRC_PX)
        except PackError as exc:
            if "Pillow" in str(exc):
                # Pack the book without figures, as before F2 and as
                # tools/duet_pack.py does; warn once, list every skip.
                state["no_pillow"] = True
                warnings.append("figures left out: Pillow is not installed (pip install pillow); "
                                "pass --no-figures to silence this")
                state["skipped"].append({"chapter": cid, "src": src, "reason": "Pillow is not installed"})
                continue
            state["skipped"].append({"chapter": cid, "src": src, "reason": str(exc)})
            continue
        state["running"] += 1
        num, short = figure_caption(f.get("caption", ""), f.get("alt", ""), state["running"])
        line = figure_marker_line(num, short)
        k = 2
        while normalize_text(line) in used:
            line = figure_marker_line(num, (short + " (%d)" % k).strip())
            k += 1
        used.add(normalize_text(line))
        out.insert(at, [line])
        shift += 1
        figs.append({"line": line, "image": img, "src": src})
    return out, figs


def cmd_pack(args, *, stream=None) -> int:
    mode_smil = bool(args.smil)
    if mode_smil == bool(args.alignment):
        raise PackError("pack requires exactly one of --alignment FILE or --smil / --epub-overlays")
    epub_path = args.epub
    audio_path = args.audio
    if not os.path.isfile(epub_path):
        raise PackError("EPUB not found: %s" % epub_path)
    if not os.path.isfile(audio_path):
        raise PackError("audio file not found: %s" % audio_path)
    audio_ext = os.path.splitext(audio_path)[1].lower()
    if audio_ext in (".m4p", ".aax", ".aa"):
        raise PackError(
            "DRM-protected audio is not supported (%s); supply a DRM-free audio file"
            % os.path.basename(audio_path)
        )
    audio_id = _validate_audio_id(args.audio_id)
    audio_name = _validate_audio_name(args.audio_file_name or os.path.basename(audio_path))
    book_id = slugify_book_id(args.book_id)
    duration_ms = resolve_pack_duration(audio_path, args.duration_ms)
    audio_sha = sha256_file(audio_path)
    epub_sha = sha256_file(epub_path)
    book = read_epub(epub_path, getattr(args, "heading_lines", False))
    if not book.chapters:
        raise PackError("EPUB %s has no narratable spine chapters (no XHTML text found)" % epub_path)

    chapter_map = load_chapter_map(args.chapter_map)
    warnings = []
    used_map_keys = set()
    want_figures = getattr(args, "figures", True)
    fig_state = {"running": 0, "skipped": []}
    epub_zip = zipfile.ZipFile(epub_path)

    smil_cues = {}
    if mode_smil:
        align_source = "media-overlay"
        smil_cues, smil_audio_paths = parse_smil_overlays(book, epub_path)
        if smil_audio_paths and posixpath.basename(smil_audio_paths[0]) != os.path.basename(audio_path):
            msg = (
                "SMIL audio %r differs from --audio %r; clip times are assumed to be in the --audio media clock"
                % (smil_audio_paths[0], os.path.basename(audio_path))
            )
            warnings.append(msg)
        align_by_source = None
    else:
        align_source = args.alignment_source or "manual"
        if align_source not in ALIGNMENT_SOURCES:
            raise PackError("invalid --alignment-source %r" % align_source)
        align_list = load_alignment_file(args.alignment, allow_repeats=getattr(args, "dedupe_sentences", False))
        align_by_source = {c["source"]: c for c in align_list}
        book_sources = {ch.source for ch in book.chapters}
        for src in align_by_source:
            if src not in book_sources:
                raise PackError(
                    "alignment chapter source %r is not a narratable spine chapter of this EPUB "
                    "(wrong edition or stale alignment?)" % src
                )

    title = clean_text(args.title or "") or clean_text(book.title) or "Untitled"
    author = clean_text(args.author or "") or clean_text(book.author) or "Unknown"
    language = clean_text(book.language) or "en"

    pkg_chapters = []
    report_chapters = []
    skipped_chapters = []
    chapters_without_cues = []

    for ci, item in enumerate(book.chapters):
        order = ci + 1
        cid = chapter_id_for(order)
        source = item.source
        cm = None
        if source in chapter_map:
            cm = chapter_map[source]
            used_map_keys.add(source)
        elif posixpath.basename(source) in chapter_map:
            cm = chapter_map[posixpath.basename(source)]
            used_map_keys.add(posixpath.basename(source))
        title_override = clean_text(cm["title"]) if (cm and cm.get("title")) else ""
        ch_title = title_override or item.title or ("Chapter %d" % order)
        skip_reason = None
        if cm and cm.get("skip"):
            skip_reason = "chapter-map"
        if not mode_smil and source not in align_by_source and skip_reason is None:
            skip_reason = "not in alignment"
        sentences = list(item.doc.sentences)
        paragraphs_for_chapter = [list(p) for p in item.doc.paragraphs]
        chapter_figs = []
        chapter_inline = []
        if want_figures and item.doc.figures and skip_reason is None:
            paragraphs_for_chapter, chapter_figs = insert_figure_markers(
                item.doc.figures, paragraphs_for_chapter, epub_zip.read, fig_state, warnings, cid,
                inline=chapter_inline)
            sentences = [s for p in paragraphs_for_chapter for s in p]
        duplicate_sentences = []
        if getattr(args, "dedupe_sentences", False):
            # Real trade EPUBs sometimes repeat an epigraph/attribution line in one
            # chapter. Text IDs are content-derived, so keep the first occurrence and
            # flag the repeats instead of refusing the whole book.
            seen_norm = set()
            deduped_sentences, deduped_paragraphs = [], []
            # Walk the figure-marked paragraphs, not item.doc.paragraphs:
            # the marker lines must survive or .figs rows point at nothing.
            for para in paragraphs_for_chapter:
                kept_para = []
                for s in para:
                    n = normalize_text(s)
                    if n in seen_norm:
                        duplicate_sentences.append(s)
                        continue
                    seen_norm.add(n)
                    kept_para.append(s)
                    deduped_sentences.append(s)
                if kept_para:
                    deduped_paragraphs.append(kept_para)
            sentences = deduped_sentences
            paragraphs_for_chapter = deduped_paragraphs
            if duplicate_sentences:
                warnings.append(
                    "chapter %s: skipped %d repeated sentence(s) whose normalized text is identical"
                    % (cid, len(duplicate_sentences))
                )
        sent_ids = [make_text_id(cid, s) for s in sentences]
        repeat_slots = Counter(make_text_id(cid, s) for s in duplicate_sentences)
        id_to_idx = {}
        for idx, sid in enumerate(sent_ids):
            if sid in id_to_idx:
                raise PackError(
                    "chapter %s: text ID collision (%s) - two sentence lines normalize to the same text; cannot pack"
                    % (cid, sid)
                )
            id_to_idx[sid] = idx
        if skip_reason is not None:
            skipped_chapters.append({"source": source, "title": ch_title, "reason": skip_reason})
            continue
        rows = []
        narr_unm = []
        if mode_smil:
            for c in smil_cues.get(source, []):
                if c["text_id"] not in id_to_idx:
                    raise PackError("internal error: SMIL cue %s not found in chapter %s" % (c["text_id"], cid))
                rows.append((c["text_id"], c["start_ms"], c["end_ms"], "text"))
        else:
            ach = align_by_source[source]
            for c in ach["cues"]:
                if c["text_id"] not in id_to_idx:
                    raise PackError(
                        "alignment cue text_id %r not found in EPUB chapter %r (%s); "
                        "alignment was made for a different edition of this book or is stale"
                        % (c["text_id"], source, cid)
                    )
                rows.append((c["text_id"], c["start_ms"], c["end_ms"], "text"))
            for u in ach["narration_unmatched"]:
                rows.append(("-", u["start_ms"], u["end_ms"], "unmatched"))
                narr_unm.append({"start_ms": u["start_ms"], "end_ms": u["end_ms"]})
        rows.sort(key=lambda r: (r[1], r[2], 0 if r[3] == "text" else 1, r[0]))
        prev = None
        seen_text = set()
        for (tid, s, e, kind) in rows:
            if s < 0:
                raise PackError("chapter %s: negative cue start_ms %d" % (cid, s))
            if e <= s:
                raise PackError("chapter %s: backwards/zero-length cue %s %d..%d ms" % (cid, tid, s, e))
            if e > duration_ms:
                raise PackError(
                    "chapter %s: cue %s (%d..%d ms) exceeds audio duration %d ms; "
                    "wrong audio file, wrong --duration-ms, or alignment for another edition/recording?"
                    % (cid, tid, s, e, duration_ms)
                )
            if prev is not None and s < prev[2]:
                raise PackError(
                    "chapter %s: overlapping cues (%s %d..%d ms and %s %d..%d ms)"
                    % (cid, prev[0], prev[1], prev[2], tid, s, e)
                )
            if kind == "text":
                if tid in seen_text:
                    if not repeat_slots[tid]:
                        raise PackError("chapter %s: duplicate text cue for %s" % (cid, tid))
                    repeat_slots[tid] -= 1
                seen_text.add(tid)
            prev = (tid, s, e)
        ch_start = rows[0][1] if rows else 0
        ch_end = max(r[2] for r in rows) if rows else 0
        narrated = len(seen_text)
        # Figure marker lines are text rows but never narrated: keep them out
        # of the coverage denominator and out of unmatched_epub.
        marker_lines = set(fg["line"] for fg in chapter_figs)
        inline_lines = set(im["line"] for im in chapter_inline)
        unmatched_epub_texts = [s for idx, s in enumerate(sentences)
                                if sent_ids[idx] not in seen_text and s not in marker_lines
                                and s not in inline_lines]
        rc = {
            "id": cid,
            "order": order,
            "source": source,
            "title": ch_title,
            "sentences": len(sentences) - len(marker_lines) - len(inline_lines),
            "figure_markers": len(marker_lines),
            "inline_images": len(inline_lines),
            "narrated_sentences": narrated,
            "unmatched_epub": unmatched_epub_texts,
            "narration_unmatched": narr_unm,
            "start_ms": ch_start,
            "end_ms": ch_end,
        }
        report_chapters.append(rc)
        if narrated == 0:
            chapters_without_cues.append({"id": cid, "source": source, "title": ch_title})
        if len(sentences) > RA_MAX_SENTENCES:
            warnings.append(
                "chapter %s has %d sentences (core engine RA_MAX_SENTENCES is %d)" % (cid, len(sentences), RA_MAX_SENTENCES)
            )
        if len(rows) > RA_MAX_CUES:
            warnings.append("chapter %s has %d cue rows (core engine RA_MAX_CUES is %d)" % (cid, len(rows), RA_MAX_CUES))
        if len(ch_title.encode("utf-8")) > 95:
            warnings.append("chapter %s title exceeds 95 UTF-8 bytes (core RA_TITLE_CAP is 96)" % cid)
        pkg_chapters.append(
            {
                "id": cid,
                "order": order,
                "source": source,
                "title": ch_title,
                "sentences": sentences,
                "paragraphs": paragraphs_for_chapter,
                "duplicate_sentences": duplicate_sentences,
                "rows": rows,
                "start_ms": ch_start,
                "end_ms": ch_end,
                "narrated": narrated,
                "figures": chapter_figs,
                "inline": chapter_inline,
            }
        )

    for key in chapter_map:
        if key not in used_map_keys:
            warnings.append("chapter-map key %r did not match any narratable spine chapter" % key)
    if not pkg_chapters:
        raise PackError("no chapters left to pack (every chapter was skipped or missing from the alignment)")
    if len(title.encode("utf-8")) > 95:
        warnings.append("book title exceeds 95 UTF-8 bytes (core RA_TITLE_CAP is 96)")
    if len(author.encode("utf-8")) > 95:
        warnings.append("book author exceeds 95 UTF-8 bytes (core RA_AUTHOR_CAP is 96)")

    # Chapter ranges must not overlap within the single audio file.
    nonempty = sorted([c for c in pkg_chapters if c["rows"]], key=lambda c: (c["start_ms"], c["end_ms"], c["order"]))
    for a, b in zip(nonempty, nonempty[1:]):
        if b["start_ms"] < a["end_ms"]:
            raise PackError(
                "chapter time ranges overlap in audio %r: %s (%d..%d ms) and %s (%d..%d ms); "
                "check alignment chapter order/timestamps" % (audio_id, a["id"], a["start_ms"], a["end_ms"], b["id"], b["start_ms"], b["end_ms"])
            )

    out_dir = args.out
    chap_dir = os.path.join(out_dir, "chapters")
    audio_dir = os.path.join(out_dir, "audio")
    os.makedirs(chap_dir, exist_ok=True)
    audio_rel = "audio/%s" % audio_name
    copied = False
    if args.copy_audio:
        os.makedirs(audio_dir, exist_ok=True)
        dst = os.path.join(audio_dir, audio_name)
        same = False
        if os.path.exists(dst):
            try:
                same = os.path.samefile(audio_path, dst)
            except OSError:
                same = False
        if not same:
            shutil.copyfile(audio_path, dst)
            copied = True
    elif stream is None:
        warnings.append(
            "audio was not copied (pass --copy-audio); manifest declares %r - place the DRM-free audio there before validate" % audio_rel
        )

    manifest_chapters = []
    fig_total = 0
    fig_report = []
    inl_total, inl_state, inl_report = 0, {}, []
    rich_by_file, rich_total, notes_total = None, 0, 0
    if getattr(args, "rich", True):
        # F5: emphasis, block kinds and footnotes (tools/epub_rich.py). Optional:
        # any failure packs the book plain.
        try:
            sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
            import epub_images as _ei  # noqa: E402
            import epub_rich as _er  # noqa: E402
            rich_by_file = {}
            for p in _ei.scan(epub_path, rich=True)[0]:
                rich_by_file.setdefault(p["file"], []).append(p)
        except Exception as exc:  # noqa: BLE001
            warnings.append("rich text left out: %s" % exc)
            rich_by_file = None
    for c in pkg_chapters:
        text_rel = "chapters/%s.txt" % c["id"]
        cues_rel = "chapters/%s.cues" % c["id"]
        _write_text(os.path.join(out_dir, "chapters", "%s.txt" % c["id"]), _format_chapter_text(c["paragraphs"]))
        _write_text(os.path.join(out_dir, "chapters", "%s.cues" % c["id"]), _format_cues(c["rows"]))
        mc = {
            "id": c["id"],
            "order": c["order"],
            "title": c["title"],
            "text": text_rel,
            "cues": cues_rel,
            "audio_id": audio_id,
            "start_ms": c["start_ms"],
            "end_ms": c["end_ms"],
            "sentences": len(c["sentences"]),
            "narrated_sentences": c["narrated"],
        }
        if c.get("figures"):
            rows_f = []
            for fg in c["figures"]:
                fig_total += 1
                row = write_figure_files(out_dir, fig_total, fg["image"])
                row["text_id"] = make_text_id(c["id"], fg["line"])
                rows_f.append(row)
                fig_report.append({"chapter": c["id"], "line": fg["line"], "source": fg["src"],
                                   "w": row["w"], "h": row["h"], "w2": row["w2"], "h2": row["h2"]})
            figs_rel = "chapters/%s.figs" % c["id"]
            _write_text(os.path.join(out_dir, "chapters", "%s.figs" % c["id"]), format_figs(rows_f))
            mc["figures"] = figs_rel
            mc["figure_count"] = len(rows_f)
        if c.get("inline"):
            inl_total += write_chapter_inline(out_dir, c["id"], text_rel, c["inline"], inl_state, mc, inl_report)
        if rich_by_file and rich_by_file.get(c["source"]):
            lines = [[clean_text(s) for s in para if clean_text(s)] for para in c["paragraphs"]]
            rows = _er.chapter_rows(rich_by_file[c["source"]], lines, is_figure_label)
            nr, nn = _er.write_chapter(out_dir, c["id"], text_rel, rows, make_text_id, mc)
            rich_total += nr
            notes_total += nn
        manifest_chapters.append(mc)
    epub_zip.close()

    manifest = {
        "format": PACKAGE_FORMAT,
        "version": PACKAGE_VERSION,
        "book": {"id": book_id, "title": title, "author": author, "language": language},
        "audio": {
            "files": [
                {"id": audio_id, "file": audio_rel, "sha256": audio_sha, "duration_ms": duration_ms}
            ]
        },
        "chapters": manifest_chapters,
        "source": {"epub_sha256": epub_sha, "audio_sha256": audio_sha, "alignment": align_source},
    }
    if rich_total:
        manifest["book"]["rich"] = {"format": "ra-rich-1", "rows": rich_total, "notes": notes_total}
    if stream is not None:
        file = manifest["audio"]["files"][0]
        file["stream"] = stream
        if not copied:
            file.pop("file")
            file["original_file"] = audio_name
    if fig_total:
        manifest["book"]["figures"] = figures_book_block(fig_total)
    if inl_total:
        manifest["book"]["inline_images"] = inline_book_block(inl_total, len(inl_state.get("files", {})))
    for sk in fig_state["skipped"]:
        warnings.append("figure skipped (%s %s): %s" % (sk["chapter"], sk["src"], sk["reason"]))
    write_search_index(out_dir, manifest)
    _write_json(os.path.join(out_dir, "manifest.json"), manifest)

    glyphs = package_glyphs(out_dir, manifest)
    gw = glyph_warning(glyphs)
    if gw:
        warnings.append(gw)

    total_markers = sum(len(c.get("figures") or []) for c in pkg_chapters)
    total_sentences = sum(len(c["sentences"]) for c in pkg_chapters) - total_markers - inl_total
    total_narrated = sum(c["narrated"] for c in pkg_chapters)
    total_rows = sum(len(c["rows"]) for c in pkg_chapters)
    all_unm_narr = []
    all_unm_epub = []
    for rc in report_chapters:
        for u in rc["narration_unmatched"]:
            all_unm_narr.append({"chapter": rc["id"], "start_ms": u["start_ms"], "end_ms": u["end_ms"]})
        for text in rc["unmatched_epub"]:
            all_unm_epub.append({"chapter": rc["id"], "source": rc["source"], "text": text})
    report = {
        "version": 1,
        "book_id": book_id,
        "mode": "smil" if mode_smil else "alignment",
        "audio_file": manifest["audio"]["files"][0].get("file"),
        "audio_copied": copied,
        "duration_ms": duration_ms,
        "summary": {
            "chapters_packed": len(pkg_chapters),
            "chapters_skipped": len(skipped_chapters),
            "sentences": total_sentences,
            "figure_markers": total_markers,
            "inline_images": inl_total,
            "narrated_sentences": total_narrated,
            "unmatched_epub_sentences": len(all_unm_epub),
            "unmatched_narration_spans": len(all_unm_narr),
            "cue_rows": total_rows,
        },
        "skipped_chapters": skipped_chapters,
        "chapters_without_cues": chapters_without_cues,
        "duplicate_sentences_skipped": [
            {"chapter": c["id"], "text": s} for c in pkg_chapters for s in c.get("duplicate_sentences", [])
        ],
        "chapters": report_chapters,
        "unmatched_epub": all_unm_epub,
        "unmatched_narration": all_unm_narr,
        "glyphs": glyphs,
        "figures": {"count": fig_total, "figures": fig_report, "skipped": fig_state["skipped"]},
        "inline_images": {"count": inl_total, "files": len(inl_state.get("files", {})),
                          "bytes": inl_state.get("bytes", 0), "images": inl_report},
        "warnings": list(warnings),
    }
    _write_json(os.path.join(out_dir, "alignment-report.json"), report)

    for w in warnings:
        print("warning: %s" % w, file=sys.stderr)
    if stream is not None:
        return 0  # The stream builder reports after validating and publishing.
    print(
        "packed: %s -> %s (%d chapters, %d/%d sentences narrated, %d cue rows, %d unmatched narration span(s), %d skipped chapter(s))"
        % (book_id, out_dir, len(pkg_chapters), total_narrated, total_sentences, total_rows, len(all_unm_narr), len(skipped_chapters))
        + (", %d figure(s)" % total_markers if total_markers else "")
        + (", %d inline image(s)" % inl_total if inl_total else "")
    )
    return 0


# ---------------------------------------------------------------------------
# validate
# ---------------------------------------------------------------------------


def check_safe_rel_path(p, what: str) -> list:
    """Validate a package-relative path per docs/package-format.md: relative,
    forward slashes, no '..', '.', empty segments, absolute or control chars."""
    if not isinstance(p, str) or not p:
        raise PackError("%s: path must be a non-empty string" % what)
    if any(ord(c) < 0x20 or ord(c) == 0x7F for c in p):
        raise PackError("%s: path contains control characters: %r" % (what, p))
    if "\\" in p:
        raise PackError("%s: path must use '/' separators: %r" % (what, p))
    if p.startswith("/"):
        raise PackError("%s: absolute path is not allowed: %r" % (what, p))
    if re.match(r"^[A-Za-z]:", p):
        raise PackError("%s: absolute path is not allowed: %r" % (what, p))
    if "?" in p or "#" in p:
        raise PackError("%s: path may not contain '?' or '#': %r" % (what, p))
    parts = p.split("/")
    for part in parts:
        if part in ("", ".", ".."):
            raise PackError("%s: unsafe path %r (empty, '.' or '..' segment)" % (what, p))
    return parts


def _validate_cover(pkg_dir: str, cover) -> dict:
    """Validate the optional pre-rendered RGB565 Library cover block."""
    ctx = "manifest.json: book.cover"
    if not isinstance(cover, dict):
        raise PackError("%s: must be an object" % ctx)
    if cover.get("format") != "rgb565le":
        raise PackError("%s: format must be 'rgb565le'" % ctx)
    ints = {}
    for key in ("width", "height", "thumb_width", "thumb_height"):
        if key not in cover:
            raise PackError("%s: missing required key %r" % (ctx, key))
        ints[key] = _require_int(cover[key], ctx + "." + key)
        if ints[key] <= 0 or ints[key] > 1024:
            raise PackError("%s: %s out of range" % (ctx, key))
    for key, wkey, hkey in (("hero", "width", "height"), ("thumb", "thumb_width", "thumb_height")):
        rel = cover.get(key)
        if not isinstance(rel, str) or not rel:
            raise PackError("%s: missing %r path" % (ctx, key))
        parts = check_safe_rel_path(rel, ctx + "." + key)
        path = os.path.join(pkg_dir, *parts)
        if not os.path.isfile(path):
            raise PackError("%s: cover file not found: %r" % (ctx, rel))
        expect = ints[wkey] * ints[hkey] * 2
        actual = os.path.getsize(path)
        if actual != expect:
            raise PackError("%s: %r has %d bytes, expected %d (%dx%d RGB565)" % (
                ctx, rel, actual, expect, ints[wkey], ints[hkey]))
    return dict(ints, format=cover["format"], hero=cover["hero"], thumb=cover["thumb"])


def _validate_stream(pkg_dir: str, stream, ctx: str) -> dict:
    """Validate the optional segmented-audio block (audio.files[].stream)."""
    if not isinstance(stream, dict):
        raise PackError("%s: must be an object" % ctx)
    if stream.get("format") != "mp3-cbr-segments":
        raise PackError("%s: unsupported format %r (expected 'mp3-cbr-segments')" % (ctx, stream.get("format")))
    if stream.get("codec") != "mp3":
        raise PackError("%s: codec must be 'mp3'" % ctx)
    ints = {}
    for key in ("sample_rate", "channels", "bitrate_kbps", "frame_samples",
                "frames_per_segment", "preroll_frames", "total_frames",
                "segment_count", "duration_ms"):
        if key not in stream:
            raise PackError("%s: missing required key %r" % (ctx, key))
        v = _require_int(stream[key], ctx + "." + key)
        ints[key] = v
    if ints["sample_rate"] not in (11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000):
        raise PackError("%s: unsupported sample_rate %d" % (ctx, ints["sample_rate"]))
    if ints["channels"] not in (1, 2):
        raise PackError("%s: channels must be 1 or 2" % ctx)
    if ints["bitrate_kbps"] <= 0 or ints["frame_samples"] <= 0:
        raise PackError("%s: bitrate_kbps and frame_samples must be positive" % ctx)
    if ints["frames_per_segment"] < 32:
        raise PackError("%s: frames_per_segment must be >= 32" % ctx)
    if ints["preroll_frames"] < 0 or ints["preroll_frames"] > ints["frames_per_segment"] or ints["preroll_frames"] > 32:
        raise PackError("%s: preroll_frames out of range" % ctx)
    if ints["total_frames"] <= 0 or ints["segment_count"] <= 0 or ints["duration_ms"] <= 0:
        raise PackError("%s: total_frames, segment_count and duration_ms must be positive" % ctx)
    expect_count = (ints["total_frames"] + ints["frames_per_segment"] - 1) // ints["frames_per_segment"]
    if ints["segment_count"] != expect_count:
        raise PackError("%s: segment_count %d does not match total_frames/frames_per_segment (%d)"
                        % (ctx, ints["segment_count"], expect_count))
    decl_dir = stream.get("dir")
    if not isinstance(decl_dir, str) or not decl_dir:
        raise PackError("%s: 'dir' must be a non-empty relative path" % ctx)
    dir_parts = check_safe_rel_path(decl_dir, ctx + ".dir")
    pattern = stream.get("pattern")
    if not isinstance(pattern, str) or pattern.count("%04d") != 1 or not pattern.lower().endswith(".mp3"):
        raise PackError("%s: 'pattern' must contain one %%04d and end with .mp3" % ctx)
    seg_dir = os.path.join(pkg_dir, *dir_parts)
    if not os.path.isdir(seg_dir):
        raise PackError("%s: segment directory not found: %r" % (ctx, decl_dir))
    total_bytes = 0
    for k in range(ints["segment_count"]):
        name = pattern % k
        if "/" in name or "\\" in name or name.startswith("."):
            raise PackError("%s: bad segment name %r" % (ctx, name))
        p = os.path.join(seg_dir, name)
        if not os.path.isfile(p):
            raise PackError("%s: missing audio segment %r" % (ctx, decl_dir + "/" + name))
        size = os.path.getsize(p)
        if size == 0:
            raise PackError("%s: empty audio segment %r" % (ctx, decl_dir + "/" + name))
        total_bytes += size
    out = dict(ints)
    out.update({"format": stream["format"], "codec": stream["codec"], "dir": decl_dir,
                "pattern": pattern, "total_bytes": total_bytes})
    return out


# ---------------------------------------------------------------------------
# glyph coverage (F1 book fonts)
# ---------------------------------------------------------------------------

# Written by tools/font_prep.py next to the generated LVGL fonts.
FONT_META_PATH = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "ui", "fonts", "ra_fonts.json")
# Never drawn as glyphs (line breaks are structure; the packer folds Unicode spaces).
_NON_GLYPH = set(range(0x20)) | {0x7F, 0xFEFF, 0x200B, 0x200C, 0x200D, 0x00AD}


def load_font_coverage(path: str = None):
    """Set of codepoints every ReadAlong font draws, or None if the font
    metadata is missing (coverage is then not checked)."""
    path = path or FONT_META_PATH
    try:
        with open(path, "r", encoding="utf-8") as f:
            meta = json.load(f)
        return {int(u[2:], 16) for u in meta.get("covered", [])}
    except (OSError, ValueError):
        return None


def glyph_coverage(texts, covered=None) -> dict:
    """Count non-ASCII codepoints in texts and those the book fonts lack.
    Returns {"non_ascii": {"U+XXXX": n}, "uncovered": {"U+XXXX": n},
    "fonts": "ra_fonts.json" | None}."""
    if covered is None:
        covered = load_font_coverage()
    non_ascii = {}
    uncovered = {}
    for t in texts:
        for ch in t:
            cp = ord(ch)
            if cp < 0x80 and cp not in _NON_GLYPH:
                if covered is not None and cp not in covered:
                    key = "U+%04X" % cp
                    uncovered[key] = uncovered.get(key, 0) + 1
                continue
            if cp in _NON_GLYPH:
                continue
            key = "U+%04X" % cp
            non_ascii[key] = non_ascii.get(key, 0) + 1
            if covered is not None and cp not in covered:
                uncovered[key] = uncovered.get(key, 0) + 1
    return {
        "non_ascii": dict(sorted(non_ascii.items())),
        "uncovered": dict(sorted(uncovered.items())),
        "fonts": os.path.basename(FONT_META_PATH) if covered is not None else None,
    }


def glyph_warning(glyphs: dict):
    """One warning line for uncovered codepoints, or None."""
    unc = glyphs.get("uncovered") or {}
    if not unc:
        return None
    parts = ["%s %r x%d" % (k, chr(int(k[2:], 16)), n) for k, n in unc.items()]
    return ("%d codepoint(s) not covered by the book fonts (drawn as placeholder boxes; "
            "add them with tools/font_prep.py --scan <package>): %s" % (len(unc), ", ".join(parts)))


def package_glyphs(pkg_dir: str, manifest: dict) -> dict:
    texts = []
    book = manifest.get("book", {})
    texts += [str(book.get("title", "")), str(book.get("author", ""))]
    for ch in manifest.get("chapters", []):
        texts.append(str(ch.get("title", "")))
        try:
            parts = check_safe_rel_path(ch["text"], "glyphs")
            with open(os.path.join(pkg_dir, *parts), "r", encoding="utf-8") as f:
                texts.append(f.read())
        except (KeyError, OSError, UnicodeDecodeError, PackError):
            pass
    return glyph_coverage(texts)


def _validate_chapter_figures(pkg_dir: str, ch: dict, cctx: str, cid: str, sent_lines: dict, narrated_ids: set) -> int:
    """F2 figures of one chapter: chapters/chNN.figs rows point at marker
    lines of this chapter that have no text cue, at RGB565 files of exactly
    w*h*2 bytes inside the viewer box, and figure_count matches."""
    has_file = "figures" in ch
    has_count = "figure_count" in ch
    if not has_file and not has_count:
        return 0
    if has_file != has_count:
        raise PackError("%s: 'figures' and 'figure_count' must be given together" % cctx)
    count = _require_int(ch["figure_count"], cctx + " figure_count", 0)
    rel = ch["figures"]
    if not isinstance(rel, str) or not rel:
        raise PackError("%s: 'figures' must be a path" % cctx)
    parts = check_safe_rel_path(rel, cctx + " figures")
    fpath = os.path.join(pkg_dir, *parts)
    if not os.path.isfile(fpath):
        raise PackError("%s: figures file not found: %r" % (cctx, rel))
    try:
        with open(fpath, "rb") as f:
            ftext = f.read().decode("utf-8")
    except (OSError, UnicodeDecodeError) as exc:
        raise PackError("%s: cannot read figures file %r: %s" % (cctx, rel, exc))
    if "\r" in ftext:
        raise PackError("%s: figures file %r contains CR characters" % (cctx, rel))
    seen = set()
    n = 0
    for ln, line in enumerate(ftext.split("\n"), 1):
        if line == "" or line.startswith("#"):
            continue
        rctx = "%s: figures file %r line %d" % (cctx, rel, ln)
        cols = line.split("\t")
        if len(cols) not in (4, 7):
            raise PackError("%s: expected 4 or 7 tab-separated fields (text_id, file, w, h[, file2x, w2, h2]), got %d" % (rctx, len(cols)))
        tid = cols[0]
        if tid not in sent_lines:
            raise PackError("%s: unknown text ID %r (not a line of chapter %r)" % (rctx, tid, cid))
        if not FIGURE_MARKER_RE.match(sent_lines[tid].strip()):
            raise PackError("%s: line %r is not a figure marker ('[Figure N] caption')" % (rctx, sent_lines[tid]))
        if tid in narrated_ids:
            raise PackError("%s: figure marker %r must not have a text cue" % (rctx, tid))
        if tid in seen:
            raise PackError("%s: duplicate figure row for %r" % (rctx, tid))
        seen.add(tid)
        specs = [(cols[1], cols[2], cols[3], FIGURE_BOX_W, FIGURE_BOX_H, FIGURE_BOX_W * FIGURE_BOX_H * 2)]
        if len(cols) == 7:
            specs.append((cols[4], cols[5], cols[6], FIGURE_ZOOM_MAX_W, FIGURE_ZOOM_MAX_H, FIGURE_ZOOM_MAX_BYTES))
        for frel, ws, hs, mw, mh, mb in specs:
            if not re.fullmatch(r"[0-9]+", ws) or not re.fullmatch(r"[0-9]+", hs):
                raise PackError("%s: width/height must be decimal integers (got %r x %r)" % (rctx, ws, hs))
            w, h = int(ws), int(hs)
            if w <= 0 or h <= 0 or w > mw or h > mh or w * h * 2 > mb:
                raise PackError("%s: image %dx%d outside the %dx%d / %d byte limit" % (rctx, w, h, mw, mh, mb))
            fparts = check_safe_rel_path(frel, rctx + " file")
            ipath = os.path.join(pkg_dir, *fparts)
            if not os.path.isfile(ipath):
                raise PackError("%s: figure image not found: %r" % (rctx, frel))
            if len(frel) > 47:
                raise PackError("%s: figure path %r longer than 47 bytes (device table)" % (rctx, frel))
            size = os.path.getsize(ipath)
            if size != w * h * 2:
                raise PackError("%s: %r has %d bytes, expected %d (%dx%d RGB565)" % (rctx, frel, size, w * h * 2, w, h))
        n += 1
    if n != count:
        raise PackError("%s: figure_count is %d but %r has %d rows" % (cctx, count, rel, n))
    if n > FIGURE_MAX_PER_CHAPTER:
        raise PackError("%s: %d figures exceed the device limit of %d per chapter" % (cctx, n, FIGURE_MAX_PER_CHAPTER))
    return n


def _validate_chapter_inline(pkg_dir: str, ch: dict, cctx: str, cid: str, sent_lines: dict, narrated_ids: set) -> int:
    """Inline images of one chapter: chapters/chNN.imgs (next to the text
    file) rows point at "[Image K]" lines without a text cue and at packed
    bitmaps of exactly h * ceil(w * bpp / 8) bytes inside the column box."""
    has_file = "inline_images" in ch
    has_count = "inline_image_count" in ch
    if not has_file and not has_count:
        return 0
    if has_file != has_count:
        raise PackError("%s: 'inline_images' and 'inline_image_count' must be given together" % cctx)
    count = _require_int(ch["inline_image_count"], cctx + " inline_image_count", 0)
    rel = ch["inline_images"]
    if not isinstance(rel, str) or rel != inline_imgs_path(ch.get("text", "")):
        raise PackError("%s: 'inline_images' must be %r (readers find it next to the text file)"
                        % (cctx, inline_imgs_path(str(ch.get("text", "")))))
    parts = check_safe_rel_path(rel, cctx + " inline_images")
    fpath = os.path.join(pkg_dir, *parts)
    try:
        with open(fpath, "rb") as f:
            ftext = f.read().decode("utf-8")
    except (OSError, UnicodeDecodeError) as exc:
        raise PackError("%s: cannot read inline image file %r: %s" % (cctx, rel, exc))
    if "\r" in ftext:
        raise PackError("%s: inline image file %r contains CR characters" % (cctx, rel))
    seen = set()
    n = 0
    for ln, line in enumerate(ftext.split("\n"), 1):
        if line == "" or line.startswith("#"):
            continue
        rctx = "%s: inline image file %r line %d" % (cctx, rel, ln)
        cols = line.split("\t")
        if len(cols) != 5:
            raise PackError("%s: expected 5 tab-separated fields (text_id, file, w, h, bpp), got %d" % (rctx, len(cols)))
        tid, frel, ws, hs, bs = cols
        if tid not in sent_lines:
            raise PackError("%s: unknown text ID %r (not a line of chapter %r)" % (rctx, tid, cid))
        if not INLINE_MARKER_RE.match(sent_lines[tid].strip()):
            raise PackError("%s: line %r is not an inline image line ('[Image K]')" % (rctx, sent_lines[tid]))
        if tid in narrated_ids:
            raise PackError("%s: inline image line %r must not have a text cue" % (rctx, tid))
        if tid in seen:
            raise PackError("%s: duplicate inline image row for %r" % (rctx, tid))
        seen.add(tid)
        if not all(re.fullmatch(r"[0-9]+", v) for v in (ws, hs, bs)):
            raise PackError("%s: w, h and bpp must be decimal integers" % rctx)
        w, h, bpp = int(ws), int(hs), int(bs)
        if bpp not in (1, 4):
            raise PackError("%s: bpp must be 1 or 4, got %d" % (rctx, bpp))
        if w <= 0 or h <= 0 or w > INLINE_COL_W or h > INLINE_MAX_H:
            raise PackError("%s: image %dx%d outside the %dx%d column box" % (rctx, w, h, INLINE_COL_W, INLINE_MAX_H))
        fparts = check_safe_rel_path(frel, rctx + " file")
        if len(frel) > 47:
            raise PackError("%s: inline image path %r longer than 47 bytes (device table)" % (rctx, frel))
        ipath = os.path.join(pkg_dir, *fparts)
        if not os.path.isfile(ipath):
            raise PackError("%s: inline image not found: %r" % (rctx, frel))
        want = h * inline_stride(w, bpp)
        size = os.path.getsize(ipath)
        if size != want:
            raise PackError("%s: %r has %d bytes, expected %d (%dx%d at %d bpp)" % (rctx, frel, size, want, w, h, bpp))
        n += 1
    if n != count:
        raise PackError("%s: inline_image_count is %d but %r has %d rows" % (cctx, count, rel, n))
    if n > INLINE_MAX_PER_CHAPTER:
        raise PackError("%s: %d inline images exceed the device limit of %d per chapter" % (cctx, n, INLINE_MAX_PER_CHAPTER))
    return n


RICH_BLOCK_RE = re.compile(r"(h=[1-3]|q|li=[1-3]:[^;\t]{0,7}|td=[0-9]+:[0-9]+)")
RICH_RUN_RE = re.compile(r"([0-9]+)-([0-9]+):([ibcpu]+)")
RICH_REF_RE = re.compile(r"([0-9]+):([0-9]+)")
RICH_MAX_ROWS = 640      # RA_RICH_MAX_ROWS (ui/ra_rich_map.h)
RICH_MAX_NOTES = 96      # RA_RICH_MAX_NOTES
RICH_MAX_BYTES = 8192    # RA_RICH_BUF_CAP: larger files lose their last rows on the device
NOTES_MAX_BYTES = 4096   # RA_RICH_NOTES_CAP


def _read_sidecar(pkg_dir, rel, cctx, what):
    parts = check_safe_rel_path(rel, cctx + " " + what)
    try:
        with open(os.path.join(pkg_dir, *parts), "rb") as f:
            text = f.read().decode("utf-8")
    except (OSError, UnicodeDecodeError) as exc:
        raise PackError("%s: cannot read %s file %r: %s" % (cctx, what, rel, exc))
    if "\r" in text:
        raise PackError("%s: %s file %r contains CR characters" % (cctx, what, rel))
    return text


def _validate_chapter_rich(pkg_dir: str, ch: dict, cctx: str, cid: str, sent_lines: dict) -> dict:
    """F5 rich text of one chapter: chapters/chNN.rich rows name lines of the
    chapter and give block kinds, style runs on UTF-8 boundaries of the line
    and footnote refs into chapters/chNN.notes (docs/package-format.md)."""
    out = {"rows": 0, "notes": 0, "warnings": []}
    base = str(ch.get("text", "")).rsplit(".", 1)[0]
    for key, cnt in (("rich", "rich_count"), ("notes", "note_count")):
        if (key in ch) != (cnt in ch):
            raise PackError("%s: %r and %r must be given together" % (cctx, key, cnt))
    if "notes" in ch and "rich" not in ch:
        raise PackError("%s: 'notes' needs 'rich'" % cctx)
    if "rich" not in ch:
        return out
    for key, ext in (("rich", ".rich"), ("notes", ".notes")):
        if key in ch and ch[key] != base + ext:
            raise PackError("%s: %r must be %r (readers find it next to the text file)" % (cctx, key, base + ext))
    note_count = _require_int(ch.get("note_count", 0), cctx + " note_count", 0)
    if "notes" in ch:
        ntext = _read_sidecar(pkg_dir, ch["notes"], cctx, "notes")
        rows = [l for l in ntext.split("\n") if l]
        for k, line in enumerate(rows, 1):
            cols = line.split("\t")
            if len(cols) != 3 or cols[0] != str(k) or not cols[2]:
                raise PackError("%s: notes file %r line %d must be 'k<TAB>label<TAB>text' with k = %d" % (cctx, ch["notes"], k, k))
        if len(rows) != note_count:
            raise PackError("%s: note_count is %d but %r has %d rows" % (cctx, note_count, ch["notes"], len(rows)))
        if len(rows) > RICH_MAX_NOTES or len(ntext.encode("utf-8")) > NOTES_MAX_BYTES:
            out["warnings"].append("%s: %r exceeds the device note table (%d notes, %d bytes)" % (cctx, ch["notes"], RICH_MAX_NOTES, NOTES_MAX_BYTES))
    rtext = _read_sidecar(pkg_dir, ch["rich"], cctx, "rich")
    seen = set()
    n = 0
    for ln, line in enumerate(rtext.split("\n"), 1):
        if not line:
            continue
        rctx = "%s: rich file %r line %d" % (cctx, ch["rich"], ln)
        cols = line.split("\t")
        if len(cols) != 4:
            raise PackError("%s: expected 4 tab-separated fields (text_id, block, runs, notes), got %d" % (rctx, len(cols)))
        tid, block, runs, refs = cols
        if tid not in sent_lines:
            raise PackError("%s: unknown text ID %r (not a line of chapter %r)" % (rctx, tid, cid))
        if tid in seen:
            raise PackError("%s: duplicate row for %r" % (rctx, tid))
        seen.add(tid)
        data = sent_lines[tid].strip().encode("utf-8")
        if block and not all(RICH_BLOCK_RE.fullmatch(b) for b in block.split(";")):
            raise PackError("%s: bad block %r" % (rctx, block))

        def boundary(k):
            return k == len(data) or (k < len(data) and (data[k] & 0xC0) != 0x80)
        last = 0
        for r in runs.split(",") if runs else []:
            m = RICH_RUN_RE.fullmatch(r)
            if not m:
                raise PackError("%s: bad run %r (expected a-b:flags)" % (rctx, r))
            a, b = int(m.group(1)), int(m.group(2))
            if not (last <= a < b <= len(data)) or not boundary(a) or not boundary(b):
                raise PackError("%s: run %r outside the line, overlapping or not on a character boundary" % (rctx, r))
            last = b
        for r in refs.split(",") if refs else []:
            m = RICH_REF_RE.fullmatch(r)
            if not m:
                raise PackError("%s: bad footnote ref %r (expected byte:k)" % (rctx, r))
            at, k = int(m.group(1)), int(m.group(2))
            if not boundary(at) or not 1 <= k <= note_count:
                raise PackError("%s: footnote ref %r outside the line or the notes file" % (rctx, r))
        n += 1
    if n != _require_int(ch["rich_count"], cctx + " rich_count", 0):
        raise PackError("%s: rich_count is %s but %r has %d rows" % (cctx, ch["rich_count"], ch["rich"], n))
    if n > RICH_MAX_ROWS or len(rtext.encode("utf-8")) > RICH_MAX_BYTES:
        out["warnings"].append("%s: %r exceeds the device table (%d rows, %d bytes): later rows draw plain"
                               % (cctx, ch["rich"], RICH_MAX_ROWS, RICH_MAX_BYTES))
    out["rows"], out["notes"] = n, note_count
    return out


def validate_package(pkg_dir: str) -> dict:
    """Validate a package against every rule in docs/package-format.md.
    Raises PackError with a clear message on the first violation. Returns a
    summary dict for validate/inspect."""
    if not os.path.isdir(pkg_dir):
        raise PackError("package directory not found: %s" % pkg_dir)
    manifest_path = os.path.join(pkg_dir, "manifest.json")
    manifest = _read_json(manifest_path, "manifest")
    if not isinstance(manifest, dict):
        raise PackError("manifest.json: top-level JSON value must be an object")
    if manifest.get("format") != PACKAGE_FORMAT:
        raise PackError(
            "manifest.json: wrong or missing 'format' (expected %r, got %r)" % (PACKAGE_FORMAT, manifest.get("format"))
        )
    version = manifest.get("version")
    if isinstance(version, bool) or version != PACKAGE_VERSION:
        raise PackError("manifest.json: wrong or missing 'version' (expected %d, got %r)" % (PACKAGE_VERSION, version))
    for key in ("format", "version", "book", "audio", "chapters", "source"):
        if key not in manifest:
            raise PackError("manifest.json: missing required key %r" % key)

    # ---- book ----
    book = manifest["book"]
    if not isinstance(book, dict):
        raise PackError("manifest.json: 'book' must be an object")
    for key in ("id", "title", "author", "language"):
        if key not in book:
            raise PackError("manifest.json: missing required key 'book.%s'" % key)
        v = book[key]
        if not isinstance(v, str) or not v.strip():
            raise PackError("manifest.json: 'book.%s' must be a non-empty string" % key)
        if any(ord(c) < 0x20 or ord(c) == 0x7F for c in v):
            raise PackError("manifest.json: 'book.%s' contains control characters" % key)
    if not re.fullmatch(r"[A-Za-z0-9._-]+", book["id"]):
        raise PackError("manifest.json: 'book.id' may only contain letters, digits, '.', '_' or '-' (got %r)" % book["id"])
    if len(book["id"].encode("utf-8")) > 63:
        raise PackError("manifest.json: 'book.id' exceeds 63 bytes")
    if "cover" in book:
        _validate_cover(pkg_dir, book["cover"])

    # ---- source ----
    source = manifest["source"]
    if not isinstance(source, dict):
        raise PackError("manifest.json: 'source' must be an object")
    for key in ("epub_sha256", "audio_sha256", "alignment"):
        if key not in source:
            raise PackError("manifest.json: missing required key 'source.%s'" % key)
    for key in ("epub_sha256", "audio_sha256"):
        v = source[key]
        if not isinstance(v, str) or not HEX64_RE.fullmatch(v):
            raise PackError("manifest.json: 'source.%s' must be 64 lowercase hex characters" % key)
    # The format lists media-overlay | storyteller | whisper | manual as the
    # conventional producers; validation only requires a non-empty producer tag
    # so hand-built packages (e.g. fixture/dist) with other tags still validate.
    if not isinstance(source["alignment"], str) or not source["alignment"].strip():
        raise PackError("manifest.json: 'source.alignment' must be a non-empty string (media-overlay | storyteller | whisper | manual)")
    if re.search(r"[\s\x00-\x1f\x7f]", source["alignment"]):
        raise PackError(
            "manifest.json: 'source.alignment' must be a single token such as media-overlay | storyteller | whisper | manual (got %r)"
            % source["alignment"]
        )

    # ---- audio ----
    audio = manifest["audio"]
    if not isinstance(audio, dict):
        raise PackError("manifest.json: 'audio' must be an object")
    if "files" not in audio:
        raise PackError("manifest.json: missing required key 'audio.files'")
    files = audio["files"]
    if not isinstance(files, list) or not files:
        raise PackError("manifest.json: 'audio.files' must be a non-empty list")
    audio_by_id = {}
    audio_details = []
    for k, f in enumerate(files):
        fctx = "manifest.json: audio.files[%d]" % k
        if not isinstance(f, dict):
            raise PackError("%s: must be an object" % fctx)
        for key in ("id", "sha256", "duration_ms"):
            if key not in f:
                raise PackError("%s: missing required key %r" % (fctx, key))
        aid = f["id"]
        if not isinstance(aid, str) or not re.fullmatch(r"[A-Za-z0-9._-]{1,15}", aid):
            raise PackError("%s: invalid audio id %r (1-15 chars: letters, digits, '.', '_', '-')" % (fctx, aid))
        if aid in audio_by_id:
            raise PackError("%s: duplicate audio id %r" % (fctx, aid))
        if not isinstance(f["sha256"], str) or not HEX64_RE.fullmatch(f["sha256"]):
            raise PackError("%s: 'sha256' must be 64 lowercase hex characters" % fctx)
        dur = _require_int(f["duration_ms"], fctx + ".duration_ms")
        if dur <= 0:
            raise PackError("%s: 'duration_ms' must be positive" % fctx)
        decl_file = None
        file_present = False
        if "file" in f:
            decl_file = f["file"]
            parts = check_safe_rel_path(decl_file, fctx + ".file")
            if parts[-1].lower().endswith(".m4p"):
                raise PackError("%s: DRM-protected .m4p audio is not allowed: %r" % (fctx, decl_file))
            apath = os.path.join(pkg_dir, *parts)
            if not os.path.exists(apath):
                raise PackError("%s: declared audio file not found: %r" % (fctx, decl_file))
            if not os.path.isfile(apath):
                raise PackError("%s: declared audio path is not a regular file: %r" % (fctx, decl_file))
            file_present = True
            actual = sha256_file(apath)
            if actual != f["sha256"]:
                raise PackError(
                    "%s: SHA-256 mismatch for %r: manifest has %s, file has %s"
                    % (fctx, decl_file, f["sha256"], actual)
                )
        stream_info = None
        if "stream" in f:
            stream_info = _validate_stream(pkg_dir, f["stream"], fctx + ".stream")
        audio_by_id[aid] = {"id": aid, "sha256": f["sha256"], "duration_ms": dur, "file": decl_file,
                            "present": file_present, "stream": stream_info}
        audio_details.append(audio_by_id[aid])

    # ---- chapters ----
    if "chapters" not in manifest:
        raise PackError("manifest.json: missing required key 'chapters'")
    chapters = manifest["chapters"]
    if not isinstance(chapters, list) or not chapters:
        raise PackError("manifest.json: 'chapters' must be a non-empty list")
    seen_cids = {}
    seen_orders = {}
    prev_order = None
    ch_summaries = []
    ranges_by_audio = defaultdict(list)
    total_sentences = total_narrated = total_cues = total_unmatched = total_gaps = 0
    total_figures = 0
    total_inline = 0
    total_word_cues = 0
    total_rich, total_notes, rich_warnings = 0, 0, []
    for k, ch in enumerate(chapters):
        cctx = "manifest.json: chapters[%d]" % k
        if not isinstance(ch, dict):
            raise PackError("%s: must be an object" % cctx)
        for key in (
            "id", "order", "title", "text", "cues", "audio_id",
            "start_ms", "end_ms", "sentences", "narrated_sentences",
        ):
            if key not in ch:
                raise PackError("%s: missing required key %r" % (cctx, key))
        cid = ch["id"]
        if not isinstance(cid, str) or not re.fullmatch(r"[A-Za-z0-9_-]{1,15}", cid):
            raise PackError("%s: invalid chapter id %r (1-15 chars: letters, digits, '_', '-')" % (cctx, cid))
        cctx = "manifest.json: chapter %r" % cid
        if cid in seen_cids:
            raise PackError("%s: duplicate chapter id (also chapters[%d])" % (cctx, seen_cids[cid]))
        seen_cids[cid] = k
        order = _require_int(ch["order"], cctx + " order")
        if order < 1:
            raise PackError("%s: 'order' must be >= 1 (got %d)" % (cctx, order))
        if order in seen_orders:
            raise PackError("%s: duplicate chapter order %d (also chapter %r)" % (cctx, order, seen_orders[order]))
        seen_orders[order] = cid
        if prev_order is not None and order <= prev_order:
            raise PackError("%s: chapter 'order' %d is not strictly increasing (previous order %d)" % (cctx, order, prev_order))
        prev_order = order
        if not isinstance(ch["title"], str) or not ch["title"].strip():
            raise PackError("%s: 'title' must be a non-empty string" % cctx)
        audio_id = ch["audio_id"]
        if not isinstance(audio_id, str) or audio_id not in audio_by_id:
            raise PackError("%s: unknown audio_id %r (not in audio.files)" % (cctx, audio_id))
        af = audio_by_id[audio_id]
        dur = af["duration_ms"]
        start_ms = _require_int(ch["start_ms"], cctx + " start_ms")
        end_ms = _require_int(ch["end_ms"], cctx + " end_ms")
        sentences_decl = _require_int(ch["sentences"], cctx + " sentences")
        narrated_decl = _require_int(ch["narrated_sentences"], cctx + " narrated_sentences")
        if start_ms < 0 or end_ms < 0:
            raise PackError("%s: negative chapter range %d..%d ms" % (cctx, start_ms, end_ms))
        if start_ms > end_ms:
            raise PackError("%s: backwards chapter range (start_ms %d > end_ms %d)" % (cctx, start_ms, end_ms))
        if end_ms > dur:
            raise PackError("%s: chapter range %d..%d ms exceeds audio %r duration %d ms" % (cctx, start_ms, end_ms, audio_id, dur))

        # text file
        tparts = check_safe_rel_path(ch["text"], cctx + " text")
        cparts = check_safe_rel_path(ch["cues"], cctx + " cues")
        tpath = os.path.join(pkg_dir, *tparts)
        cpath = os.path.join(pkg_dir, *cparts)
        if not os.path.isfile(tpath):
            raise PackError("%s: text file not found: %r" % (cctx, ch["text"]))
        if not os.path.isfile(cpath):
            raise PackError("%s: cue file not found: %r" % (cctx, ch["cues"]))
        try:
            with open(tpath, "rb") as f:
                tbytes = f.read()
            ttext = tbytes.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise PackError("%s: text file %r is not valid UTF-8: %s" % (cctx, ch["text"], exc))
        except OSError as exc:
            raise PackError("%s: cannot read text file %r: %s" % (cctx, ch["text"], exc))
        if "\r" in ttext:
            raise PackError("%s: text file %r contains CR characters (LF line endings required)" % (cctx, ch["text"]))
        if not ttext.endswith("\n"):
            raise PackError("%s: text file %r must end with a newline" % (cctx, ch["text"]))
        sent_ids = {}
        sent_lines = {}
        for ln, line in enumerate(ttext.split("\n")[:-1], 1):
            if line.strip(" \t") == "":
                continue  # paragraph separator
            if normalize_text(line) == "":
                raise PackError("%s: text file %r line %d has no narratable content" % (cctx, ch["text"], ln))
            sid = make_text_id(cid, line)
            if sid in sent_ids:
                raise PackError(
                    "%s: duplicate text ID %r in text file %r (line %d duplicates line %d after normalization)"
                    % (cctx, sid, ch["text"], ln, sent_ids[sid])
                )
            sent_ids[sid] = ln
            sent_lines[sid] = line
        if not sent_ids:
            raise PackError("%s: text file %r contains no sentences" % (cctx, ch["text"]))

        # cue file
        try:
            with open(cpath, "rb") as f:
                cbytes = f.read()
            ctext = cbytes.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise PackError("%s: cue file %r is not valid UTF-8: %s" % (cctx, ch["cues"], exc))
        except OSError as exc:
            raise PackError("%s: cannot read cue file %r: %s" % (cctx, ch["cues"], exc))
        if "\r" in ctext:
            raise PackError("%s: cue file %r contains CR characters (LF line endings required)" % (cctx, ch["cues"]))
        rows = []
        seen_text_ids = set()
        prev_row = None
        n_unmatched = n_gap = 0
        for ln, line in enumerate(ctext.split("\n"), 1):
            rctx = "%s: cue file %r line %d" % (cctx, ch["cues"], ln)
            if line == "" or line.startswith("#"):
                continue
            cols = line.split("\t")
            if len(cols) != 4:
                raise PackError(
                    "%s: bad columns: expected 4 tab-separated fields (text_id, start_ms, end_ms, kind), got %d" % (rctx, len(cols))
                )
            tid, s_str, e_str, kind = cols
            if kind not in ("text", "unmatched", "gap"):
                raise PackError("%s: unknown cue kind %r (expected text, unmatched or gap)" % (rctx, kind))
            if not re.fullmatch(r"[0-9]+", s_str) or not re.fullmatch(r"[0-9]+", e_str):
                raise PackError(
                    "%s: timestamps must be non-negative decimal integers (got start_ms=%r, end_ms=%r)" % (rctx, s_str, e_str)
                )
            s = int(s_str)
            e = int(e_str)
            if s >= e:
                raise PackError(
                    "%s: start_ms (%d) must be less than end_ms (%d)%s" % (rctx, s, e, " (backwards cue)" if s > e else "")
                )
            if e > dur:
                raise PackError("%s: cue %d..%d ms is out of range for audio %r (duration_ms %d)" % (rctx, s, e, audio_id, dur))
            if s < start_ms or e > end_ms:
                raise PackError(
                    "%s: cue %d..%d ms is outside chapter range %d..%d ms" % (rctx, s, e, start_ms, end_ms)
                )
            if kind == "text":
                if tid not in sent_ids:
                    raise PackError("%s: unknown text ID %r (not a sentence ID of chapter %r)" % (rctx, tid, cid))
                # The same sentence may be narrated again later (moved/repeated
                # passages from leaf-duet). Rows still may not overlap in time; the
                # first cue is the sentence's tap-to-seek target in the engine.
                seen_text_ids.add(tid)
            else:
                if tid != "-":
                    raise PackError("%s: kind %r requires text_id '-' (got %r)" % (rctx, kind, tid))
                if kind == "unmatched":
                    n_unmatched += 1
                else:
                    n_gap += 1
            if prev_row is not None:
                if s < prev_row[0]:
                    raise PackError(
                        "%s: cue rows are not sorted by start_ms (%d follows row starting at %d)" % (rctx, s, prev_row[0])
                    )
                if s < prev_row[1]:
                    raise PackError(
                        "%s: overlapping cue rows (row %d..%d ms starts before previous row's end_ms %d)"
                        % (rctx, s, e, prev_row[1])
                    )
            rows.append((tid, s, e, kind))
            prev_row = (s, e)

        if rows:
            if not (start_ms < end_ms):
                raise PackError(
                    "%s: chapter range %d..%d ms does not contain its cue rows (start_ms must be < end_ms)" % (cctx, start_ms, end_ms)
                )
            if rows[0][1] < start_ms or rows[-1][2] > end_ms:
                raise PackError(
                    "%s: chapter range %d..%d ms does not contain cue rows %d..%d ms"
                    % (cctx, start_ms, end_ms, rows[0][1], rows[-1][2])
                )
            ranges_by_audio[audio_id].append((start_ms, end_ms, cid))
        elif start_ms != end_ms:
            raise PackError(
                "%s: chapter has no cue rows so its range must be empty (start_ms == end_ms); got %d..%d ms"
                % (cctx, start_ms, end_ms)
            )
        n_figs = _validate_chapter_figures(pkg_dir, ch, cctx, cid, sent_lines, seen_text_ids)
        total_figures += n_figs
        n_inl = _validate_chapter_inline(pkg_dir, ch, cctx, cid, sent_lines, seen_text_ids)
        total_inline += n_inl
        total_word_cues += _validate_chapter_words(pkg_dir, ch, cctx, cid, sent_lines,
                                                   [(t, s, e) for t, s, e, k in rows if k == "text"])
        rich = _validate_chapter_rich(pkg_dir, ch, cctx, cid, sent_lines)
        total_rich += rich["rows"]
        total_notes += rich["notes"]
        rich_warnings.extend(rich["warnings"])
        # 'sentences' counts every text line, figure marker lines included.
        if sentences_decl != len(sent_ids):
            raise PackError("%s: manifest 'sentences' is %d but text file has %d sentences" % (cctx, sentences_decl, len(sent_ids)))
        if narrated_decl != len(seen_text_ids):
            raise PackError(
                "%s: manifest 'narrated_sentences' is %d but cue file has %d distinct text cues"
                % (cctx, narrated_decl, len(seen_text_ids))
            )
        total_sentences += len(sent_ids)
        total_narrated += len(seen_text_ids)
        total_cues += len(rows)
        total_unmatched += n_unmatched
        total_gaps += n_gap
        ch_summaries.append(
            {
                "id": cid,
                "order": order,
                "title": ch["title"],
                "audio_id": audio_id,
                "start_ms": start_ms,
                "end_ms": end_ms,
                "sentences": len(sent_ids),
                "narrated_sentences": len(seen_text_ids),
                "cue_rows": len(rows),
                "text_cues": len(seen_text_ids),
                "unmatched_cues": n_unmatched,
                "gap_cues": n_gap,
                "text": ch["text"],
                "cues": ch["cues"],
                "figures": n_figs,
                "inline_images": n_inl,
            }
        )

    if "inline_images" in book:
        ib = book["inline_images"]
        if not isinstance(ib, dict) or ib.get("format") != INLINE_FORMAT:
            raise PackError("manifest.json: book.inline_images must be an object with format %r" % INLINE_FORMAT)
        cnt = _require_int(ib.get("count"), "manifest.json: book.inline_images.count", 0)
        if cnt != total_inline:
            raise PackError("manifest.json: book.inline_images.count is %d but chapters list %d inline images" % (cnt, total_inline))
    elif total_inline:
        raise PackError("manifest.json: chapters have inline images but book.inline_images is missing")

    if "figures" in book:
        fb = book["figures"]
        if not isinstance(fb, dict) or fb.get("format") != "rgb565le":
            raise PackError("manifest.json: book.figures must be an object with format 'rgb565le'")
        cnt = _require_int(fb.get("count"), "manifest.json: book.figures.count", 0)
        if cnt != total_figures:
            raise PackError("manifest.json: book.figures.count is %d but chapters list %d figures" % (cnt, total_figures))
    elif total_figures:
        raise PackError("manifest.json: chapters have figures but book.figures is missing")

    # source.audio_sha256 must match the audio file used by the first chapter.
    first_audio = audio_by_id[chapters[0]["audio_id"]]
    if first_audio["sha256"] != source["audio_sha256"]:
        raise PackError(
            "manifest.json: 'source.audio_sha256' (%s) does not match sha256 of audio file %r (%s)"
            % (source["audio_sha256"], first_audio["id"], first_audio["sha256"])
        )

    # Chapter ranges must not overlap within one audio file.
    for aid, ranges in ranges_by_audio.items():
        ranges.sort(key=lambda r: (r[0], r[1], r[2]))
        for a, b in zip(ranges, ranges[1:]):
            if b[0] < a[1]:
                raise PackError(
                    "chapter ranges overlap in audio %r: chapter %r (%d..%d ms) and chapter %r (%d..%d ms)"
                    % (aid, a[2], a[0], a[1], b[2], b[0], b[1])
                )

    return {
        "package": pkg_dir,
        "book": book,
        "source": source,
        "audio_files": audio_details,
        "chapters": ch_summaries,
        "sentences": total_sentences,
        "narratable_sentences": total_sentences - total_figures - total_inline,
        "narrated_sentences": total_narrated,
        "cue_rows": total_cues,
        "word_cues": total_word_cues,
        "text_cues": total_narrated,
        "unmatched_cues": total_unmatched,
        "gap_cues": total_gaps,
        "figures": total_figures,
        "inline_images": total_inline,
        "search": validate_search_index(pkg_dir, manifest),
        "rich": {"rows": total_rich, "notes": total_notes, "warnings": rich_warnings},
        "epub_sha256": source["epub_sha256"],
        "glyphs": package_glyphs(pkg_dir, manifest),
    }


def validate_reader_package(pkg_dir: str) -> dict:
    """Also check the fixed buffers and playback clock used by the Nano reader."""
    summary = validate_package(pkg_dir)
    # app/ra_manifest.h, app/ra_chapter.h and core/readalong.h
    if os.path.getsize(os.path.join(pkg_dir, "manifest.json")) > 128 * 1024:
        raise PackError("manifest exceeds the reader's 128 KiB buffer")
    if len(summary["chapters"]) > 128:
        raise PackError("more than 128 chapters in one book")
    ends = {}
    for ch in summary["chapters"]:
        cid, aid = ch["id"], ch["audio_id"]
        if ch["start_ms"] >= ch["end_ms"] or ch["start_ms"] < ends.get(aid, 0):
            raise PackError(f"{cid}: empty or out-of-order chapter range on the playback clock")
        ends[aid] = ch["end_ms"]
        if ch["sentences"] > RA_MAX_SENTENCES or ch["cue_rows"] > RA_MAX_CUES:
            raise PackError(f"{cid}: too many sentences or cues for the reader")
        for key, capacity in (("text", 98304), ("cues", 36864)):
            if os.path.getsize(os.path.join(pkg_dir, ch[key])) >= capacity:
                raise PackError(f"{cid}: {key} must be smaller than {capacity} bytes")
    return summary



# ---------------------------------------------------------------------------
# Word timings (chapters/chNN.words, docs/package-format.md)
# ---------------------------------------------------------------------------

WORD_UNIT_MS = 20
WORDS_MAX_BYTES = 36863           # the device reads a chapter file into 36864 bytes, NUL included
WORD_MIN_MATCH = 0.5              # share of a sentence's words the transcript must confirm
WORD_SWEEP_MS = 2 * WORD_UNIT_MS  # two words in a row shorter than this: the row is not stored
_WORD_SPLIT_RE = re.compile(r"[ \t\n\r\f\v]+")


def sentence_words(line: str) -> list:
    """Words of a chapter line exactly as the device splits them: maximal runs of
    bytes that are not ASCII whitespace (core/readalong.c ra_word_span)."""
    return [w for w in _WORD_SPLIT_RE.split(line) if w]


def _word_weight(word: str) -> int:
    """Spoken length of a word for the by-length share (ra_word_weight): its letters
    (ASCII alphanumerics and one per non-ASCII character) + 1, plus a pause after
    , ; : (2) and . ! ? (4), closing quotes and brackets ignored."""
    wt = 1 + sum(1 for ch in word if ch.isascii() and ch.isalnum() or not ch.isascii())
    core = word
    while core and (core[-1] in "\"')]" or not core[-1].isascii()):
        core = core[:-1]
    if core:
        if core[-1] in ",;:":
            wt += 2
        elif core[-1] in ".!?":
            wt += 4
    return wt


def load_timed_words(path: str) -> list:
    """Timed transcript words [(text, start_ms, end_ms)] sorted by start, from any
    transcript readalong_pack reads plus whisper.cpp word-level JSON
    ({"transcription": [{"text", "offsets": {"from", "to"}}]}, -ml 1), whose
    zero-length tokens the strict loader rejects."""
    with open(path, "rb") as f:
        raw = f.read()
    words = []
    data = None
    try:
        data = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, ValueError):
        data = None
    if (isinstance(data, dict) and isinstance(data.get("transcription"), list)
            and all(isinstance(item, dict) and "offsets" in item
                    and len(str(item.get("text", "")).split()) <= 1 for item in data["transcription"])):
        # whisper.cpp -ml 1: one token per item; a token that does not start
        # with a space continues the word before it ("Don" "ella", "1993" ",").
        for it in data["transcription"]:
            if not isinstance(it, dict):
                continue
            off = it.get("offsets") or {}
            raw = str(it.get("text", ""))
            text = raw.strip()
            if not text or (text.startswith("[") and text.endswith("]")):
                continue
            try:
                a, b = int(off["from"]), int(off["to"])
            except (KeyError, TypeError, ValueError):
                continue
            b = max(a, b)
            if words and not raw[:1].isspace():
                t0, s0, e0 = words[-1]
                words[-1] = (t0 + text, s0, max(e0, b))
                continue
            parts = text.split()
            for k, p in enumerate(parts):
                s = a + (b - a) * k // len(parts)
                e = a + (b - a) * (k + 1) // len(parts)
                words.append((p, s, e))
    else:
        try:
            text = raw.decode("utf-8-sig")
        except UnicodeDecodeError as exc:
            raise PackError("transcript %s is not valid UTF-8: %s" % (path, exc))
        fmt = _detect_transcript_format(path, text)
        if fmt == "srt":
            entries, loose = parse_srt(text)
        else:
            d = json.loads(text)
            if fmt == "whisper":
                entries, loose = parse_whisper_json(d)
            elif fmt == "storyteller":
                entries, loose = parse_storyteller_json(d)
            else:
                entries, loose = [], parse_words_json(d)
        found = list(loose or [])
        for entry in entries:
            found.extend(entry.words or [])
        words = [(w.text.strip(), int(w.start_ms), int(w.end_ms)) for w in found]
    words = [w for w in words if w[0]]
    words.sort(key=lambda w: (w[1], w[2]))
    return words


def _share(t0: int, t1: int, weights: list) -> list:
    """Starts of len(weights) words spread over [t0, t1) by weight."""
    total = sum(weights) or 1
    out, acc = [], 0
    for w in weights:
        out.append(t0 + (t1 - t0) * acc // total)
        acc += w
    return out


def cue_word_starts(line: str, start_ms: int, end_ms: int, timed: list, starts_index: list = None):
    """Word starts (media ms) of one text cue from transcript words, or None when
    the transcript does not confirm enough of the sentence (the device then
    shares the cue by word length). Matched words take their transcript start;
    the words between two matches share that span by length."""
    import bisect
    import difflib
    words = sentence_words(line)
    n = len(words)
    if n == 0 or end_ms - start_ms < WORD_UNIT_MS:
        return None
    keys = starts_index if starts_index is not None else [w[1] for w in timed]
    lo = bisect.bisect_left(keys, start_ms - 1500)
    hi = bisect.bisect_right(keys, end_ms + 500)
    window = timed[lo:hi]
    if not window:
        return None
    book = ["".join(norm_words(w)) for w in words]
    heard = ["".join(norm_words(w[0])) for w in window]
    sm = difflib.SequenceMatcher(a=book, b=heard, autojunk=False)
    anchor = {}
    for blk in sm.get_matching_blocks():
        for k in range(blk.size):
            i, j = blk.a + k, blk.b + k
            if book[i]:
                anchor[i] = window[j][1]
    content = sum(1 for b in book if b)
    if not anchor or len(anchor) < WORD_MIN_MATCH * max(1, content):
        return None
    last_ok = end_ms - WORD_UNIT_MS
    # A word heard after the cue has ended does not confirm the cue. One such
    # match (a short word of the next sentence) is dropped; more mean the
    # sentence runs on past its cue, and clamping those words to the cue end
    # would sweep the underline over them in a few milliseconds. Words heard
    # early are clamped to the cue start and spread below.
    late = [i for i in anchor if anchor[i] >= end_ms]
    if len(late) > 1:
        return None
    for i in late:
        del anchor[i]
    if len(anchor) < WORD_MIN_MATCH * max(1, content):
        return None
    # Keep anchors in order (a late repeat can match early).
    clean, prev = {}, start_ms
    for i in sorted(anchor):
        t = min(max(anchor[i], start_ms), last_ok)
        if t >= prev:
            clean[i] = t
            prev = t
    if not clean:
        return None
    weights = [_word_weight(w) for w in words]
    starts = [None] * n
    idx = sorted(clean)
    for i in idx:
        starts[i] = clean[i]
    # Before the first anchor: from the cue start.
    first = idx[0]
    if first > 0:
        starts[:first] = _share(start_ms, clean[first], weights[:first])
    # Between anchors: the span shared by the words from the left anchor.
    for a, b in zip(idx, idx[1:]):
        if b - a > 1:
            sub = _share(clean[a], clean[b], weights[a:b])
            starts[a + 1:b] = sub[1:]
    # After the last anchor: up to the cue end.
    last = idx[-1]
    if last < n - 1:
        sub = _share(clean[last], end_ms, weights[last:])
        starts[last + 1:] = sub[1:]
    out, prev = [], start_ms
    for t in starts:
        t = min(max(int(t), prev), last_ok)
        out.append(t)
        prev = t
    # Recognizers often stamp a few words with one time (the first words after
    # a pause): spread such a run by length up to the next distinct start.
    k = 0
    while k < n:
        j = k
        while j + 1 < n and out[j + 1] - out[k] < 2 * WORD_UNIT_MS:
            j += 1
        if j > k:
            nxt = out[j + 1] if j + 1 < n else end_ms
            out[k:j + 1] = _share(out[k], nxt, weights[k:j + 1])
        k = j + 1
    # Never store a sweep: two words in a row shorter than WORD_SWEEP_MS each
    # would flick the underline past them; the device's share by length reads
    # better than that.
    spans = [b - a for a, b in zip(out, out[1:] + [end_ms])]
    if any(a < WORD_SWEEP_MS and b < WORD_SWEEP_MS for a, b in zip(spans, spans[1:])):
        return None
    return out


def format_words_row(start_ms: int, end_ms: int, starts: list) -> str:
    """'start_ms<TAB>hex': per word its start after the previous one (the cue start
    for the first) in WORD_UNIT_MS units, two hex digits, saturating at ff. The
    stored starts never drift: each delta is taken from the stored sum."""
    acc = start_ms
    out = []
    for t in starts:
        d = int(round((t - acc) / WORD_UNIT_MS))
        d = max(0, min(255, d))
        if acc + d * WORD_UNIT_MS >= end_ms:
            d = max(0, (end_ms - 1 - acc) // WORD_UNIT_MS)
        acc += d * WORD_UNIT_MS
        out.append("%02x" % d)
    return "%d\t%s" % (start_ms, "".join(out))


def parse_words_hex(hexs: str) -> list:
    if len(hexs) % 2 or not re.fullmatch(r"[0-9a-fA-F]*", hexs):
        raise ValueError("bad hex")
    return [int(hexs[k:k + 2], 16) for k in range(0, len(hexs), 2)]


def _read_chapter_lines(pkg_dir: str, ch: dict) -> dict:
    with open(os.path.join(pkg_dir, ch["text"]), "r", encoding="utf-8") as f:
        lines = [ln.strip(" \t\r") for ln in f.read().split("\n")]
    return {make_text_id(ch["id"], ln): ln for ln in lines if ln}


def _read_text_cues(pkg_dir: str, ch: dict) -> list:
    rows = []
    with open(os.path.join(pkg_dir, ch["cues"]), "r", encoding="utf-8") as f:
        for ln in f.read().split("\n"):
            if not ln.strip() or ln.startswith("#"):
                continue
            c = ln.rstrip("\r").split("\t")
            if len(c) == 4 and c[3] == "text":
                rows.append((c[0], int(c[1]), int(c[2])))
    return rows


def words_path_for(text_rel: str) -> str:
    base = text_rel[:-4] if text_rel.endswith(".txt") else text_rel
    return base + ".words"


def build_package_words(pkg_dir: str, transcript: str, write: bool = True, *, timed=None) -> dict:
    """Write chapters/chNN.words from a transcript's word times for every text cue
    the transcript confirms, and the manifest keys; chapters with none lose
    theirs. Importers can pass preloaded (word, start_ms, end_ms) rows in time order."""
    mpath = os.path.join(pkg_dir, "manifest.json")
    manifest = _read_json(mpath, "manifest.json")
    if timed is None:
        timed = load_timed_words(transcript)
    keys = [w[1] for w in timed]
    report = dict(transcript=os.path.basename(transcript), transcript_words=len(timed),
                  text_cues=0, timed_cues=0, dropped_for_size=0, timed_words=0, chapters=[])
    for ch in manifest.get("chapters", []):
        lines = _read_chapter_lines(pkg_dir, ch)
        rows, nwords = [], 0
        cues = _read_text_cues(pkg_dir, ch)
        for tid, s, e in cues:
            line = lines.get(tid)
            if line is None:
                continue
            starts = cue_word_starts(line, s, e, timed, keys)
            if starts is None:
                continue
            rows.append(format_words_row(s, e, starts))
            nwords += len(starts)
        size, kept = 0, []
        for r in rows:
            if size + len(r) + 1 > WORDS_MAX_BYTES:
                break
            kept.append(r)
            size += len(r) + 1
        dropped = len(rows) - len(kept)
        rel = words_path_for(ch["text"])
        if write:
            p = os.path.join(pkg_dir, rel)
            if kept:
                _write_text(p, "".join(r + "\n" for r in kept))
                ch["words"] = rel
                ch["word_cues"] = len(kept)
            else:
                if os.path.exists(p):
                    os.remove(p)
                ch.pop("words", None)
                ch.pop("word_cues", None)
        report["text_cues"] += len(cues)
        report["timed_cues"] += len(kept)
        report["dropped_for_size"] += dropped
        report["timed_words"] += nwords
        report["chapters"].append(dict(id=ch["id"], text_cues=len(cues), timed_cues=len(kept), bytes=size,
                                       dropped_for_size=dropped))
    if write:
        if report["timed_cues"]:
            manifest.setdefault("book", {})["words"] = dict(unit_ms=WORD_UNIT_MS, source=report["transcript"],
                                                           timed_cues=report["timed_cues"])
        else:
            manifest.get("book", {}).pop("words", None)
        _write_json(mpath, manifest)
    return report


def _validate_chapter_words(pkg_dir: str, ch: dict, cctx: str, cid: str, sent_lines: dict,
                            text_cues: list) -> int:
    """chapters/chNN.words: rows key text cues by start, one hex byte per word."""
    rel = ch.get("words")
    count = ch.get("word_cues")
    if rel is None:
        if count is not None:
            raise PackError("%s: word_cues without words" % cctx)
        return 0
    check_safe_rel_path(rel, "%s.words" % cctx)
    path = os.path.join(pkg_dir, rel)
    if not os.path.isfile(path):
        raise PackError("%s: words file %s is missing" % (cctx, rel))
    if os.path.getsize(path) > WORDS_MAX_BYTES:
        raise PackError("%s: words file %s is over %d bytes (the device cannot read it)"
                        % (cctx, rel, WORDS_MAX_BYTES))
    by_start = {s: (tid, e) for tid, s, e in text_cues}
    seen, rows = set(), 0
    with open(path, "r", encoding="ascii") as f:
        for no, ln in enumerate(f.read().split("\n"), 1):
            if not ln or ln.startswith("#"):
                continue
            wctx = "%s:%d" % (rel, no)
            c = ln.split("\t")
            if len(c) != 2 or not c[0].isdigit():
                raise PackError("%s: expected start_ms<TAB>hex" % wctx)
            s = int(c[0])
            if s not in by_start:
                raise PackError("%s: no text cue starts at %d" % (wctx, s))
            if s in seen:
                raise PackError("%s: cue %d listed twice" % (wctx, s))
            seen.add(s)
            tid, e = by_start[s]
            try:
                d = parse_words_hex(c[1])
            except ValueError:
                raise PackError("%s: bad hex" % wctx)
            n = len(sentence_words(sent_lines[tid]))
            if len(d) != n:
                raise PackError("%s: %d word times for %d words of %s" % (wctx, len(d), n, tid))
            if s + sum(d) * WORD_UNIT_MS >= e:
                raise PackError("%s: a word starts at or after the cue end %d" % (wctx, e))
            rows += 1
    if count is not None and count != rows:
        raise PackError("%s: word_cues %s but %s has %d rows" % (cctx, count, rel, rows))
    return rows


def cmd_words(args) -> int:
    report = build_package_words(args.dir, args.transcript, write=not args.dry_run)
    if args.report:
        _write_json(args.report, report)
    share = report["timed_cues"] * 100.0 / max(1, report["text_cues"])
    print("words: %d of %d text cues timed from %s (%.1f%%), %d words, %d dropped for size%s"
          % (report["timed_cues"], report["text_cues"], report["transcript"], share, report["timed_words"],
             report["dropped_for_size"], " (dry run)" if args.dry_run else ""))
    if not args.dry_run:
        validate_package(args.dir)
    return 0


def cmd_validate(args) -> int:
    summary = validate_package(args.dir)
    gw = glyph_warning(summary["glyphs"])
    if gw:
        print("warning: %s" % gw, file=sys.stderr)
    if summary.get("search") is None:
        print("warning: no search index: Search on the iPod will say 'This book has no search index'; "
              "add one with: readalong_pack.py index %s" % args.dir, file=sys.stderr)
    print(
        "valid: %s - %d chapter(s), %d/%d sentences narrated, %d cue row(s) (%d text, %d unmatched, %d gap), %d audio file(s)"
        % (
            summary["book"]["id"],
            len(summary["chapters"]),
            summary["narrated_sentences"],
            summary["narratable_sentences"],
            summary["cue_rows"],
            summary["text_cues"],
            summary["unmatched_cues"],
            summary["gap_cues"],
            len(summary["audio_files"]),
        )
    )
    return 0


def cmd_inspect(args) -> int:
    summary = validate_package(args.dir)
    b = summary["book"]
    print("Book: %s (%s) by %s [%s]" % (b["title"], b["id"], b["author"], b["language"]))
    cv = b.get("cover")
    if cv:
        print("Cover: %s (%dx%d), %s (%dx%d), RGB565 little-endian" % (
            cv["hero"], cv["width"], cv["height"], cv["thumb"], cv["thumb_width"], cv["thumb_height"]))
    for af in summary["audio_files"]:
        if af["file"]:
            st = "file present, sha256 ok" if af["present"] else "no file declared"
            print(
                "Audio: id=%s  file=%s  duration_ms=%d  sha256=%s  (%s)"
                % (af["id"], af["file"], af["duration_ms"], af["sha256"][:16] + "...", st)
            )
        else:
            print("Audio: id=%s  no file declared  duration_ms=%d  sha256=%s" % (af["id"], af["duration_ms"], af["sha256"][:16] + "..."))
        st = af.get("stream")
        if st:
            print(
                "  stream: %s  %d Hz x %d  %d kbps  %d frames in %d segments (%d frames/seg, %d preroll)  %.1f MB  %.0f ms"
                % (st["format"], st["sample_rate"], st["channels"], st["bitrate_kbps"],
                   st["total_frames"], st["segment_count"], st["frames_per_segment"], st["preroll_frames"],
                   st["total_bytes"] / 1048576.0, st["duration_ms"])
            )
    print(
        "Source: alignment=%s  epub_sha256=%s  audio_sha256=%s"
        % (summary["source"]["alignment"], summary["epub_sha256"][:16] + "...", summary["source"]["audio_sha256"][:16] + "...")
    )
    print("Chapters (%d):" % len(summary["chapters"]))
    for ch in summary["chapters"]:
        print(
            "  %-5s order %-3d %-6d..%-6d ms  %2d/%2d sentences narrated  %d cue row(s) (%d text, %d unmatched, %d gap)  %r  [%s]"
            % (
                ch["id"],
                ch["order"],
                ch["start_ms"],
                ch["end_ms"],
                ch["narrated_sentences"],
                ch["sentences"],
                ch["cue_rows"],
                ch["text_cues"],
                ch["unmatched_cues"],
                ch["gap_cues"],
                ch["title"],
                ch["cues"],
            )
        )
    print(
        "Totals: %d sentence(s), %d narrated, %d cue row(s), audio %r"
        % (summary["sentences"], summary["narrated_sentences"], summary["cue_rows"], summary["chapters"][0]["audio_id"])
    )
    return 0


# ---------------------------------------------------------------------------
# align command
# ---------------------------------------------------------------------------


def cmd_align(args) -> int:
    if not os.path.isfile(args.epub):
        raise PackError("EPUB not found: %s" % args.epub)
    if args.duration_ms is not None and args.duration_ms <= 0:
        raise PackError("--duration-ms must be a positive integer")
    if args.min_match_ratio is None or args.min_match_ratio < 0 or args.min_match_ratio > 1:
        raise PackError("--min-match-ratio must be between 0 and 1")
    book = read_epub(args.epub, getattr(args, "heading_lines", False))
    if not book.chapters:
        raise PackError("EPUB %s has no narratable spine chapters" % args.epub)
    windows = load_transcript(args.transcript, args.format)
    windows, clamped = normalize_windows(windows, args.duration_ms)
    alignment, stats = align_book(book, windows, args.min_match_ratio)
    out_path = args.out
    parent = os.path.dirname(os.path.abspath(out_path))
    if parent:
        os.makedirs(parent, exist_ok=True)
    _write_json(out_path, alignment)
    note = ""
    if clamped:
        note = ", %d window end(s) clamped to --duration-ms" % clamped
    print(
        "aligned: %s -> %s (%d/%d sentences matched, %d unmatched narration span(s), %d chapter(s) without cues%s)"
        % (
            os.path.basename(args.epub),
            out_path,
            stats["matched"],
            stats["sentences"],
            stats["unmatched_narration_spans"],
            len(stats["chapters_without_cues"]),
            note,
        )
    )
    return 0


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="readalong_pack.py",
        description="Align transcripts, pack and validate ReadAlong packages (format v1).",
    )
    sub = p.add_subparsers(dest="command", required=True)

    a = sub.add_parser("align", help="align a transcript to an EPUB and write ALIGNMENT.json")
    a.add_argument("--epub", required=True, help="EPUB file (DRM-free)")
    a.add_argument("--transcript", required=True, help="transcript file (whisper/storyteller/srt/words)")
    a.add_argument("--out", required=True, help="output ALIGNMENT.json path")
    a.add_argument("--duration-ms", type=int, default=None, help="audio duration in ms; ends are clamped and starts beyond it rejected")
    a.add_argument("--format", choices=["whisper", "storyteller", "srt", "words"], default=None, help="transcript format (default: auto-detect)")
    a.add_argument("--min-match-ratio", type=float, default=DEFAULT_MIN_MATCH_RATIO, help="fail as wrong-edition if fewer EPUB sentences match (default 0.15)")
    a.add_argument("--heading-lines", dest="heading_lines", action="store_true", default=False, help="headings are narratable lines too, not only chapter titles (pack with the same flag)")
    a.set_defaults(func=cmd_align)

    pk = sub.add_parser("pack", help="build a package from ALIGNMENT.json or EPUB 3 Media Overlays")
    g = pk.add_mutually_exclusive_group(required=True)
    g.add_argument("--alignment", metavar="FILE", help="ALIGNMENT.json produced by align")
    g.add_argument("--smil", "--epub-overlays", dest="smil", action="store_true", help="read EPUB 3 Media Overlays (SMIL)")
    pk.add_argument("--epub", required=True, help="EPUB file")
    pk.add_argument("--audio", required=True, help="DRM-free audio file (not .m4p)")
    pk.add_argument("--out", required=True, help="output package directory")
    pk.add_argument("--book-id", required=True, help="book id (sanitized to a lowercase slug)")
    pk.add_argument("--title", default=None, help="book title (default: OPF dc:title)")
    pk.add_argument("--author", default=None, help="book author (default: OPF dc:creator)")
    pk.add_argument("--audio-id", default="main", help="audio file id in the manifest (default: main)")
    pk.add_argument("--audio-file-name", default=None, help="name under audio/ in the manifest (default: audio basename)")
    cg = pk.add_mutually_exclusive_group()
    cg.add_argument("--copy-audio", dest="copy_audio", action="store_true", default=False, help="copy the audio file into <out>/audio/<name>")
    cg.add_argument("--no-audio-copy", dest="copy_audio", action="store_false", help="do not copy audio (default)")
    pk.add_argument("--chapter-map", metavar="JSON", default=None, help="JSON mapping source paths to title overrides / skip")
    pk.add_argument("--duration-ms", type=int, default=None, help="audio duration in ms (required if ffprobe is unavailable)")
    pk.add_argument("--alignment-source", choices=list(ALIGNMENT_SOURCES), default="manual", help="manifest source.alignment value for --alignment mode (default: manual)")
    pk.add_argument("--no-figures", dest="figures", action="store_false", default=True, help="do not extract EPUB figures (no markers, no images/)")
    pk.add_argument("--no-rich", dest="rich", action="store_false", default=True, help="do not write chapters/*.rich / *.notes (F5 emphasis, headings, lists, footnotes)")
    pk.add_argument("--heading-lines", dest="heading_lines", action="store_true", default=False, help="headings are narratable lines too, so the rich sidecar can mark them h=1..3 (use the same flag as the align run)")
    pk.add_argument("--dedupe-sentences", action="store_true", default=False, help="skip later sentences whose normalized text repeats within a chapter (recorded in the report)")
    pk.set_defaults(func=cmd_pack)

    v = sub.add_parser("validate", help="validate a package against docs/package-format.md")
    v.add_argument("dir", help="package directory")
    v.set_defaults(func=cmd_validate)

    ix = sub.add_parser("index", help="(re)build search.idx for an existing package and record it in the manifest")
    ix.add_argument("dir", help="package directory")
    ix.set_defaults(func=cmd_index)
    w = sub.add_parser("words", help="time the words inside each sentence from a transcript's word times")
    w.add_argument("dir", help="package directory (rewritten in place: chapters/chNN.words + manifest keys)")
    w.add_argument("--transcript", required=True, help="transcript with word times (whisper.cpp JSON, words JSON, storyteller)")
    w.add_argument("--report", default=None, help="write a JSON report here")
    w.add_argument("--dry-run", action="store_true", help="report only, write nothing")
    w.set_defaults(func=cmd_words)

    i = sub.add_parser("inspect", help="human summary of a package")
    i.add_argument("dir", help="package directory")
    i.set_defaults(func=cmd_inspect)
    return p


def main(argv=None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except PackError as exc:
        print("error: %s" % exc, file=sys.stderr)
        return 1
    except BrokenPipeError:
        return 1


if __name__ == "__main__":
    sys.exit(main())
