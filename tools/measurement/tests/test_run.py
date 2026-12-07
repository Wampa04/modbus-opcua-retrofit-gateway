"""Tests für run.py: benötigte Simulator-Ports und Gültigkeit eines Durchlaufs."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from layout import RunSpec
from run import needed_sim_ports, remote_run_dir, slave_targets, validity

GOOD = {"scenario": "secure", "throttled_before": "0x0", "throttled_after": "0x0",
        "client_exit_code": 0, "tcpdump_dropped": "0", "scp_exit_code": 0, "missing_files": []}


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

    def test_validity_copy_failed(self):
        self.assertFalse(validity(dict(GOOD, scp_exit_code=1))[0])
        valid, reasons = validity(dict(GOOD, missing_files=["capture.pcap"]))
        self.assertFalse(valid)
        self.assertIn("capture.pcap", reasons[0])

    def test_validity_names_pi_start_error(self):
        valid, reasons = validity({"scenario": "secure", "pi_start_error": "exit 4: unreachable 192.168.0.100:5020"})
        self.assertFalse(valid)
        self.assertIn("unreachable 192.168.0.100:5020", reasons[0])

    def test_remote_run_dir_unique_per_attempt(self):
        spec = RunSpec("secure", 5, 1)
        first = remote_run_dir(spec, "2026-12-07T10:00:00.000+00:00")
        second = remote_run_dir(spec, "2026-12-07T10:06:00.000+00:00")
        self.assertNotEqual(first, second)
        self.assertTrue(first.startswith("/home/oberndt/measurement-runs/secure/05slaves/run1_"))

    def test_slave_targets(self):
        self.assertEqual(slave_targets(1), ["192.168.0.120:502"])
        self.assertEqual(slave_targets(5)[-1], "192.168.0.100:5023")
        self.assertEqual(len(slave_targets(20)), 20)


if __name__ == "__main__":
    unittest.main()
