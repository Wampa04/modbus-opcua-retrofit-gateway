"""Tests für series.py: Fortsetzen nach Abbruch, ohne Daten zu verlieren."""
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from layout import RunSpec
from series import pending

SPEC = RunSpec("secure", 5, 1)


class SeriesTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.run_dir = self.root / SPEC.rel_dir

    def tearDown(self):
        self.tmp.cleanup()

    def test_pending_skips_complete(self):
        self.run_dir.mkdir(parents=True)
        (self.run_dir / "meta.json").write_text(json.dumps({"valid": True}))
        self.assertEqual(pending([SPEC], self.root), [])

    def test_pending_keeps_missing(self):
        self.assertEqual(pending([SPEC], self.root), [SPEC])

    def test_pending_moves_stale_dir(self):
        self.run_dir.mkdir(parents=True)
        (self.run_dir / "capture.pcap").write_text("x")
        self.assertEqual(pending([SPEC], self.root), [SPEC])
        moved = self.run_dir.with_name("run1_invalid_1")
        self.assertTrue((moved / "capture.pcap").exists())
        self.assertFalse(self.run_dir.exists())
        # Ein zweiter halber Lauf bekommt die nächste freie Nummer
        self.run_dir.mkdir()
        pending([SPEC], self.root)
        self.assertTrue(self.run_dir.with_name("run1_invalid_2").exists())


if __name__ == "__main__":
    unittest.main()
