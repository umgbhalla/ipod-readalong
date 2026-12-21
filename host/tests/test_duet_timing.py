"""A missed sentence needs both unique context and reviewed boundaries."""
import contextlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import duet_pack


class DuetTimingTests(unittest.TestCase):
    first = "Early birds return through the valley."
    mid = "Sail home."
    last = "Mountain winds bend the trees again."

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.audio, self.epub = self.root / "voice.mp3", self.root / "test.epub"
        self.audio.write_bytes(b"audio hash test")
        self.epub.write_bytes(b"epub hash test")
        self.text = f"{self.first} {self.mid} {self.last}"
        self.duet = {
            "sections": [{"name": "One", "p": 0, "t": 0}],
            "paragraphs": [{"text": self.text, "section": 0}],
            "epub": str(self.epub), "duration": 8,
            "cues": [
                {"t": 0, "end": 4, "text": f"{self.first} {self.mid}",
                 "p": 0, "word": 3, "kind": "match"},
                {"t": 4, "end": 8, "text": self.last, "p": 0, "word": 10, "kind": "match"},
            ],
        }

        self.target = duet_pack.hp.make_text_id("ch01", self.mid)

    def pack(self, reviewed=None, *, sentences=3):
        src, out = self.root / "book.json", self.root / "package"
        src.write_text(json.dumps(self.duet))
        args = ["--duet-json", str(src), "--audio", str(self.audio), "--book-id", "sample",
                "--no-stream", "--no-audio-copy", "--no-cover", "--out", str(out)]
        if reviewed is not None:
            path = self.root / "times.json"
            path.write_text(json.dumps(reviewed) if not isinstance(reviewed, str) else reviewed)
            args += ["--reviewed-times", str(path)]
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            duet_pack.main(args)
        report = json.loads((out / "alignment-report.json").read_text())
        rows = [r.split("\t") for r in (out / "chapters/ch01.cues").read_text().splitlines()]
        self.assertEqual(report["summary"]["sentences"], sentences)
        return report["timing_evidence"], rows

    def reviewed(self, *, sentences=3):
        audit, _ = self.pack(sentences=sentences)
        return dict(**audit["sources"], intervals=[
            {"tid": self.target, "start_ms": 2800, "end_ms": 3700}
        ])

    def test_no_automatic_recovery(self):
        audit, rows = self.pack()
        self.assertEqual(audit["original_missing"], 1)
        self.assertEqual(audit["candidates"], [
            dict(tid=self.target, start_ms=0, end_ms=4000, join_ms=4000)
        ])
        self.assertFalse(audit["recovered"])
        self.assertEqual(len(rows), 2)

    def pinned(self, *, cue=1, start=3800, end=4900, sentences=3):
        audit, _ = self.pack(sentences=sentences)
        return dict(**audit["sources"], intervals=[
            dict(tid=self.target, heard=self.mid, cue=cue, start_ms=start, end_ms=end)
        ])

    def test_pinned_sentence_across_two_aside_captions(self):
        left, right = self.duet["cues"]
        left.update(kind="aside", text=f"{self.first} Sail")
        right.update(kind="aside", text=f"home. {self.last}")
        before, original = self.pack()
        self.assertEqual(before["recovered"], [])
        result, after = self.pack(self.pinned(cue=0))
        self.assertEqual(result["recovered"],
                         [dict(tid=self.target, start_ms=3800, end_ms=4900, cue=0)])
        self.assertEqual(after, [[original[0][0], "0", "3800", "text"],
                                 [self.target, "3800", "4900", "text"],
                                 [original[1][0], "4900", "8000", "text"]])
        self.assertEqual(self.pack(), (before, original))
        for start, end in ((3881, 4900), (3800, 4119), (4100, 4900)):
            with self.subTest(start=start, end=end), self.assertRaises(SystemExit):
                self.pack(self.pinned(cue=0, start=start, end=end))

    def test_pinned_caption_cannot_consume_a_gap_or_unrelated_prefix(self):
        left, right = self.duet["cues"]
        left.update(text=self.first, end=3)
        right.update(text=f"{self.mid} {self.last}")
        _, rows = self.pack(self.pinned(start=4000))
        self.assertEqual((rows[0][2], rows[1][1]), ("3000", "4000"))
        with self.assertRaises(SystemExit):
            self.pack(self.pinned())  # would fill a real gap
        left.update(end=4, text="Early birds return through the")
        right.update(text=f"valley. {self.mid} {self.last}")
        _, rows = self.pack(self.pinned(start=4210))
        self.assertEqual((rows[0][2], rows[1][1]), ("4210", "4210"))
        right.update(text=f"ocean. {self.mid} {self.last}")
        with self.assertRaises(SystemExit):
            self.pack(self.pinned(start=4210))

    def test_pinned_whole_audio_caption_preserves_following_narration(self):
        self.duet["paragraphs"][0]["text"] = f"{self.first} {self.mid}"
        left, right = self.duet["cues"]
        left.update(text=self.first)
        right.update(text=self.mid, kind="audio", p=None, word=None, end=6)
        self.duet["cues"].append(dict(t=6, end=8, text="Publisher credits.", kind="audio"))
        _, before = self.pack(sentences=2)
        self.assertEqual(before[1], ["-", "4000", "8000", "unmatched"])
        _, after = self.pack(self.pinned(sentences=2), sentences=2)
        self.assertEqual(after, [[before[0][0], "0", "3800", "text"],
                                 [self.target, "3800", "4900", "text"],
                                 ["-", "4900", "8000", "unmatched"]])
        for text in ("Other words.", "Sail home now.", "Sail home. Sail home."):
            right.update(text=text)
            with self.subTest(text=text), self.assertRaises(SystemExit):
                self.pack(self.pinned(sentences=2), sentences=2)

    def test_pinned_whole_audio_caption_can_stand_alone(self):
        left, right = self.duet["cues"]
        left.update(text="An unrelated aside.", kind="aside", end=3)
        self.duet["cues"].insert(1, dict(t=3, end=4, kind="audio", text=self.mid))
        _, before = self.pack()
        _, after = self.pack(self.pinned(start=3000, end=4000))
        self.assertEqual(after, [before[0], [self.target, "3000", "4000", "text"], before[2]])

    def test_pinned_sentence_requires_full_unique_evidence_and_confirmed_neighbours(self):
        left, right = self.duet["cues"]
        left.update(text=self.first)
        right.update(text=f"{self.mid} {self.last}")
        review = self.pinned()
        for change in (dict(cue=True), dict(cue=None), dict(cue=0), dict(cue=2), dict(cue=-1),
                       dict(heard=None), dict(heard="Sail."), dict(caption="Sale home."),
                       dict(start_ms=100), dict(start_ms=4100), dict(end_ms=3999), dict(end_ms=7900)):
            with self.subTest(change=change), self.assertRaises(SystemExit):
                self.pack(dict(review, intervals=[dict(review["intervals"][0], **change)]))
        for ls, rs, kind in (("Wrong.", "Sail home. New text.", "match"),
                             (self.first, "Sail home. Sail home. " + self.last, "match"),
                             (self.first, self.mid + " " + self.last, "near"),
                             (self.first, self.mid + " " + self.last, "audio"),
                             (self.first, "Sale home. " + self.last, "match")):
            left.update(text=ls)
            right.update(text=rs, kind=kind)
            with self.subTest(ls=ls, rs=rs, kind=kind), self.assertRaises(SystemExit):
                self.pack(self.pinned())

    def test_boundary_only_moves_the_reviewed_edge(self):
        audit, before = self.pack()
        self.assertEqual(audit["boundaries"], [])
        for cut in (3200, 4300):
            move = dict(left_tid=before[0][0], right_tid=before[1][0], old_ms=4000, new_ms=cut)
            checked, after = self.pack(dict(**audit["sources"], intervals=[], boundaries=[move]))
            self.assertEqual(checked["boundaries"], [move])
            self.assertEqual(checked["recovered"], [])
            self.assertEqual(after, [[before[0][0], "0", str(cut), "text"],
                                     [before[1][0], str(cut), "8000", "text"]])
        self.assertEqual(self.pack(), (audit, before))

    def test_stale_or_malformed_boundaries_leave_existing_package_intact(self):
        audit, rows = self.pack()
        move = dict(left_tid=rows[0][0], right_tid=rows[1][0], old_ms=4000, new_ms=3900)
        for bad in (None, {}, [None], [move, move], [dict(move, old_ms=4001)],
                    [dict(move, new_ms=4000)], [dict(move, new_ms=3999.0)],
                    [dict(move, new_ms=True)], [dict(move, new_ms=119)],
                    [dict(move, new_ms=7881)], [dict(move, left_tid=self.target)],
                    [dict(move, right_tid=rows[0][0])], [dict(move, extra=0)]):
            with self.subTest(bad=bad), self.assertRaises(SystemExit):
                self.pack(dict(**audit["sources"], intervals=[], boundaries=bad))
        path = self.root / "package/chapters/ch01.cues"
        self.assertEqual([r.split("\t") for r in path.read_text().splitlines()], rows)

    def test_boundaries_cannot_replace_reviewed_intervals_or_cross_silence(self):
        review = self.reviewed()
        review["intervals"][0]["end_ms"] = 4000
        _, rows = self.pack(review)
        move = dict(left_tid=self.target, right_tid=rows[2][0], old_ms=4000, new_ms=3900)
        with self.assertRaises(SystemExit):
            self.pack(dict(review, boundaries=[move]))
        left, right = self.duet["cues"]
        move["left_tid"] = rows[0][0]
        for end, kind in ((3.99, "match"), (4.01, "match"), (4, "aside"), (4, "near")):
            left.update(kind=kind, end=end)
            audit, _ = self.pack()
            with self.subTest(end=end, kind=kind), self.assertRaises(SystemExit):
                self.pack(dict(**audit["sources"], intervals=[], boundaries=[move]))
        left.update(marks=[3, 4])  # approximate first caption with a marked heading
        audit, _ = self.pack()
        result, _ = self.pack(dict(**audit["sources"], intervals=[], boundaries=[move]))
        self.assertEqual(result["boundaries"], [move])

    def test_multiple_boundaries_cannot_cross_a_caption_or_each_other(self):
        item = self.interrupted()
        audit, rows = self.pack()
        first = dict(left_tid=item["tid"], right_tid=self.target, old_ms=5000, new_ms=5400)
        second = dict(left_tid=self.target, right_tid=rows[-1][0], old_ms=6000, new_ms=5600)
        review = dict(**audit["sources"], intervals=[], continuations=[item])
        result, after = self.pack(dict(review, boundaries=[second, first]))
        self.assertEqual(result["boundaries"], [first, second])
        self.assertEqual(after[1][1:3], ["5400", "5600"])
        for bad in ([dict(first, new_ms=2900)], [first, dict(second, new_ms=5350)],
                    [first, dict(second, new_ms=5519)]):
            with self.subTest(bad=bad), self.assertRaises(SystemExit):
                self.pack(dict(review, boundaries=bad))

    def interrupted(self):
        self.duet["cues"] = [
            dict(t=0, end=2, text="Early birds", kind="match", p=0, word=0, marks=[0, 1]),
            dict(t=2, end=3, text="return through", kind="aside", p=0, word=7, marks=[6, 7]),
            dict(t=3, end=5, text="the valley.", kind="match", p=0, word=5, marks=[4, 5]),
            dict(t=5, end=6, text=self.mid, kind="match", p=0, word=6, marks=[6, 7]),
            dict(t=6, end=8, text=self.last, kind="match", p=0, word=9, marks=[8, 9]),
        ]
        return dict(cue=1, tid=duet_pack.hp.make_text_id("ch01", self.first),
                    from_tid=self.target, start_ms=2000, end_ms=3000)

    def test_continuation_needs_a_listener_and_preserves_the_genuine_repeat(self):
        item = self.interrupted()
        audit, before = self.pack()
        self.assertEqual(audit["continuation_candidates"], [item])
        self.assertEqual(audit["continued"], [])
        self.assertEqual([r[0] for r in before[:4]], [item["tid"], self.target] * 2)
        review = dict(**audit["sources"], intervals=[], continuations=[item])
        checked, after = self.pack(review)
        self.assertEqual(checked["continued"], [item])
        self.assertEqual(after, [[item["tid"], "0", "5000", "text"], *before[3:]])
        self.assertEqual(after[1], [self.target, "5000", "6000", "text"])

    def test_wrong_continuation_cannot_replace_an_existing_package(self):
        item = self.interrupted()
        audit, before = self.pack()
        for bad in (None, {}, [item, item], [dict(item, cue=True)], [dict(item, extra=1)],
                    [dict(item, tid=self.target)], [dict(item, from_tid="other")],
                    [dict(item, start_ms=2001)], [dict(item, end_ms=3000.0)], [dict(item, cue=2)]):
            with self.subTest(bad=bad), self.assertRaises(SystemExit):
                self.pack(dict(**audit["sources"], intervals=[], continuations=bad))
        path = self.root / "package/chapters/ch01.cues"
        self.assertEqual([r.split("\t") for r in path.read_text().splitlines()], before)

    def test_continuation_cannot_cross_a_gap_unmatched_or_weak_anchor(self):
        for index, change in ((0, dict(kind="near")), (0, dict(marks=None)),
                              (0, dict(marks=[1, 0])), (1, dict(t=2.001)),
                              (1, dict(end=3.01)), (1, dict(kind="audio", p=None, word=None)),
                              (2, dict(marks=[2, 3])), (2, dict(marks=[4])),
                              (2, dict(word=9)), (3, dict(kind="near"))):
            self.interrupted()
            self.duet["cues"][index].update(change)
            with self.subTest(index=index, change=change):
                audit, _ = self.pack()
                self.assertEqual(audit["continuation_candidates"], [])

    def test_only_a_short_unmarked_echo_at_the_right_anchor_is_eligible(self):
        for dur, word, marks, allow in ((.04, 4, [], True), (.12, 4, [], False),
                                       (.04, 5, [], False), (.04, 4, [4], False)):
            item = self.interrupted()
            cues = self.duet["cues"]
            cues[2]["t"] = 3 + dur
            cues.insert(2, dict(t=3, end=3+dur, kind="near", p=0, word=word,
                                marks=marks, text="echo"))
            with self.subTest(duration=dur, word=word, marks=marks):
                audit, _ = self.pack()
                self.assertEqual(audit["continuation_candidates"], [item] if allow else [])

    def pair(self):
        self.duet["paragraphs"][0]["text"] = f"{self.first} {self.mid} Turn left. {self.last}"
        left, right = self.duet["cues"]
        left.update(text=f"{self.first} {self.mid} Turn left.")
        right.update(word=12, t=4, kind="match")
        self.second = duet_pack.hp.make_text_id("ch01", "Turn left.")
        review = self.reviewed(sentences=4)
        review["intervals"][0].update(end_ms=3300)
        review["intervals"].append(dict(tid=self.second, start_ms=3300, end_ms=4100))
        return review

    def test_complete_reviewed_pair_in_one_caption(self):
        review = self.pair()
        raw, before = self.pack(sentences=4)
        self.assertEqual(raw["original_missing"], 2)
        self.assertEqual(len(before), 2)
        review["intervals"].reverse()
        audit, rows = self.pack(review, sentences=4)
        self.assertEqual(rows[1:3], [[self.target, "2800", "3300", "text"],
                                     [self.second, "3300", "4100", "text"]])
        self.assertEqual((rows[0][2], rows[3][1]), ("2800", "4100"))
        self.assertEqual(audit["recovered"], review["intervals"][::-1])

    def test_incomplete_reversed_or_overlapping_pair(self):
        for bad in ("first", "last", "overlap", "reversed", "heard", "outside"):
            with self.subTest(bad=bad):
                review = self.pair()
                second = review["intervals"][1]
                if bad == "first":
                    review["intervals"].pop(0)
                elif bad == "last":
                    review["intervals"].pop()
                elif bad == "overlap":
                    second.update(start_ms=3299)
                elif bad == "reversed":
                    second.update(start_ms=1000, end_ms=2000)
                elif bad == "heard":
                    second.update(heard="Turn left.")
                elif bad == "outside":
                    second.update(start_ms=4000, end_ms=4500)
                with self.assertRaises(SystemExit):
                    self.pack(review, sentences=4)

    def test_pair_needs_matching_captions_without_a_gap(self):
        for bad in ("text", "kind", "gap", "repeat"):
            with self.subTest(bad=bad):
                self.pair()
                left, right = self.duet["cues"]
                if bad == "text":
                    left["text"] = left["text"].replace("left", "right")
                elif bad == "kind":
                    right["kind"] = "near"
                elif bad == "gap":
                    right["t"] = 4.01
                elif bad == "repeat":
                    self.duet["paragraphs"][0]["text"] += f" {self.mid}"
                audit, _ = self.pack(sentences=4)
                review = dict(**audit["sources"], intervals=[
                    dict(tid=self.target, start_ms=2800, end_ms=3300),
                    dict(tid=self.second, start_ms=3300, end_ms=4100),
                ])
                with self.assertRaises(SystemExit):
                    self.pack(review, sentences=4)

    def test_review_can_shorten_neighbours(self):
        _, original = self.pack()
        review = self.reviewed()
        audit, rows = self.pack(review)
        self.assertEqual(rows[1], [self.target, "2800", "3700", "text"])
        self.assertEqual(rows[0][2], "2800")
        self.assertEqual(rows[2], original[1])
        self.assertEqual(audit["recovered"], review["intervals"])
        # A checked word straddles the boundary of two matched captions.
        review["intervals"][0]["end_ms"] = 4210
        audit, rows = self.pack(review)
        self.assertEqual(rows[2][1], "4210")

    def test_no_timing_for_skipped_text_or_unmatched_audio(self):
        self.duet["cues"][0]["text"] = self.first
        audit, rows = self.pack()
        self.assertEqual(audit["omitted_ids"], 1)
        self.assertFalse(audit["recovered"])
        self.assertEqual(len(rows), 2)
        with self.assertRaises(SystemExit):
            self.pack(self.reviewed())
        self.duet["cues"][0].update(p=None, kind="audio", text=f"{self.first} {self.mid}")
        audit, rows = self.pack()
        self.assertFalse(audit["recovered"])
        self.assertEqual(rows[0][-1], "unmatched")
        with self.assertRaises(SystemExit):
            self.pack(self.reviewed())

    def test_no_merging_across_real_gap(self):
        self.duet["cues"][0]["t"] = 1
        self.duet["cues"].insert(0, {**self.duet["cues"][0], "t": 0, "end": 0.5})
        _, rows = self.pack()
        self.assertEqual((rows[0][2], rows[1][1]), ("500", "1000"))

    def test_review_can_split_the_first_caption_after_silence(self):
        left, right = self.duet["cues"]
        left.update(text=self.first, end=3)
        right.update(text=f"{self.mid} {self.last}")
        audit, original = self.pack()
        self.assertFalse(audit["recovered"])
        self.assertNotIn("join_ms", audit["candidates"][0])
        review = self.reviewed()
        review["intervals"][0].update(start_ms=4100, end_ms=4900)
        audit, rows = self.pack(review)
        self.assertEqual(audit["recovered"], review["intervals"])
        self.assertEqual(rows, [original[0], [self.target, "4100", "4900", "text"],
                                [original[1][0], "4900", "8000", "text"]])
        self.assertEqual(rows[0][2], "3000")

    def test_review_after_silence_must_stay_in_one_matched_caption(self):
        original = self.duet
        for bad in ("pause", "before", "near", "trailing", "split", "overrun", "unanchored"):
            with self.subTest(bad=bad):
                self.duet = json.loads(json.dumps(original))
                left, right = self.duet["cues"]
                left.update(text=self.first, end=3)
                right.update(text=f"{self.mid} {self.last}")
                if bad == "before":
                    left["kind"] = "near"
                if bad == "near":
                    right["kind"] = "near"
                if bad == "trailing":
                    left.update(text=f"{self.first} {self.mid}")
                    right.update(text=self.last)
                if bad in ("split", "overrun", "unanchored"):
                    a, b = {"split": ("Sail", "home. " + self.last),
                            "overrun": (self.mid + " Mountain", "winds bend the trees again."),
                            "unanchored": (self.mid, self.last)}[bad]
                    right.update(text=a, end=5)
                    self.duet["cues"].append({**right, "t": 5, "end": 8, "text": b})
                review = self.reviewed()
                review["intervals"][0].update(start_ms=3999 if bad == "pause" else 4100,
                                              end_ms=5100 if bad == "overrun" else 4900)
                with self.assertRaises(SystemExit):
                    self.pack(review)

    def test_heard_but_uncaptioned_at_unique_join(self):
        self.duet["cues"][0]["text"] = self.first
        review = self.reviewed()
        review["intervals"][0].update(heard="Sail home!", end_ms=4200)
        audit, rows = self.pack(review)
        self.assertEqual(rows[1], [self.target, "2800", "4200", "text"])
        self.assertEqual((rows[0][2], rows[2][1]), ("2800", "4200"))
        self.assertEqual(audit["omitted_ids"], 1)
        self.assertEqual(audit["candidates"], [])
        self.assertEqual(audit["recovered"], [
            dict(tid=self.target, start_ms=2800, end_ms=4200, uncaptioned=True)
        ])

    def test_heard_prefix_keeps_unmatched_audio_and_silence(self):
        left, right = self.duet["cues"]
        left.update(text=self.first, end=2)
        right.update(text=f"{self.mid} {self.last}")
        self.duet["cues"].insert(1, dict(t=2, end=3, text="Unrelated aside.", kind="audio"))
        before, rows = self.pack()
        self.assertEqual(rows[1], ["-", "2000", "3000", "unmatched"])
        self.assertEqual(before["recovered"], [])
        review = self.reviewed()
        cut = review["intervals"][0]
        cut.update(start_ms=4000, end_ms=5000)
        with self.assertRaises(SystemExit):
            self.pack(review)  # no listener transcript at this boundary
        cut["heard"] = self.mid
        report, after = self.pack(review)
        self.assertEqual(after, rows[:2] + [[self.target, "4000", "5000", "text"],
                                            [rows[2][0], "5000", "8000", "text"]])
        self.assertEqual(report["recovered"], [
            dict(tid=self.target, start_ms=4000, end_ms=5000, caption_start=True)
        ])
        self.assertEqual(self.pack(), (before, rows))

    def test_heard_prefix_needs_the_exact_start_and_the_next_sentence_in_one_caption(self):
        original = self.duet
        for bad in ("early", "late", "tail", "leading", "near", "changed", "repeat",
                    "two cues", "preceding row", "wrong transcript"):
            with self.subTest(bad=bad):
                self.duet = json.loads(json.dumps(original))
                left, right = self.duet["cues"]
                left.update(text=self.first)
                right.update(text=f"{self.mid} {self.last}")
                if bad == "leading":
                    right["text"] = "Well. " + right["text"]
                elif bad == "near":
                    right["kind"] = "near"
                elif bad == "changed":
                    right["text"] = right["text"].replace("again", "today")
                elif bad == "repeat":
                    left["text"] += " " + right["text"]
                elif bad == "two cues":
                    right.update(text=self.mid + " Mountain winds", end=6)
                    self.duet["cues"].append({**right, "text": "bend the trees again.", "t": 6, "end": 8})
                elif bad == "preceding row":
                    # The first part of this same successor row is already spoken.
                    left.update(end=3)
                    self.duet["cues"].insert(1, {**right, "text": "Mountain.", "t": 3, "end": 4})
                review = self.reviewed()
                review["intervals"][0].update(
                    heard="Home sail." if bad == "wrong transcript" else self.mid,
                    start_ms={"early": 3999, "late": 4001}.get(bad, 4000),
                    end_ms=7881 if bad == "tail" else 5000)
                with self.assertRaises(SystemExit):
                    self.pack(review)

    def test_heard_requires_exact_words_and_a_straddled_boundary(self):
        self.duet["cues"][0]["text"] = self.first
        for changes in (dict(heard=None), dict(heard=True), dict(heard="..."),
                        dict(heard="Sail."), dict(heard="Home sail."),
                        dict(end_ms=4000), dict(start_ms=4000)):
            with self.subTest(changes=changes):
                review = self.reviewed()
                review["intervals"][0].update(heard=self.mid, end_ms=4200)
                review["intervals"][0].update(changes)
                with self.assertRaises(SystemExit):
                    self.pack(review)

    def test_correction_requires_two_transcripts_and_never_changes_default_pack(self):
        for printed, caption in (("Sail home.", "Sale home."),
                                 ("Sail home now.", "Sail home."),
                                 ("See seagulls.", "See sea gulls."),
                                 ("See sea gulls.", "See seagulls.")):
            with self.subTest(printed=printed):
                self.duet["paragraphs"][0]["text"] = f"{self.first} {printed} {self.last}"
                self.duet["cues"][0]["text"] = f"{self.first} {caption}"
                self.target = duet_pack.hp.make_text_id("ch01", printed)
                audit, before = self.pack()
                self.assertEqual(len(before), 2)
                self.assertEqual(audit["recovered"], [])
                review = self.reviewed()
                item = review["intervals"][0]
                item.update(heard=printed, end_ms=4200)
                with self.assertRaises(SystemExit):
                    self.pack(review)
                item.update(caption=caption)
                result, rows = self.pack(review)
                self.assertEqual(rows[1], [self.target, "2800", "4200", "text"])
                self.assertEqual((rows[0][2], rows[2][1]), ("2800", "4200"))
                self.assertEqual(result["recovered"], [
                    dict(tid=self.target, start_ms=2800, end_ms=4200, corrected_caption=True)
                ])
                self.assertEqual(result["caption_omissions"], [])
                self.assertEqual(self.pack(), (audit, before))

    def test_correction_rejects_an_unverified_transcript(self):
        self.duet["cues"][0]["text"] = f"{self.first} Sale home."
        review = self.reviewed()
        row = review["intervals"][0]
        row.update(end_ms=4200, caption="Sale home.")
        with self.assertRaises(SystemExit):
            self.pack(review)  # no listener transcript
        row.update(heard="Sale home.")
        with self.assertRaises(SystemExit):
            self.pack(review)  # wrong listener transcript
        for bad in (None, 1, "..", "Sail away.", "Sail home."):
            with self.subTest(caption=bad):
                row.update(heard=self.mid, caption=bad)
                with self.assertRaises(SystemExit):
                    self.pack(review)

    def test_correction_rejects_an_unrelated_or_extra_caption(self):
        for caption in ("Gone fishing.", "Sale homes.", "Sail the home.",
                        "Sail home.", "Sail.", "Sail home today."):
            with self.subTest(caption=caption):
                self.duet["cues"][0]["text"] = f"{self.first} {caption}"
                review = self.reviewed()
                row = review["intervals"][0]
                row.update(end_ms=4200, caption=caption, heard=self.mid)
                with self.assertRaises(SystemExit):
                    self.pack(review)

    def test_correction_needs_exact_unique_flanks_and_a_single_confirmed_join(self):
        original = self.duet
        for bad in ("gap", "near", "repeat book", "repeat caption", "flank", "one cue", "cut"):
            with self.subTest(bad=bad):
                self.duet = json.loads(json.dumps(original))
                left, right = self.duet["cues"]
                left["text"] = f"{self.first} Sale"
                right["text"] = f"home. {self.last}"
                if bad == "gap":
                    right["t"] += 0.01
                elif bad == "near":
                    right["kind"] = "near"
                elif bad == "repeat book":
                    self.duet["paragraphs"][0]["text"] += " Again, " + self.first
                elif bad == "repeat caption":
                    right["text"] += " " + self.first
                elif bad == "flank":
                    left["text"] = left["text"].replace("Early", "Young")
                elif bad == "one cue":
                    left.update(text=left["text"] + " " + right["text"], end=8)
                    self.duet["cues"].pop()
                count = 4 if bad == "repeat book" else 3
                review = self.reviewed(sentences=count)
                review["intervals"][0].update(heard=self.mid, caption="Sale home.",
                                               end_ms=4000 if bad == "cut" else 4200)
                with self.assertRaises(SystemExit):
                    self.pack(review, sentences=count)

    def test_heard_cannot_bypass_missing_context(self):
        original = self.duet
        for bad in ("near", "gap", "same", "captioned", "repeat", "multiple"):
            with self.subTest(bad=bad):
                self.duet = json.loads(json.dumps(original))
                left, right = self.duet["cues"]
                if bad != "captioned":
                    left["text"] = self.first
                if bad == "near":
                    right["kind"] = "near"
                elif bad == "gap":
                    right["t"] += 0.01
                elif bad == "same":
                    left.update(text=f"{self.first} {self.last}", end=8)
                    self.duet["cues"].pop()
                elif bad == "repeat":
                    self.duet["paragraphs"][0]["text"] += " " + self.text
                elif bad == "multiple":
                    self.duet["paragraphs"][0]["text"] = self.text.replace(self.mid, self.mid + " Stop here.")
                review = self.reviewed(sentences=4 if bad == "multiple" else 3)
                review["intervals"][0].update(heard=self.mid, end_ms=4200)
                with self.assertRaises(SystemExit):
                    self.pack(review)

    def test_bad_review_cannot_erase_existing_package(self):
        for field in ("duet_sha256", "audio_sha256", "epub_sha256"):
            for wrong in (None, "a"*64):
                with self.subTest(field=field, wrong=wrong):
                    review = self.reviewed()
                    sentinel = self.root / "package" / "previous"
                    sentinel.write_text("keep")
                    if wrong:
                        review[field] = wrong
                    else:
                        del review[field]
                    with self.assertRaises(SystemExit):
                        self.pack(review)
                    self.assertEqual(sentinel.read_text(), "keep")

    def test_malformed_and_out_of_range_intervals(self):
        for changes in (dict(tid="other"), dict(tid=True), dict(start_ms=True),
                        dict(start_ms=-1), dict(start_ms=80), dict(end_ms=7990),
                        dict(end_ms=2840), dict(end_ms=2800), dict(end_ms=3020.5),
                        dict(start_ms=4100, end_ms=4600), dict(extra=1)):
            with self.subTest(changes=changes):
                review = self.reviewed()
                review["intervals"][0].update(changes)
                with self.assertRaises(SystemExit):
                    self.pack(review)
        for value in (None, "a", {}, [None]):
            with self.assertRaises(SystemExit):
                self.pack(dict(self.reviewed(), intervals=value))
        review = self.reviewed()
        review["intervals"] *= 2
        with self.assertRaises(SystemExit):
            self.pack(review)
        duplicate = json.dumps(self.reviewed()).replace('"tid":', '"tid":"wrong", "tid":')
        with self.assertRaises(SystemExit):
            self.pack(duplicate)

    def test_ambiguous_or_unconfirmed_join(self):
        for kind in ("repeated", "disjoint", "near", "unmatched", "not-local"):
            with self.subTest(kind=kind):
                original = self.duet
                self.duet = json.loads(json.dumps(original))
                first, last = self.duet["cues"]
                if kind == "repeated":
                    self.duet["paragraphs"][0]["text"] += " " + self.text
                elif kind == "disjoint":
                    last["t"] = 4.01
                elif kind == "near":
                    first["kind"] = "near"
                elif kind == "unmatched":
                    last.update(p=None, kind="audio")
                else:
                    first["text"] = first["text"].replace("home", "elsewhere")
                with self.assertRaises(SystemExit):
                    self.pack(self.reviewed())
                self.duet = original

    def test_review_uses_final_chapter_id_after_empty_section(self):
        for cue in self.duet["cues"]:
            cue["p"] = 1
        self.duet["sections"][0].update(p=1)
        self.duet["sections"].insert(0, {"name": "Zero", "p": 0, "t": 0})
        self.duet["paragraphs"][0]["section"] = 1
        self.duet["paragraphs"].insert(0, {"text": "Skip.", "section": 0})
        self.duet["cues"].insert(0, dict(t=0, end=0, text="Skip.", p=0, word=0, kind="match"))
        audit, rows = self.pack(self.reviewed())
        self.assertEqual(audit["candidates"][0]["tid"], self.target)
        self.assertEqual(rows[1][0], self.target)
