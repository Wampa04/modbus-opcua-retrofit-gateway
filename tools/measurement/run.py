"""Ein Messdurchlauf: startet die Pi-Seite, lässt den Messclient laufen und holt die Dateien.

Aufruf (auf dem Desktop-Rechner, im Repository):
  python tools/measurement/run.py <scenario> <slaves> <run> [--root DIR] [--duration S]

Szenarien und Ablauf: docs/superpowers/specs/2026-12-05-messskript-design.md. Der Durchlauf
landet in <root>/<scenario>/<NN>slaves/run<k>/; ein vorhandener Ordner bricht ab. Bei reference
liest der Desktop-Rechner den realen Slave direkt, ohne Pi und ohne Gateway. Exit 0 nur bei
gültigem Durchlauf.
"""
import argparse
import json
import socket
import subprocess
import sys
import threading
import time
from datetime import datetime, timezone
from pathlib import Path

from layout import (MEASUREMENTS, OPCUA_URL, PI_HOST, PI_REPO, PI_RUNS, POLL_INTERVAL_S, REPO,
                    ROUNDS, SCENARIOS, SIM_BASE_PORT, SIM_HOST, SLAVE_HOST, RunSpec)

PI_RUN = Path(__file__).resolve().parent / "pi_run.sh"
MEASURE_CLIENT = REPO / "tools" / "measure_client.py"
OUTAGE_START_S = 60
MAX_OUTAGE_S = 55  # Puffer von 60 s aus L-Z5 mit etwas Spielraum; längere Ausfälle zählen nicht
OUTAGE_S = {"reliability-source": 15, "reliability-target": 30}
OUTAGE_CABLE = {"reliability-source": "the Modbus slave (192.168.0.120)",
                "reliability-target": "the desktop computer (192.168.0.100)"}


REQUIRED_FILES = ("capture.pcap", "client.csv", "resources.csv", "gateway.log")


def needed_sim_ports(slaves: int) -> list[int]:
    return list(range(SIM_BASE_PORT, SIM_BASE_PORT + slaves - 1))


def slave_targets(slaves: int) -> list[str]:
    """host:port aller Slaves der Konfiguration, für die Prüfung vom Pi aus."""
    return [f"{SLAVE_HOST}:502"] + [f"{SIM_HOST}:{port}" for port in needed_sim_ports(slaves)]


def remote_run_dir(spec: RunSpec, start_utc: str) -> str:
    """Eigener Ordner je Versuch auf dem Pi, damit Wiederholungen nicht am alten Ordner scheitern."""
    stamp = "".join(c for c in start_utc[:19] if c.isdigit())
    return f"{PI_RUNS}/{spec.rel_dir}_{stamp}"


def last_recv_unix(csv: Path):
    """Empfangszeit des letzten Werts im Client-Log (None, wenn keine Daten)."""
    try:
        lines = csv.read_text().splitlines()
        return datetime.fromisoformat(lines[-1].split(",", 1)[0]).timestamp() if len(lines) > 1 else None
    except (OSError, ValueError):
        return None


def validity(meta: dict) -> tuple[bool, list[str]]:
    reasons = [f"aborted: {meta['error']}"] if "error" in meta else []
    if meta["scenario"] == "reference":
        return not reasons, reasons
    if "pi_start_error" in meta:
        reasons.append(f"pi start: {meta['pi_start_error']}")
    if meta.get("scp_exit_code") != 0:
        reasons.append(f"scp exit code {meta.get('scp_exit_code', 'missing')}")
    if meta.get("missing_files", ["unknown"]):
        reasons.append(f"missing files: {', '.join(meta.get('missing_files', ['unknown']))}")
    for key in ("throttled_before", "throttled_after"):
        if meta.get(key) != "0x0":
            reasons.append(f"{key.replace('_', ' ')}: {meta.get(key, 'missing')}")
    if meta.get("client_exit_code") != 0:
        reasons.append(f"client exit code {meta.get('client_exit_code', 'missing')}")
    if meta["scenario"] in OUTAGE_S:
        # Ein Ausfalllauf zählt nur, wenn nach dem Stecken wieder Werte beim Client ankommen
        events = {e["what"]: e["t_unix"] for e in meta.get("events", [])}
        last = meta.get("last_client_recv_unix")
        if "unplug" not in events or "plug" not in events:
            reasons.append("outage not carried out (unplug/plug event missing)")
        elif events["plug"] - events["unplug"] > MAX_OUTAGE_S:
            reasons.append(f"outage {events['plug'] - events['unplug']:.0f} s, longer than {MAX_OUTAGE_S} s (L-Z5 buffer)")
        elif last is None or last < events["plug"] + 5:
            reasons.append("client received no data after the cable was plugged back in")
    if meta.get("tcpdump_dropped") != "0":
        reasons.append(f"tcpdump dropped {meta.get('tcpdump_dropped', 'missing')} packets")
    return not reasons, reasons


