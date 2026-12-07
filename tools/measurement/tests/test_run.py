"""Tests für run.py: benötigte Simulator-Ports und Gültigkeit eines Durchlaufs."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from run import needed_sim_ports, validity

GOOD = {"scenario": "secure", "throttled_before": "0x0", "throttled_after": "0x0",
        "client_exit_code": 0, "tcpdump_dropped": "0"}


class RunTest(unittest.TestCase):
    def test_needed_sim_ports(self):
        self.assertEqual(needed_sim_ports(1), [])
        self.assertEqual(needed_sim_ports(5), [5020, 5021, 5022, 5023])
        self.assertEqual(len(needed_sim_ports(20)), 19)
        self.assertEqual(needed_sim_ports(20)[-1], 5038)

    def test_validity_ok(self):
        self.assertEqual(validity(GOOD), (True, []))

    def test_validity_throttled(self):
        valid, reasons = validity(dict(GOOD, throttled_after="0x50005"))
        self.assertFalse(valid)
        self.assertIn("throttled after", reasons[0])

    def test_validity_client_failed(self):
        self.assertFalse(validity(dict(GOOD, client_exit_code=1))[0])
        self.assertFalse(validity(dict(GOOD, client_exit_code=-1))[0])

    def test_validity_dropped(self):
        self.assertFalse(validity(dict(GOOD, tcpdump_dropped="3"))[0])
        self.assertFalse(validity(dict(GOOD, tcpdump_dropped="unknown"))[0])

    def test_validity_missing_pi_values(self):
        # Ein abgebrochener Start liefert keine Werte vom Pi: ungültig, nicht gültig
        self.assertFalse(validity({"scenario": "secure", "client_exit_code": 0})[0])

    def test_validity_reference(self):
        self.assertEqual(validity({"scenario": "reference"}), (True, []))

    def test_validity_aborted(self):
        # Ein Abbruch mit Ausnahme (z. B. Slave nicht erreichbar) darf nie als gültig gelten
        self.assertFalse(validity({"scenario": "reference", "error": "cannot connect"})[0])
        self.assertFalse(validity(dict(GOOD, error="KeyboardInterrupt"))[0])


if __name__ == "__main__":
    unittest.main()
