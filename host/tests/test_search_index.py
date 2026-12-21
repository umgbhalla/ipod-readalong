"""search.idx: the packer's index and the reader's C query agree with a
brute-force scan of the chapter text (docs/package-format.md, Search index)."""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "host"))

import readalong_pack as hp  # noqa: E402

FIXTURE = os.path.join(REPO, "fixture", "dist", "the-lantern-keeper")

CHAPTERS = [
    ["The lantern keeper climbs the stair.", "[Figure 1] A lantern", "",
     "Don\u2019t let the light go out, said the keeper.", "Caf\u00e9 au lait at dawn."],
    [],
    ["Keepers keep lanterns.", "A storm on the water.", "x y z"],
]


def brute(chapters, query):
    terms = [t for t in query.split() if len(t) >= 2]
    if not terms:
        return []
    out = []
    for c, lines in enumerate(chapters):
        k = 0
        for line in lines:
            if not line.strip():
                continue
            if not hp._SEARCH_MARKER_RE.match(line.strip()):
                words = hp.search_words(line)
                if all(any(w.startswith(t[:hp.SEARCH_WORD_MAX]) for w in words) for t in terms):
                    out.append((c, k))
            k += 1
    return out


class SearchIndexTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp()
        cls.tool = None
        cc = shutil.which("cc") or shutil.which("clang")
        if cc:
            exe = os.path.join(cls.tmp, "search_query")
            subprocess.run([cc, "-O1", "-I" + os.path.join(REPO, "ui"), "-o", exe,
                            os.path.join(REPO, "tools", "search_query.c"),
                            os.path.join(REPO, "ui", "ra_search_idx.c")], check=True)
            cls.tool = exe

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def lines_of(self, chapters):
        return [[ln.strip() for ln in ch if ln.strip()] for ch in chapters]

    def test_words_fold_accents_and_apostrophes(self):
        self.assertEqual(hp.search_words("Don\u2019t caf\u00e9, a B2-bomber!"), {"dont", "cafe", "b2", "bomber"})

    def test_round_trip_and_markers_not_indexed(self):
        data = hp.build_search_index(self.lines_of(CHAPTERS))
        idx = hp.parse_search_index(data)
        self.assertEqual(idx["bases"], [0, 4, 4, 7])
        self.assertIn("lantern", idx["words"])
        self.assertEqual(idx["words"]["lantern"], [0])          # the marker line (id 1) is not indexed
        self.assertEqual(idx["words"]["keepers"], [4])

    def test_dense_postings_use_a_bitmap(self):
        chapters = [["the %d" % i for i in range(40)]]
        data = hp.build_search_index(chapters)
        idx = hp.parse_search_index(data)
        self.assertEqual(idx["words"]["the"], list(range(40)))
        self.assertLess(len(data), 300)

    def test_corruption_is_rejected(self):
        data = bytearray(hp.build_search_index(self.lines_of(CHAPTERS)))
        with self.assertRaises(hp.PackError):
            hp.parse_search_index(bytes(data[:-1]))
        data[0] = ord("X")
        with self.assertRaises(hp.PackError):
            hp.parse_search_index(bytes(data))

    def run_c(self, path, query):
        out = subprocess.run([self.tool, path, query], check=True, capture_output=True, text=True).stdout.split("\n")
        total = int(out[0])
        rows = [tuple(int(v) for v in ln.split()) for ln in out[1:] if ln.strip()]
        self.assertEqual(total, len(rows))
        return rows

    def test_c_reader_matches_brute_force(self):
        if not self.tool:
            self.skipTest("no C compiler")
        path = os.path.join(self.tmp, "t.idx")
        with open(path, "wb") as f:
            f.write(hp.build_search_index(self.lines_of(CHAPTERS)))
        for q in ["lantern", "keep", "keeper lantern", "dont", "cafe", "storm water", "x", "zz", "the light", "la"]:
            self.assertEqual(self.run_c(path, q), brute(CHAPTERS, q), q)

    def test_fixture_package_index_is_valid_and_queries_match(self):
        summary = hp.validate_package(FIXTURE)
        self.assertIsNotNone(summary["search"], "fixture package carries search.idx")
        if not self.tool:
            return
        import json
        with open(os.path.join(FIXTURE, "manifest.json"), encoding="utf-8") as f:
            man = json.load(f)
        chapters = []
        for c in sorted(man["chapters"], key=lambda c: c["order"]):
            with open(os.path.join(FIXTURE, c["text"]), encoding="utf-8") as f:
                chapters.append(f.read().split("\n"))
        idx_path = os.path.join(FIXTURE, "search.idx")
        for q in ["lantern", "the", "light point", "sto", "mara", "evening sun", "qqq"]:
            self.assertEqual(self.run_c(idx_path, q), brute(chapters, q), q)

    def test_validate_warns_when_a_package_has_no_index(self):
        """Older packages (made before search) validate but say Search will
        be empty, and 'index' fixes them in place."""
        import contextlib
        import io
        import json
        pkg = os.path.join(self.tmp, "noindex")
        shutil.rmtree(pkg, ignore_errors=True)
        shutil.copytree(FIXTURE, pkg)
        os.remove(os.path.join(pkg, hp.SEARCH_INDEX_FILE))
        mpath = os.path.join(pkg, "manifest.json")
        with open(mpath, encoding="utf-8") as f:
            man = json.load(f)
        man["book"].pop("search", None)
        with open(mpath, "w", encoding="utf-8") as f:
            json.dump(man, f)

        class A:
            dir = pkg

        err = io.StringIO()
        with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(hp.cmd_validate(A()), 0)
        self.assertIn("no search index", err.getvalue())
        self.assertIn("readalong_pack.py index", err.getvalue())
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(hp.cmd_index(A()), 0)
        err = io.StringIO()
        with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(hp.cmd_validate(A()), 0)
        self.assertNotIn("no search index", err.getvalue())
        self.assertIsNotNone(hp.validate_package(pkg)["search"])

    def test_stale_index_is_rejected(self):
        tmp = os.path.join(self.tmp, "pkg")
        shutil.copytree(FIXTURE, tmp)
        import json
        with open(os.path.join(tmp, "manifest.json"), encoding="utf-8") as f:
            man = json.load(f)
        first = sorted(man["chapters"], key=lambda c: c["order"])[0]
        with open(os.path.join(tmp, "search.idx"), "wb") as f:
            f.write(hp.build_search_index([["something else entirely"]] * len(man["chapters"])))
        with self.assertRaises(hp.PackError):
            hp.validate_search_index(tmp, man)
        self.assertTrue(first["text"])


if __name__ == "__main__":
    unittest.main()
