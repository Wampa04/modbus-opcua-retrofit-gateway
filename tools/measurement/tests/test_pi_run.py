"""Test für pi_run.sh mit Ersatzprogrammen für vcgencmd, tcpdump und das Gateway.

Läuft nur, wo bash und /proc vorhanden sind (Linux); unter Windows wird er übersprungen.
"""
import os
import shutil
import socket
import subprocess
import tempfile
import time
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / "pi_run.sh"

FAKES = {
    "vcgencmd": '#!/bin/bash\ncase "$1" in get_throttled) echo "throttled=${FAKE_THROTTLED:-0x0}";; '
                'measure_temp) echo "temp=45.2\'C";; esac\n',
    "tcpdump": "#!/bin/bash\ntrap 'echo \"0 packets dropped by kernel\" >&2; exit 0' TERM\n"
               "touch \"${@: -2:1}\"\nwhile true; do sleep 0.1; done\n",
    "gateway": "#!/bin/bash\ntrap 'echo stopped; exit 0' TERM\necho \"config $1\"\n"
               "while true; do sleep 0.1; done\n",
}


def parse(output: str) -> dict:
    return dict(line.split("=", 1) for line in output.splitlines() if "=" in line)


@unittest.skipUnless(shutil.which("bash") and Path("/proc/self/stat").exists(), "needs bash and /proc")
class PiRunTest(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        bin_dir = self.tmp / "bin"
        bin_dir.mkdir()
        for name, body in FAKES.items():
            (bin_dir / name).write_text(body)
            (bin_dir / name).chmod(0o755)
        self.config = self.tmp / "scale_01.toml"
        self.config.write_text("")
        self.env = dict(os.environ, PATH=f"{bin_dir}:{os.environ['PATH']}", GATEWAY=str(bin_dir / "gateway"))

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def pi_run(self, *args, **env):
        return subprocess.run(["bash", str(SCRIPT), *args], capture_output=True, text=True, timeout=30,
                              env=dict(self.env, **env))

    def test_start_and_stop(self):
        run_dir = self.tmp / "runs" / "secure" / "01slaves" / "run1"
        start = self.pi_run("start", str(self.config), str(run_dir))
        self.assertEqual(start.returncode, 0, start.stderr)
        values = parse(start.stdout)
        self.assertEqual(values["throttled_before"], "0x0")
        self.assertEqual(len(values["gateway_sha256"]), 64)
        self.assertTrue(values["clk_tck"].isdigit())
        time.sleep(2.5)
        stop = self.pi_run("stop", str(run_dir))
        self.assertEqual(stop.returncode, 0, stop.stderr)
        values = parse(stop.stdout)
        self.assertEqual(values["throttled_after"], "0x0")
        self.assertEqual(values["dropped"], "0")
        rows = (run_dir / "resources.csv").read_text().splitlines()
        self.assertEqual(rows[0], "t_unix,utime_ticks,stime_ticks,rss_kb")
        self.assertGreaterEqual(len(rows), 3)
        self.assertIn("stopped", (run_dir / "gateway.log").read_text())
        self.assertTrue((run_dir / "capture.pcap").exists())
        for pid_file in run_dir.glob("*.pid"):
            pid = int(pid_file.read_text())
            self.assertFalse(Path(f"/proc/{pid}").exists(), f"{pid_file.name} still running")

    def test_start_refuses_when_throttled(self):
        start = self.pi_run("start", str(self.config), str(self.tmp / "run"), FAKE_THROTTLED="0x50005")
        self.assertEqual(start.returncode, 2)
        self.assertEqual(parse(start.stdout)["throttled_before"], "0x50005")
        self.assertFalse((self.tmp / "run").exists())

    def test_start_refuses_while_gateway_runs(self):
        first = self.tmp / "run1"
        self.assertEqual(self.pi_run("start", str(self.config), str(first)).returncode, 0)
        try:
            second = self.pi_run("start", str(self.config), str(self.tmp / "run2"))
            self.assertEqual(second.returncode, 3)
            self.assertIn("still running", second.stderr)
        finally:
            self.pi_run("stop", str(first))

    def test_start_checks_slaves_reachable(self):
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            listener.listen()
            open_port = listener.getsockname()[1]
            with socket.socket() as probe:
                probe.bind(("127.0.0.1", 0))
                closed_port = probe.getsockname()[1]
            start = self.pi_run("start", str(self.config), str(self.tmp / "run"),
                                f"127.0.0.1:{open_port}", f"127.0.0.1:{closed_port}")
        self.assertEqual(start.returncode, 4)
        self.assertIn(f"127.0.0.1:{closed_port}", start.stderr)
        self.assertFalse((self.tmp / "run").exists())

    def test_start_refuses_existing_dir(self):
        (self.tmp / "run").mkdir()
        self.assertEqual(self.pi_run("start", str(self.config), str(self.tmp / "run")).returncode, 3)


if __name__ == "__main__":
    unittest.main()
