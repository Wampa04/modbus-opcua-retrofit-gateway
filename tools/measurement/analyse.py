"""Auswertung der Messreihen, nur auswerten: liest measurements/, schreibt Tabellen nach measurements/results/.

Aufruf (auf dem Desktop-Rechner, braucht weder Pi noch Netz, aber tshark):
  python tools/measurement/analyse.py [--root DIR]

Festlegungen: docs/superpowers/specs/2026-12-05-messskript-design.md. Zeiten in s (Uhr des Pi),
Tabellen in ms. Gateway-Latenz: Modbus-Antwort am Pi bis zur OPC-UA-Nachricht mit dem letzten
Wert dieser Antwort (exact, nur ohne Verschlüsselung) bzw. bis zur ersten Nachricht vom Pi
danach (approx, Näherung bei Verschlüsselung).
"""
import argparse
import csv
import json
import statistics
import sys
from bisect import bisect_right
from collections import defaultdict
from datetime import datetime
from pathlib import Path

from layout import DISCARD, MEASUREMENTS, POLL_INTERVAL_S, ROUNDS, SCENARIOS, SLAVE_COUNTS, is_complete, matrix

CLASS_A_S = 0.100
CLASS_B_S = 0.010


def trim(exchanges, start: float) -> list[tuple[str, float, float]]:
    """Je Slave die Antworten ab Beginn der Aufzeichnung beim Client, ohne die ersten DISCARD, höchstens ROUNDS."""
    by_slave = defaultdict(list)
    for exchange in sorted(exchanges, key=lambda e: e[2]):
        # start ist der erste Quell-Zeitstempel beim Client, gesetzt Mikrosekunden nach der Antwort
        if exchange[2] >= start - 0.001:
            by_slave[exchange[0]].append(exchange)
    return sorted((e for rows in by_slave.values() for e in rows[DISCARD:ROUNDS]), key=lambda e: e[2])


def exact_latencies(exchanges, messages, client_rows) -> dict[tuple[str, float], float]:
    """Zuordnung über (Slave, Source Timestamp); das Gateway setzt den Zeitstempel direkt nach dem Lesen."""
    slaves_of_stamp = defaultdict(set)
    for slave, stamp in client_rows:
        slaves_of_stamp[round(stamp * 1e6)].add(slave)
    responses = defaultdict(list)
    for slave, _, t_response in exchanges:
        responses[slave].append(t_response)
    for times in responses.values():
        times.sort()
    sent = {}
    for t_message, stamps in messages:
        for stamp in stamps:
            micros = round(stamp * 1e6)
            # client.csv hat Mikrosekunden, der Mitschnitt 100 ns: ±1 µs zulassen
            slaves = set().union(*(slaves_of_stamp.get(micros + d, set()) for d in (-1, 0, 1)))
            candidates = []
            for slave in slaves:
                times = responses.get(slave, [])
                index = bisect_right(times, stamp + 1e-6) - 1
                # Nur die Antwort direkt vor dem Zeitstempel; Werte aus nicht ausgewerteten Runden fallen weg
                if index >= 0 and stamp - times[index] < POLL_INTERVAL_S / 2:
                    candidates.append((stamp - times[index], slave, times[index]))
            if candidates:
                # Teilen sich Slaves den Zeitstempel, gehört er zu der Antwort, die ihm am nächsten vorausgeht
                _, slave, t_response = min(candidates)
                key = (slave, t_response)
                sent[key] = max(sent.get(key, t_message), t_message)
    return {key: t_message - key[1] for key, t_message in sent.items()}


def approx_latencies(exchanges, out_times) -> dict[tuple[str, float], float]:
    latencies = {}
    for slave, _, t_response in exchanges:
        index = bisect_right(out_times, t_response)
        if index < len(out_times):
            latencies[(slave, t_response)] = out_times[index] - t_response
    return latencies


def mismatch_rate(exact: dict, approx: dict, tol_s: float = 1e-6) -> float:
    common = [key for key in exact if key in approx]
    if not common:
        return float("nan")
    return sum(abs(exact[k] - approx[k]) > tol_s for k in common) / len(common)


