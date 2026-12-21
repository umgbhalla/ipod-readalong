#!/usr/bin/env python3
"""Unit/CLI tests for host/readalong_pack.py (stdlib only).

Run from the repo root:
    python3 -m unittest discover -s host/tests -v
"""

import contextlib
import copy
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from xml.sax.saxutils import escape as xml_escape

HERE = Path(__file__).resolve().parent
HOST = HERE.parent
REPO = HOST.parent
sys.path.insert(0, str(HOST))

import readalong_pack as rp  # noqa: E402

SCRIPT = HOST / "readalong_pack.py"
FIXTURE_SRC = REPO / "fixture" / "src"

DURATION = 20000

# Standard synthetic book (original text, 2 chapters, 6 sentences).
BOOK_TITLE = "The Bell Book"
BOOK_AUTHOR = "Test Author"
CH1_TITLE = "The Bell Tower"
CH2_TITLE = "A Letter from the Harbor"
CH1_TEXT = (
    "Mara climbed the old stone steps. The bell above her rang twice.",
    "She stopped at the window and listened.",
)
CH2_TEXT = (
    "A letter arrived before noon. It carried a faded blue seal.",
    "Mara read every word twice.",
)
CH1_SENTENCES = [
    "Mara climbed the old stone steps.",
    "The bell above her rang twice.",
    "She stopped at the window and listened.",
]
CH2_SENTENCES = [
    "A letter arrived before noon.",
    "It carried a faded blue seal.",
    "Mara read every word twice.",
]
# (text, start_ms, end_ms); "It carried a faded blue seal." is deliberately absent.
CH1_TIMES = [(1000, 3200), (3600, 5600), (6200, 8600)]
CH2_TIMES = [(10000, 11600), (12000, 14200), (14800, 17000)]
PREAMBLE = ("This recording is a work of fiction.", 0, 900)
BRIDGE = ("The story continues.", 9000, 9800)
MISSING_SENTENCE = CH2_SENTENCES[1]


# ---------------------------------------------------------------------------
# CLI + fixture helpers
# ---------------------------------------------------------------------------


