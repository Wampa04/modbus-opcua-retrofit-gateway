"""Tests für layout.py: Matrix der Durchläufe, Konfigurationsnamen und Ordnerstruktur."""
import json
import sys
import tempfile
import unittest
from pathlib import Path, PurePosixPath

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from layout import SCENARIOS, RunSpec, is_complete, matrix


class LayoutTest(unittest.TestCase):
    def test_matrix_counts(self):
        self.assertEqual(len(matrix(SCENARIOS)), 3 + 12 + 12 + 3 + 3)

    def test_config_names(self):
        self.assertEqual(RunSpec("none", 5, 1).config_name, "scale_05_none.toml")
        self.assertEqual(RunSpec("secure", 20, 3).config_name, "scale_20.toml")
        self.assertEqual(RunSpec("reliability-target", 1, 1).config_name, "scale_01.toml")
        self.assertEqual(RunSpec("reference", 1, 1).config_name, "")

    def test_policy_and_duration(self):
        self.assertEqual(RunSpec("none", 1, 1).policy, "none")
        self.assertEqual(RunSpec("none", 1, 1).duration_s, 310)
        self.assertEqual(RunSpec("reliability-source", 1, 1).policy, "rsapss")
        self.assertEqual(RunSpec("reliability-source", 1, 1).duration_s, 180)

    def test_rel_dir(self):
        self.assertEqual(RunSpec("secure", 5, 2).rel_dir, PurePosixPath("secure/05slaves/run2"))

    def test_incomplete_without_meta(self):
        with tempfile.TemporaryDirectory() as tmp:
            run_dir = Path(tmp)
            self.assertFalse(is_complete(run_dir))
            (run_dir / "meta.json").write_text(json.dumps({"valid": False}))
            self.assertFalse(is_complete(run_dir))
            (run_dir / "meta.json").write_text(json.dumps({"valid": True}))
            self.assertTrue(is_complete(run_dir))


if __name__ == "__main__":
    unittest.main()