def utc_now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds")


def key_values(text: str) -> dict:
    return dict(line.split("=", 1) for line in text.splitlines() if "=" in line)


def pi_run(*args: str) -> subprocess.CompletedProcess:
    # Das Skript geht über stdin an den Pi, damit dort keine Kopie gepflegt werden muss
    with open(PI_RUN, "rb") as script:
        return subprocess.run(["ssh", PI_HOST, "bash", "-s", "--", *args], stdin=script,
                              capture_output=True, text=True, timeout=60)


def port_open(host: str, port: int, timeout: float = 1.0) -> bool:
    try:
        with socket.create_connection((host, port), timeout=timeout):
            return True
    except OSError:
        return False


def wait_for_port(host: str, port: int, seconds: float) -> bool:
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if port_open(host, port):
            return True
        time.sleep(0.5)
    return False


def check_clean_worktree():
    status = subprocess.run(["git", "status", "--porcelain", "--", "gateway", "tools"], cwd=REPO,
                            capture_output=True, text=True, check=True).stdout
    if status.strip():
        raise SystemExit(f"uncommitted changes under gateway/ or tools/, commit first:\n{status}")


def outage_prompts(scenario: str, events: list):
    """Fordert nach OUTAGE_START_S zum Ziehen und nach OUTAGE_S zum Stecken auf (Uhr des Desktop-Rechners)."""
    time.sleep(OUTAGE_START_S)
    input(f"\a\n>>> UNPLUG the cable of {OUTAGE_CABLE[scenario]} now, then press Enter ")
    events.append({"what": "unplug", "t_unix": time.time()})
    time.sleep(OUTAGE_S[scenario])
    input(f"\a>>> PLUG the cable of {OUTAGE_CABLE[scenario]} back in now, then press Enter ")
    events.append({"what": "plug", "t_unix": time.time()})


def gateway_run(spec: RunSpec, run_dir: Path, duration: float, meta: dict):
    remote_dir = meta["pi_dir"] = remote_run_dir(spec, meta["start_utc"])
    start = pi_run("start", f"{PI_REPO}/gateway/config/{spec.config_name}", remote_dir, *slave_targets(spec.slaves))
    meta.update(key_values(start.stdout))
    if start.returncode != 0:
        meta["pi_start_error"] = f"exit {start.returncode}: {start.stderr.strip()}"
        return
    try:
        if not wait_for_port(PI_HOST.split("@")[1], 4840, 15):
            meta["client_exit_code"] = -1
            meta["pi_start_error"] = "OPC UA port 4840 did not open within 15 s"
            return
        client = subprocess.Popen([sys.executable, str(MEASURE_CLIENT), "--out", str(run_dir / "client.csv"),
                                   "--policy", spec.policy, "--duration", str(duration), "--url", OPCUA_URL])
        if spec.scenario in OUTAGE_S:
            prompts = threading.Thread(target=outage_prompts, args=(spec.scenario, meta["events"]), daemon=True)
            prompts.start()
        meta["client_exit_code"] = client.wait()
    finally:
        stop = pi_run("stop", remote_dir)
        values = key_values(stop.stdout)
        meta.update(throttled_after=values.get("throttled_after"), temp_after=values.get("temp_after"),
                    tcpdump_dropped=values.get("dropped"))
        copy = subprocess.run(["scp", "-q", "-r", f"{PI_HOST}:{remote_dir}/*", str(run_dir)], check=False)
        meta["scp_exit_code"] = copy.returncode
        meta["missing_files"] = [name for name in REQUIRED_FILES if not (run_dir / name).exists()]
        meta["last_client_recv_unix"] = last_recv_unix(run_dir / "client.csv")