def summary(latencies_s) -> dict:
    values = sorted(latencies_s)
    if len(values) < 2:
        return {"n": len(values), "median_ms": None, "p95_ms": None, "p99_ms": None, "jitter_ms": None,
                "class_a": None, "class_b": None}
    cuts = statistics.quantiles(values, n=100, method="inclusive")
    median, p95, p99 = statistics.median(values), cuts[94], cuts[98]
    return {"n": len(values), "median_ms": median * 1e3, "p95_ms": p95 * 1e3, "p99_ms": p99 * 1e3,
            "jitter_ms": (p99 - median) * 1e3, "class_a": p99 < CLASS_A_S, "class_b": p99 < CLASS_B_S}


def resource_stats(rows, clk_tck: int) -> dict:
    """rows: (t_unix, utime_ticks, stime_ticks, rss_kb) je Sekunde aus resources.csv."""
    cpu = [((u1 + s1) - (u0 + s0)) / clk_tck / (t1 - t0) * 100
           for (t0, u0, s0, _), (t1, u1, s1, _) in zip(rows, rows[1:]) if t1 > t0]
    rss = [r[3] / 1024 for r in rows]
    return {"cpu_mean_pct": statistics.fmean(cpu) if cpu else None, "cpu_max_pct": max(cpu, default=None),
            "rss_mean_mb": statistics.fmean(rss) if rss else None, "rss_max_mb": max(rss, default=None)}


def _counter_rows(client_rows_full, slave="ModbusSlave"):
    """client_rows_full: (slave, variable, status, source_ts, value); nur der Zähler des Slaves, nach Zeit."""
    return sorted((r for r in client_rows_full if r[0] == slave and r[1] == "counter" and r[3] is not None),
                  key=lambda r: r[3])


def reliability_source(client_rows_full, exchanges) -> dict:
    rows = _counter_rows(client_rows_full)
    first_bad = next((i for i, r in enumerate(rows) if r[2] == "BadNoCommunication"), None)
    detect = recover = None
    if first_bad is not None:
        t_bad = rows[first_bad][3]
        last_good = max((r[3] for r in rows[:first_bad] if r[2] == "Good"), default=None)
        if last_good is not None:
            detect = round((t_bad - last_good) / POLL_INTERVAL_S)
        responses = sorted(e[2] for e in exchanges if e[0] == "ModbusSlave" and e[2] > t_bad)
        good_after = next((r[3] for r in rows[first_bad:] if r[2] == "Good"), None)
        if responses and good_after is not None:
            recover = round((good_after - responses[0]) / POLL_INTERVAL_S)
    # Lücke ohne Kennzeichnung: zwei aufeinanderfolgende Good-Meldungen mit mehr als einem Takt Abstand
    unmarked = sum(1 for a, b in zip(rows, rows[1:])
                   if a[2] == "Good" and b[2] == "Good" and b[3] - a[3] > 1.5 * POLL_INTERVAL_S)
    return {"detect_cycles": detect, "recover_cycles": recover, "unmarked_gaps": unmarked}


def reliability_target(client_rows_full, exchanges) -> dict:
    rows = [r for r in _counter_rows(client_rows_full) if r[2] == "Good"]
    if not rows:
        return {"polls": 0, "received": 0, "lost": None}
    start, end = rows[0][3] - POLL_INTERVAL_S / 2, rows[-1][3]
    polls = sum(1 for e in exchanges if e[0] == "ModbusSlave" and start <= e[2] <= end)
    return {"polls": polls, "received": len(rows), "lost": polls - len(rows)}


VARIABLES_PER_SLAVE = 8  # sieben Messgrößen und ConnectionState
WAIT_BIN_MS = 0.25


def read_client(path: Path) -> list[tuple]:
    """client.csv als (slave, variable, status, source_ts, value)."""
    with open(path, newline="", encoding="utf-8") as file:
        return [(r["slave"], r["variable"], r["status"],
                 datetime.fromisoformat(r["source_utc"]).timestamp() if r["source_utc"] else None, r["value"])
                for r in csv.DictReader(file)]


def read_resources(path: Path) -> list[tuple]:
    with open(path, newline="", encoding="utf-8") as file:
        return [(float(r["t_unix"]), int(r["utime_ticks"]), int(r["stime_ticks"]), int(r["rss_kb"]))
                for r in csv.DictReader(file) if r["rss_kb"]]


