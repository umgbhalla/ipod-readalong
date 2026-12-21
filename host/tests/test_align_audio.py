"""Check boundaries and refusal paths before spending time on a full recording."""
import json
from pathlib import Path
import shutil
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import align_audio as audio

hp = audio.hp
FIRST = "Everyone brought a different colored kite."
SECOND = "The breeze carried them above the trees."
LAST = "The wind died down at sunset."
ASIDE = "A volunteer explained the local weather."


def book(*chapters):
    return SimpleNamespace(language="en", chapters=[
        SimpleNamespace(source=f"chapter{i}", title=str(i), doc=SimpleNamespace(sentences=lines))
        for i, lines in enumerate(chapters)])


def windows(*lines):
    return [hp.Window(text, hp.norm_words(text), i * 1000, i * 1000 + 900)
            for i, text in enumerate(lines)]


class GeneralAlignment(unittest.TestCase):
    def test_english_cardinals_only_in_prose(self):
        self.assertEqual(audio.spoken_words("I saw 27 birds."), audio.spoken_words("I saw twenty-seven birds."))
        self.assertEqual(audio.spoken_words("Ada’s 5 birds."), ["adas", "five", "birds"])
        self.assertEqual(audio.spoken_words("27 chats", False), ["27", "chats"])
        for line in ("x = y + 2", "45", "12 + 45 birds", "[Image 2]", "pi is 3.14"):
            self.assertIsNotNone(audio.excluded(line))

    def test_number_conflict_and_equation_never_advance_clock(self):
        middle = "I counted 13 very large blue kites in the sky."
        b = book([FIRST, middle, "x = 5", "There were 25 birds.", LAST])
        w = windows(FIRST, middle.replace("13", "six"), "x equals five", "There were twenty-five birds.", LAST)
        a, reasons, _, _ = audio.align(b, w)
        self.assertEqual([q["start_ms"] for q in a["chapters"][0]["cues"]], [0, 3000, 4000])
        self.assertEqual(audio.score(a, reasons)["failures"], {"equation_or_marker": 1, "number_mismatch": 1})

    def test_spoken_gap_stays_in_current_chapter(self):
        b = book([FIRST], [SECOND, LAST])
        a, _ = hp.align_book(b, windows(FIRST, SECOND, ASIDE, LAST))
        self.assertEqual(a["chapters"][0]["narration_unmatched"], [])
        self.assertEqual(a["chapters"][1]["narration_unmatched"], [{"start_ms": 2000, "end_ms": 2900}])

    def test_recover_only_unique_inside_chapter(self):
        b = book([ASIDE, FIRST, SECOND, LAST])
        a, reasons, _, stats = audio.align(b, windows(FIRST, SECOND, ASIDE, LAST))
        self.assertEqual(stats["exact_recoveries"], 1)
        self.assertEqual(audio.score(a, reasons)["credited"], 4)
        self.assertEqual(a["chapters"][0]["cues"][2]["text_id"], hp.make_text_id("ch01", ASIDE))
        sent = hp.build_align_sentences(book([ASIDE, FIRST], [SECOND, LAST]))
        printed = [s.words for s in sent]
        spoken = [w.words for w in windows(FIRST, SECOND, ASIDE, LAST)]
        pairs = [(2, 1, 1, 1.), (3, 3, 3, 1.)]
        self.assertFalse(list(audio.exact_asides(sent, printed, spoken, pairs)))
        sent[0].chapter_idx = 1
        self.assertFalse(list(audio.exact_asides(sent, printed, spoken + [spoken[2]], pairs)))

    def test_silent_chapter_and_duplicate_lines_count_against_score(self):
        b = book([ASIDE], [FIRST, SECOND, SECOND, LAST])
        a, reasons, _, stats = audio.align(b, windows(FIRST, SECOND, LAST))
        q = audio.score(a, reasons, duplicates=stats["sentences"] - len(reasons))
        self.assertEqual(q["score_pct"], 40)
        self.assertEqual(q["basis"], "transcript_estimate")
        self.assertEqual(q["failures"], {"repeated_text": 2, "no_reliable_match": 1})
        self.assertEqual([ch["source"] for ch in audio.playable(a)["chapters"]], ["chapter1"])

    def test_require_both_endpoints_and_known_edition(self):
        a, reasons, _, _ = audio.align(book([FIRST, SECOND, LAST]), windows(FIRST, SECOND, LAST))
        first, second, _ = a["chapters"][0]["cues"]
        truth = {first["text_id"]: dict(first, start_ms=500), second["text_id"]: dict(second, end_ms=2401)}
        q = audio.score(a, reasons, truth)
        self.assertEqual(q["score_pct"], 33.33)
        self.assertEqual(q["failures"], {"mistimed": 1, "unexpected_highlight": 1})
        with self.assertRaises(hp.PackError):
            audio.score(a, reasons, {"other": first})

    def test_word_fragments_and_pauses(self):
        raw = [{"text": t, "offsets": {"from": a, "to": b}} for t, a, b in [
            (" Good", 0, 250), ("bye", 250, 750), (".", 750, 750), (" Hello.", 750, 1600)]]
        w = audio.word_windows(raw)
        self.assertEqual([s.text for s in w], ["Goodbye.", "Hello."])
        out = audio.trim_pauses(w, [(480, 860)])
        self.assertEqual((out[0].end_ms, out[1].start_ms), (480, 860))
        self.assertEqual(audio.trim_pauses(w, [(20, 860)]), w)
        raw[-1]["offsets"]["from"] = 0
        self.assertEqual([s.text for s in audio.word_windows(raw)], ["Goodbye. Hello."])
        raw[-1]["offsets"]["to"] = -1
        with self.assertRaises(hp.PackError):
            audio.word_windows(raw)

    def test_discontinuous_and_unrelated_audio(self):
        w = windows(FIRST, "The breeze carried them", "above the trees.", LAST)
        w[1].end_ms = 1100
        a, reasons, _, _ = audio.align(book([FIRST, SECOND, LAST]), w)
        self.assertEqual(audio.score(a, reasons)["credited"], 2)
        with self.assertRaises(hp.PackError):
            audio.align(book([FIRST]), windows(LAST))

    def test_reader_rejects_ranges_and_buffers_the_file_format_allows(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root / "manifest.json").write_text("{}")
            (root / "text").write_bytes(b"x")
            (root / "cues").write_bytes(b"y")
            chapter = dict(id="ch01", audio_id="a", start_ms=0, end_ms=0, text="text",
                           cues="cues", sentences=1, cue_rows=1)
            with patch.object(hp, "validate_package", return_value={"chapters": [chapter]}):
                with self.assertRaisesRegex(hp.PackError, "empty"):
                    hp.validate_reader_package(d)
                chapter["end_ms"] = 100
                hp.validate_reader_package(d)
                (root / "text").write_bytes(b"x" * 98304)
                with self.assertRaisesRegex(hp.PackError, "text must"):
                    hp.validate_reader_package(d)

    def test_caption_wrapping(self):
        src = ("1\n00:00:00,100 --> 00:00:01,000\nThe wind died\n\n"
               "2\n00:00:01,000 --> 00:00:02,000\ndown at sunset.\n")
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "captions.srt"
            p.write_text(src)
            self.assertEqual(audio.cached_windows(p), [hp.Window(LAST, hp.norm_words(LAST), 100, 2000)])

    @unittest.skipUnless(shutil.which("ffmpeg") and shutil.which("ffprobe"), "requires ffmpeg and ffprobe")
    def test_validated_stream_and_independent_overlay(self):
        f = ROOT / "fixture" / "src"
        with tempfile.TemporaryDirectory() as d:
            out = Path(d) / "out"
            args = SimpleNamespace(epub=f / "the-lantern-keeper.epub", audio=f / "narration.mp3",
                                   transcript=f / "words.json", out=out, book_id=None, language=None, reference=None)
            result = audio.build(args)
            self.assertEqual((result["basis"], result["credited"], result["sentences"]), ("reference", 9, 10))
            self.assertEqual(json.loads((out / "alignment-report.json").read_text())["quality"], result)
            metadata = json.loads((out / "manifest.json").read_text())
            self.assertNotIn("file", metadata["audio"]["files"][0])
            self.assertTrue((out / "audio" / "seg" / "s0000.mp3").is_file())
            with self.assertRaises(hp.PackError):
                audio.build(args)
            args.out = Path(d) / "bad"
            truth = audio.overlay_reference(hp.read_epub(str(args.epub)), args.epub, args.audio)
            next(iter(truth.values()))["end_ms"] += 2000
            with patch.object(audio, "overlay_reference", return_value=truth), \
                    patch.object(audio.stream_prep, "prepare") as encode:
                with self.assertRaisesRegex(hp.PackError, "mistimed"):
                    audio.build(args)
                encode.assert_not_called()
            self.assertFalse(args.out.exists())
