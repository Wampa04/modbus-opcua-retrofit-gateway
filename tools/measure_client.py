"""Messclient für die Messreihen: abonniert alle Variablen des Gateways und protokolliert jede Meldung.

Aufruf (auf dem Desktop-Rechner):
  python measure_client.py --out messung.csv [--policy rsapss|none] [--duration 310]
                           [--url opc.tcp://192.168.0.110:4840] [--client-dir ~/gateway-client]

Der Client meldet sich als Benutzer "reader" an (Passwort aus <client-dir>/password.txt, sonst
Abfrage), wahlweise über Aes256_Sha256_RsaPss mit SignAndEncrypt oder über den Endpunkt ohne
Sicherheit (nur wenn das Gateway mit allow_unencrypted = true läuft, für L-S4). Zertifikat und
Schlüssel legt make_client_cert.py an.

Abonniert werden je Slave alle Messgrößen und ConnectionState mit Sendeintervall 5 ms,
Abtastintervall 0 und Trigger StatusValueTimestamp, sodass jede Abfrage des Gateways genau eine
Meldung je Variable auslöst (festgelegt am 28. und 29. November 2026). Die Gateway-Latenz selbst
kommt aus dem Mitschnitt am Pi; die CSV-Datei dient dazu, Meldungen zu zählen, Lücken zu finden
und die Mitschnitte zuzuordnen. Die Empfangszeit stammt von der Uhr des Desktop-Rechners.

Spalten der CSV-Datei: recv_utc, slave, variable, status, source_utc, server_utc, value
"""
import argparse
import asyncio
import csv
import getpass
import logging
import sys
from collections import defaultdict
from datetime import datetime, timezone
from pathlib import Path

from asyncua import Client, ua
from asyncua.crypto.security_policies import SecurityPolicyAes256Sha256RsaPss

# Muss mit APPLICATION_URI in make_client_cert.py übereinstimmen
APPLICATION_URI = "urn:ba-retrofit-gateway:measure-client"
NAMESPACE_URI = "urn:ba-retrofit-gateway"
USER = "reader"
PUBLISHING_INTERVAL_MS = 5

# Beim Kabeltest meldet asyncua jede Sekunde einen Traceback und verdeckt die Aufforderung zum Stecken.
logging.getLogger("asyncua.client.ua_session.UaSession").addFilter(
    lambda record: "Publish iteration crashed" not in record.getMessage())


def iso(ts):
    if ts is None:
        return ""
    if ts.tzinfo is None:
        ts = ts.replace(tzinfo=timezone.utc)
    return ts.isoformat(timespec="microseconds")


class Recorder:
    """Sammelt die Meldungen im Speicher; geschrieben wird erst nach der Messung."""

    def __init__(self, names):
        self.names = names  # NodeId -> (slave, variable)
        self.rows = []

    def datachange_notification(self, node, value, data):
        recv = datetime.now(timezone.utc)
        dv = data.monitored_item.Value
        slave, variable = self.names[node.nodeid]
        self.rows.append((recv, slave, variable, dv.StatusCode.name,
                          dv.SourceTimestamp, dv.ServerTimestamp,
                          dv.Value.Value if dv.Value is not None else None))