def write_table(path: Path, header: list[str], rows):
    def cell(value):
        return f"{value:.4f}" if isinstance(value, float) else ("" if value is None else value)

    with open(path, "w", newline="", encoding="utf-8") as file:
        writer = csv.writer(file)
        writer.writerow(header)
        writer.writerows([cell(v) for v in row] for row in rows)


def gateway_run(run_dir: Path, meta: dict) -> dict:
    """Kennzahlen eines Durchlaufs mit Gateway (secure, none, reliability-*)."""
    import extract  # braucht tshark, nur für Läufe mit Mitschnitt

    pcap = run_dir / "capture.pcap"
    client = read_client(run_dir / "client.csv")
    stamps = [r[3] for r in client if r[3] is not None]
    start, end = min(stamps), max(stamps)
    exchanges = extract.modbus_exchanges(pcap)
    trimmed = trim(exchanges, start)
    result = {"exchanges": exchanges, "client": client,
              "approx": approx_latencies(trimmed, extract.opcua_out_times(pcap)),
              "rtt": [e[2] - e[1] for e in trimmed],
              "resources": resource_stats(read_resources(run_dir / "resources.csv"), int(meta["clk_tck"])),
              "bytes_per_s": extract.bytes_out(pcap) / (meta.get("duration_override") or meta["duration_s"])}
    if meta["scenario"] == "none":
        result["exact"] = exact_latencies(trimmed, extract.opcua_messages(pcap),
                                          [(r[0], r[3]) for r in client if r[3] is not None])
    polls = sum(1 for e in exchanges if start - 0.001 <= e[2] <= end)
    result["notifications"] = (polls, polls * VARIABLES_PER_SLAVE, len(client))
    return result


