"""Tests für die Kennzahlen in analyse.py (synthetische Daten, keine Mitschnitte)."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from analyse import (approx_latencies, exact_latencies, mismatch_rate, reliability_source,
                     reliability_target, resource_stats, summary, trim)

T0 = 1_796_000_000.0


class MetricsTest(unittest.TestCase):
    def test_summary_classes(self):
        fast = summary([i * 1e-6 for i in range(1, 1001)])
        self.assertEqual(fast["n"], 1000)
        self.assertLess(fast["p99_ms"], 10)
        self.assertTrue(fast["class_a"] and fast["class_b"])
        slow = summary([0.001] * 980 + [0.05] * 20)
        self.assertAlmostEqual(slow["p99_ms"], 50, places=3)
        self.assertTrue(slow["class_a"])
        self.assertFalse(slow["class_b"])
        self.assertAlmostEqual(slow["jitter_ms"], slow["p99_ms"] - slow["median_ms"])

    def test_exact_uses_slave_and_timestamp(self):
        exchanges = [("ModbusSlave", T0, T0 + 0.002), ("Sim01", T0 + 0.001, T0 + 0.004)]
        stamp = T0 + 0.005  # beide Slaves haben zufällig denselben Quell-Zeitstempel
        messages = [(T0 + 0.006, [stamp]), (T0 + 0.008, [stamp])]
        client_rows = [("ModbusSlave", stamp), ("Sim01", stamp)]
        latencies = exact_latencies(exchanges, messages, client_rows)
        self.assertAlmostEqual(latencies[("ModbusSlave", T0 + 0.002)], 0.006, places=5)
        self.assertAlmostEqual(latencies[("Sim01", T0 + 0.004)], 0.004, places=5)

    def test_exact_takes_last_message(self):
        exchanges = [("ModbusSlave", T0, T0 + 0.002)]
        stamp = T0 + 0.0021
        messages = [(T0 + 0.003, [stamp] * 5), (T0 + 0.008, [stamp] * 3)]
        latencies = exact_latencies(exchanges, messages, [("ModbusSlave", stamp)])
        self.assertAlmostEqual(latencies[("ModbusSlave", T0 + 0.002)], 0.006, places=5)

    def test_exact_tolerates_microsecond_rounding(self):
        # client.csv hat Mikrosekunden, der Mitschnitt 100 ns
        exchanges = [("ModbusSlave", T0, T0 + 0.002)]
        latencies = exact_latencies(exchanges, [(T0 + 0.004, [T0 + 0.0021004])], [("ModbusSlave", T0 + 0.002100)])
        self.assertIn(("ModbusSlave", T0 + 0.002), latencies)

    def test_approx_first_after_response(self):
        latencies = approx_latencies([("ModbusSlave", T0 - 0.001, T0)], [T0 - 0.001, T0 + 0.002, T0 + 0.007])
        self.assertAlmostEqual(latencies[("ModbusSlave", T0)], 0.002, places=5)

    def test_mismatch_rate(self):
        exact = {("a", 1.0): 0.002, ("a", 2.0): 0.003, ("a", 3.0): 0.001, ("a", 4.0): 0.004}
        approx = {**exact, ("a", 4.0): 0.001}
        self.assertAlmostEqual(mismatch_rate(exact, approx), 0.25)

    def test_trim_short_run(self):
        exchanges = [("ModbusSlave", T0 + i * 0.1, T0 + i * 0.1 + 0.002) for i in range(150)]
        self.assertEqual(len(trim(exchanges, T0)), 50)
        full = [("Sim01", T0 + i * 0.1, T0 + i * 0.1 + 0.002) for i in range(3200)]
        self.assertEqual(len(trim(full, T0)), 3000)

    def test_trim_ignores_polls_before_client(self):
        exchanges = [("ModbusSlave", T0 + i * 0.1, T0 + i * 0.1 + 0.002) for i in range(300)]
        self.assertEqual(trim(exchanges, T0 + 10)[0][2], T0 + 20.002)

    def test_resource_stats(self):
        rows = [(T0 + s, 50 * s, 0, 4000 + s * 100) for s in range(5)]
        stats = resource_stats(rows, clk_tck=100)
        self.assertAlmostEqual(stats["cpu_mean_pct"], 50)
        self.assertAlmostEqual(stats["rss_max_mb"], 4400 / 1024)

    def test_reliability_source(self):
        rows = [("ModbusSlave", "counter", "Good", T0 + 9.9, 1), ("ModbusSlave", "counter", "Good", T0 + 10.0, 1),
                ("ModbusSlave", "counter", "UncertainLastUsableValue", T0 + 10.1, 1),
                ("ModbusSlave", "counter", "UncertainLastUsableValue", T0 + 10.2, 1),
                ("ModbusSlave", "counter", "BadNoCommunication", T0 + 10.3, None),
                ("ModbusSlave", "counter", "Good", T0 + 25.1, 16)]
        exchanges = [("ModbusSlave", T0 + 9.998, T0 + 10.0), ("ModbusSlave", T0 + 24.998, T0 + 25.0)]
        result = reliability_source(rows, exchanges)
        self.assertEqual(result, {"detect_cycles": 3, "recover_cycles": 1, "unmarked_gaps": 0})

    def test_reliability_source_unmarked_gap(self):
        rows = [("ModbusSlave", "counter", "Good", T0 + 10.0, 1), ("ModbusSlave", "counter", "Good", T0 + 12.0, 3)]
        self.assertEqual(reliability_source(rows, [])["unmarked_gaps"], 1)

    def test_reliability_target(self):
        exchanges = [("ModbusSlave", T0 + i * 0.1, T0 + i * 0.1 + 0.002) for i in range(100)]
        rows = [("ModbusSlave", "counter", "Good", t + 0.0001, 1) for _, _, t in exchanges[:90]]
        self.assertEqual(reliability_target(rows, exchanges), {"polls": 90, "received": 90, "lost": 0})
        rows = rows[:40] + rows[50:]
        self.assertEqual(reliability_target(rows, exchanges)["lost"], 10)


if __name__ == "__main__":
    unittest.main()