async def run(args):
    client_dir = Path(args.client_dir).expanduser()
    # Ohne auto_reconnect gibt asyncua eine Sekunde nach dem Kabelzug auf. Mit Wiederverbindung nimmt der Client
    # die Sitzung auf einem neuen Kanal wieder auf und übernimmt die Subscription; Pausen höchstens 5 s.
    client = Client(args.url, timeout=10, auto_reconnect=True, reconnect_max_delay=5)
    client.application_uri = APPLICATION_URI
    client.name = "Retrofit-Gateway measurement client"
    if args.policy == "rsapss":
        await client.set_security(SecurityPolicyAes256Sha256RsaPss,
                                  str(client_dir / "client_cert.der"), str(client_dir / "client_key.pem"),
                                  mode=ua.MessageSecurityMode.SignAndEncrypt)
    password_file = client_dir / "password.txt"
    password = (password_file.read_text(encoding="utf-8").strip() if password_file.exists()
                else getpass.getpass(f"password for {USER}: "))
    client.set_user(USER)
    client.set_password(password)

    async with client:
        ns = await client.get_namespace_index(NAMESPACE_URI)
        names = {}
        for obj in await client.nodes.objects.get_children():
            if obj.nodeid.NamespaceIndex != ns:
                continue
            slave = (await obj.read_browse_name()).Name
            for var in await obj.get_children(nodeclassmask=ua.NodeClass.Variable):
                names[var.nodeid] = (slave, (await var.read_browse_name()).Name)
        if not names:
            raise SystemExit("no gateway variables found")
        slaves = sorted({s for s, _ in names.values()})
        print(f"{len(slaves)} slave(s), {len(names)} variables, policy {args.policy}", flush=True)

        recorder = Recorder(names)
        params = ua.CreateSubscriptionParameters()
        params.RequestedPublishingInterval = PUBLISHING_INTERVAL_MS
        params.RequestedMaxKeepAliveCount = 1000
        # Lebensdauer ohne Publish-Anfragen: 15.000 x 5 ms = 75 s, länger als die 60 s aus L-Z5
        params.RequestedLifetimeCount = 15000
        params.MaxNotificationsPerPublish = 0
        params.PublishingEnabled = True
        params.Priority = 0
        sub = await client.create_subscription(params, recorder)
        print(f"revised publishing interval: {sub.parameters.RequestedPublishingInterval} ms", flush=True)

        requests = []
        for handle, node_id in enumerate(names, start=1):
            mp = ua.MonitoringParameters()
            # asyncua ordnet die Meldungen über den ClientHandle zu, er muss je Variable eindeutig sein
            mp.ClientHandle = handle
            mp.SamplingInterval = 0
            # 60 s bei 100 ms Abfragetakt (L-Z5); das Gateway erlaubt bis max_queue_size
            mp.QueueSize = 600
            mp.DiscardOldest = True
            trigger = ua.DataChangeFilter()
            trigger.Trigger = ua.DataChangeTrigger.StatusValueTimestamp
            mp.Filter = trigger
            req = ua.MonitoredItemCreateRequest()
            req.ItemToMonitor = ua.ReadValueId(NodeId=node_id, AttributeId=ua.AttributeIds.Value)
            req.MonitoringMode = ua.MonitoringMode.Reporting
            req.RequestedParameters = mp
            requests.append(req)
        results = await sub.create_monitored_items(requests)
        bad = [r for r in results if not isinstance(r, int)]
        if bad:
            raise SystemExit(f"creating monitored items failed: {bad[0]}")

        print(f"recording for {args.duration} s ...", flush=True)
        await asyncio.sleep(args.duration)

    return recorder, slaves


def write_csv(path, rows):
    with open(path, "w", newline="", encoding="utf-8") as file:
        writer = csv.writer(file)
        writer.writerow(["recv_utc", "slave", "variable", "status", "source_utc", "server_utc", "value"])
        for recv, slave, variable, status, source, server, value in rows:
            writer.writerow([iso(recv), slave, variable, status, iso(source), iso(server),
                             "" if value is None else value])


def summary(rows, slaves):
    # Abfragerunden je Slave: verschiedene Quell-Zeitstempel von counter
    rounds = defaultdict(set)
    per_item = defaultdict(int)
    for _, slave, variable, _, source, _, _ in rows:
        per_item[(slave, variable)] += 1
        if variable == "counter" and source is not None:
            rounds[slave].add(source)
    counts = sorted(per_item.values())
    print(f"notifications: {len(rows)}, per variable min {counts[0]} max {counts[-1]}")
    for slave in slaves:
        stamps = sorted(rounds[slave])
        gaps = [(b - a).total_seconds() * 1000 for a, b in zip(stamps, stamps[1:])]
        largest = max(gaps) if gaps else 0
        print(f"  {slave}: {len(stamps)} polls, largest gap between polls {largest:.0f} ms")


def main():
    parser = argparse.ArgumentParser(description="Record all gateway notifications for the measurements")
    parser.add_argument("--out", required=True, help="CSV file to write")
    parser.add_argument("--policy", choices=("rsapss", "none"), default="rsapss",
                        help="rsapss: Aes256_Sha256_RsaPss SignAndEncrypt (default); none: endpoint without security")
    parser.add_argument("--duration", type=float, default=310.0,
                        help="recording time in s (default 310: 3,100 polls at 100 ms, the first 100 are discarded)")
    parser.add_argument("--url", default="opc.tcp://192.168.0.110:4840")
    parser.add_argument("--client-dir", default=str(Path.home() / "gateway-client"),
                        help="folder with client_cert.der, client_key.pem and password.txt")
    args = parser.parse_args()

    out = Path(args.out)
    if out.exists():
        raise SystemExit(f"{out} already exists")
    recorder, slaves = asyncio.run(run(args))
    write_csv(out, recorder.rows)
    print(f"wrote {out}")
    summary(recorder.rows, slaves)


if __name__ == "__main__":
    sys.exit(main())