def analyse(root: Path = MEASUREMENTS) -> Path:
    root = Path(root)
    results = root / "results"
    results.mkdir(exist_ok=True)
    runs = defaultdict(list)  # (scenario, slaves) -> [(run, meta, Kennzahlen)]
    for spec in matrix(SCENARIOS):
        run_dir = root / spec.rel_dir
        if not is_complete(run_dir):
            continue
        meta = json.loads((run_dir / "meta.json").read_text(encoding="utf-8"))
        if spec.scenario == "reference":
            with open(run_dir / "reference.csv", newline="", encoding="utf-8") as file:
                rtts = [float(r["rtt_ms"]) / 1e3 for r in csv.DictReader(file) if r["ok"] == "1"]
            data = {"rtt": rtts[DISCARD:ROUNDS]}
        else:
            data = gateway_run(run_dir, meta)
        runs[(spec.scenario, spec.slaves)].append((spec.run, meta, data))

    latency_rows, rtt_rows, resource_rows, overhead_rows, approximation_rows = [], [], [], [], []
    notification_rows, reliability_rows, wait_rows = [], [], []
    pooled = {}
    for (scenario, slaves), entries in sorted(runs.items(), key=lambda item: (SCENARIOS.index(item[0][0]), item[0][1])):
        rtt = summary([v for _, _, d in entries for v in d["rtt"]])
        rtt_rows.append([scenario, slaves, rtt["n"], rtt["median_ms"], rtt["p95_ms"], rtt["p99_ms"]])
        if scenario == "reference":
            continue
        for run, meta, d in entries:
            polls, expected, received = d["notifications"]
            notification_rows.append([scenario, slaves, run, polls, expected, received, expected - received])
        if scenario.startswith("reliability"):
            for run, meta, d in entries:
                if scenario == "reliability-source":
                    r = reliability_source(d["client"], d["exchanges"])
                    reliability_rows.append([scenario, run, r["detect_cycles"], r["recover_cycles"], r["unmarked_gaps"], None])
                else:
                    r = reliability_target(d["client"], d["exchanges"])
                    reliability_rows.append([scenario, run, None, None, None, r["lost"]])
            continue
        for method in ("exact", "approx") if scenario == "none" else ("approx",):
            values = [v for _, _, d in entries for v in d[method].values()]
            s = summary(values)
            per_run = [summary(list(d[method].values()))["p99_ms"] for _, _, d in sorted(entries, key=lambda e: e[0])]
            latency_rows.append([scenario, slaves, method, s["n"], s["median_ms"], s["p95_ms"], s["p99_ms"],
                                 s["jitter_ms"], s["class_a"], s["class_b"], *(per_run + [None] * 3)[:3]])
            pooled[(scenario, slaves, method)] = s
        stats = [d["resources"] for _, _, d in entries]
        cpu = statistics.fmean(x["cpu_mean_pct"] for x in stats if x["cpu_mean_pct"] is not None)
        bytes_per_s = statistics.fmean(d["bytes_per_s"] for _, _, d in entries)
        throttled = any(m.get("throttled_after") != "0x0" for _, m, _ in entries)
        resource_rows.append([scenario, slaves, cpu, max(x["cpu_max_pct"] or 0 for x in stats),
                              statistics.fmean(x["rss_mean_mb"] for x in stats), max(x["rss_max_mb"] for x in stats),
                              bytes_per_s, throttled])
        pooled[(scenario, slaves, "cpu")], pooled[(scenario, slaves, "bytes")] = cpu, bytes_per_s
        if scenario == "none":
            rates = [mismatch_rate(d["exact"], d["approx"]) for _, _, d in entries]
            approximation_rows.append([slaves, statistics.fmean(rates)])
            if slaves == 1:
                bins = defaultdict(int)
                for _, _, d in entries:
                    for v in d["exact"].values():
                        bins[int(v * 1e3 // WAIT_BIN_MS)] += 1
                wait_rows = [[b * WAIT_BIN_MS, bins[b]] for b in sorted(bins)]
    for slaves in SLAVE_COUNTS:
        secure, none = pooled.get(("secure", slaves, "approx")), pooled.get(("none", slaves, "approx"))
        if secure and none and secure["n"] > 1 and none["n"] > 1:
            overhead_rows.append([slaves, secure["median_ms"] - none["median_ms"], secure["p99_ms"] - none["p99_ms"],
                                  pooled[("secure", slaves, "cpu")] - pooled[("none", slaves, "cpu")],
                                  pooled[("secure", slaves, "bytes")] - pooled[("none", slaves, "bytes")]])
    invalid_rows = []
    for path in sorted(root.glob("*/*/run*_invalid_*")):
        meta_file = path / "meta.json"
        reasons = json.loads(meta_file.read_text(encoding="utf-8")).get("invalid_reasons", []) if meta_file.exists() else ["no meta.json"]
        invalid_rows.append([path.relative_to(root).as_posix(), "; ".join(reasons)])

    write_table(results / "latency.csv", ["scenario", "slaves", "method", "n", "median_ms", "p95_ms", "p99_ms",
                                          "jitter_ms", "class_a", "class_b", "p99_run1", "p99_run2", "p99_run3"], latency_rows)
    write_table(results / "approximation.csv", ["slaves", "mismatch_rate"], approximation_rows)
    write_table(results / "modbus_rtt.csv", ["scenario", "slaves", "n", "median_ms", "p95_ms", "p99_ms"], rtt_rows)
    write_table(results / "resources.csv", ["scenario", "slaves", "cpu_mean_pct", "cpu_max_pct", "rss_mean_mb",
                                            "rss_max_mb", "bytes_out_per_s", "throttled_any"], resource_rows)
    write_table(results / "encryption_overhead.csv", ["slaves", "delta_median_ms", "delta_p99_ms",
                                                      "delta_cpu_mean_pct", "delta_bytes_out_per_s"], overhead_rows)
    write_table(results / "wait_distribution.csv", ["bin_ms", "count"], wait_rows)
    write_table(results / "notifications.csv", ["scenario", "slaves", "run", "polls", "expected", "received",
                                                "missing"], notification_rows)
    write_table(results / "reliability.csv", ["scenario", "run", "detect_cycles", "recover_cycles",
                                              "unmarked_gaps", "lost"], reliability_rows)
    write_table(results / "invalid_runs.csv", ["path", "reasons"], invalid_rows)
    print(f"wrote tables to {results}")
    return results


def main():
    parser = argparse.ArgumentParser(description="Analyse all valid measurement runs")
    parser.add_argument("--root", type=Path, default=MEASUREMENTS)
    analyse(parser.parse_args().root)
    return 0


if __name__ == "__main__":
    sys.exit(main())
