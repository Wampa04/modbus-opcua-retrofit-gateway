"""Auswertung der Messreihen, nur auswerten: liest measurements/, schreibt Tabellen nach measurements/results/.

Aufruf (auf dem Desktop-Rechner, braucht weder Pi noch Netz, aber tshark):
  python tools/measurement/analyse.py [--root DIR]

Festlegungen: docs/superpowers/specs/2026-12-05-messskript-design.md. Zeiten in s (Uhr des Pi),
Tabellen in ms. Gateway-Latenz: Modbus-Antwort am Pi bis zur OPC-UA-Nachricht mit dem letzten
Wert dieser Antwort (exact, nur ohne Verschlüsselung) bzw. bis zur ersten Nachricht vom Pi
danach (approx, Näherung bei Verschlüsselung).
"""
import statistics
from bisect import bisect_left, bisect_right
from collections import defaultdict

from layout import DISCARD, POLL_INTERVAL_S, ROUNDS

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
            for slave in slaves:
                times = responses.get(slave, [])
                index = bisect_right(times, stamp + 1e-6) - 1
                if index >= 0:
                    key = (slave, times[index])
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
