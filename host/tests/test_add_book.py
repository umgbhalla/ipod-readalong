"""Add Book: build, check, preview and copy to a fake iPod mount (tools/add_book)."""
import json
from pathlib import Path
import shutil
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import add_book as ab  # noqa: E402
import add_book_web as web  # noqa: E402

FIX = ROOT / "fixture" / "src"
EPUB = FIX / "the-lantern-keeper.epub"
HAVE_VOICE = (ab.PLATFORM / "tools" / "vocalizer_book.py").is_file()
HAVE_MOCK = (ab.ROOT / "mock" / "Makefile").is_file()  # ensure_mock builds or refreshes it
REAL = [p for p in (Path(__import__("os").environ.get("ADDBOOK_REAL_ROOT", ab.ROOT.parent / "ipod-readalong"))
                    / "private").glob("*/package-rc4") if (p / "manifest.json").is_file()]


def fake_ipod(root: Path) -> Path:
    m = root / "IPOD"
    (m / "Data").mkdir(parents=True)
    (m / "Library").mkdir()
    (m / "Library" / "resident.hbapp").write_bytes(b"resident")
    return m


class AddBookTest(unittest.TestCase):
    def setUp(self):
        self.td = Path(tempfile.mkdtemp())
        self.mount = fake_ipod(self.td)
        self.work = self.td / "work"

    def tearDown(self):
        shutil.rmtree(self.td, ignore_errors=True)

    def books(self):
        return self.mount / "Data" / "ReadAlong" / "books"

    def assert_resident_untouched(self):
        self.assertEqual((self.mount / "Library" / "resident.hbapp").read_bytes(), b"resident")
        self.assertEqual(sorted(p.name for p in (self.mount / "Library").iterdir()), ["resident.hbapp"])

    def timed(self, **kw):
        return ab.add_book(EPUB, audio=[FIX / "narration.mp3"], transcript=FIX / "words.json",
                           work_root=self.work, ipod=self.mount, pages_check=False,
                           preview=HAVE_MOCK, **kw)

    def test_timed_dry_run_writes_nothing(self):
        rep = self.timed()
        self.assertEqual(rep["mode"], "timed")
        self.assertEqual(rep["score"]["score_pct"], 90.0)
        self.assertTrue(rep["install"]["dry_run"])
        self.assertFalse((self.mount / "Data" / "ReadAlong").exists())
        self.assertTrue((self.work / "the-lantern-keeper" / "report.json").is_file())
        if HAVE_MOCK:
            self.assertEqual(len(rep["checks"]["preview"]), 3)
            shots = [Path(p).read_bytes() for p in rep["checks"]["preview"]]
            for b in shots:
                self.assertEqual(b[:4], b"\x89PNG")
            # Regression: the fixture's first chapter is under 3 pages; the
            # preview goes on into the next chapter instead of repeating.
            self.assertEqual(len(set(shots)), 3, "preview pages must be distinct")
        self.assert_resident_untouched()

    def test_install_backup_compare_rename(self):
        rep = self.timed(do_install=True)
        dest = self.books() / "the-lantern-keeper"
        self.assertTrue(rep["install"]["installed"])
        self.assertTrue(ab._same_tree(Path(rep["package"]), dest))
        again = ab.install(Path(rep["package"]), self.mount, self.work / "backups", dry_run=False)
        self.assertTrue(again["identical"])
        (dest / "chapters" / "ch01.txt").write_text("edited on the device\n")
        before = {p: (dest / p).read_bytes() for p in ab._tree_files(dest)}
        plan = ab.install(Path(rep["package"]), self.mount, self.work / "backups", dry_run=True)
        self.assertTrue(plan["replaces_existing"])
        self.assertEqual((dest / "chapters" / "ch01.txt").read_text(), "edited on the device\n")
        done = ab.install(Path(rep["package"]), self.mount, self.work / "backups", dry_run=False)
        backup = Path(done["backup"])
        self.assertEqual({p: (backup / p).read_bytes() for p in ab._tree_files(backup)}, before)
        self.assertTrue(ab._same_tree(Path(rep["package"]), dest))
        self.assertEqual([p.name for p in self.books().iterdir()], ["the-lantern-keeper"])
        self.assert_resident_untouched()

    def test_refuses_unmounted_and_mismatched(self):
        rep = self.timed()
        plan = ab.install(Path(rep["package"]), self.td / "nope", self.work / "backups", dry_run=False)
        self.assertIn("not a mounted iPod", plan["problem"])
        self.assertFalse((self.td / "nope").exists())
        odd = self.td / "renamed"
        shutil.copytree(rep["package"], odd)
        with self.assertRaises(ab.AddBookError):
            ab.install(odd, self.mount, self.work / "backups", dry_run=True)

    def test_mp3_folder_is_joined_in_order(self):
        parts = self.td / "parts"
        parts.mkdir()
        for name in ("part10.mp3", "part2.mp3", "part1.mp3", ".hidden.mp3", "cover.jpg"):
            shutil.copyfile(FIX / "narration.mp3", parts / name)
        files = ab.collect_audio([parts])
        self.assertEqual([f.name for f in files], ["part1.mp3", "part2.mp3", "part10.mp3"])
        joined = ab.join_audio(files, self.td / "j")
        self.assertGreater(ab.hp.probe_duration_ms(str(joined)), 3 * 48000)
        with self.assertRaises(ab.AddBookError):
            ab.collect_audio([self.td / "book.aax"])
        # Regression: separate files (shell glob, file picker) join in natural order too.
        listed = sorted(parts / n for n in ("part10.mp3", "part2.mp3", "part1.mp3"))
        self.assertEqual([f.name for f in ab.collect_audio(listed)], ["part1.mp3", "part2.mp3", "part10.mp3"])

    def test_drop_page_uploads_join_in_natural_order(self):
        """Regression: the page prefixes uploads with the browser index
        (file-picker order part1, part10, part2); the build drops it."""
        up = self.td / "audio"
        up.mkdir()
        for i, n in enumerate(("book_part1.mp3", "book_part10.mp3", "book_part2.mp3", "a_x.mp3", "b_x.mp3")):
            shutil.copyfile(FIX / "narration.mp3", up / f"{i:04d}-{n}")
        (up / "0005-a_x.mp3").write_bytes((up / "0003-a_x.mp3").read_bytes())  # same name twice: kept apart
        files = ab.collect_audio(web._strip_upload_index(sorted(up.glob("*"))))
        names = [f.name for f in files]
        self.assertEqual(names[-3:], ["book_part1.mp3", "book_part2.mp3", "book_part10.mp3"])
        self.assertIn("b_x.mp3", names)
        self.assertIn("0003-a_x.mp3", names)
        self.assertIn("0005-a_x.mp3", names)

    def test_ensure_mock_refreshes_existing_binary(self):
        """Regression: a stale mock (built before --browse) was reused because
        ensure_mock only built a missing binary. It now always runs make."""
        calls = []
        real_run, real_fresh = ab.subprocess.run, ab._MOCK_FRESH

        def fake_run(cmd, **kw):
            calls.append(cmd)
            return ab.subprocess.CompletedProcess(cmd, 0, "", "")
        ab.subprocess.run, ab._MOCK_FRESH = fake_run, False
        try:
            if ab.MOCK.is_file():
                ab.ensure_mock()
                ab.ensure_mock()
                self.assertEqual(len(calls), 1, "make runs once per process, also when the binary exists")
                self.assertIn("make", calls[0])
                self.assertIn(str(ab.ROOT / "mock"), calls[0])
        finally:
            ab.subprocess.run, ab._MOCK_FRESH = real_run, real_fresh

    @unittest.skipUnless(HAVE_MOCK, "needs the mock reader")
    def test_preview_page1_has_no_resumed_pill(self):
        """Regression: the preview opened the chapter at its first cue; when
        that is past the chapter start (Art of Doing Science: PREFACE at 15:11)
        the one-shot 'Resumed' pill covered the last lines of page 1."""
        pkg = self.td / "late" / "the-lantern-keeper"
        shutil.copytree(ROOT / "fixture" / "dist" / "the-lantern-keeper", pkg)
        cues = pkg / "chapters" / "ch01.cues"
        rows = cues.read_text().splitlines()
        f = rows[0].split("\t")
        self.assertEqual(f[1], "0")
        rows[0] = "\t".join([f[0], "3000"] + f[2:])  # the first sentence starts after a gap
        cues.write_text("\n".join(rows) + "\n")
        shots = ab.render_preview(pkg, self.td / "prev", pages=1)
        # Page 1 is exactly what a fresh open of the book shows.
        bmp, png = self.td / "fresh.bmp", self.td / "fresh.png"
        import subprocess
        r = subprocess.run([str(ab.MOCK), "--headless", "--paused", "--fresh", "--theme", "light",
                            "--state", str(self.td / "none.pos"), "--package", str(pkg),
                            "--screenshot", str(bmp), "--browse", "0"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout[-400:])
        self.assertNotIn("Resumed pill shown", r.stdout)
        subprocess.run(["sips", "-s", "format", "png", str(bmp), "--out", str(png)], capture_output=True, check=True)
        self.assertEqual(Path(shots[0]).read_bytes(), png.read_bytes())
        # The guard itself: a saved position past the start does show the pill.
        st = self.td / "late.pos"
        st.write_text("book=the-lantern-keeper\nchapter=ch01\ntext=%s\naudio=main\nmedia_ms=3000\n" % f[0])
        r = subprocess.run([str(ab.MOCK), "--headless", "--paused", "--state", str(st), "--package", str(pkg),
                            "--screenshot", str(bmp), "--browse", "0"], capture_output=True, text=True)
        self.assertIn("Resumed pill shown", r.stdout)

    def test_preview_skips_front_matter(self):
        """Regression: a list of other books (Thinking in Systems page 1) is not prose."""
        books = ["OTHER BOOKS BY DONELLA H. MEADOWS:"] + [
            "Harvesting One Hundredfold: Key Concepts and Case Studies (%d)." % y if y % 2 else
            "The Global Citizen, Island Press, Washington DC %d" % y for y in range(1972, 1988)]
        copyright_ = ["Copyright 2008 by Sustainability Institute."] + ["All rights reserved, no part %d." % i
                                                                      for i in range(20)]
        contents = ["CONTENTS"] + ["Chapter %d" % i for i in range(30)]
        prose = ["This is a long sentence of real running prose, number %d, about systems." % i
                 for i in range(30)]
        self.assertEqual(ab._first_substantial([books, ["Title"], copyright_, contents, prose]), 4)
        for pkg in REAL:
            man = json.loads((pkg / "manifest.json").read_text())
            texts = [[l for l in (pkg / c["text"]).read_text().splitlines() if l.strip()] for c in man["chapters"]]
            pick = ab._first_substantial(texts)
            self.assertNotRegex(texts[pick][0], r"(?i)other books|copyright|contents|dedication", pkg)

    def test_epub_alone_is_not_a_silent_voice_default(self):
        """Regression: an EPUB alone made a Vocalizer edition that this
        reader's Library shows as "Can't open"."""
        if ab.reader_opens_vocalizer():
            self.skipTest("this reader opens Vocalizer editions")
        with self.assertRaisesRegex(ab.AddBookError, "Can't open"):
            ab.add_book(EPUB, work_root=self.work, ipod=self.mount, pages_check=False, preview=False)
        self.assertFalse((self.work / "the-lantern-keeper-voice").exists())

    @unittest.skipUnless(HAVE_VOICE, "needs NanoApps-platform tools/vocalizer_book.py")
    def test_voice_pages_walk_every_chapter_and_flags_glyphs(self):
        """Regressions: book-pages walked one chapter of a voice edition; a
        glyph the fonts lack (Jørgen drawn as J?RGEN) was not flagged."""
        pkg = self.work / "v" / "lk-voice"
        ab.build_voice(EPUB, pkg, "lk-voice")
        man = json.loads((pkg / "manifest.json").read_text())
        with open(pkg / man["chapters"][0]["text"], "a", encoding="utf-8") as f:
            f.write("\nJ\u00f8rgen Randers wrote it.\nThe end.\n\nThe end.\n")  # a repeat, as in real books
        shadow = ab.layout_shadow(pkg, self.td / "shadow" / "lk-voice-layout")
        sm = json.loads((shadow / "manifest.json").read_text())
        self.assertEqual([c["id"] for c in sm["chapters"]], [c["id"] for c in man["chapters"]])
        ab.hp.validate_reader_package(str(shadow))
        res = ab.check_package(pkg, None, pages_check=HAVE_MOCK)
        self.assertIn("U+00F8", res["glyphs"]["uncovered"])
        self.assertTrue(any("U+00F8" in w for w in res["warnings"]), res["warnings"])
        if HAVE_MOCK:
            rows = [l.split(",") for l in res["pages"]["tail"] if l[:1].isdigit()]
            self.assertTrue(rows and all(int(r[2]) == len(man["chapters"]) for r in rows), res["pages"])

    @unittest.skipUnless(HAVE_VOICE, "needs NanoApps-platform tools/vocalizer_book.py")
    def test_voice_edition(self):
        rep = ab.add_book(EPUB, voice=True, work_root=self.work, ipod=self.mount, do_install=True,
                          pages_check=False, preview=HAVE_MOCK)
        if not ab.reader_opens_vocalizer():
            self.assertIn("Can't open", rep["install"]["warning"])
            self.assertTrue(any("Can't open" in w for w in rep["warnings"]))
        self.assertEqual(rep["book_id"], "the-lantern-keeper-voice")
        man = json.loads((self.books() / rep["book_id"] / "manifest.json").read_text())
        self.assertEqual(man["narration"], "vocalizer")
        self.assertNotIn("audio", man)
        self.assertEqual(rep["score"]["published_sentences"], 10)
        self.assert_resident_untouched()

    def test_voice_split_fits_reader(self):
        from types import SimpleNamespace as NS
        long = [["Sentence number %d is here." % i for i in range(500)] for _ in range(4)]
        book = NS(chapters=[NS(title="Long: part/one", doc=NS(heading="", paragraphs=long))])
        chs = ab.voice_chapters(book)
        self.assertEqual([t for t, _ in chs], ["Long - part-one (1)", "Long - part-one (2)",
                                               "Long - part-one (3)", "Long - part-one (4)"])
        for _, lines in chs:
            self.assertLessEqual(sum(1 for l in lines if l), ab.VOICE_MAX_LINES)


@unittest.skipUnless(HAVE_VOICE, "needs NanoApps-platform tools/vocalizer_book.py")
class AddBookWebTest(unittest.TestCase):
    def setUp(self):
        self.td = Path(tempfile.mkdtemp())
        self.mount = fake_ipod(self.td)
        self.srv, self.url, self.token = web.serve(0, self.td / "work")
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()

    def tearDown(self):
        self.srv.shutdown()
        self.srv.server_close()
        shutil.rmtree(self.td, ignore_errors=True)

    def call(self, path, method="GET", body=None, token=True):
        req = urllib.request.Request(self.url.rstrip("/") + path, data=body, method=method)
        if token:
            req.add_header("X-Token", self.token)
        with urllib.request.urlopen(req, timeout=120) as r:
            data = r.read()
            return json.loads(data) if r.headers["Content-Type"] == "application/json" else data

    def test_drop_build_preview_copy(self):
        page = self.call("/")
        self.assertIn(self.token.encode(), page)
        with self.assertRaises(urllib.error.HTTPError) as e:
            self.call("/api/job", "POST", b"", token=False)
        self.assertEqual(e.exception.code, 403)
        job = self.call("/api/job", "POST", b"")["job"]
        self.call(f"/api/job/{job}/file?kind=epub&name=0000-the-lantern-keeper.epub", "PUT", EPUB.read_bytes())
        with self.assertRaises(urllib.error.HTTPError) as e:
            self.call(f"/api/job/{job}/file?kind=bin&name=x.epub", "PUT", b"x")
        self.assertEqual(e.exception.code, 400)
        other = self.call("/api/job", "POST", b"")["job"]
        self.call(f"/api/job/{other}/file?kind=epub&name=..%2F..%2F..%2Fx.epub", "PUT", b"x")
        self.assertEqual([p.name for p in (self.td / "work").rglob("x.epub")], ["x.epub"])
        self.assertTrue((self.td / "work" / "uploads" / other / "epub" / "x.epub").is_file())
        self.call(f"/api/job/{job}/build", "POST", json.dumps({"ipod": str(self.mount), "voice": True}).encode())
        for _ in range(600):
            st = self.call(f"/api/job/{job}")
            if st["state"] in ("done", "error"):
                break
            time.sleep(0.2)
        self.assertEqual(st["state"], "done", st)
        self.assertEqual(st["result"]["score"]["basis"], "vocalizer")
        if HAVE_MOCK:
            self.assertEqual(st["previews"], [1, 2, 3])
            self.assertEqual(self.call(f"/api/job/{job}/preview/1")[:4], b"\x89PNG")
        dry = self.call(f"/api/job/{job}/install", "POST", json.dumps({"ipod": str(self.mount)}).encode())
        self.assertTrue(dry["dry_run"])
        self.assertFalse((self.mount / "Data" / "ReadAlong").exists())
        done = self.call(f"/api/job/{job}/install", "POST",
                         json.dumps({"ipod": str(self.mount), "confirm": True}).encode())
        self.assertTrue(done["installed"])
        self.assertTrue((self.mount / "Data/ReadAlong/books/the-lantern-keeper-voice/manifest.json").is_file())
        self.assertEqual((self.mount / "Library" / "resident.hbapp").read_bytes(), b"resident")


if __name__ == "__main__":
    unittest.main()
