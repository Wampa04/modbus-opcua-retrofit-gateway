"""Measurement client for the measurement series: subscribes to all gateway variables and logs every notification.

Usage (on the desktop computer):
  python measure_client.py --out measurement.csv [--policy rsapss|none] [--duration 310]
                           [--url opc.tcp://192.168.0.110:4840] [--client-dir ~/gateway-client]

The client logs in as user "reader" (password from <client-dir>/password.txt, otherwise
prompted), either via Aes256_Sha256_RsaPss with SignAndEncrypt or via the endpoint without
security (only if the gateway runs with allow_unencrypted = true, for L-S4). Certificate and
key are created by make_client_cert.py.

For each slave it subscribes to all quantities and ConnectionState with publishing interval 5 ms,
sampling interval 0 and trigger StatusValueTimestamp, so that every gateway poll triggers exactly
one notification per variable (decided on 28 and 29 November 2026). The gateway latency itself
comes from the capture on the Pi; the CSV file is used to count notifications, find gaps and
match the captures. The receive time comes from the desktop computer's clock.

Columns of the CSV file: recv_utc, slave, variable, status, source_utc, server_utc, value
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

# Must match APPLICATION_URI in make_client_cert.py
APPLICATION_URI = "urn:ba-retrofit-gateway:measure-client"
NAMESPACE_URI = "urn:ba-retrofit-gateway"
USER = "reader"
PUBLISHING_INTERVAL_MS = 5

# During the cable test asyncua prints a traceback every second, hiding the prompt to plug the cable back in.
logging.getLogger("asyncua.client.ua_session.UaSession").addFilter(
    lambda record: "Publish iteration crashed" not in record.getMessage())


def iso(ts):
    if ts is None:
        return ""
    if ts.tzinfo is None:
        ts = ts.replace(tzinfo=timezone.utc)
    return ts.isoformat(timespec="microseconds")


class Recorder:
    """Collects the notifications in memory; they are written only after the measurement."""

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
    # Without auto_reconnect asyncua gives up one second after the cable is pulled. With reconnection the client
    # resumes the session on a new channel and transfers the subscription; pauses of at most 5 s.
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
        # Lifetime without publish requests: 15,000 x 5 ms = 75 s, longer than the 60 s from L-Z5
        params.RequestedLifetimeCount = 15000
        params.MaxNotificationsPerPublish = 0
        params.PublishingEnabled = True
        params.Priority = 0
        sub = await client.create_subscription(params, recorder)
        print(f"revised publishing interval: {sub.parameters.RequestedPublishingInterval} ms", flush=True)

        requests = []
        for handle, node_id in enumerate(names, start=1):
            mp = ua.MonitoringParameters()
            # asyncua matches notifications by ClientHandle, so it must be unique per variable
            mp.ClientHandle = handle
            mp.SamplingInterval = 0
            # 60 s at 100 ms poll interval (L-Z5); the gateway allows up to max_queue_size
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
    # Poll rounds per slave: distinct source timestamps of counter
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
