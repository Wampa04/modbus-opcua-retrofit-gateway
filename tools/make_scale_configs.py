"""Erzeugt die Konfigurationen für die Messreihen (1, 5, 10 und 20 Slaves).

Aufruf: python make_scale_configs.py [--sim-host 192.168.0.100] [--base-port 5020]
                                     [--poll-interval-ms 100] [--response-timeout-ms 50]
                                     [--allow-unencrypted]

Liest gateway/config/gateway.toml (realer Slave als erster [[slave]]) und schreibt
gateway/config/scale_01.toml, scale_05.toml, scale_10.toml und scale_20.toml: jeweils
der reale Slave plus simulierte Slaves (sim_slaves.py) mit derselben Registerbelegung
und denselben Abfrageparametern. Abfragetakt und Zeitüberschreitung gelten für die
Messreihen (100 ms und 50 ms, festgelegt am 28. November 2026) und ersetzen die Werte aus
gateway.toml. Die Absicherung ([opcua.security]) wird übernommen; mit --allow-unencrypted
bekommt der Server zusätzlich den Endpunkt ohne Sicherheit für die Messung des Overheads der
Verschlüsselung (L-S4). Die erzeugten Dateien nicht von Hand ändern, sondern gateway.toml anpassen und
dieses Skript erneut ausführen. Braucht Python ab 3.11 (tomllib).
"""
import argparse
import tomllib
from pathlib import Path

SIZES = (1, 5, 10, 20)
CONFIG_DIR = Path(__file__).resolve().parent.parent / "gateway" / "config"

SECURITY_KEYS = ("certificate", "private_key", "trusted_clients", "users")
SLAVE_KEYS = ("poll_interval_ms", "response_timeout_ms", "failures_until_offline",
              "first_register", "register_count")
CHANNEL_KEYS = ("name", "unit", "offset", "type", "scale", "decimals", "no_value_marker")


def toml_value(value) -> str:
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, str):
        return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'
    return repr(value)


def slave_block(name: str, host: str, port: int, unit_id: int, template: dict) -> list[str]:
    lines = ["[[slave]]",
             f"name = {toml_value(name)}",
             f"host = {toml_value(host)}",
             f"port = {port}",
             f"unit_id = {unit_id}"]
    lines += [f"{key} = {toml_value(template[key])}" for key in SLAVE_KEYS]
    for channel in template["channel"]:
        lines += ["", "  [[slave.channel]]"]
        lines += [f"  {key} = {toml_value(channel[key])}" for key in CHANNEL_KEYS]
    return lines + [""]


def main():
    parser = argparse.ArgumentParser(description="Generate gateway configs for the scalability tests")
    parser.add_argument("--sim-host", default="192.168.0.100", help="host running sim_slaves.py")
    parser.add_argument("--base-port", type=int, default=5020, help="port of the first simulated slave")
    parser.add_argument("--poll-interval-ms", type=int, default=100, help="poll interval for the measurements")
    parser.add_argument("--response-timeout-ms", type=int, default=50, help="response timeout for the measurements")
    parser.add_argument("--allow-unencrypted", action="store_true",
                        help="add the endpoint without security (measurement of the encryption overhead)")
    args = parser.parse_args()

    with open(CONFIG_DIR / "gateway.toml", "rb") as file:
        base = tomllib.load(file)
    # Abfrageparameter der Messreihen statt des normalen Betriebs
    real = dict(base["slave"][0], poll_interval_ms=args.poll_interval_ms,
                response_timeout_ms=args.response_timeout_ms)

    for size in SIZES:
        lines = [f"# Messreihe mit {size} Slave(s): realer Slave plus {size - 1} simulierte, "
                 f"Abfragetakt {args.poll_interval_ms} ms, Zeitüberschreitung {args.response_timeout_ms} ms",
                 "# Erzeugt von tools/make_scale_configs.py aus gateway.toml, nicht von Hand ändern.",
                 "# Simulierte Slaves: python tools/sim_slaves.py --count 19 auf dem Desktop-Rechner",
                 *(["# Endpunkt ohne Sicherheit zugeschaltet (Messung des Overheads der Verschlüsselung)"]
                   if args.allow_unencrypted else []),
                 "",
                 "[opcua]",
                 f"port = {base['opcua']['port']}",
                 f"min_publishing_interval_ms = {toml_value(base['opcua']['min_publishing_interval_ms'])}",
                 f"max_queue_size = {toml_value(base['opcua']['max_queue_size'])}",
                 "",
                 "[opcua.security]",
                 *[f"{key} = {toml_value(base['opcua']['security'][key])}" for key in SECURITY_KEYS],
                 f"allow_unencrypted = {toml_value(args.allow_unencrypted)}",
                 "",
                 "[log]",
                 "values = false  # Messläufe ohne Wertezeilen",
                 ""]
        lines += slave_block(real["name"], real["host"], real["port"], real["unit_id"], real)
        for index in range(size - 1):
            lines += slave_block(f"Sim{index + 1:02d}", args.sim_host, args.base_port + index, 1, real)
        # Eigene Dateien, damit die Konfigurationen mit und ohne Sicherheit nebeneinander liegen
        suffix = "_none" if args.allow_unencrypted else ""
        path = CONFIG_DIR / f"scale_{size:02d}{suffix}.toml"
        path.write_text("\n".join(lines), encoding="utf-8")
        print(f"wrote {path}")


if __name__ == "__main__":
    main()