def run_cli(*argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        try:
            rc = rp.main([str(a) for a in argv])
        except SystemExit as exc:  # argparse errors
            rc = exc.code if isinstance(exc.code, int) else 2
    return rc, out.getvalue(), err.getvalue()


def words_for(sentence, start, end):
    tokens = sentence.split()
    weights = [len(t) for t in tokens]
    spans = rp._allocate_spans(start, end, weights)
    return [
        {"text": tok, "start_ms": a, "end_ms": b} for tok, (a, b) in zip(tokens, spans)
    ]


def srt_time(ms):
    h, rem = divmod(ms, 3600000)
    m, rem = divmod(rem, 60000)
    s, ms_ = divmod(rem, 1000)
    return "%02d:%02d:%02d,%03d" % (h, m, s, ms_)


def whisper_time(ms):
    h, rem = divmod(ms, 3600000)
    m, rem = divmod(rem, 60000)
    s, ms_ = divmod(rem, 1000)
    return "%02d:%02d:%02d,%03d" % (h, m, s, ms_)


def transcript_segments():
    """Audio-order transcript pieces: (text, start, end). All sentences except
    MISSING_SENTENCE, plus preamble narration and a bridge between chapters."""
    segs = [PREAMBLE]
    segs += [(s, a, b) for s, (a, b) in zip(CH1_SENTENCES, CH1_TIMES)]
    segs.append(BRIDGE)
    segs.append((CH2_SENTENCES[0], CH2_TIMES[0][0], CH2_TIMES[0][1]))
    segs.append((CH2_SENTENCES[2], CH2_TIMES[2][0], CH2_TIMES[2][1]))
    return segs


def make_words_transcript():
    words = []
    for text, start, end in transcript_segments():
        words.extend(words_for(text, start, end))
    return {"words": words}


def make_whisper_json():
    segs = []
    for text, start, end in transcript_segments():
        toks = [{"text": "[_BEG_]", "id": 50364, "p": 0.99}]
        for i, w in enumerate(words_for(text, start, end)):
            toks.append({"text": " " + w["text"], "offsets": {"from": w["start_ms"], "to": w["end_ms"]}, "id": 100 + i, "p": 0.9})
        toks.append({"text": "[_TT_1]", "id": 50365, "p": 0.5})
        segs.append(
            {
                "offsets": {"from": start, "to": end},
                "timestamps": {"from": whisper_time(start), "to": whisper_time(end)},
                "text": " " + text,
                "tokens": toks,
            }
        )
    return {"systeminfo": "test", "model": {"type": "test"}, "transcription": segs}


def make_storyteller_json():
    timeline = []
    for text, start, end in transcript_segments():
        timeline.append(
            {
                "type": "sentence",
                "text": text,
                "startTime": start / 1000.0,
                "endTime": end / 1000.0,
                "timeline": [
                    {
                        "type": "word",
                        "text": w["text"],
                        "startTime": w["start_ms"] / 1000.0,
                        "endTime": w["end_ms"] / 1000.0,
                    }
                    for w in words_for(text, start, end)
                ],
            }
        )
    return {
        "transcript": " ".join(s[0] for s in transcript_segments()),
        "timeline": timeline,
        "language": "en",
        "duration": DURATION / 1000.0,
    }


def make_srt_transcript():
    blocks = []
    for i, (text, start, end) in enumerate(transcript_segments(), 1):
        blocks.append("%d\n%s --> %s\n%s\n" % (i, srt_time(start), srt_time(end), text))
    return "\n".join(blocks)


def build_epub(
    path,
    docs,
    title=BOOK_TITLE,
    author=BOOK_AUTHOR,
    language="en",
    overlays=None,
    nav=True,
    ncx=False,
    ncx_titles=None,
):
    """Write a small synthetic EPUB.

    docs: list of dicts with keys id, href (relative to OEBPS/), title (None to
    omit <title>), body (HTML body) or xhtml (full document), overlay (manifest
    media-overlay id), linear ("no" allowed).
    overlays: {id: (href relative to OEBPS/, smil xml string)}.
    """
    files = {}
    manifest = []
    spine = []
    nav_links = []
    for i, d in enumerate(docs):
        did = d.get("id", "doc%d" % (i + 1))
        href = d.get("href", did + ".xhtml")
        if "xhtml" in d:
            xhtml = d["xhtml"]
        else:
            head = ""
            if d.get("title") is not None:
                head = "<title>%s</title>" % xml_escape(d["title"])
            body = d.get("body", "")
            xhtml = (
                '<?xml version="1.0" encoding="UTF-8"?>\n'
                '<html xmlns="http://www.w3.org/1999/xhtml"><head>%s</head><body>%s</body></html>'
                % (head, body)
            )
        files["OEBPS/" + href] = xhtml
        item = '<item id="%s" href="%s" media-type="application/xhtml+xml"' % (did, href)
        if d.get("overlay"):
            item += ' media-overlay="%s"' % d["overlay"]
        item += "/>"
        manifest.append(item)
        lin = ' linear="no"' if d.get("linear") == "no" else ""
        spine.append('<itemref idref="%s"%s/>' % (did, lin))
        nav_links.append('<li><a href="%s">%s</a></li>' % (href, xml_escape(d.get("title") or did)))
    for oid, (ohref, smil) in (overlays or {}).items():
        files["OEBPS/" + ohref] = smil
        manifest.append('<item id="%s" href="%s" media-type="application/smil+xml"/>' % (oid, ohref))
    if nav:
        files["OEBPS/nav.xhtml"] = (
            '<?xml version="1.0" encoding="UTF-8"?>\n'
            '<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Contents</title></head>'
            '<body><nav epub:type="toc"><ol>%s</ol></nav></body></html>' % "".join(nav_links)
        )
        manifest.append('<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>')
    spine_attr = ""
    if ncx:
        titles = ncx_titles or {}
        points = []
        for i, d in enumerate(docs):
            href = d.get("href", d.get("id", "doc%d" % (i + 1)) + ".xhtml")
            label = titles.get(href) or d.get("title")
            if not label:
                continue
            points.append(
                '<navPoint id="np%d"><navLabel><text>%s</text></navLabel><content src="%s"/></navPoint>'
                % (i + 1, xml_escape(label), href)
            )
        files["OEBPS/toc.ncx"] = (
            '<?xml version="1.0" encoding="UTF-8"?>\n'
            '<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1"><navMap>%s</navMap></ncx>'
            % "".join(points)
        )
        manifest.append('<item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>')
        spine_attr = ' toc="ncx"'

    opf = (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<package xmlns="http://www.idpf.org/2007/opf" version="3.0">'
        '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">'
        "<dc:title>%s</dc:title><dc:creator>%s</dc:creator><dc:language>%s</dc:language>"
        "</metadata><manifest>%s</manifest><spine%s>%s</spine></package>"
        % (xml_escape(title), xml_escape(author), language, "".join(manifest), spine_attr, "".join(spine))
    )
    files["OEBPS/package.opf"] = opf
    container = (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
        '<rootfiles><rootfile full-path="OEBPS/package.opf" media-type="application/oebps-package+xml"/></rootfiles></container>'
    )
    with zipfile.ZipFile(path, "w") as zf:
        zf.writestr("mimetype", "application/epub+zip", compress_type=zipfile.ZIP_STORED)
        zf.writestr("META-INF/container.xml", container)
        for name in sorted(files):
            zf.writestr(name, files[name])
    return path


def standard_docs():
    return [
        {"id": "ch1doc", "href": "ch1.xhtml", "title": CH1_TITLE, "body": "<h1>%s</h1>" % CH1_TITLE + "".join("<p>%s</p>" % p for p in CH1_TEXT)},
        {"id": "ch2doc", "href": "ch2.xhtml", "title": CH2_TITLE, "body": "<h1>%s</h1>" % CH2_TITLE + "".join("<p>%s</p>" % p for p in CH2_TEXT)},
    ]


class PackerTestBase(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory(prefix="readalong-test-")
        self.tmp = Path(self._tmp.name)
        self.addCleanup(self._tmp.cleanup)

    # -- builders ---------------------------------------------------------

    def path(self, *parts):
        return self.tmp.joinpath(*parts)

    def make_standard_epub(self, name="book.epub", **kwargs):
        return build_epub(self.path(name), standard_docs(), **kwargs)

    def make_words_file(self, name="words.json", words=None):
        p = self.path(name)
        p.write_text(json.dumps(make_words_transcript() if words is None else words), encoding="utf-8")
        return p

    def make_audio(self, name="audio.mp3", size=2048):
        p = self.path(name)
        # Dummy bytes: ffprobe cannot read them, so --duration-ms is required.
        p.write_bytes(b"ID3" + bytes((i * 7 + 3) % 251 for i in range(size)))
        return p

    def align_standard(self, out_name="alignment.json", epub=None, transcript=None, extra=()):
        epub = epub or self.make_standard_epub()
        if transcript is None:
            transcript = self.make_words_file()
        out = self.path(out_name)
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", transcript, "--out", out, *extra)
        return rc, so, se, out, epub

    def make_valid_package(self, out_name="pkg", extra_pack=()):
        rc, so, se, alignment, epub = self.align_standard()
        self.assertEqual(rc, 0, se)
        audio = self.make_audio()
        out = self.path(out_name)
        rc, so, se = run_cli(
            "pack", "--alignment", alignment, "--epub", epub, "--audio", audio,
            "--out", out, "--book-id", "the-bell-book", "--duration-ms", DURATION,
            "--copy-audio", *extra_pack,
        )
        self.assertEqual(rc, 0, se)
        return out

    def read_json(self, p):
        return json.loads(Path(p).read_text(encoding="utf-8"))

    def write_json(self, p, obj):
        Path(p).write_text(json.dumps(obj, ensure_ascii=False, indent=2), encoding="utf-8")

    def copy_pkg(self, src, name):
        dst = self.path(name)
        shutil.copytree(src, dst)
        return dst

    def assert_fails(self, rc, err, *needles):
        self.assertNotEqual(rc, 0)
        low = err.lower()
        if needles:
            self.assertTrue(any(n.lower() in low for n in needles), "stderr %r does not mention any of %r" % (err, needles))


# ---------------------------------------------------------------------------
# 1. Text normalization / hashing / sentence splitting
# ---------------------------------------------------------------------------


class TextModelTests(unittest.TestCase):
    def test_normalize_and_fnv1a(self):
        self.assertEqual(rp.normalize_text("  Hello\t\tWorld \n "), "hello world")
        # Only ASCII A-Z are lowercased; non-ASCII bytes are kept unchanged.
        self.assertEqual(rp.normalize_text("CAFÉ\u00a0OlÉ"), "cafÉ\u00a0olÉ")
        self.assertEqual(rp.normalize_text("A\u000bB\u000cC"), "a b c")
        self.assertEqual(rp.fnv1a32(b"hello"), 0x4F9F2CAB)
        self.assertEqual(rp.fnv1a32(b""), 0x811C9DC5)
        self.assertEqual(rp.fnv1a32_hex("hello"), "4f9f2cab")
        self.assertEqual(rp.make_text_id("ch01", "  THE Bell\tBook "), "ch01-" + rp.fnv1a32_hex("the bell book"))
        # Known-good value from fixture/src/README.md (docs text_id).
        line = (
            "Every evening, just as the sun slipped behind the hills, Mara climbed "
            "the winding path to the old stone lighthouse."
        )
        self.assertEqual(rp.make_text_id("ch01", line), "ch01-d6676374")

    def test_slugify(self):
        self.assertEqual(rp.slugify_book_id("  The Lantern Keeper!! "), "the-lantern-keeper")
        self.assertEqual(rp.slugify_book_id("Café déjà vu"), "cafe-deja-vu")
        self.assertEqual(rp.slugify_book_id("a---b___c"), "a-b-c")
        self.assertLessEqual(len(rp.slugify_book_id("x" * 200)), 63)
        with self.assertRaises(rp.PackError):
            rp.slugify_book_id("!!!")

    def test_sentence_splitter(self):
        cases = [
            ("Hello world. This is fine!", ["Hello world.", "This is fine!"]),
            ("Mr. Smith went to St. Louis. He met Dr. Jones.", ["Mr. Smith went to St. Louis.", "He met Dr. Jones."]),
            ("J. K. Rowling wrote it. It sold well.", ["J. K. Rowling wrote it.", "It sold well."]),
            ("The U.S. Army came. It stayed.", ["The U.S. Army came.", "It stayed."]),
            ('He said "Go." Then he left.', ['He said "Go."', "Then he left."]),
            ("Wait... What happened?", ["Wait...", "What happened?"]),
            ("She paused… Then she smiled.", ["She paused…", "Then she smiled."]),
            ("Why? Because. No...", ["Why?", "Because.", "No..."]),
            ("It cost 3.14 dollars. Cheap, e.g. a bargain.", ["It cost 3.14 dollars.", "Cheap, e.g. a bargain."]),
            ("No punctuation here", ["No punctuation here"]),
            ("  Multiple   spaces\tbecome one.  Done. ", ["Multiple spaces become one.", "Done."]),
            ("'Tis a test. (Really.) Yes.", ["'Tis a test.", "(Really.)", "Yes."]),
            ("Version 2. 3 dogs came.", ["Version 2.", "3 dogs came."]),
            ("Not a split here. lower case continues.", ["Not a split here. lower case continues."]),
        ]
        for text, expected in cases:
            self.assertEqual(rp.split_sentences(text), expected, text)

    def test_clean_text(self):
        self.assertEqual(rp.clean_text(" a\u00a0 b\u00adc \ufeff "), "a bc")
        self.assertTrue(rp._word_ends_sentence("continues."))
        self.assertTrue(rp._word_ends_sentence('home."'))
        self.assertFalse(rp._word_ends_sentence("Mr."))
        self.assertFalse(rp._word_ends_sentence("U.S."))
        self.assertFalse(rp._word_ends_sentence("3.14"))
        self.assertEqual(rp.norm_words("Don't STOP, café!"), ["don", "t", "stop", "café"])


# ---------------------------------------------------------------------------
# 2. EPUB extraction
# ---------------------------------------------------------------------------


class EpubExtractionTests(PackerTestBase):
    def test_epub_spine_paragraphs_entities_scripts(self):
        docs = [
            {"id": "cover", "href": "cover.xhtml", "title": "Cover", "body": "<p></p>"},
            {"id": "linear_no", "href": "ad.xhtml", "title": "Ad", "body": "<p>Not in linear order.</p>", "linear": "no"},
            {
                "id": "c1", "href": "text/c1.xhtml", "title": "Chapter One: The Bell",
                "body": (
                    "<script>var hidden = 'STOP. DO NOT READ.';</script>"
                    "<style>p { color: red; }</style>"
                    "<p>Mara &amp; Tom climbed the steps. The bell rang twice.</p>"
                    "<p>Mr. Smith&#8217;s lamp burned&nbsp;low &mdash; very low. He waited.</p>"
                    "<p><br/>A final line with <em>emphasis</em>.</p>"
                ),
            },
            {"id": "c2", "href": "text/c2.xhtml", "title": "Chapter Two", "body": "<p>Short chapter. Only two lines.</p>"},
        ]
        epub = build_epub(self.path("book.epub"), docs, nav=False, ncx=True, ncx_titles={"text/c1.xhtml": "NCX One", "text/c2.xhtml": "NCX Two"})
        book = rp.read_epub(str(epub))
        self.assertEqual(book.title, BOOK_TITLE)
        self.assertEqual(book.author, BOOK_AUTHOR)
        self.assertEqual(book.language, "en")
        self.assertEqual([c.source for c in book.chapters], ["OEBPS/text/c1.xhtml", "OEBPS/text/c2.xhtml"])
        self.assertEqual(book.chapters[0].title, "Chapter One: The Bell")
        self.assertEqual(book.chapters[1].title, "Chapter Two")
        self.assertEqual(
            book.chapters[0].doc.paragraphs,
            [
                ["Mara & Tom climbed the steps.", "The bell rang twice."],
                ["Mr. Smith’s lamp burned low — very low.", "He waited."],
                ["A final line with emphasis."],
            ],
        )
        self.assertEqual(book.chapters[1].doc.sentences, ["Short chapter.", "Only two lines."])
        # linear="no" is not part of linear reading order; cover has no narratable text
        self.assertEqual(len(book.spine), 3)

    def test_titles_fallback_nav_ncx_and_chapter_n(self):
        # c1: no <title>, no heading -> NCX label; c2: nothing -> "Chapter 2".
        docs = [
            {"id": "c1", "href": "c1.xhtml", "xhtml": "<html><head></head><body><p>First text. More text.</p></body></html>"},
            {"id": "c2", "href": "c2.xhtml", "xhtml": "<html><head></head><body><p>Second text.</p></body></html>"},
            {"id": "c3", "href": "c3.xhtml", "xhtml": "<html><head></head><body><p>Third text.</p></body></html>"},
        ]
        epub = build_epub(self.path("a.epub"), docs, nav=False, ncx=True, ncx_titles={"c1.xhtml": "From NCX"})
        book = rp.read_epub(str(epub))
        self.assertEqual([c.title for c in book.chapters], ["From NCX", "Chapter 2", "Chapter 3"])

        # nav label fallback when no NCX
        docs2 = [{"id": "c1", "href": "c1.xhtml", "title": "From Nav", "xhtml": "<html><head></head><body><p>Only text here.</p></body></html>"}]
        epub2 = build_epub(self.path("b.epub"), docs2, nav=True)
        book2 = rp.read_epub(str(epub2))
        self.assertEqual(book2.chapters[0].title, "From Nav")

        # heading fallback when no <title>; heading itself is not part of body text
        docs3 = [{"id": "c1", "href": "c1.xhtml", "xhtml": "<html><head></head><body><h2>Heading Title</h2><p>Body sentence.</p></body></html>"}]
        epub3 = build_epub(self.path("c.epub"), docs3, title="Heading Title")
        book3 = rp.read_epub(str(epub3))
        self.assertEqual(book3.chapters[0].title, "Heading Title")
        self.assertEqual(book3.chapters[0].doc.sentences, ["Body sentence."])

    def test_id_texts_collected_for_smil(self):
        docs = [{"id": "c1", "href": "c1.xhtml", "title": "One", "body": '<p><span id="s1">First sentence.</span> <span id="s2">Second sentence.</span></p>'}]
        book = rp.read_epub(str(build_epub(self.path("book.epub"), docs)))
        self.assertEqual(book.chapters[0].doc.id_texts["s1"], "First sentence.")
        self.assertEqual(book.chapters[0].doc.id_texts["s2"], "Second sentence.")

    def test_bad_epub_files_rejected(self):
        with self.assertRaises(rp.PackError):
            rp.read_epub(str(self.path("missing.epub")))
        bad = self.path("bad.epub")
        bad.write_bytes(b"this is not a zip file")
        with self.assertRaises(rp.PackError):
            rp.read_epub(str(bad))
        # zip without container.xml
        no_container = self.path("nocontainer.epub")
        with zipfile.ZipFile(no_container, "w") as zf:
            zf.writestr("mimetype", "application/epub+zip")
        with self.assertRaises(rp.PackError):
            rp.read_epub(str(no_container))


# ---------------------------------------------------------------------------
# 3. Alignment
# ---------------------------------------------------------------------------


class AlignmentTests(PackerTestBase):
    def check_standard_alignment(self, alignment):
        self.assertEqual(set(alignment.keys()), {"version", "chapters"})
        self.assertEqual(alignment["version"], 1)
        self.assertEqual([c["source"] for c in alignment["chapters"]], ["OEBPS/ch1.xhtml", "OEBPS/ch2.xhtml"])
        for ch in alignment["chapters"]:
            self.assertEqual(set(ch.keys()), {"source", "title", "cues", "narration_unmatched", "unmatched_epub"})
        ch1, ch2 = alignment["chapters"]
        self.assertEqual([c["text_id"] for c in ch1["cues"]], ["ch01-" + rp.fnv1a32_hex(s) for s in CH1_SENTENCES])
        self.assertEqual([(c["start_ms"], c["end_ms"]) for c in ch1["cues"]], CH1_TIMES)
        self.assertEqual(ch1["unmatched_epub"], [])
        # preamble (before first match) + bridge (after ch1's last match) both belong to ch01
        self.assertEqual(ch1["narration_unmatched"], [{"start_ms": 0, "end_ms": 900}, {"start_ms": 9000, "end_ms": 9800}])
        self.assertEqual([c["text_id"] for c in ch2["cues"]], ["ch02-" + rp.fnv1a32_hex(CH2_SENTENCES[0]), "ch02-" + rp.fnv1a32_hex(CH2_SENTENCES[2])])
        self.assertEqual([(c["start_ms"], c["end_ms"]) for c in ch2["cues"]], [CH2_TIMES[0], CH2_TIMES[2]])
        self.assertEqual(ch2["narration_unmatched"], [])
        self.assertEqual(ch2["unmatched_epub"], [MISSING_SENTENCE])

    def test_align_words_format_with_gap_and_missing_sentence(self):
        rc, so, se, out, _ = self.align_standard()
        self.assertEqual(rc, 0, se)
        self.check_standard_alignment(self.read_json(out))

    def test_align_auto_detect_and_bare_words_list(self):
        # Bare list of words, auto-detected as words format.
        bare = make_words_transcript()["words"]
        words_path = self.make_words_file("bare.json", bare)
        rc, so, se, out, _ = self.align_standard(out_name="a.json", transcript=words_path)
        self.assertEqual(rc, 0, se)
        self.check_standard_alignment(self.read_json(out))
        # explicit --format words works too
        rc, so, se, out2, _ = self.align_standard(out_name="b.json", transcript=words_path, extra=("--format", "words"))
        self.assertEqual(rc, 0, se)
        self.assertEqual(self.read_json(out), self.read_json(out2))

    def test_word_format_accepts_word_key_and_seconds_keys(self):
        seconds_words = [
            {"word": w["text"], "start": w["start_ms"] / 1000.0, "end": w["end_ms"] / 1000.0}
            for w in make_words_transcript()["words"]
        ]
        wp = self.make_words_file("sec.json", {"words": seconds_words})
        rc, so, se, out, _ = self.align_standard(out_name="sec-align.json", transcript=wp, extra=("--format", "words"))
        self.assertEqual(rc, 0, se)
        self.check_standard_alignment(self.read_json(out))

    def test_align_whisper_storyteller_srt_agree_with_words(self):
        rc, so, se, words_out, _ = self.align_standard()
        self.assertEqual(rc, 0, se)
        expected = self.read_json(words_out)

        whisper_path = self.path("whisper.json")
        self.write_json(whisper_path, make_whisper_json())
        storyteller_path = self.path("storyteller.json")
        self.write_json(storyteller_path, make_storyteller_json())
        srt_path = self.path("transcript.srt")
        srt_path.write_text(make_srt_transcript(), encoding="utf-8")

        for fmt, path, expect_windows in (
            ("whisper", whisper_path, None),
            ("storyteller", storyteller_path, None),
            ("srt", srt_path, None),
        ):
            out = self.path("align-%s.json" % fmt)
            rc, so, se = run_cli("align", "--epub", self.make_standard_epub(), "--transcript", path, "--out", out, "--format", fmt)
            self.assertEqual(rc, 0, "%s: %s" % (fmt, se))
            self.check_standard_alignment(self.read_json(out), )
            self.assertEqual(self.read_json(out), expected, fmt)
            # auto-detect gives the same result
            out2 = self.path("align-%s-auto.json" % fmt)
            rc, so, se = run_cli("align", "--epub", self.make_standard_epub(), "--transcript", path, "--out", out2)
            self.assertEqual(rc, 0, "%s auto: %s" % (fmt, se))
            self.assertEqual(self.read_json(out2), expected, fmt + " auto")

    def test_storyteller_list_and_sentences_object(self):
        base = make_storyteller_json()
        # bare list of sentences (seconds via startTime/endTime)
        lst = [{"text": s["text"], "startTime": s["startTime"], "endTime": s["endTime"]} for s in base["timeline"]]
        p1 = self.path("st-list.json")
        self.write_json(p1, lst)
        rc, so, se, out1, _ = self.align_standard(out_name="st1.json", transcript=p1, extra=("--format", "storyteller"))
        self.assertEqual(rc, 0, se)
        self.check_standard_alignment(self.read_json(out1))
        # object with "sentences" using ms keys
        obj = {"sentences": [{"text": s["text"], "start_ms": int(round(s["startTime"] * 1000)), "end_ms": int(round(s["endTime"] * 1000))} for s in base["timeline"]]}
        p2 = self.path("st-ms.json")
        self.write_json(p2, obj)
        rc, so, se, out2, _ = self.align_standard(out_name="st2.json", transcript=p2, extra=("--format", "storyteller"))
        self.assertEqual(rc, 0, se)
        self.check_standard_alignment(self.read_json(out2))
        # storyteller object with only words (ms keys) uses stream chunking
        p3 = self.make_words_file("st-words.json", {"words": make_words_transcript()["words"]})
        rc, so, se, out3, _ = self.align_standard(out_name="st3.json", transcript=p3, extra=("--format", "storyteller"))
        self.assertEqual(rc, 0, se)
        self.check_standard_alignment(self.read_json(out3))

    def test_whisper_openai_style_seconds_and_whisper_timestamps_only(self):
        # OpenAI-style {"segments": [{"start": sec, "end": sec, "text": ...}]}
        segs = [{"start": a / 1000.0, "end": b / 1000.0, "text": t} for t, a, b in transcript_segments()]
        p = self.path("openai.json")
        self.write_json(p, {"segments": segs})
        rc, so, se, out, _ = self.align_standard(out_name="openai-align.json", transcript=p, extra=("--format", "whisper"))
        self.assertEqual(rc, 0, se)
        self.check_standard_alignment(self.read_json(out))
        # whisper.cpp segment with only timestamps strings (no offsets) and no tokens
        segs2 = [{"timestamps": {"from": whisper_time(a), "to": whisper_time(b)}, "text": " " + t} for t, a, b in transcript_segments()]
        p2 = self.path("tsonly.json")
        self.write_json(p2, {"transcription": segs2})
        rc, so, se, out2, _ = self.align_standard(out_name="ts-align.json", transcript=p2, extra=("--format", "whisper"))
        self.assertEqual(rc, 0, se)
        self.check_standard_alignment(self.read_json(out2))

    def test_whisper_subword_tokens_and_split_sentence_absorption(self):
        # Build a whisper.cpp JSON where "The bell above her rang twice." is split across two
        # segments ("The bell above her" / "rang twice."), tokens are sub-word tokens.
        epub = self.make_standard_epub()
        segs = []
        # preamble as one segment with subword tokens
        segs.append({
            "offsets": {"from": 0, "to": 900},
            "text": " This recording is a work of fiction.",
            "tokens": [{"text": " This", "offsets": {"from": 0, "to": 150}},
                       {"text": " record", "offsets": {"from": 150, "to": 380}},
                       {"text": "ing", "offsets": {"from": 380, "to": 420}},
                       {"text": " is", "offsets": {"from": 420, "to": 520}},
                       {"text": " a", "offsets": {"from": 520, "to": 560}},
                       {"text": " work", "offsets": {"from": 560, "to": 700}},
                       {"text": " of", "offsets": {"from": 700, "to": 760}},
                       {"text": " fiction.", "offsets": {"from": 760, "to": 900}}],
        })
        segs.append({"offsets": {"from": 1000, "to": 3200}, "text": " Mara climbed the old stone steps."})
        segs.append({"offsets": {"from": 3600, "to": 4700}, "text": " The bell above her"})
        segs.append({"offsets": {"from": 4700, "to": 5600}, "text": " rang twice."})
        segs.append({"offsets": {"from": 6200, "to": 8600}, "text": " She stopped at the window and listened."})
        segs.append({"offsets": {"from": 9000, "to": 9800}, "text": " The story continues."})
        segs.append({"offsets": {"from": 10000, "to": 11600}, "text": " A letter arrived before noon."})
        segs.append({"offsets": {"from": 14800, "to": 17000}, "text": " Mara read every word twice."})
        p = self.path("split.json")
        self.write_json(p, {"transcription": segs})
        out = self.path("split-align.json")
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", p, "--out", out, "--format", "whisper")
        self.assertEqual(rc, 0, se)
        al = self.read_json(out)
        ch1, ch2 = al["chapters"]
        # The split sentence is matched across both segments (absorbed).
        self.assertEqual([(c["text_id"], c["start_ms"], c["end_ms"]) for c in ch1["cues"]],
                         [("ch01-" + rp.fnv1a32_hex(s), a, b) for s, (a, b) in zip(CH1_SENTENCES, CH1_TIMES)])
        self.assertEqual(ch1["narration_unmatched"], [{"start_ms": 0, "end_ms": 900}, {"start_ms": 9000, "end_ms": 9800}])
        self.assertEqual(len(ch2["cues"]), 2)
        self.assertEqual(ch2["unmatched_epub"], [MISSING_SENTENCE])

    def test_whisper_segment_with_two_sentences_is_split(self):
        epub = self.make_standard_epub()
        segs = [
            {"offsets": {"from": 1000, "to": 5600}, "text": " Mara climbed the old stone steps. The bell above her rang twice."},
            {"offsets": {"from": 6200, "to": 8600}, "text": " She stopped at the window and listened."},
            {"offsets": {"from": 10000, "to": 14200}, "text": " A letter arrived before noon. It carried a faded blue seal."},
            {"offsets": {"from": 14800, "to": 17000}, "text": " Mara read every word twice."},
        ]
        p = self.path("two.json")
        self.write_json(p, {"transcription": segs})
        out = self.path("two-align.json")
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", p, "--out", out, "--format", "whisper")
        self.assertEqual(rc, 0, se)
        al = self.read_json(out)
        self.assertEqual(len(al["chapters"][0]["cues"]), 3)
        self.assertEqual(len(al["chapters"][1]["cues"]), 3)
        # cues are ordered and non-overlapping
        for ch in al["chapters"]:
            rows = ch["cues"] + ch["narration_unmatched"]
            rows = sorted(rows, key=lambda r: r["start_ms"])
            for a, b in zip(rows, rows[1:]):
                self.assertLessEqual(a["end_ms"], b["start_ms"])

    def test_align_word_stream_pause_chunking_without_punctuation(self):
        # Words with no punctuation at all: windows split on >= 800 ms pauses.
        words = []
        for i, (text, start, end) in enumerate(
            [("hello", 0, 500), ("there", 550, 1000), ("general", 2000, 2500), ("kenobi", 2550, 3000)]
        ):
            words.append({"text": text, "start_ms": start, "end_ms": end})
        docs = [
            {"id": "c1", "href": "c1.xhtml", "title": "One", "body": "<p>Hello there.</p><p>General Kenobi.</p>"},
        ]
        epub = build_epub(self.path("pause.epub"), docs)
        tp = self.path("pause.json")
        self.write_json(tp, {"words": words})
        out = self.path("pause-align.json")
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", tp, "--out", out, "--format", "words")
        self.assertEqual(rc, 0, se)
        al = self.read_json(out)
        self.assertEqual([(c["start_ms"], c["end_ms"]) for c in al["chapters"][0]["cues"]], [(0, 1000), (2000, 3000)])

    def test_align_wrong_edition_rejected(self):
        words = []
        for i, (t, a, b) in enumerate(
            [("Bananas are yellow.", 0, 1000), ("Rockets fly upward.", 1200, 2300), ("Winter brings snow.", 2500, 3600)]
        ):
            words.extend(words_for(t, a, b))
        tp = self.make_words_file("other.json", {"words": words})
        out = self.path("wrong.json")
        rc, so, se = run_cli("align", "--epub", self.make_standard_epub(), "--transcript", tp, "--out", out)
        self.assert_fails(rc, se, "does not match", "wrong edition")
        self.assertFalse(out.exists())
        # --min-match-ratio can force failure even when some sentences match
        rc, so, se, out2, _ = self.align_standard(out_name="strict.json", extra=("--min-match-ratio", "0.99"))
        self.assert_fails(rc, se, "does not match")
        self.assertFalse(out2.exists())

    def test_align_bad_inputs_rejected(self):
        epub = self.make_standard_epub()
        tp = self.make_words_file()
        # missing epub
        rc, so, se = run_cli("align", "--epub", self.path("nope.epub"), "--transcript", tp, "--out", self.path("x.json"))
        self.assert_fails(rc, se, "not found")
        # missing transcript
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", self.path("nope.json"), "--out", self.path("x.json"))
        self.assert_fails(rc, se, "not found")
        # invalid JSON
        bad = self.path("bad.json")
        bad.write_text("{not json", encoding="utf-8")
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", bad, "--out", self.path("x.json"), "--format", "words")
        self.assert_fails(rc, se, "invalid json")
        # empty transcript
        empty = self.path("empty.json")
        self.write_json(empty, {"words": []})
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", empty, "--out", self.path("x.json"), "--format", "words")
        self.assert_fails(rc, se, "no narratable", "no timed")
        # malformed SRT
        srt = self.path("bad.srt")
        srt.write_text("1\nnot a timecode\nHello.\n", encoding="utf-8")
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", srt, "--out", self.path("x.json"), "--format", "srt")
        self.assert_fails(rc, se, "timecode")
        # negative word time
        neg = self.make_words_file("neg.json", {"words": [{"text": "Hello.", "start_ms": -5, "end_ms": 10}]})
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", neg, "--out", self.path("x.json"), "--format", "words")
        self.assert_fails(rc, se, "negative")

    def test_align_backwards_transcript_timestamps_rejected(self):
        epub = self.make_standard_epub()
        words = [
            {"text": "Mara", "start_ms": 3000, "end_ms": 3200},
            {"text": "climbed", "start_ms": 3200, "end_ms": 3400},
            {"text": "up.", "start_ms": 1000, "end_ms": 1200},  # backwards: 1000 < 3000
        ]
        tp = self.make_words_file("back.json", {"words": words})
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", tp, "--out", self.path("x.json"), "--format", "words")
        self.assert_fails(rc, se, "out of order", "backwards")
        # backwards sentence entries in storyteller
        st = self.path("back-st.json")
        self.write_json(st, {"sentences": [{"text": "Mara climbed the old stone steps.", "start_ms": 2000, "end_ms": 3000},
                                           {"text": "The bell above her rang twice.", "start_ms": 1000, "end_ms": 1500}]})
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", st, "--out", self.path("x.json"), "--format", "storyteller")
        self.assert_fails(rc, se, "out of order", "backwards")
        # backwards entry (end <= start)
        st2 = self.path("back2.json")
        self.write_json(st2, {"sentences": [{"text": "The bell above her rang twice.", "start_ms": 500, "end_ms": 500}]})
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", st2, "--out", self.path("x.json"), "--format", "storyteller")
        self.assert_fails(rc, se, "end_ms <= start_ms", "greater than start")
        # SRT backwards
        srt = self.path("back.srt")
        srt.write_text("1\n00:00:05,000 --> 00:00:02,000\nHello.\n", encoding="utf-8")
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", srt, "--out", self.path("x.json"), "--format", "srt")
        self.assert_fails(rc, se, "greater than start")

    def test_align_duration_clamps_and_validates(self):
        epub = self.make_standard_epub()
        tp = self.make_words_file()
        # duration cuts through the final sentence's window end (17000): end clamped, still valid
        out = self.path("clamped.json")
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", tp, "--out", out, "--duration-ms", "16500")
        self.assertEqual(rc, 0, se)
        self.assertIn("clamped", so)
        al = self.read_json(out)
        last = al["chapters"][1]["cues"][-1]
        self.assertEqual((last["start_ms"], last["end_ms"]), (14800, 16500))
        # all cues within duration
        for ch in al["chapters"]:
            for c in ch["cues"] + ch["narration_unmatched"]:
                self.assertLessEqual(c["end_ms"], 16500)
        # duration shorter than a window start -> rejected
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", tp, "--out", self.path("short.json"), "--duration-ms", "10000")
        self.assert_fails(rc, se, "at/after --duration-ms")
        self.assertFalse(self.path("short.json").exists())
        # non-positive duration rejected
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", tp, "--out", self.path("z.json"), "--duration-ms", "0")
        self.assert_fails(rc, se, "--duration-ms")

    def test_align_chapter_with_no_matched_cues_is_kept_empty(self):
        # Transcript covers only chapter 1 (with preamble). ch2 must be kept with empty cues.
        words = []
        for t, a, b in [PREAMBLE] + [(s, a, b) for s, (a, b) in zip(CH1_SENTENCES, CH1_TIMES)]:
            words.extend(words_for(t, a, b))
        tp = self.make_words_file("ch1only.json", {"words": words})
        out = self.path("ch1only-align.json")
        rc, so, se = run_cli("align", "--epub", self.make_standard_epub(), "--transcript", tp, "--out", out)
        self.assertEqual(rc, 0, se)
        al = self.read_json(out)
        self.assertEqual(al["chapters"][1]["cues"], [])
        self.assertEqual(al["chapters"][1]["unmatched_epub"], CH2_SENTENCES)
        self.assertEqual(al["chapters"][0]["narration_unmatched"], [{"start_ms": 0, "end_ms": 900}])
        # Pack: chapter with no matched cues stays with empty cues, counted in report
        audio = self.make_audio()
        pkg = self.path("pkg-ch1")
        rc, so, se = run_cli("pack", "--alignment", out, "--epub", self.make_standard_epub(), "--audio", audio,
                             "--out", pkg, "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio")
        self.assertEqual(rc, 0, se)
        manifest = self.read_json(pkg / "manifest.json")
        self.assertEqual([c["id"] for c in manifest["chapters"]], ["ch01", "ch02"])
        ch2 = manifest["chapters"][1]
        self.assertEqual((ch2["sentences"], ch2["narrated_sentences"], ch2["start_ms"], ch2["end_ms"]), (3, 0, 0, 0))
        self.assertEqual((pkg / "chapters" / "ch02.cues").read_text(encoding="utf-8"), "")
        report = self.read_json(pkg / "alignment-report.json")
        self.assertEqual(report["chapters_without_cues"][0]["id"], "ch02")
        rc, so, se = run_cli("validate", pkg)
        self.assertEqual(rc, 0, se)


# ---------------------------------------------------------------------------
# 4. Pack / validate / inspect happy paths
# ---------------------------------------------------------------------------


class PackValidateInspectTests(PackerTestBase):
    def test_valid_pack_validate_inspect(self):
        pkg = self.make_valid_package()
        # validate
        rc, so, se = run_cli("validate", pkg)
        self.assertEqual(rc, 0, se)
        self.assertEqual(len(so.strip().splitlines()), 1)
        self.assertIn("valid:", so)
        self.assertIn("5/6 sentences narrated", so)
        # inspect
        rc, so, se = run_cli("inspect", pkg)
        self.assertEqual(rc, 0, se)
        self.assertIn("The Bell Book (the-bell-book) by Test Author [en]", so)
        self.assertIn("ch01", so)
        self.assertIn("ch02", so)
        self.assertIn("The Bell Tower", so)
        self.assertIn("A Letter from the Harbor", so)

        manifest = self.read_json(pkg / "manifest.json")
        self.assertEqual(manifest["format"], "ipod-readalong")
        self.assertEqual(manifest["version"], 1)
        search = manifest["book"].pop("search")
        self.assertEqual(search["file"], "search.idx")
        self.assertEqual(search["bytes"], (pkg / "search.idx").stat().st_size)
        self.assertEqual(manifest["book"], {"id": "the-bell-book", "title": BOOK_TITLE, "author": BOOK_AUTHOR, "language": "en"})
        af = manifest["audio"]["files"][0]
        self.assertEqual(af["id"], "main")
        self.assertEqual(af["file"], "audio/audio.mp3")
        self.assertEqual(af["duration_ms"], DURATION)
        self.assertEqual(af["sha256"], rp.sha256_file(str(self.path("audio.mp3"))))
        self.assertTrue((pkg / "audio" / "audio.mp3").is_file())
        self.assertEqual(manifest["source"]["alignment"], "manual")
        self.assertEqual(manifest["source"]["audio_sha256"], af["sha256"])
        self.assertEqual(manifest["source"]["epub_sha256"], rp.sha256_file(str(self.path("book.epub"))))
        self.assertEqual(set(manifest.keys()), {"format", "version", "book", "audio", "chapters", "source"})
        self.assertEqual(set(af.keys()), {"id", "file", "sha256", "duration_ms"})

        ch1, ch2 = manifest["chapters"]
        self.assertEqual(ch1["id"], "ch01")
        self.assertEqual(ch1["order"], 1)
        self.assertEqual(ch1["title"], CH1_TITLE)
        self.assertEqual((ch1["start_ms"], ch1["end_ms"]), (0, 9800))
        self.assertEqual((ch1["sentences"], ch1["narrated_sentences"]), (3, 3))
        self.assertEqual((ch1["text"], ch1["cues"], ch1["audio_id"]), ("chapters/ch01.txt", "chapters/ch01.cues", "main"))
        self.assertEqual(ch2["id"], "ch02")
        self.assertEqual(ch2["order"], 2)
        self.assertEqual(ch2["title"], CH2_TITLE)
        self.assertEqual((ch2["start_ms"], ch2["end_ms"]), (10000, 17000))
        self.assertEqual((ch2["sentences"], ch2["narrated_sentences"]), (3, 2))

        # text files: UTF-8, LF, trailing newline, one sentence per line, blank lines between paragraphs
        t1 = (pkg / "chapters" / "ch01.txt").read_text(encoding="utf-8")
        self.assertEqual(t1, "\n".join(CH1_SENTENCES[:2]) + "\n\n" + CH1_SENTENCES[2] + "\n")
        t2 = (pkg / "chapters" / "ch02.txt").read_text(encoding="utf-8")
        self.assertEqual(t2, "\n".join(CH2_SENTENCES[:2]) + "\n\n" + CH2_SENTENCES[2] + "\n")
        self.assertNotIn("\r", t1 + t2)

        # cue tables: sorted by start_ms, text rows + unmatched narration row
        c1 = (pkg / "chapters" / "ch01.cues").read_text(encoding="utf-8")
        rows1 = [line.split("\t") for line in c1.splitlines()]
        self.assertEqual(
            rows1,
            [
                ["-", "0", "900", "unmatched"],
                ["ch01-" + rp.fnv1a32_hex(CH1_SENTENCES[0]), "1000", "3200", "text"],
                ["ch01-" + rp.fnv1a32_hex(CH1_SENTENCES[1]), "3600", "5600", "text"],
                ["ch01-" + rp.fnv1a32_hex(CH1_SENTENCES[2]), "6200", "8600", "text"],
                ["-", "9000", "9800", "unmatched"],
            ],
        )
        c2 = (pkg / "chapters" / "ch02.cues").read_text(encoding="utf-8")
        rows2 = [line.split("\t") for line in c2.splitlines()]
        self.assertEqual([r[1] for r in rows2], ["10000", "14800"])
        self.assertEqual(rows2[0][:3], ["ch02-" + rp.fnv1a32_hex(CH2_SENTENCES[0]), "10000", "11600"])
        self.assertTrue(all(r[3] == "text" for r in rows2))

        # alignment report
        report = self.read_json(pkg / "alignment-report.json")
        self.assertEqual(report["mode"], "alignment")
        self.assertEqual(report["summary"]["chapters_packed"], 2)
        self.assertEqual(report["summary"]["sentences"], 6)
        self.assertEqual(report["summary"]["narrated_sentences"], 5)
        self.assertEqual(report["summary"]["unmatched_epub_sentences"], 1)
        self.assertEqual(report["summary"]["unmatched_narration_spans"], 2)
        self.assertEqual(report["unmatched_epub"], [{"chapter": "ch02", "source": "OEBPS/ch2.xhtml", "text": MISSING_SENTENCE}])
        self.assertEqual(
            report["unmatched_narration"],
            [{"chapter": "ch01", "start_ms": 0, "end_ms": 900}, {"chapter": "ch01", "start_ms": 9000, "end_ms": 9800}],
        )
        rc1 = report["chapters"][0]
        self.assertEqual((rc1["id"], rc1["sentences"], rc1["narrated_sentences"]), ("ch01", 3, 3))
        self.assertEqual(rc1["unmatched_epub"], [])
        rc2 = report["chapters"][1]
        self.assertEqual((rc2["id"], rc2["sentences"], rc2["narrated_sentences"]), ("ch02", 3, 2))
        self.assertEqual(rc2["unmatched_epub"], [MISSING_SENTENCE])
        self.assertEqual(report["skipped_chapters"], [])
        self.assertEqual(report["chapters_without_cues"], [])

    def test_pack_book_id_title_author_audio_options(self):
        rc, so, se, alignment, epub = self.align_standard()
        self.assertEqual(rc, 0, se)
        audio = self.make_audio("My Narration.mp3")
        out = self.path("pkg2")
        rc, so, se = run_cli(
            "pack", "--alignment", alignment, "--epub", epub, "--audio", audio, "--out", out,
            "--book-id", "  The Bell Book — A Test!  ", "--title", "Custom Title", "--author", "Custom Author",
            "--audio-id", "main2", "--audio-file-name", "bell.mp3", "--copy-audio",
            "--duration-ms", str(DURATION), "--alignment-source", "whisper",
        )
        self.assertEqual(rc, 0, se)
        m = self.read_json(out / "manifest.json")
        self.assertEqual(m["book"]["id"], "the-bell-book-a-test")
        self.assertEqual(m["book"]["title"], "Custom Title")
        self.assertEqual(m["book"]["author"], "Custom Author")
        self.assertEqual(m["audio"]["files"][0]["id"], "main2")
        self.assertEqual(m["audio"]["files"][0]["file"], "audio/bell.mp3")
        self.assertTrue((out / "audio" / "bell.mp3").is_file())
        self.assertEqual(m["chapters"][0]["audio_id"], "main2")
        self.assertEqual(m["source"]["alignment"], "whisper")
        rc, so, se = run_cli("validate", out)
        self.assertEqual(rc, 0, se)

        # Title/author fallback when OPF metadata is missing uses defaults.
        docs = standard_docs()
        epub_no_meta = build_epub(self.path("nometa.epub"), docs, title=" ", author=" ")
        rc, so, se, al2, _ = self.align_standard(out_name="al2.json", epub=epub_no_meta)
        self.assertEqual(rc, 0, se)
        out2 = self.path("pkg-nometa")
        rc, so, se = run_cli("pack", "--alignment", al2, "--epub", epub_no_meta, "--audio", audio, "--out", out2,
                             "--book-id", "book-7", "--duration-ms", str(DURATION), "--copy-audio")
        self.assertEqual(rc, 0, se)
        m2 = self.read_json(out2 / "manifest.json")
        self.assertEqual(m2["book"]["title"], "Untitled")
        self.assertEqual(m2["book"]["author"], "Unknown")
        self.assertEqual(m2["book"]["language"], "en")

    def test_pack_without_copy_audio_and_no_audio_copy_flag(self):
        rc, so, se, alignment, epub = self.align_standard()
        self.assertEqual(rc, 0, se)
        audio = self.make_audio()
        for flag in (None, "--no-audio-copy"):
            name = "pkg-nocopy" if flag is None else "pkg-explicit-nocopy"
            out = self.path(name)
            argv = ["pack", "--alignment", alignment, "--epub", epub, "--audio", audio, "--out", out,
                    "--book-id", "bell", "--duration-ms", str(DURATION)]
            if flag:
                argv.append(flag)
            rc, so, se = run_cli(*argv)
            self.assertEqual(rc, 0, se)
            m = self.read_json(out / "manifest.json")
            # manifest always points at audio/<basename>
            self.assertEqual(m["audio"]["files"][0]["file"], "audio/audio.mp3")
            self.assertFalse((out / "audio" / "audio.mp3").exists())
            # validate must reject a declared-but-missing audio file
            rc, so, se = run_cli("validate", out)
            self.assert_fails(rc, se, "audio file not found")
            report = self.read_json(out / "alignment-report.json")
            self.assertTrue(any("not copied" in w for w in report["warnings"]))
            # placing the DRM-free file there manually makes it valid
            (out / "audio").mkdir(exist_ok=True)
            shutil.copyfile(audio, out / "audio" / "audio.mp3")
            rc, so, se = run_cli("validate", out)
            self.assertEqual(rc, 0, se)

    def test_repack_is_deterministic_and_preserves_alignment_chapter_order(self):
        rc, so, se, alignment, epub = self.align_standard()
        self.assertEqual(rc, 0, se)
        audio = self.make_audio()
        out_a = self.path("pkg-a")
        out_b = self.path("pkg-b")
        for out in (out_a, out_b):
            rc, so, se = run_cli("pack", "--alignment", alignment, "--epub", epub, "--audio", audio, "--out", out,
                                 "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio")
            self.assertEqual(rc, 0, se)
        for rel in ("manifest.json", "chapters/ch01.txt", "chapters/ch01.cues", "chapters/ch02.txt",
                    "chapters/ch02.cues", "alignment-report.json", "audio/audio.mp3"):
            self.assertEqual((out_a / rel).read_bytes(), (out_b / rel).read_bytes(), rel)
        # Repack over the same directory is stable too.
        before = (out_a / "chapters" / "ch01.cues").read_bytes()
        rc, so, se = run_cli("pack", "--alignment", alignment, "--epub", epub, "--audio", audio, "--out", out_a,
                             "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio")
        self.assertEqual(rc, 0, se)
        self.assertEqual(before, (out_a / "chapters" / "ch01.cues").read_bytes())

        # Chapters in the alignment listed in reverse order still pack in EPUB spine order.
        al = self.read_json(alignment)
        al["chapters"] = list(reversed(al["chapters"]))
        rev = self.path("reversed-align.json")
        self.write_json(rev, al)
        out_c = self.path("pkg-c")
        rc, so, se = run_cli("pack", "--alignment", rev, "--epub", epub, "--audio", audio, "--out", out_c,
                             "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio")
        self.assertEqual(rc, 0, se)
        self.assertEqual((out_a / "chapters" / "ch01.cues").read_bytes(), (out_c / "chapters" / "ch01.cues").read_bytes())
        self.assertEqual((out_a / "manifest.json").read_bytes(), (out_c / "manifest.json").read_bytes())

    def test_chapter_map_title_override_and_skip(self):
        rc, so, se, alignment, epub = self.align_standard()
        self.assertEqual(rc, 0, se)
        audio = self.make_audio()
        cm = self.path("chapter-map.json")
        self.write_json(cm, {"OEBPS/ch1.xhtml": "Renamed One", "ch2.xhtml": {"title": "Renamed Two"}})
        out = self.path("pkg-map")
        rc, so, se = run_cli("pack", "--alignment", alignment, "--epub", epub, "--audio", audio, "--out", out,
                             "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio", "--chapter-map", cm)
        self.assertEqual(rc, 0, se)
        m = self.read_json(out / "manifest.json")
        self.assertEqual([c["title"] for c in m["chapters"]], ["Renamed One", "Renamed Two"])
        rc, so, se = run_cli("validate", out)
        self.assertEqual(rc, 0, se)

        # skip chapter 2 -> listed in report skipped_chapters, package validates
        cm2 = self.path("chapter-map2.json")
        self.write_json(cm2, [{"source": "OEBPS/ch2.xhtml", "skip": True}])
        out2 = self.path("pkg-map-skip")
        rc, so, se = run_cli("pack", "--alignment", alignment, "--epub", epub, "--audio", audio, "--out", out2,
                             "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio", "--chapter-map", cm2)
        self.assertEqual(rc, 0, se)
        m2 = self.read_json(out2 / "manifest.json")
        self.assertEqual([c["id"] for c in m2["chapters"]], ["ch01"])
        report = self.read_json(out2 / "alignment-report.json")
        self.assertEqual(report["skipped_chapters"], [{"source": "OEBPS/ch2.xhtml", "title": CH2_TITLE, "reason": "chapter-map"}])
        self.assertFalse((out2 / "chapters" / "ch02.txt").exists())
        rc, so, se = run_cli("validate", out2)
        self.assertEqual(rc, 0, se)

    def test_pack_alignment_missing_chapter_is_skipped_and_reported(self):
        rc, so, se, alignment, epub = self.align_standard()
        self.assertEqual(rc, 0, se)
        al = self.read_json(alignment)
        al["chapters"] = [al["chapters"][0]]
        trimmed = self.path("trimmed.json")
        self.write_json(trimmed, al)
        audio = self.make_audio()
        out = self.path("pkg-trimmed")
        rc, so, se = run_cli("pack", "--alignment", trimmed, "--epub", epub, "--audio", audio, "--out", out,
                             "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio")
        self.assertEqual(rc, 0, se)
        m = self.read_json(out / "manifest.json")
        self.assertEqual([c["id"] for c in m["chapters"]], ["ch01"])
        report = self.read_json(out / "alignment-report.json")
        self.assertEqual(report["skipped_chapters"][0]["source"], "OEBPS/ch2.xhtml")
        self.assertEqual(report["skipped_chapters"][0]["reason"], "not in alignment")
        rc, so, se = run_cli("validate", out)
        self.assertEqual(rc, 0, se)

    def test_cli_runs_as_subprocess(self):
        rc, so, se, alignment, epub = self.align_standard()
        self.assertEqual(rc, 0, se)
        audio = self.make_audio()
        out = self.path("pkg-sub")
        res = subprocess.run(
            [sys.executable, str(SCRIPT), "pack", "--alignment", str(alignment), "--epub", str(epub), "--audio", str(audio),
             "--out", str(out), "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio"],
            capture_output=True, text=True,
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        res = subprocess.run([sys.executable, str(SCRIPT), "validate", str(out)], capture_output=True, text=True)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertTrue(res.stdout.startswith("valid:"))
        res = subprocess.run([sys.executable, str(SCRIPT), "inspect", str(out)], capture_output=True, text=True)
        self.assertEqual(res.returncode, 0, res.stderr)
        # invalid package exits non-zero with a clear stderr message
        (out / "manifest.json").unlink()
        res = subprocess.run([sys.executable, str(SCRIPT), "validate", str(out)], capture_output=True, text=True)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("manifest", res.stderr.lower())


# ---------------------------------------------------------------------------
# 5. Pack rejection cases (alignment input, audio, duration, wrong edition)
# ---------------------------------------------------------------------------


class PackRejectionTests(PackerTestBase):
    def aligned(self):
        rc, so, se, alignment, epub = self.align_standard()
        self.assertEqual(rc, 0, se)
        return alignment, epub

    def pack_alignment(self, alignment, epub, audio, out, extra=()):
        return run_cli("pack", "--alignment", alignment, "--epub", epub, "--audio", audio, "--out", out,
                       "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio", *extra)

    def test_backwards_out_of_order_and_overlapping_alignment_cues_rejected(self):
        alignment, epub = self.aligned()
        audio = self.make_audio()
        base = self.read_json(alignment)

        def variant(name, mutate):
            al = copy.deepcopy(base)
            mutate(al["chapters"][0])
            p = self.path(name + ".json")
            self.write_json(p, al)
            out = self.path("out-" + name)
            rc, so, se = self.pack_alignment(p, epub, audio, out)
            self.assertFalse((out / "manifest.json").exists(), name)
            return rc, se

        # out-of-order cues (swap first two)
        rc, se = variant("outoforder", lambda ch: ch["cues"].__setitem__(slice(0, 2), [ch["cues"][1], ch["cues"][0]]))
        self.assert_fails(rc, se, "out of order", "backwards")

        # overlapping cues: extend cue 1 into cue 2
        def overlap(ch):
            ch["cues"][0]["end_ms"] = ch["cues"][1]["start_ms"] + 100
        rc, se = variant("overlap", overlap)
        self.assert_fails(rc, se, "overlapping cues")

        # backwards cue (end <= start)
        def backwards(ch):
            ch["cues"][0]["end_ms"] = ch["cues"][0]["start_ms"]
        rc, se = variant("backwards", backwards)
        self.assert_fails(rc, se, "backwards")

        # negative cue
        def negative(ch):
            ch["cues"][0]["start_ms"] = -10
        rc, se = variant("negative", negative)
        self.assert_fails(rc, se, "negative")

        # narration_unmatched overlapping a text cue
        def span_overlap(ch):
            ch["narration_unmatched"].insert(1, {"start_ms": 3000, "end_ms": 3500})
        rc, se = variant("spanoverlap", span_overlap)
        self.assert_fails(rc, se, "overlapping")

        # duplicate text_id (same sentence mapped twice at different times)
        def dup_tid(ch):
            ch["cues"].append({"text_id": ch["cues"][0]["text_id"], "start_ms": 8700, "end_ms": 8900})
        rc, se = variant("duptid", dup_tid)
        self.assert_fails(rc, se, "duplicate text_id")

        # backwards narration span
        def bad_span(ch):
            ch["narration_unmatched"].append({"start_ms": 9500, "end_ms": 9400})
        rc, se = variant("badspan", bad_span)
        self.assert_fails(rc, se, "backwards")

    def test_bad_alignment_files_rejected(self):
        alignment, epub = self.aligned()
        audio = self.make_audio()
        # missing alignment
        rc, so, se = self.pack_alignment(self.path("missing.json"), epub, audio, self.path("o1"))
        self.assert_fails(rc, se, "not found")
        # bad JSON
        bad = self.path("bad.json")
        bad.write_text("{oops", encoding="utf-8")
        rc, so, se = self.pack_alignment(bad, epub, audio, self.path("o2"))
        self.assert_fails(rc, se, "invalid json")
        # wrong version
        p = self.path("v2.json")
        self.write_json(p, {"version": 2, "chapters": []})
        rc, so, se = self.pack_alignment(p, epub, audio, self.path("o3"))
        self.assert_fails(rc, se, "version")
        # neither --alignment nor --smil
        rc, so, se = run_cli("pack", "--epub", epub, "--audio", audio, "--out", self.path("o4"), "--book-id", "x", "--duration-ms", str(DURATION))
        self.assertNotEqual(rc, 0)
        self.assertIn("--alignment", se)
        # both --alignment and --smil
        rc, so, se = run_cli("pack", "--alignment", alignment, "--smil", "--epub", epub, "--audio", audio, "--out", self.path("o5"), "--book-id", "x", "--duration-ms", str(DURATION))
        self.assertNotEqual(rc, 0)

    def test_pack_bad_files_and_options_rejected(self):
        alignment, epub = self.aligned()
        audio = self.make_audio()
        out = self.path("out")
        # missing epub
        rc, so, se = self.pack_alignment(alignment, self.path("missing.epub"), audio, out)
        self.assert_fails(rc, se, "epub not found")
        # missing audio
        rc, so, se = self.pack_alignment(alignment, epub, self.path("missing.mp3"), out)
        self.assert_fails(rc, se, "audio file not found")
        # DRM .m4p audio
        m4p = self.path("protected.m4p")
        m4p.write_bytes(b"drm-ish")
        rc, so, se = self.pack_alignment(alignment, epub, m4p, out)
        self.assert_fails(rc, se, "drm", ".m4p")
        # no duration and ffprobe cannot read the dummy audio -> clear error
        rc, so, se = run_cli("pack", "--alignment", alignment, "--epub", epub, "--audio", audio, "--out", out,
                             "--book-id", "bell", "--copy-audio")
        self.assert_fails(rc, se, "duration", "--duration-ms")
        # invalid book-id (empty slug)
        rc, so, se = run_cli("pack", "--alignment", alignment, "--epub", epub, "--audio", audio, "--out", out,
                             "--book-id", "!!!", "--duration-ms", str(DURATION))
        self.assert_fails(rc, se, "book-id")
        # invalid audio id
        rc, so, se = self.pack_alignment(alignment, epub, audio, out, extra=("--audio-id", "bad id with spaces"))
        self.assert_fails(rc, se, "audio-id")
        # invalid audio file name with a slash
        rc, so, se = self.pack_alignment(alignment, epub, audio, out, extra=("--audio-file-name", "../evil.mp3"))
        self.assert_fails(rc, se, "audio-file-name")
        # bad chapter map
        cm = self.path("cm.json")
        self.write_json(cm, {"OEBPS/ch1.xhtml": 42})
        rc, so, se = self.pack_alignment(alignment, epub, audio, out, extra=("--chapter-map", cm))
        self.assert_fails(rc, se, "chapter map")
        self.assertFalse((out / "manifest.json").exists())

    def test_duration_too_short_rejected(self):
        alignment, epub = self.aligned()
        audio = self.make_audio()
        out = self.path("out-short")
        # last cue ends at 17000 ms; 16000 ms is beyond duration
        rc, so, se = run_cli("pack", "--alignment", alignment, "--epub", epub, "--audio", audio, "--out", out,
                             "--book-id", "bell", "--duration-ms", "16000", "--copy-audio")
        self.assert_fails(rc, se, "exceeds audio duration", "duration")
        self.assertFalse((out / "manifest.json").exists())
        # wrong --duration-ms in align also surfaces in pack
        rc, so, se, al_short, _ = self.align_standard(out_name="short-al.json", extra=("--duration-ms", "9500"))
        self.assert_fails(rc, se, "at/after --duration-ms")
        self.assertFalse(al_short.exists())
        # a smaller duration that still contains every cue is accepted
        out_ok = self.path("out-ok")
        rc, so, se = run_cli("pack", "--alignment", alignment, "--epub", epub, "--audio", audio, "--out", out_ok,
                             "--book-id", "bell", "--duration-ms", "17000", "--copy-audio")
        self.assertEqual(rc, 0, se)
        rc, so, se = run_cli("validate", out_ok)
        self.assertEqual(rc, 0, se)

    def test_wrong_edition_alignment_rejected(self):
        # Alignment made for the standard book, packed against a different EPUB.
        alignment, epub = self.aligned()
        audio = self.make_audio()
        other_docs = [
            {"id": "c1", "href": "other1.xhtml", "title": "Other One", "body": "<p>Completely different words appear here.</p>"},
            {"id": "c2", "href": "other2.xhtml", "title": "Other Two", "body": "<p>Nothing in common with the first book.</p>"},
        ]
        other_epub = build_epub(self.path("other.epub"), other_docs, title="Other Book")
        out = self.path("out-other")
        rc, so, se = self.pack_alignment(alignment, other_epub, audio, out)
        self.assert_fails(rc, se, "not a narratable spine chapter", "wrong edition")
        self.assertFalse((out / "manifest.json").exists())

        # Same chapter source names, but the text changed (new edition) -> unknown text_id.
        changed_docs = standard_docs()
        changed_docs[0]["body"] = "<p>Mara climbed the old stone steps. The bell above her rang three times.</p><p>She stopped at the window and listened.</p>"
        changed_epub = build_epub(self.path("changed.epub"), changed_docs)
        out2 = self.path("out-changed")
        rc, so, se = self.pack_alignment(alignment, changed_epub, audio, out2)
        self.assert_fails(rc, se, "not found in epub chapter", "different edition")
        self.assertFalse((out2 / "manifest.json").exists())

    def test_overlapping_chapter_ranges_rejected(self):
        alignment, epub = self.aligned()
        audio = self.make_audio()
        al = self.read_json(alignment)
        # Move ch02's first cue into ch01's range (ch01 ends at 9800 because of its bridge narration):
        # ch02 then starts at 9300, overlapping ch01's 0..9800 range in the same audio file.
        al["chapters"][1]["cues"][0]["start_ms"] = 9300
        al["chapters"][1]["cues"][0]["end_ms"] = 10600
        p = self.path("swapped.json")
        self.write_json(p, al)
        out = self.path("out-swap")
        rc, so, se = self.pack_alignment(p, epub, audio, out)
        self.assert_fails(rc, se, "overlap", "range")
        self.assertFalse((out / "manifest.json").exists())

    def test_audio_duration_probe_mismatch_rejected(self):
        # Only meaningful when ffprobe is installed and can read a real file.
        if not shutil.which("ffprobe"):
            self.skipTest("ffprobe not available")
        wav = self.path("tone.wav")
        import wave, struct
        with wave.open(str(wav), "wb") as w:
            w.setnchannels(1)
            w.setsampwidth(2)
            w.setframerate(8000)
            w.writeframes(struct.pack("<h", 0) * 8000)  # 1.0 s
        alignment, epub = self.aligned()
        out = self.path("out-wav")
        rc, so, se = run_cli("pack", "--alignment", alignment, "--epub", epub, "--audio", wav, "--out", out,
                             "--book-id", "bell", "--duration-ms", "9000", "--copy-audio")
        self.assert_fails(rc, se, "disagrees with --duration-ms", "ffprobe")


# ---------------------------------------------------------------------------
# 6. SMIL (EPUB 3 Media Overlays)
# ---------------------------------------------------------------------------


SMIL_ID_BODY = (
    '<h1>%s</h1>'
    '<p><span id="a">%s</span> <span id="b">%s</span></p>'
    '<p><span id="c">%s</span></p>'
)


def smil_doc(pars, textref="../ch1.xhtml"):
    items = []
    for text_src, audio_src, begin, end in pars:
        a = '<audio src="%s"' % audio_src
        if begin is not None:
            a += ' clipBegin="%s"' % begin
        a += ' clipEnd="%s"/>' % end
        items.append("<par><text src=\"%s\"/>%s</par>" % (text_src, a))
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<smil xmlns="http://www.w3.org/ns/SMIL" xmlns:epub="http://www.idpf.org/2007/ops" version="3.0"><body><seq epub:textref="%s">%s</seq></body></smil>'
        % (textref, "".join(items))
    )


class SmilTests(PackerTestBase):
    def make_smil_epub(self, name="smil.epub", ch1_pars=None, ch2_pars=None, audio_src="../audio/audio.mp3", ch1_body=None, ch2_body=None, extra_overlays=None, overlays_override=None):
        if ch1_pars is None:
            ch1_pars = [
                ("../ch1.xhtml#a", audio_src, "0:00:01.000", "0:00:03.200"),
                ("../ch1.xhtml#b", audio_src, "0:00:03.600", "0:00:05.600"),
                ("../ch1.xhtml#c", audio_src, "6.2", "8.6"),
            ]
        if ch2_pars is None:
            ch2_pars = [
                ("../ch2.xhtml#a", audio_src, "0:00:10.000", "0:00:11.600"),
                ("../ch2.xhtml#c", audio_src, "00:14.8", "00:17.0"),
            ]
        body1 = ch1_body or (SMIL_ID_BODY % (CH1_TITLE, CH1_SENTENCES[0], CH1_SENTENCES[1], CH1_SENTENCES[2]))
        body2 = ch2_body or (SMIL_ID_BODY % (CH2_TITLE, CH2_SENTENCES[0], CH2_SENTENCES[1], CH2_SENTENCES[2]))
        docs = [
            {"id": "ch1", "href": "ch1.xhtml", "title": CH1_TITLE, "body": body1, "overlay": "overlay1"},
            {"id": "ch2", "href": "ch2.xhtml", "title": CH2_TITLE, "body": body2, "overlay": "overlay2"},
        ]
        overlays = {
            "overlay1": ("overlays/ch1.smil", smil_doc(ch1_pars, "../ch1.xhtml")),
            "overlay2": ("overlays/ch2.smil", smil_doc(ch2_pars, "../ch2.xhtml")),
        }
        if extra_overlays:
            overlays.update(extra_overlays)
        if overlays_override is not None:
            overlays = overlays_override
        return build_epub(self.path(name), docs, overlays=overlays)

    def test_smil_pack_validate_inspect(self):
        epub = self.make_smil_epub()
        audio = self.make_audio()
        out = self.path("pkg-smil")
        rc, so, se = run_cli("pack", "--smil", "--epub", epub, "--audio", audio, "--out", out,
                             "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio")
        self.assertEqual(rc, 0, se)
        rc, so, se = run_cli("validate", out)
        self.assertEqual(rc, 0, se)
        rc, so, se = run_cli("inspect", out)
        self.assertEqual(rc, 0, se)
        m = self.read_json(out / "manifest.json")
        self.assertEqual(m["source"]["alignment"], "media-overlay")
        ch1, ch2 = m["chapters"]
        self.assertEqual((ch1["start_ms"], ch1["end_ms"]), (1000, 8600))
        self.assertEqual((ch2["start_ms"], ch2["end_ms"]), (10000, 17000))
        self.assertEqual((ch1["sentences"], ch1["narrated_sentences"]), (3, 3))
        self.assertEqual((ch2["sentences"], ch2["narrated_sentences"]), (3, 2))
        c1 = [line.split("\t") for line in (out / "chapters" / "ch01.cues").read_text(encoding="utf-8").splitlines()]
        self.assertEqual(
            c1,
            [
                ["ch01-" + rp.fnv1a32_hex(CH1_SENTENCES[0]), "1000", "3200", "text"],
                ["ch01-" + rp.fnv1a32_hex(CH1_SENTENCES[1]), "3600", "5600", "text"],
                ["ch01-" + rp.fnv1a32_hex(CH1_SENTENCES[2]), "6200", "8600", "text"],
            ],
        )
        c2 = [line.split("\t") for line in (out / "chapters" / "ch02.cues").read_text(encoding="utf-8").splitlines()]
        self.assertEqual(
            c2,
            [
                ["ch02-" + rp.fnv1a32_hex(CH2_SENTENCES[0]), "10000", "11600", "text"],
                ["ch02-" + rp.fnv1a32_hex(CH2_SENTENCES[2]), "14800", "17000", "text"],
            ],
        )
        report = self.read_json(out / "alignment-report.json")
        self.assertEqual(report["mode"], "smil")
        self.assertEqual(report["unmatched_epub"], [{"chapter": "ch02", "source": "OEBPS/ch2.xhtml", "text": MISSING_SENTENCE}])
        self.assertEqual(report["unmatched_narration"], [])

        # --epub-overlays is an accepted alias for --smil
        out2 = self.path("pkg-overlays")
        rc, so, se = run_cli("pack", "--epub-overlays", "--epub", epub, "--audio", audio, "--out", out2,
                             "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio")
        self.assertEqual(rc, 0, se)
        self.assertEqual((out / "manifest.json").read_bytes(), (out2 / "manifest.json").read_bytes())

    def test_smil_missing_clipbegin_defaults_zero_and_fuzzy_text_match(self):
        # chapter 2: element "b" text differs slightly (curly quote + extra spacing) -> fuzzy match;
        # clipBegin omitted defaults to 0.
        body2 = (
            '<h1>%s</h1><p><span id="a">%s</span> <span id="b">It carried a  faded blue seal!</span></p><p><span id="c">%s</span></p>'
            % (CH2_TITLE, CH2_SENTENCES[0], CH2_SENTENCES[2])
        )
        ch2_pars = [
            ("../ch2.xhtml#a", "../audio/audio.mp3", "10.0", "11.6"),
            ("../ch2.xhtml#b", "../audio/audio.mp3", "12.0", "14.2"),
            ("../ch2.xhtml#c", "../audio/audio.mp3", "14.8", "17.0"),
        ]
        ch1_body = SMIL_ID_BODY % (CH1_TITLE, CH1_SENTENCES[0], CH1_SENTENCES[1], CH1_SENTENCES[2])
        # chapter 1: single par at clipBegin omitted -> 0
        ch1_pars = [("../ch1.xhtml#a", "../audio/audio.mp3", None, "3.2")]
        epub = self.make_smil_epub("fuzzy.epub", ch1_pars=ch1_pars, ch2_pars=ch2_pars, ch2_body=body2)
        audio = self.make_audio()
        out = self.path("pkg-fuzzy")
        rc, so, se = run_cli("pack", "--smil", "--epub", epub, "--audio", audio, "--out", out,
                             "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio")
        self.assertEqual(rc, 0, se)
        m = self.read_json(out / "manifest.json")
        self.assertEqual(m["chapters"][0]["narrated_sentences"], 1)
        self.assertEqual(m["chapters"][1]["narrated_sentences"], 3)
        c2 = [line.split("\t") for line in (out / "chapters" / "ch02.cues").read_text(encoding="utf-8").splitlines()]
        # The EPUB sentence now ends with "!" (the SMIL text element was fuzzy-matched to it).
        self.assertEqual(c2[1], ["ch02-" + rp.fnv1a32_hex("It carried a faded blue seal!"), "12000", "14200", "text"])

    def test_smil_multiple_audio_files_rejected(self):
        ch2_pars = [
            ("../ch2.xhtml#a", "../audio/other.mp3", "10.0", "11.6"),
            ("../ch2.xhtml#c", "../audio/audio.mp3", "14.8", "17.0"),
        ]
        epub = self.make_smil_epub("multi.epub", ch2_pars=ch2_pars)
        rc, so, se = run_cli("pack", "--smil", "--epub", epub, "--audio", self.make_audio(), "--out", self.path("o"),
                             "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio")
        self.assert_fails(rc, se, "multiple audio files")
        self.assertFalse(self.path("o", "manifest.json").exists())

    def test_smil_bad_overlays_rejected(self):
        audio = self.make_audio()
        cases = []
        # multi-sentence element
        ch1_pars = [("../ch1.xhtml#para", "../audio/audio.mp3", "1.0", "3.2")]
        body = '<h1>%s</h1><p id="para">%s %s</p><p><span id="c">%s</span></p>' % (
            CH1_TITLE, CH1_SENTENCES[0], CH1_SENTENCES[1], CH1_SENTENCES[2])
        cases.append(("multi_sentence", dict(ch1_pars=ch1_pars, ch1_body=body), "contains 2 sentences"))
        # missing fragment id
        cases.append(("missing_id", dict(ch1_pars=[("../ch1.xhtml#nope", "../audio/audio.mp3", "1.0", "3.2")]), "not found"))
        # overlapping clips
        ch1_overlap = [
            ("../ch1.xhtml#a", "../audio/audio.mp3", "1.0", "3.7"),
            ("../ch1.xhtml#b", "../audio/audio.mp3", "3.6", "5.6"),
        ]
        cases.append(("overlap", dict(ch1_pars=ch1_overlap), "overlapping smil clips"))
        # backwards clips
        ch1_back = [
            ("../ch1.xhtml#a", "../audio/audio.mp3", "5.0", "6.0"),
            ("../ch1.xhtml#b", "../audio/audio.mp3", "1.0", "2.0"),
        ]
        cases.append(("backwards", dict(ch1_pars=ch1_back), "out of order"))
        # clipEnd missing
        cases.append(("no_end", dict(ch1_pars=[("../ch1.xhtml#a", "../audio/audio.mp3", "1.0", None)]), "clipEnd"))
        # clipEnd before clipBegin
        cases.append(("bad_range", dict(ch1_pars=[("../ch1.xhtml#a", "../audio/audio.mp3", "4.0", "1.0")]), "greater than clipbegin"))
        # duplicate mapping of one sentence
        ch1_dup = [
            ("../ch1.xhtml#a", "../audio/audio.mp3", "1.0", "2.0"),
            ("../ch1.xhtml#a", "../audio/audio.mp3", "2.0", "3.0"),
        ]
        cases.append(("dup", dict(ch1_pars=ch1_dup), "already has a cue"))
        # unparseable clip time
        cases.append(("bad_time", dict(ch1_pars=[("../ch1.xhtml#a", "../audio/audio.mp3", "abc", "3.0")]), "timestamp"))
        for name, kwargs, needle in cases:
            # For missing clipEnd we bypass smil_doc formatting (None end)
            if kwargs.get("ch1_pars") and kwargs["ch1_pars"][0][3] is None:
                smil = ('<smil xmlns="http://www.w3.org/ns/SMIL"><body><seq>'
                        '<par><text src="../ch1.xhtml#a"/><audio src="../audio/audio.mp3" clipBegin="1.0"/></par>'
                        '</seq></body></smil>')
                body = kwargs.get("ch1_body") or (SMIL_ID_BODY % (CH1_TITLE, CH1_SENTENCES[0], CH1_SENTENCES[1], CH1_SENTENCES[2]))
                docs = [
                    {"id": "ch1", "href": "ch1.xhtml", "title": CH1_TITLE, "body": body, "overlay": "overlay1"},
                    {"id": "ch2", "href": "ch2.xhtml", "title": CH2_TITLE, "body": SMIL_ID_BODY % (CH2_TITLE, CH2_SENTENCES[0], CH2_SENTENCES[1], CH2_SENTENCES[2]), "overlay": "overlay2"},
                ]
                overlays = {
                    "overlay1": ("overlays/ch1.smil", smil),
                    "overlay2": ("overlays/ch2.smil", smil_doc([("../ch2.xhtml#a", "../audio/audio.mp3", "10.0", "11.6")], "../ch2.xhtml")),
                }
                epub = build_epub(self.path(name + ".epub"), docs, overlays=overlays)
            else:
                epub = self.make_smil_epub(name + ".epub", **kwargs)
            out = self.path("out-" + name)
            rc, so, se = run_cli("pack", "--smil", "--epub", epub, "--audio", audio, "--out", out,
                                 "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio")
            self.assert_fails(rc, se, needle)
            self.assertFalse((out / "manifest.json").exists(), name)

        # clip beyond audio duration
        epub = self.make_smil_epub("toolate.epub", ch1_pars=[("../ch1.xhtml#a", "../audio/audio.mp3", "19.0", "25.0")])
        out = self.path("out-late")
        rc, so, se = run_cli("pack", "--smil", "--epub", epub, "--audio", audio, "--out", out,
                             "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio")
        self.assert_fails(rc, se, "exceeds audio duration")
        self.assertFalse((out / "manifest.json").exists())

    def test_smil_cross_document_reference_rejected(self):
        ch1_pars = [("../ch2.xhtml#a", "../audio/audio.mp3", "1.0", "3.2")]
        epub = self.make_smil_epub("cross.epub", ch1_pars=ch1_pars)
        out = self.path("out-cross")
        rc, so, se = run_cli("pack", "--smil", "--epub", epub, "--audio", self.make_audio(), "--out", out,
                             "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio")
        self.assert_fails(rc, se, "cross-document")
        self.assertFalse((out / "manifest.json").exists())

    def test_smil_document_without_overlay_kept_with_empty_cues(self):
        docs = [
            {"id": "ch1", "href": "ch1.xhtml", "title": CH1_TITLE, "body": SMIL_ID_BODY % (CH1_TITLE, CH1_SENTENCES[0], CH1_SENTENCES[1], CH1_SENTENCES[2]), "overlay": "overlay1"},
            {"id": "ch2", "href": "ch2.xhtml", "title": CH2_TITLE, "body": SMIL_ID_BODY % (CH2_TITLE, CH2_SENTENCES[0], CH2_SENTENCES[1], CH2_SENTENCES[2])},
        ]
        overlays = {"overlay1": ("overlays/ch1.smil", smil_doc([("../ch1.xhtml#a", "../audio/audio.mp3", "1.0", "3.2")], "../ch1.xhtml"))}
        epub = build_epub(self.path("partial.epub"), docs, overlays=overlays)
        out = self.path("out-partial")
        rc, so, se = run_cli("pack", "--smil", "--epub", epub, "--audio", self.make_audio(), "--out", out,
                             "--book-id", "bell", "--duration-ms", str(DURATION), "--copy-audio")
        self.assertEqual(rc, 0, se)
        m = self.read_json(out / "manifest.json")
        self.assertEqual([(c["id"], c["narrated_sentences"], c["start_ms"], c["end_ms"]) for c in m["chapters"]],
                         [("ch01", 1, 1000, 3200), ("ch02", 0, 0, 0)])
        report = self.read_json(out / "alignment-report.json")
        self.assertEqual(report["chapters_without_cues"][0]["id"], "ch02")
        rc, so, se = run_cli("validate", out)
        self.assertEqual(rc, 0, se)


# ---------------------------------------------------------------------------
# 7. Validator rules (mutating a valid package)
# ---------------------------------------------------------------------------


class ValidateRulesTests(PackerTestBase):
    def setUp(self):
        super().setUp()
        self.pkg = self.make_valid_package()

    def mutate_and_validate(self, name, mutate, *needles):
        pkg = self.copy_pkg(self.pkg, "mut-" + name)
        mutate(pkg)
        rc, so, se = run_cli("validate", pkg)
        # A ResourceWarning may include the name of the mutation directory.
        # Only the validator's diagnostic can establish which check fired.
        errors = "\n".join(line for line in se.splitlines() if line.startswith("error:"))
        self.assert_fails(rc, errors, *needles)
        return se

    def edit_manifest(self, pkg, fn):
        p = pkg / "manifest.json"
        m = json.loads(p.read_text(encoding="utf-8"))
        fn(m)
        p.write_text(json.dumps(m, indent=2), encoding="utf-8")

    def edit_cues(self, pkg, chapter, fn):
        p = pkg / "chapters" / (chapter + ".cues")
        p.write_text(fn(p.read_text(encoding="utf-8")), encoding="utf-8")

    def edit_text(self, pkg, chapter, fn):
        p = pkg / "chapters" / (chapter + ".txt")
        p.write_text(fn(p.read_text(encoding="utf-8")), encoding="utf-8")

    # -- format / manifest structure ---------------------------------------

    def test_wrong_format_and_version(self):
        self.mutate_and_validate("format", lambda p: self.edit_manifest(p, lambda m: m.__setitem__("format", "other")), "format")
        self.mutate_and_validate("noformat", lambda p: self.edit_manifest(p, lambda m: m.pop("format")), "format")
        self.mutate_and_validate("version", lambda p: self.edit_manifest(p, lambda m: m.__setitem__("version", 2)), "version")
        self.mutate_and_validate("version_str", lambda p: self.edit_manifest(p, lambda m: m.__setitem__("version", "1")), "version")
        self.mutate_and_validate("version_bool", lambda p: self.edit_manifest(p, lambda m: m.__setitem__("version", True)), "version")
        self.mutate_and_validate("noversion", lambda p: self.edit_manifest(p, lambda m: m.pop("version")), "version")

    def test_missing_manifest_keys(self):
        for key in ("book", "audio", "chapters", "source"):
            self.mutate_and_validate("no-" + key, lambda p, k=key: self.edit_manifest(p, lambda m: m.pop(k)), key)
        for key in ("id", "title", "author", "language"):
            self.mutate_and_validate("no-book-" + key, lambda p, k=key: self.edit_manifest(p, lambda m: m["book"].pop(k)), "book." + key)
        for key in ("epub_sha256", "audio_sha256", "alignment"):
            self.mutate_and_validate("no-source-" + key, lambda p, k=key: self.edit_manifest(p, lambda m: m["source"].pop(k)), "source." + key)
        for key in ("id", "sha256", "duration_ms"):
            self.mutate_and_validate("no-audio-" + key, lambda p, k=key: self.edit_manifest(p, lambda m: m["audio"]["files"][0].pop(k)), key)
        for key in ("id", "order", "title", "text", "cues", "audio_id", "start_ms", "end_ms", "sentences", "narrated_sentences"):
            self.mutate_and_validate("no-ch-" + key, lambda p, k=key: self.edit_manifest(p, lambda m: m["chapters"][0].pop(k)), key)
        self.mutate_and_validate("no-files", lambda p: self.edit_manifest(p, lambda m: m["audio"].pop("files")), "audio.files")
        self.mutate_and_validate("empty-files", lambda p: self.edit_manifest(p, lambda m: m["audio"].__setitem__("files", [])), "audio.files")
        self.mutate_and_validate("empty-chapters", lambda p: self.edit_manifest(p, lambda m: m["chapters"].__setitem__(slice(None), [])), "chapters")
        self.mutate_and_validate("json-broken", lambda p: (p / "manifest.json").write_text("{not json", encoding="utf-8"), "json")
        self.mutate_and_validate("manifest-missing", lambda p: (p / "manifest.json").unlink(), "manifest")

    def test_unsafe_paths_rejected(self):
        bad_paths = ["../outside.txt", "/etc/passwd", "chapters/../../x.txt", "chapters\\ch01.txt", "chapters//ch01.txt", "./chapters/ch01.txt", "chapters/ch01.txt/", "a/./b.txt"]
        for i, bad in enumerate(bad_paths):
            def mut(p, bp=bad):
                self.edit_manifest(p, lambda m: m["chapters"][0].__setitem__("text", bp))
            self.mutate_and_validate("path%d" % i, mut, "path")
            def mut2(p, bp=bad):
                self.edit_manifest(p, lambda m: m["chapters"][0].__setitem__("cues", bp))
            self.mutate_and_validate("cpath%d" % i, mut2, "path")
        self.mutate_and_validate("audio-path", lambda p: self.edit_manifest(p, lambda m: m["audio"]["files"][0].__setitem__("file", "../audio.mp3")), "path")

    def test_missing_files_rejected(self):
        self.mutate_and_validate("no-text", lambda p: (p / "chapters" / "ch01.txt").unlink(), "text file not found")
        self.mutate_and_validate("no-cues", lambda p: (p / "chapters" / "ch01.cues").unlink(), "cue file not found")
        self.mutate_and_validate("no-audio", lambda p: (p / "audio" / "audio.mp3").unlink(), "audio file not found")

    def test_sha_mismatch_and_drm_rejected(self):
        # manifest hash does not match the copied audio bytes
        self.mutate_and_validate("sha-manifest", lambda p: self.edit_manifest(p, lambda m: m["audio"]["files"][0].__setitem__("sha256", "0" * 64)), "sha-256 mismatch")
        # audio bytes changed after packing
        def tamper(p):
            with open(p / "audio" / "audio.mp3", "ab") as f:
                f.write(b"x")
        self.mutate_and_validate("sha-bytes", tamper, "sha-256 mismatch")
        # source.audio_sha256 inconsistent with audio file
        self.mutate_and_validate("source-audio-sha", lambda p: self.edit_manifest(p, lambda m: m["source"].__setitem__("audio_sha256", "1" * 64)), "source.audio_sha256")
        # malformed hashes
        self.mutate_and_validate("sha-short", lambda p: self.edit_manifest(p, lambda m: m["audio"]["files"][0].__setitem__("sha256", "abc")), "sha256")
        self.mutate_and_validate("sha-upper", lambda p: self.edit_manifest(p, lambda m: m["audio"]["files"][0].__setitem__("sha256", m["audio"]["files"][0]["sha256"].upper())), "sha256")
        # DRM extension declared
        def m4p(p):
            os.rename(p / "audio" / "audio.mp3", p / "audio" / "audio.m4p")
            self.edit_manifest(p, lambda m: m["audio"]["files"][0].__setitem__("file", "audio/audio.m4p"))
        self.mutate_and_validate("m4p", m4p, "drm", ".m4p")

    def test_source_alignment_invalid(self):
        self.mutate_and_validate("alignment-empty", lambda p: self.edit_manifest(p, lambda m: m["source"].__setitem__("alignment", "")), "source.alignment")
        self.mutate_and_validate("alignment-num", lambda p: self.edit_manifest(p, lambda m: m["source"].__setitem__("alignment", 5)), "source.alignment")
        self.mutate_and_validate("alignment-space", lambda p: self.edit_manifest(p, lambda m: m["source"].__setitem__("alignment", "two words")), "source.alignment")
        # A non-enum single-token producer tag (like hand-built fixture packages) is tolerated.
        pkg = self.copy_pkg(self.pkg, "ok-alt-source")
        self.edit_manifest(pkg, lambda m: m["source"].__setitem__("alignment", "manual-fixture"))
        rc, so, se = run_cli("validate", pkg)
        self.assertEqual(rc, 0, se)

    # -- chapter ids / orders / ranges -------------------------------------

    def test_duplicate_ids_and_orders(self):
        self.mutate_and_validate("dup-id", lambda p: self.edit_manifest(p, lambda m: m["chapters"][1].__setitem__("id", "ch01")), "duplicate chapter id")
        self.mutate_and_validate("dup-order", lambda p: self.edit_manifest(p, lambda m: m["chapters"][1].__setitem__("order", 1)), "duplicate chapter order")
        self.mutate_and_validate("order-noninc", lambda p: self.edit_manifest(p, lambda m: m["chapters"][1].__setitem__("order", 0)), "order")
        # swap chapter array entries -> order not strictly increasing
        def swap(m):
            m["chapters"][0], m["chapters"][1] = m["chapters"][1], m["chapters"][0]
        self.mutate_and_validate("order-swap", lambda p: self.edit_manifest(p, swap), "strictly increasing")
        self.mutate_and_validate("zero-order", lambda p: self.edit_manifest(p, lambda m: m["chapters"][0].__setitem__("order", 0)), "order")

    def test_chapter_ranges(self):
        self.mutate_and_validate("range-neg", lambda p: self.edit_manifest(p, lambda m: m["chapters"][0].__setitem__("start_ms", -1)), "negative chapter range")
        self.mutate_and_validate("range-end-neg", lambda p: self.edit_manifest(p, lambda m: m["chapters"][0].__setitem__("end_ms", -5)), "negative chapter range", "backwards")
        self.mutate_and_validate("range-backwards", lambda p: self.edit_manifest(p, lambda m: m["chapters"][1].__setitem__("end_ms", 100)), "backwards chapter range")
        self.mutate_and_validate("range-outside", lambda p: self.edit_manifest(p, lambda m: m["chapters"][1].__setitem__("end_ms", DURATION + 1)), "exceeds audio")
        self.mutate_and_validate("range-contain", lambda p: self.edit_manifest(p, lambda m: m["chapters"][1].__setitem__("start_ms", 10500)), "outside chapter range")
        # overlapping chapter ranges (ch01 end 29000 > ch02 start 28000; all cues stay contained)
        def overlap(m):
            m["chapters"][0]["end_ms"] = 10500
            m["chapters"][1]["start_ms"] = 10000
        self.mutate_and_validate("range-overlap", lambda p: self.edit_manifest(p, overlap), "overlap")
        # chapter without cues must have an empty range
        def empty_range(p):
            self.write_pkg_empty_chapter(p)
        self.mutate_and_validate("empty-range", empty_range, "empty")

    def write_pkg_empty_chapter(self, p):
        # Turn ch02 into a chapter with no cue rows but non-empty range (counts updated).
        (p / "chapters" / "ch02.cues").write_text("", encoding="utf-8")
        def m(mf):
            mf["chapters"][1]["narrated_sentences"] = 0
        self.edit_manifest(p, m)

    # -- cue rows -----------------------------------------------------------

    def test_cue_row_rules(self):
        ch01_cues = None
        # bad columns
        self.mutate_and_validate("cols3", lambda p: self.edit_cues(p, "ch01", lambda t: t.replace("\t", " ", 1).split("\n", 1)[0] + "\n" + "\n".join(t.split("\n")[1:])), "bad columns")
        self.mutate_and_validate("cols5", lambda p: self.edit_cues(p, "ch01", lambda t: t.replace("\n", "\textra\n", 1)), "bad columns")
        # unknown kind
        self.mutate_and_validate("kind", lambda p: self.edit_cues(p, "ch01", lambda t: t.replace("\ttext\n", "\tword\n", 1)), "unknown cue kind")
        # start >= end
        def backwards(t):
            lines = t.splitlines()
            first = lines[1].split("\t")
            first[2] = first[1]
            lines[1] = "\t".join(first)
            return "\n".join(lines) + "\n"
        self.mutate_and_validate("cue-backwards", lambda p: self.edit_cues(p, "ch01", backwards), "start_ms")
        # negative timestamp
        self.mutate_and_validate("cue-neg", lambda p: self.edit_cues(p, "ch01", lambda t: t.replace("\t0\t900\t", "\t-1\t900\t", 1)), "non-negative")
        # out of range for audio duration
        def out_of_range(t):
            lines = t.splitlines()
            last = lines[-1].split("\t")
            last[1], last[2] = str(DURATION - 100), str(DURATION + 100)
            lines[-1] = "\t".join(last)
            return "\n".join(lines) + "\n"
        self.mutate_and_validate("cue-range", lambda p: self.edit_cues(p, "ch01", out_of_range), "out of range", "outside chapter range")
        # outside chapter range (inside audio)
        def outside_chapter(t):
            lines = t.splitlines()
            last = lines[-1].split("\t")
            last[1], last[2] = "9900", "9990"
            lines[-1] = "\t".join(last)
            return "\n".join(lines) + "\n"
        self.mutate_and_validate("cue-outside-chapter", lambda p: self.edit_cues(p, "ch01", outside_chapter), "outside chapter range")
        # unknown text ID
        def unknown(t):
            lines = t.splitlines()
            cols = lines[1].split("\t")
            cols[0] = "ch01-00000000"
            lines[1] = "\t".join(cols)
            return "\n".join(lines) + "\n"
        self.mutate_and_validate("cue-unknown-id", lambda p: self.edit_cues(p, "ch01", unknown), "unknown text id")
        # text ID from another chapter
        def wrong_chapter(t):
            lines = t.splitlines()
            cols = lines[1].split("\t")
            cols[0] = "ch02-" + cols[0].split("-", 1)[1]
            lines[1] = "\t".join(cols)
            return "\n".join(lines) + "\n"
        self.mutate_and_validate("cue-foreign-id", lambda p: self.edit_cues(p, "ch01", wrong_chapter), "unknown text id")
        # duplicate sentence ID
        def dup(t):
            lines = t.splitlines()
            lines.insert(2, lines[1])
            return "\n".join(lines) + "\n"
        self.mutate_and_validate("cue-dup", lambda p: self.edit_cues(p, "ch01", dup), "duplicate text cue", "overlap")
        # overlapping rows (second row starts before first row's end)
        def overlap(t):
            lines = t.splitlines()
            cols = lines[1].split("\t")
            cols[1] = "800"  # Row zero spans 0..900. Keep starts sorted.
            lines[1] = "\t".join(cols)
            return "\n".join(lines) + "\n"
        self.mutate_and_validate("cue-overlap", lambda p: self.edit_cues(p, "ch01", overlap), "overlap")
        # unsorted rows (a later-starting row placed first)
        def unsorted(t):
            lines = t.splitlines()
            lines[0], lines[1] = lines[1], lines[0]
            return "\n".join(lines) + "\n"
        self.mutate_and_validate("cue-unsorted", lambda p: self.edit_cues(p, "ch01", unsorted), "not sorted", "overlap")
        # kind unmatched / gap with a text id
        self.mutate_and_validate("unmatched-tid", lambda p: self.edit_cues(p, "ch01", lambda t: t.replace("-\t0\t900\tunmatched", "ch01-x\t0\t900\tunmatched")), "'-'")
        def gap_bad(p):
            def t(txt):
                lines = txt.splitlines()
                lines[-1] = "ch01-abc\t9000\t9800\tgap"
                return "\n".join(lines) + "\n"
            self.edit_cues(p, "ch01", t)
        self.mutate_and_validate("gap-tid", gap_bad, "'-'")

    def test_text_file_rules_and_counts(self):
        # duplicate text IDs (duplicate sentence line)
        def dup_line(t):
            lines = t.splitlines()
            return "\n".join(lines + [lines[0]]) + "\n"
        self.mutate_and_validate("dup-text", lambda p: self.edit_text(p, "ch01", dup_line), "duplicate text id")
        # counts
        self.mutate_and_validate("count-sentences", lambda p: self.edit_manifest(p, lambda m: m["chapters"][0].__setitem__("sentences", 4)), "sentences")
        self.mutate_and_validate("count-narrated", lambda p: self.edit_manifest(p, lambda m: m["chapters"][1].__setitem__("narrated_sentences", 3)), "narrated_sentences")
        # CRLF and missing trailing newline
        self.mutate_and_validate("text-crlf", lambda p: self.edit_text(p, "ch01", lambda t: t.replace("\n", "\r\n")), "cr")
        self.mutate_and_validate("text-no-newline", lambda p: self.edit_text(p, "ch01", lambda t: t.rstrip("\n")), "newline")
        self.mutate_and_validate("text-empty", lambda p: self.edit_text(p, "ch01", lambda t: "\n\n"), "no sentences")
        self.mutate_and_validate("cues-crlf", lambda p: self.edit_cues(p, "ch02", lambda t: t.replace("\n", "\r\n")), "cr")

    def test_valid_variants_accepted(self):
        # gap rows, comments and empty lines are allowed; counts need no change for non-text rows.
        def add_gap_comments(p):
            def t(txt):
                lines = txt.splitlines()
                return "# cue table comment\n\n" + "\n".join(lines) + "\n# trailing comment\n\n"
            self.edit_cues(p, "ch01", t)
        pkg = self.copy_pkg(self.pkg, "ok-gap")
        add_gap_comments(pkg)
        rc, so, se = run_cli("validate", pkg)
        self.assertEqual(rc, 0, se)
        rc, so, se = run_cli("inspect", pkg)
        self.assertEqual(rc, 0, se)
        self.assertIn("gap", so)

        # gap row as the only row of a zero-text chapter: range must contain it; narrated count 0.
        pkg2 = self.copy_pkg(self.pkg, "ok-gap-only")
        (pkg2 / "chapters" / "ch02.cues").write_text("-	10100	10500	gap\n", encoding="utf-8")
        self.edit_manifest(pkg2, lambda m: (m["chapters"][1].__setitem__("narrated_sentences", 0), m["chapters"][1].update({"start_ms": 10000, "end_ms": 10800})))
        rc, so, se = run_cli("validate", pkg2)
        self.assertEqual(rc, 0, se)

        # audio file key omitted: identity by id + sha256/duration only; validates.
        pkg3 = self.copy_pkg(self.pkg, "ok-no-file")
        self.edit_manifest(pkg3, lambda m: m["audio"]["files"][0].pop("file"))
        shutil.rmtree(pkg3 / "audio")
        rc, so, se = run_cli("validate", pkg3)
        self.assertEqual(rc, 0, se)
        rc, so, se = run_cli("inspect", pkg3)
        self.assertEqual(rc, 0, se)
        self.assertIn("no file declared", so)

        # leading/trailing spaces in text lines are not significant; extra blank lines allowed.
        pkg4 = self.copy_pkg(self.pkg, "ok-spaces")
        self.edit_text(pkg4, "ch01", lambda t: t.replace("\n", "  \n").replace("\n\n", "\n\n\n"))
        rc, so, se = run_cli("validate", pkg4)
        self.assertEqual(rc, 0, se)


class StreamValidationTests(PackerTestBase):
    """Optional audio.files[].stream (segmented MP3 for the on-device player)."""

    def setUp(self):
        super().setUp()
        self.pkg = self.make_valid_package()

    def make_stream_pkg(self, name="stream-pkg", total_frames=1280 * 2 + 7, seg_count=3, preroll=4):
        pkg = self.copy_pkg(self.pkg, name)
        p = pkg / "manifest.json"
        m = json.loads(p.read_text(encoding="utf-8"))
        f = m["audio"]["files"][0]
        f.pop("file", None)
        f["stream"] = {
            "format": "mp3-cbr-segments", "codec": "mp3", "sample_rate": 22050,
            "channels": 1, "bitrate_kbps": 48, "frame_samples": 576,
            "frames_per_segment": 1280, "preroll_frames": preroll,
            "total_frames": total_frames, "segment_count": seg_count,
            "dir": "audio/seg", "pattern": "s%04d.mp3", "duration_ms": 1000,
        }
        p.write_text(json.dumps(m, indent=2), encoding="utf-8")
        seg = pkg / "audio" / "seg"
        seg.mkdir(parents=True, exist_ok=True)
        for k in range(seg_count):
            (seg / ("s%04d.mp3" % k)).write_bytes(b"frame" * (k + 1))
        return pkg

    def edit_stream(self, pkg, fn):
        p = pkg / "manifest.json"
        m = json.loads(p.read_text(encoding="utf-8"))
        fn(m["audio"]["files"][0]["stream"])
        p.write_text(json.dumps(m, indent=2), encoding="utf-8")

    def test_valid_stream_package(self):
        pkg = self.make_stream_pkg()
        rc, so, se = run_cli("validate", pkg)
        self.assertEqual(rc, 0, se)
        self.assertIn("1 audio file(s)", so)
        rc, so, se = run_cli("inspect", pkg)
        self.assertEqual(rc, 0, se)
        self.assertIn("mp3-cbr-segments", so)
        self.assertIn("3 segments", so)

    def test_stream_missing_segment_file(self):
        pkg = self.make_stream_pkg("missing-seg")
        (pkg / "audio" / "seg" / "s0001.mp3").unlink()
        rc, so, se = run_cli("validate", pkg)
        self.assert_fails(rc, se, "missing audio segment")

    def test_stream_empty_segment_file(self):
        pkg = self.make_stream_pkg("empty-seg")
        (pkg / "audio" / "seg" / "s0002.mp3").write_bytes(b"")
        rc, so, se = run_cli("validate", pkg)
        self.assert_fails(rc, se, "empty audio segment")

    def test_stream_bad_count_format_and_preroll(self):
        pkg = self.make_stream_pkg("bad-count")
        self.edit_stream(pkg, lambda s: s.__setitem__("segment_count", 4))
        rc, so, se = run_cli("validate", pkg)
        self.assert_fails(rc, se, "segment_count")

        pkg = self.make_stream_pkg("bad-format")
        self.edit_stream(pkg, lambda s: s.__setitem__("format", "wav"))
        rc, so, se = run_cli("validate", pkg)
        self.assert_fails(rc, se, "unsupported format")

        pkg = self.make_stream_pkg("bad-preroll")
        self.edit_stream(pkg, lambda s: s.__setitem__("preroll_frames", 99))
        rc, so, se = run_cli("validate", pkg)
        self.assert_fails(rc, se, "preroll")


class CoverValidationTests(PackerTestBase):
    """Optional book.cover pre-rendered RGB565 Library covers."""

    def setUp(self):
        super().setUp()
        self.pkg = self.make_valid_package()

    def add_cover(self, pkg, hero_size=None, thumb_size=None):
        img = pkg / "images"
        img.mkdir(exist_ok=True)
        (img / "cover.bin").write_bytes(b"\x00" * (hero_size or 120 * 168 * 2))
        (img / "cover_thumb.bin").write_bytes(b"\x00" * (thumb_size or 52 * 72 * 2))
        p = pkg / "manifest.json"
        m = json.loads(p.read_text(encoding="utf-8"))
        m["book"]["cover"] = {
            "hero": "images/cover.bin", "thumb": "images/cover_thumb.bin",
            "format": "rgb565le", "width": 120, "height": 168,
            "thumb_width": 52, "thumb_height": 72,
        }
        p.write_text(json.dumps(m, indent=2), encoding="utf-8")

    def test_valid_cover(self):
        pkg = self.copy_pkg(self.pkg, "cover-ok")
        self.add_cover(pkg)
        rc, so, se = run_cli("validate", pkg)
        self.assertEqual(rc, 0, se)
        rc, so, se = run_cli("inspect", pkg)
        self.assertEqual(rc, 0, se)
        self.assertIn("Cover: images/cover.bin (120x168)", so)

    def test_cover_bad_size_and_missing_file(self):
        pkg = self.copy_pkg(self.pkg, "cover-bad-size")
        self.add_cover(pkg, hero_size=10)
        rc, so, se = run_cli("validate", pkg)
        self.assert_fails(rc, se, "expected")
        pkg = self.copy_pkg(self.pkg, "cover-missing")
        self.add_cover(pkg)
        (pkg / "images" / "cover_thumb.bin").unlink()
        rc, so, se = run_cli("validate", pkg)
        self.assert_fails(rc, se, "cover file not found")


@unittest.skipUnless((FIXTURE_SRC / "the-lantern-keeper.epub").is_file(), "delivered fixture not present")
class DeliveredFixtureTests(PackerTestBase):
    """Integration checks against fixture/src (if delivered)."""

    def test_fixture_align_words_and_storyteller_pack_smil(self):
        epub = FIXTURE_SRC / "the-lantern-keeper.epub"
        audio = FIXTURE_SRC / "narration.mp3"
        words = FIXTURE_SRC / "words.json"
        storyteller = FIXTURE_SRC / "storyteller_sample.json"
        al_w = self.path("al-words.json")
        al_s = self.path("al-story.json")
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", words, "--out", al_w)
        self.assertEqual(rc, 0, se)
        rc, so, se = run_cli("align", "--epub", epub, "--transcript", storyteller, "--out", al_s)
        self.assertEqual(rc, 0, se)
        aw = self.read_json(al_w)
        self.assertEqual(aw, self.read_json(al_s))
        ch1, ch2 = aw["chapters"]
        self.assertEqual([c["text_id"] for c in ch1["cues"]],
                         ["ch01-d6676374", "ch01-64053380", "ch01-8faeb1be", "ch01-d3587a25", "ch01-231c2617"])
        self.assertEqual(ch1["narration_unmatched"], [{"start_ms": 26562, "end_ms": 27975}])
        self.assertEqual(ch2["unmatched_epub"], ["She whispered a quiet promise to the dark and restless water."])
        self.assertEqual([c["text_id"] for c in ch2["cues"]],
                         ["ch02-c7944c81", "ch02-9a56caff", "ch02-91643b7f", "ch02-d4fb6861"])

        out = self.path("pkg-align")
        rc, so, se = run_cli("pack", "--alignment", al_w, "--epub", epub, "--audio", audio, "--out", out,
                             "--book-id", "the-lantern-keeper", "--alignment-source", "whisper",
                             "--duration-ms", "48624", "--copy-audio")
        self.assertEqual(rc, 0, se)
        rc, so, se = run_cli("validate", out)
        self.assertEqual(rc, 0, se)
        self.assertIn("9/10 sentences narrated", so)
        m = self.read_json(out / "manifest.json")
        self.assertEqual([(c["id"], c["start_ms"], c["end_ms"], c["sentences"], c["narrated_sentences"]) for c in m["chapters"]],
                         [("ch01", 0, 27975, 5, 5), ("ch02", 28475, 48124, 5, 4)])
        self.assertEqual(m["audio"]["files"][0]["duration_ms"], 48624)

        # SMIL mode on the same EPUB produces the same text files and 9 text cues.
        out_smil = self.path("pkg-smil")
        rc, so, se = run_cli("pack", "--smil", "--epub", epub, "--audio", audio, "--out", out_smil,
                             "--book-id", "the-lantern-keeper", "--duration-ms", "48624", "--copy-audio")
        self.assertEqual(rc, 0, se)
        rc, so, se = run_cli("validate", out_smil)
        self.assertEqual(rc, 0, se)
        self.assertEqual((out / "chapters" / "ch01.txt").read_bytes(), (out_smil / "chapters" / "ch01.txt").read_bytes())
        self.assertEqual((out / "chapters" / "ch02.txt").read_bytes(), (out_smil / "chapters" / "ch02.txt").read_bytes())
        rows = (out_smil / "chapters" / "ch01.cues").read_text(encoding="utf-8").splitlines()
        self.assertEqual(len(rows), 5)


if __name__ == "__main__":
    unittest.main()
