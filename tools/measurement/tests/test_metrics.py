"""Tests für die Kennzahlen in analyse.py (synthetische Daten, keine Mitschnitte)."""
import json
from datetime import datetime, timezone
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from analyse import (analyse, approx_latencies, exact_latencies, mismatch_rate, outage_s, reliability_source,
                     resource_stats, summary, trim, value_gaps)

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
        # Mehrdeutiger Zeitstempel: nur der Slave, dessen Antwort direkt davor liegt, bekommt ihn
        self.assertAlmostEqual(latencies[("Sim01", T0 + 0.004)], 0.004, places=5)
        self.assertNotIn(("ModbusSlave", T0 + 0.002), latencies)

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

    def test_exact_ignores_stamps_without_own_response(self):
        # Werte aus Runden nach dem ausgewerteten Bereich dürfen nicht der letzten Antwort zugeschlagen werden
        exchanges = [("ModbusSlave", T0, T0 + 0.002)]
        stamp = T0 + 10.0021
        latencies = exact_latencies(exchanges, [(T0 + 10.005, [stamp])], [("ModbusSlave", stamp)])
        self.assertEqual(latencies, {})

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
        # (slave, variable, status, source_ts, value, server_ts); Ausfall nach dem Wert von T0 + 10.0
        last = T0 + 10.0
        rows = [("ModbusSlave", "counter", "Good", T0 + 9.9, 1, T0 + 9.9), ("ModbusSlave", "counter", "Good", last, 1, last),
                ("ModbusSlave", "counter", "UncertainLastUsableValue", last, 1, T0 + 10.15),
                ("ModbusSlave", "counter", "BadNoCommunication", last, None, T0 + 10.35),
                ("ModbusSlave", "counter", "Good", T0 + 25.1036, 16, T0 + 25.1037)]
        syn_acks = [T0 + 1.0, T0 + 25.1]  # erste Verbindung beim Start, zweite nach dem Ausfall
        result = reliability_source(rows, syn_acks)
        self.assertEqual((result["detect_cycles"], result["recover_cycles"]), (3, 0))
        self.assertAlmostEqual(result["detect_ms"], 350, places=3)
        self.assertAlmostEqual(result["recover_ms"], 3.6, places=3)
        self.assertAlmostEqual(result["outage_pi_s"], 15.1, places=6)

    def test_reliability_source_without_outage(self):
        rows = [("ModbusSlave", "counter", "Good", T0, 1, T0)]
        self.assertIsNone(reliability_source(rows, [])["detect_cycles"])

    def test_value_gaps(self):
        good = [("S", "counter", "Good", T0 + i * 0.1, 1, T0 + i * 0.1) for i in range(10)]
        self.assertEqual(value_gaps(good), {"marked_missing": 0, "unmarked_missing": 0, "duplicates": 0})
        # Zwei Werte fehlen ohne Kennzeichnung, ein Wert doppelt
        lost = good[:3] + good[5:] + [good[-1]]
        self.assertEqual(value_gaps(lost), {"marked_missing": 0, "unmarked_missing": 2, "duplicates": 1})
        # Dieselbe Lücke mit Uncertain dazwischen ist gekennzeichnet
        marked = good[:3] + [("S", "counter", "UncertainLastUsableValue", T0 + 0.2, 1, T0 + 0.35)] + good[5:]
        self.assertEqual(value_gaps(marked)["marked_missing"], 2)
        self.assertEqual(value_gaps(marked)["unmarked_missing"], 0)
        # ConnectionState zählt nicht
        state = [("S", "ConnectionState", "Good", T0, 1, T0), ("S", "ConnectionState", "Good", T0 + 1, 1, T0 + 1)]
        self.assertEqual(value_gaps(state)["unmarked_missing"], 0)

    def test_outage_s(self):
        meta = {"events": [{"what": "unplug", "t_unix": T0}, {"what": "plug", "t_unix": T0 + 18.5}]}
        self.assertAlmostEqual(outage_s(meta), 18.5)
        self.assertIsNone(outage_s({"events": []}))

    def test_analyse_writes_tables(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            run_dir = root / "reference" / "01slaves" / "run1"
            run_dir.mkdir(parents=True)
            rows = "\n".join(f"{T0 + i * 0.1:.6f},{1.5 + (i % 10) * 0.1:.3f},1" for i in range(3100))
            (run_dir / "reference.csv").write_text("t_unix,rtt_ms,ok\n" + rows + "\n")
            (run_dir / "meta.json").write_text(json.dumps({"scenario": "reference", "valid": True}))
            invalid = root / "secure" / "05slaves" / "run1_invalid_1"
            invalid.mkdir(parents=True)
            (invalid / "meta.json").write_text(json.dumps({"valid": False, "invalid_reasons": ["client exit code 1"]}))
            results = analyse(root)
            table = (results / "modbus_rtt.csv").read_text().splitlines()
            self.assertTrue(table[1].startswith("reference,1,real,3000,"))
            self.assertIn("client exit code 1", (results / "invalid_runs.csv").read_text())

    def test_analyse_gateway_runs(self):
        # extract wird durch synthetische Daten ersetzt: 3.200 Runden, Antwort 2 ms nach der Anfrage,
        # Nachricht 3 ms nach der Antwort
        import types
        polls = [T0 + i * 0.1 for i in range(3200)]
        fake = types.SimpleNamespace(
            modbus_exchanges=lambda pcap: [("ModbusSlave", t, t + 0.002) for t in polls],
            opcua_out_times=lambda pcap: [t + 0.005 for t in polls],
            opcua_messages=lambda pcap: [(t + 0.005, [t + 0.0021]) for t in polls],
            bytes_out=lambda pcap: 310_000)
        sys.modules["extract"] = fake
        try:
            with tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                for scenario in ("secure", "none"):
                    run_dir = root / scenario / "01slaves" / "run1"
                    run_dir.mkdir(parents=True)
                    stamps = [datetime.fromtimestamp(t + 0.0021, timezone.utc).isoformat() for t in polls]
                    (run_dir / "client.csv").write_text("recv_utc,slave,variable,status,source_utc,server_utc,value\n" + "".join(
                        f",ModbusSlave,counter,Good,{s},,1\n" for s in stamps))
                    (run_dir / "resources.csv").write_text("t_unix,utime_ticks,stime_ticks,rss_kb\n" + "".join(
                        f"{T0 + k},{10 * k},0,4096\n" for k in range(10)))
                    (run_dir / "meta.json").write_text(json.dumps(
                        {"scenario": scenario, "valid": True, "clk_tck": "100", "duration_s": 310,
                         "duration_override": None, "throttled_after": "0x0"}))
                results = analyse(root)
                latency = (results / "latency.csv").read_text().splitlines()
                self.assertEqual(latency[1].split(",")[:4], ["secure", "1", "approx", "3000"])
                self.assertAlmostEqual(float(latency[1].split(",")[6]), 3.0, places=2)
                self.assertEqual(latency[2].split(",")[:4], ["none", "1", "exact", "3000"])
                self.assertEqual((results / "approximation.csv").read_text().splitlines()[1], "1,0.0000")
                self.assertTrue((results / "encryption_overhead.csv").read_text().splitlines()[1].startswith("1,0.0000"))
        finally:
            del sys.modules["extract"]


if __name__ == "__main__":
    unittest.main()
