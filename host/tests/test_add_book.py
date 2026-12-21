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
HAVE_MOCK = ab.MOCK.is_file()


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
            for p in rep["checks"]["preview"]:
                self.assertEqual(Path(p).read_bytes()[:4], b"\x89PNG")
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

    @unittest.skipUnless(HAVE_VOICE, "needs NanoApps-platform tools/vocalizer_book.py")
    def test_voice_edition(self):
        rep = ab.add_book(EPUB, work_root=self.work, ipod=self.mount, do_install=True,
                          pages_check=False, preview=HAVE_MOCK)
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
        self.call(f"/api/job/{job}/build", "POST", json.dumps({"ipod": str(self.mount)}).encode())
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
