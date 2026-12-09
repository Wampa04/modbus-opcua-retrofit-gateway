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
import math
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


RELIABILITY_KEYS = ("outage_pi_s", "detect_ms", "detect_cycles", "recover_ms", "recover_cycles")


def reliability_source(client_rows_full, syn_acks) -> dict:
    """Erkennung und Wiederherstellung beim Ausfall des realen Slaves, alles nach der Uhr des Pi.

    Erkennung: Quell-Zeitstempel des letzten guten Werts bis Server-Zeitstempel von BadNoCommunication
    (die Meldungen bei Ausfall tragen den Quell-Zeitstempel des letzten guten Werts). Wiederherstellung:
    erster vom Slave angenommener Verbindungsaufbau nach dem Ausfall (SYN/ACK im Mitschnitt) bis zum
    Quell-Zeitstempel des ersten guten Werts. Zyklen sind abgerundet, also vollständig vergangene Abfragetakte.
    Ausfalldauer: letzter guter Wert bis zum ersten angenommenen Verbindungsaufbau; maßgeblich statt der
    Enter-Drücke, die bei reliability-source run2 nicht zum Ausfall passen.
    """
    # Nach Server-Zeitstempel sortiert, weil Uncertain und Bad den Quell-Zeitstempel des letzten Werts behalten
    rows = sorted((r for r in client_rows_full if r[0] == "ModbusSlave" and r[1] == "counter" and r[3] is not None),
                  key=lambda r: r[5] if r[5] is not None else r[3])
    result = dict.fromkeys(RELIABILITY_KEYS)
    first_bad = next((i for i, r in enumerate(rows) if r[2] == "BadNoCommunication"), None)
    if first_bad is None or rows[first_bad][5] is None:
        return result
    t_bad = rows[first_bad][5]
    last_good = max((r[3] for r in rows[:first_bad] if r[2] == "Good"), default=None)
    if last_good is not None:
        result["detect_ms"] = (t_bad - last_good) * 1e3
        result["detect_cycles"] = math.floor((t_bad - last_good) / POLL_INTERVAL_S)
    t_back = next((t for t in sorted(syn_acks) if t > t_bad), None)
    good_after = next((r[3] for r in rows[first_bad:] if r[2] == "Good"), None)
    if t_back is not None and last_good is not None:
        result["outage_pi_s"] = t_back - last_good
    if t_back is not None and good_after is not None:
        result["recover_ms"] = (good_after - t_back) * 1e3
        result["recover_cycles"] = math.floor((good_after - t_back) / POLL_INTERVAL_S)
    return result


def value_gaps(client_rows_full) -> dict:
    """Fehlende Werte je Messgröße aus den Quell-Zeitstempeln der Good-Meldungen.

    Liegen zwei aufeinanderfolgende Good-Werte mehr als 1,5 Takte auseinander, fehlen dazwischen Werte;
    steht dazwischen eine Meldung mit anderem Status, ist die Lücke gekennzeichnet (L-Z5), sonst ist der
    Wert verloren. ConnectionState zählt nicht mit, weil es auch während eines Ausfalls Good bleibt.
    """
    series = defaultdict(list)
    for slave, variable, status, source, _, server in client_rows_full:
        if variable != "ConnectionState" and source is not None:
            series[(slave, variable)].append((server if server is not None else source, source, status))
    marked = unmarked = duplicates = 0
    for rows in series.values():
        last, flagged = None, False
        for _, source, status in sorted(rows):
            if status != "Good":
                flagged = True
                continue
            if last is not None and source - last < 1e-6:
                duplicates += 1
                continue
            if last is not None and source - last > 1.5 * POLL_INTERVAL_S:
                missing = round((source - last) / POLL_INTERVAL_S) - 1
                if flagged:
                    marked += missing
                else:
                    unmarked += missing
            last, flagged = source, False
    return {"marked_missing": marked, "unmarked_missing": unmarked, "duplicates": duplicates}


def outage_s(meta: dict) -> float | None:
    """Dauer zwischen den Enter-Drücken für Ziehen und Stecken (Uhr des Desktop-Rechners, auf Sekunden genau)."""
    events = {e["what"]: e["t_unix"] for e in meta.get("events", [])}
    return events["plug"] - events["unplug"] if "plug" in events and "unplug" in events else None


WAIT_BIN_MS = 0.25