def reference_run(run_dir: Path):
    """Liest den realen Slave direkt vom Desktop-Rechner: ROUNDS Abfragen im Abfragetakt."""
    from pymodbus.client import ModbusTcpClient

    client = ModbusTcpClient(SLAVE_HOST, port=502, timeout=1)
    if not client.connect():
        raise SystemExit(f"cannot connect to {SLAVE_HOST}:502")
    rows = []
    next_poll = time.perf_counter()
    try:
        for _ in range(ROUNDS):
            next_poll += POLL_INTERVAL_S
            sent = time.time()
            t0 = time.perf_counter_ns()
            try:
                ok = not client.read_input_registers(0, count=8).isError()
            except Exception:  # Zeitüberschreitung oder Verbindungsfehler zählt als Fehlversuch
                ok = False
            rows.append(f"{sent:.6f},{(time.perf_counter_ns() - t0) / 1e6:.3f},{int(ok)}")
            time.sleep(max(0.0, next_poll - time.perf_counter()))
    finally:
        client.close()
    (run_dir / "reference.csv").write_text("t_unix,rtt_ms,ok\n" + "\n".join(rows) + "\n", encoding="utf-8")


def run_once(spec: RunSpec, root: Path = MEASUREMENTS, duration: float | None = None) -> Path:
    run_dir = Path(root) / spec.rel_dir
    if run_dir.exists():
        raise SystemExit(f"{run_dir} already exists")
    check_clean_worktree()
    missing = [p for p in needed_sim_ports(spec.slaves) if not port_open(SIM_HOST, p)]
    if missing:
        raise SystemExit(f"simulated slaves not reachable on ports {missing}; start tools/sim_slaves.py --count 19")
    run_dir.mkdir(parents=True)
    commit = subprocess.run(["git", "rev-parse", "HEAD"], cwd=REPO, capture_output=True, text=True).stdout.strip()
    meta = {"scenario": spec.scenario, "slaves": spec.slaves, "run": spec.run, "config": spec.config_name,
            "policy": spec.policy, "duration_s": spec.duration_s, "duration_override": duration,
            "start_utc": utc_now(), "git_commit": commit, "events": []}
    try:
        if spec.scenario == "reference":
            reference_run(run_dir)
        else:
            gateway_run(spec, run_dir, duration or spec.duration_s, meta)
    except BaseException as error:
        meta["error"] = repr(error)
        raise
    finally:
        meta["end_utc"] = utc_now()
        meta["valid"], meta["invalid_reasons"] = validity(meta)
        (run_dir / "meta.json").write_text(json.dumps(meta, indent=2), encoding="utf-8")
    print(f"{run_dir}: {'valid' if meta['valid'] else 'INVALID ' + '; '.join(meta['invalid_reasons'])}")
    return run_dir


def main():
    parser = argparse.ArgumentParser(description="Run one measurement")
    parser.add_argument("scenario", choices=SCENARIOS)
    parser.add_argument("slaves", type=int)
    parser.add_argument("run", type=int)
    parser.add_argument("--root", type=Path, default=MEASUREMENTS)
    parser.add_argument("--duration", type=float, help="override the client duration (trial runs only)")
    args = parser.parse_args()
    run_dir = run_once(RunSpec(args.scenario, args.slaves, args.run), args.root, args.duration)
    meta = json.loads((run_dir / "meta.json").read_text(encoding="utf-8"))
    return 0 if meta["valid"] else 1


if __name__ == "__main__":
    sys.exit(main())
