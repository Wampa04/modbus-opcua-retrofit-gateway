"""Liest Modbus- und OPC-UA-Ereignisse mit tshark aus einem Mitschnitt am Pi (Uhr des Pi).

Alle Zeiten sind Unix-Sekunden. tshark läuft mit TZ=UTC0, damit absolute Zeitstempel aus dem
OPC-UA-Inhalt (Source Timestamp) in UTC ausgegeben werden. Feldnamen geprüft mit
`tshark -G fields`; die simulierten Slaves (5020 bis 5038) und OPC UA (4840) werden per
Decode-As zugeordnet.
"""
import os
import re
import shutil
import subprocess
from datetime import datetime, timezone
from pathlib import Path

from layout import SIM_BASE_PORT

TSHARK = shutil.which("tshark") or r"C:\Program Files\Wireshark\tshark.exe"
SLAVE_PORTS = {502, *range(SIM_BASE_PORT, SIM_BASE_PORT + 19)}
DECODE_AS = ["-d", f"tcp.port=={SIM_BASE_PORT}-{SIM_BASE_PORT + 18},mbtcp", "-d", "tcp.port==4840,opcua"]
MONTHS = {m: i for i, m in enumerate(("Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                      "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"), start=1)}
TIME_PATTERNS = (
    re.compile(r"(?P<mon>[A-Z][a-z]{2})\s+(?P<d>\d+), (?P<y>\d{4}) (?P<H>\d\d):(?P<M>\d\d):(?P<S>\d\d)(?:\.(?P<f>\d+))?"),
    re.compile(r"(?P<y>\d{4})-(?P<mo>\d\d)-(?P<d>\d\d)T(?P<H>\d\d):(?P<M>\d\d):(?P<S>\d\d)(?:\.(?P<f>\d+))?"),
)


def slave_of_port(port: int) -> str:
    return "ModbusSlave" if port == 502 else f"Sim{port - SIM_BASE_PORT + 1:02d}"


def parse_time(text: str) -> float:
    """Absoluter Zeitstempel aus tshark (UTC, je nach Version US-Format oder ISO 8601) als Unix-Sekunden."""
    for pattern in TIME_PATTERNS:
        match = pattern.search(text)
        if match:
            g = match.groupdict()
            month = MONTHS[g["mon"]] if g.get("mon") else int(g["mo"])
            whole = datetime(int(g["y"]), month, int(g["d"]), int(g["H"]), int(g["M"]), int(g["S"]),
                             tzinfo=timezone.utc).timestamp()
            fraction = g["f"] or "0"
            return whole + int(fraction) / 10 ** len(fraction)
    raise ValueError(f"unknown time format: {text!r}")


def tshark(pcap: Path, display_filter: str, *fields: str) -> list[list[str]]:
    command = [TSHARK, "-r", str(pcap), *DECODE_AS, "-Y", display_filter, "-T", "fields",
               "-E", "separator=/t", "-E", "aggregator=|", *[arg for f in fields for arg in ("-e", f)]]
    output = subprocess.run(command, capture_output=True, text=True, check=True,
                            env=dict(os.environ, TZ="UTC0")).stdout
    return [line.split("\t") for line in output.splitlines() if line.strip()]


def pair_modbus(rows) -> list[tuple[str, float, float]]:
    """Paart Anfragen und Antworten über (Slave-Port, Client-Port, Transaction ID)."""
    open_requests, exchanges = {}, []
    for t, src, dst, trans_id in rows:
        if dst in SLAVE_PORTS:
            open_requests[(dst, src, trans_id)] = t
        elif src in SLAVE_PORTS and (request := open_requests.pop((src, dst, trans_id), None)) is not None:
            exchanges.append((slave_of_port(src), request, t))
    return exchanges


def parse_opcua_messages(rows) -> list[tuple[float, list[float]]]:
    return [(t, [parse_time(s) for s in stamps.split("|")]) for t, stamps in rows if stamps]


def modbus_exchanges(pcap: Path) -> list[tuple[str, float, float]]:
    rows = tshark(pcap, "mbtcp", "frame.time_epoch", "tcp.srcport", "tcp.dstport", "mbtcp.trans_id")
    return pair_modbus((float(t), int(s), int(d), int(i.split("|")[0])) for t, s, d, i in rows)


def opcua_out_times(pcap: Path) -> list[float]:
    return sorted(float(r[0]) for r in tshark(pcap, "tcp.srcport==4840 && tcp.len>0", "frame.time_epoch"))


def opcua_messages(pcap: Path) -> list[tuple[float, list[float]]]:
    rows = tshark(pcap, "tcp.srcport==4840 && opcua.datavalue.SourceTimestamp", "frame.time_epoch", "opcua.datavalue.SourceTimestamp")
    return parse_opcua_messages((float(t), stamps) for t, stamps in rows)


def modbus_syn_acks(pcap: Path) -> list[float]:
    """Zeitpunkte, zu denen der reale Slave einen Verbindungsaufbau annimmt (SYN/ACK von Port 502)."""
    rows = tshark(pcap, "tcp.srcport==502 && tcp.flags.syn==1 && tcp.flags.ack==1", "frame.time_epoch")
    return sorted(float(r[0]) for r in rows)


def bytes_out(pcap: Path) -> int:
    return sum(int(r[0]) for r in tshark(pcap, "tcp.srcport==4840", "frame.len"))