def read_client(path: Path) -> list[tuple]:
    """client.csv als (slave, variable, status, source_ts, value, server_ts); beide Zeitstempel nach der Uhr des Pi."""
    def stamp(text):
        return datetime.fromisoformat(text).timestamp() if text else None

    with open(path, newline="", encoding="utf-8") as file:
        return [(r["slave"], r["variable"], r["status"], stamp(r["source_utc"]), r["value"], stamp(r["server_utc"]))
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
    start = min(r[3] for r in client if r[3] is not None)
    exchanges = extract.modbus_exchanges(pcap)
    trimmed = trim(exchanges, start)
    result = {"client": client,
              "approx": approx_latencies(trimmed, extract.opcua_out_times(pcap)),
              "rtt": [(e[0], e[2] - e[1]) for e in trimmed],
              "resources": resource_stats(read_resources(run_dir / "resources.csv"), int(meta["clk_tck"])),
              "bytes_per_s": extract.bytes_out(pcap) / (meta.get("duration_override") or meta["duration_s"])}
    if meta["scenario"] == "none":
        result["exact"] = exact_latencies(trimmed, extract.opcua_messages(pcap),
                                          [(r[0], r[3]) for r in client if r[3] is not None])
    if meta["scenario"] == "reliability-source":
        result["syn_acks"] = extract.modbus_syn_acks(pcap)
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
            data = {"rtt": [("ModbusSlave", v) for v in rtts[DISCARD:ROUNDS]]}
        else:
            data = gateway_run(run_dir, meta)
        runs[(spec.scenario, spec.slaves)].append((spec.run, meta, data))

    latency_rows, rtt_rows, resource_rows, overhead_rows, approximation_rows = [], [], [], [], []
    notification_rows, reliability_rows, wait_rows = [], [], []
    pooled = {}
    for (scenario, slaves), entries in sorted(runs.items(), key=lambda item: (SCENARIOS.index(item[0][0]), item[0][1])):
        # Getrennt, weil die simulierten Slaves auf dem Desktop-Rechner viel schneller antworten als der reale
        for group in ("real", "simulated"):
            rtt = summary([v for _, _, d in entries for slave, v in d["rtt"] if (slave == "ModbusSlave") == (group == "real")])
            if rtt["n"]:
                rtt_rows.append([scenario, slaves, group, rtt["n"], rtt["median_ms"], rtt["p95_ms"], rtt["p99_ms"]])
        if scenario == "reference":
            continue
        for run, meta, d in sorted(entries, key=lambda e: e[0]):
            gaps = value_gaps(d["client"])
            notification_rows.append([scenario, slaves, run, len(d["client"]), gaps["marked_missing"],
                                      gaps["unmarked_missing"], gaps["duplicates"]])
            if scenario.startswith("reliability"):
                r = (reliability_source(d["client"], d["syn_acks"]) if scenario == "reliability-source"
                     else dict.fromkeys(RELIABILITY_KEYS))
                reliability_rows.append([scenario, run, outage_s(meta), *(r[k] for k in RELIABILITY_KEYS),
                                         gaps["marked_missing"], gaps["unmarked_missing"]])
        if scenario.startswith("reliability"):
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
    # Festlegung vom 9. Dezember 2026: secure bei 10 und 20 Slaves um die Abweichung der Näherung bei none
    # korrigiert (exakt minus Näherung je Kennzahl); setzt voraus, dass die Verschlüsselung sie nicht verändert
    for slaves in (10, 20):
        parts = [pooled.get(k) for k in (("secure", slaves, "approx"), ("none", slaves, "exact"), ("none", slaves, "approx"))]
        if all(p and p["n"] > 1 for p in parts):
            secure, exact, approx = parts
            q = {k: secure[k] + exact[k] - approx[k] for k in ("median_ms", "p95_ms", "p99_ms")}
            latency_rows.append(["secure", slaves, "corrected", secure["n"], q["median_ms"], q["p95_ms"], q["p99_ms"],
                                 q["p99_ms"] - q["median_ms"], q["p99_ms"] < CLASS_A_S * 1e3,
                                 q["p99_ms"] < CLASS_B_S * 1e3, None, None, None])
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
    write_table(results / "modbus_rtt.csv", ["scenario", "slaves", "slave_group", "n", "median_ms", "p95_ms", "p99_ms"],
                rtt_rows)
    write_table(results / "resources.csv", ["scenario", "slaves", "cpu_mean_pct", "cpu_max_pct", "rss_mean_mb",
                                            "rss_max_mb", "bytes_out_per_s", "throttled_any"], resource_rows)
    write_table(results / "encryption_overhead.csv", ["slaves", "delta_median_ms", "delta_p99_ms",
                                                      "delta_cpu_mean_pct", "delta_bytes_out_per_s"], overhead_rows)
    write_table(results / "wait_distribution.csv", ["bin_ms", "count"], wait_rows)
    write_table(results / "notifications.csv", ["scenario", "slaves", "run", "received", "marked_missing",
                                                "unmarked_missing", "duplicates"], notification_rows)
    write_table(results / "reliability.csv", ["scenario", "run", "outage_s", *RELIABILITY_KEYS,
                                              "marked_missing", "unmarked_missing"], reliability_rows)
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
