"""Word timings inside sentences: chapters/chNN.words (docs/package-format.md)."""
import json
import os
import shutil
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "host"))
import readalong_pack as rp  # noqa: E402

FIXTURE = os.path.join(ROOT, "fixture", "dist", "the-lantern-keeper")


def fixture_words(pkg):
    """A words transcript that reads every text cue evenly, word by word."""
    m = rp._read_json(os.path.join(pkg, "manifest.json"), "manifest")
    words = []
    for ch in m["chapters"]:
        lines = rp._read_chapter_lines(pkg, ch)
        for tid, s, e in rp._read_text_cues(pkg, ch):
            ws = rp.sentence_words(lines[tid])
            step = (e - s) // (len(ws) + 1)
            for k, w in enumerate(ws):
                words.append({"text": w, "start_ms": s + 100 + k * step, "end_ms": s + 100 + (k + 1) * step})
    return {"words": words}


class WordsTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="ra-words-")
        self.pkg = os.path.join(self.tmp, "pkg")
        shutil.copytree(FIXTURE, self.pkg)
        self.tr = os.path.join(self.tmp, "words.json")
        with open(self.tr, "w") as f:
            json.dump(fixture_words(self.pkg), f)

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_words_split_like_the_device(self):
        self.assertEqual(rp.sentence_words("  The Lantern   Keeper\tstood. "), ["The", "Lantern", "Keeper", "stood."])
        # Only ASCII whitespace separates words (ra_word_span): a no-break space does not.
        self.assertEqual(rp.sentence_words("10 km away"), ["10 km", "away"])

    def test_weights_match_the_core(self):
        # core/tests/test_engine.c test_words: The(4) Lantern(8) Keeper(7) stood(6) still.(10)
        self.assertEqual([rp._word_weight(w) for w in ["The", "Lantern", "Keeper", "stood", "still."]], [4, 8, 7, 6, 10])
        self.assertEqual(rp._word_weight("(Dana),"), 7)
        self.assertEqual(rp._word_weight("Ünïcode"), 8)

    def test_whisper_cpp_tokens_merge_into_words(self):
        path = os.path.join(self.tmp, "w.json")
        items = [(" Don", 100, 200), ("ella", 200, 300), (",", 300, 300), (" Me", 400, 500), ("adows", 500, 700),
                 (" [_BEG_]", 0, 0)]
        with open(path, "w") as f:
            json.dump({"transcription": [{"text": t, "offsets": {"from": a, "to": b}} for t, a, b in items]}, f)
        self.assertEqual(rp.load_timed_words(path), [("Donella,", 100, 300), ("Meadows", 400, 700)])

    def test_cue_starts_follow_the_transcript(self):
        timed = [("In", 5600, 5700), ("1993", 5600, 5900), ("Donella", 6130, 6400), ("Meadows", 6400, 6900),
                 ("wrote", 7540, 7800)]
        line = "In 1993, Donella (Dana) Meadows wrote."
        st = rp.cue_word_starts(line, 5000, 9000, timed)
        self.assertEqual(len(st), 6)
        self.assertEqual(st, sorted(st))
        self.assertEqual(st[2], 6130)
        self.assertEqual(st[5], 7540)
        # "In" and "1993" share a stamp: spread by length before Donella.
        self.assertLess(st[0], st[1])
        self.assertLess(st[1], 6130)
        # "(Dana)" was not heard: between its neighbours.
        self.assertTrue(6130 < st[3] < st[4] == 6400)
        self.assertIsNone(rp.cue_word_starts(line, 5000, 9000, [("unrelated", 5600, 5700)]))

    def test_a_sentence_spoken_past_its_cue_is_not_confirmed(self):
        # Thinking in Systems ch07: the cue ends at 1631380 but the sentence is
        # heard until about 1632660. Clamping "old collection of things." to the
        # cue end swept the underline over them in 20 ms; such a row is left to
        # the device's share by length.
        line = "A system isn't just any old collection of things."
        timed = [("A", 1629600, 1629700), ("system", 1629700, 1630100), ("isn't", 1630100, 1630400),
                 ("just", 1630400, 1630700), ("any", 1631000, 1631300), ("old", 1631500, 1631800),
                 ("collection", 1631800, 1632300), ("of", 1632300, 1632400), ("things.", 1632400, 1632660)]
        self.assertIsNone(rp.cue_word_starts(line, 1629530, 1631380, timed))
        # The same speech inside a cue that covers it is confirmed and spread out.
        st = rp.cue_word_starts(line, 1629530, 1632700, timed)
        self.assertIsNotNone(st)
        self.assertEqual(st[5], 1631500)
        # One stray match after the end (a word of the next sentence) is dropped.
        stray = timed[:5] + [("things.", 1631400, 1631500)]
        st = rp.cue_word_starts(line, 1629530, 1631380, stray)
        self.assertIsNotNone(st)
        self.assertLess(max(st), 1631380)

    def test_no_stored_row_sweeps_words(self):
        # The last heard word sits at the cue end: the words after it would
        # share 30 ms, so the row is not stored.
        line = "one two three four five six"
        timed = [("one", 1000, 1300), ("two", 1400, 1800), ("three", 2370, 2390)]
        self.assertIsNone(rp.cue_word_starts(line, 1000, 2400, timed))
        # With room after it the row is stored and no two words in a row sweep.
        st = rp.cue_word_starts(line, 1000, 3400, timed)
        self.assertIsNotNone(st)
        spans = [b - a for a, b in zip(st, st[1:] + [3400])]
        self.assertFalse(any(a < rp.WORD_SWEEP_MS and b < rp.WORD_SWEEP_MS for a, b in zip(spans, spans[1:])))

    def test_rows_are_hex_and_stay_inside_the_cue(self):
        self.assertEqual(rp.format_words_row(1000, 2000, [1000, 1200, 1210, 1600]), "1000\t000a0014")
        row = rp.format_words_row(0, 20000, [0, 9000])
        self.assertEqual(row, "0\t00ff")           # saturates at 5.1 s
        row = rp.format_words_row(0, 100, [0, 99])
        d = rp.parse_words_hex(row.split("\t")[1])
        self.assertLess(sum(d) * rp.WORD_UNIT_MS, 100)

    def test_package_words_build_and_validate(self):
        rep = rp.build_package_words(self.pkg, self.tr)
        self.assertEqual(rep["timed_cues"], rep["text_cues"])
        self.assertGreater(rep["timed_cues"], 0)
        summary = rp.validate_package(self.pkg)
        self.assertEqual(summary["word_cues"], rep["timed_cues"])
        m = rp._read_json(os.path.join(self.pkg, "manifest.json"), "manifest")
        ch = m["chapters"][0]
        self.assertEqual(ch["words"], "chapters/ch01.words")
        self.assertEqual(m["book"]["words"]["unit_ms"], 20)
        with open(os.path.join(self.pkg, ch["words"])) as f:
            first = f.readline().rstrip("\n").split("\t")
        lines = rp._read_chapter_lines(self.pkg, ch)
        tid, s, e = rp._read_text_cues(self.pkg, ch)[0]
        self.assertEqual(int(first[0]), s)
        self.assertEqual(len(first[1]), 2 * len(rp.sentence_words(lines[tid])))

    def test_validation_rejects_bad_rows(self):
        rp.build_package_words(self.pkg, self.tr)
        wpath = os.path.join(self.pkg, "chapters", "ch01.words")
        with open(wpath) as f:
            good = f.read()
        rows = good.splitlines()
        start, hexs = rows[0].split("\t")
        cases = {
            "word times for": "%s\t%s\n" % (start, hexs[:-2]),
            "no text cue starts": "%d\t%s\n" % (int(start) + 1, hexs),
            "bad hex": "%s\t%szz\n" % (start, hexs[:-2]),
            "at or after the cue end": "%s\t%s\n" % (start, "ff" * (len(hexs) // 2)),
            "listed twice": rows[0] + "\n" + rows[0] + "\n",
        }
        for msg, body in cases.items():
            with open(wpath, "w") as f:
                f.write(body)
            with self.assertRaises(rp.PackError) as cm:
                rp.validate_package(self.pkg)
            self.assertIn(msg, str(cm.exception))
        with open(wpath, "w") as f:
            f.write(good + "#" * (rp.WORDS_MAX_BYTES + 1))
        with self.assertRaises(rp.PackError) as cm:
            rp.validate_package(self.pkg)
        self.assertIn("cannot read it", str(cm.exception))

    def test_old_packages_stay_valid_and_untimed_chapters_lose_the_key(self):
        rp.validate_package(self.pkg)          # no words: valid as before
        empty = os.path.join(self.tmp, "none.json")
        with open(empty, "w") as f:
            json.dump({"words": [{"text": "zzz", "start_ms": 0, "end_ms": 10}]}, f)
        rp.build_package_words(self.pkg, self.tr)
        rep = rp.build_package_words(self.pkg, empty)
        self.assertEqual(rep["timed_cues"], 0)
        m = rp._read_json(os.path.join(self.pkg, "manifest.json"), "manifest")
        self.assertNotIn("words", m["chapters"][0])
        self.assertNotIn("words", m["book"])
        self.assertFalse(os.path.exists(os.path.join(self.pkg, "chapters", "ch01.words")))
        rp.validate_package(self.pkg)


if __name__ == "__main__":
    unittest.main()
