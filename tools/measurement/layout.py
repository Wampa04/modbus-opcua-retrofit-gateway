"""Shared constants of the measurement scripts: measurement setup, matrix of runs, folder structure.

For the decisions see docs/superpowers/specs/2026-12-05-messskript-design.md.
"""
import json
from dataclasses import dataclass
from pathlib import Path, PurePosixPath

SCENARIOS = ("reference", "secure", "none", "reliability-source", "reliability-target")
SLAVE_COUNTS = (1, 5, 10, 20)
RUNS = 3
ROUNDS = 3100  # poll rounds per run, of which the first DISCARD are discarded
DISCARD = 100
POLL_INTERVAL_S = 0.1

PI_HOST = "oberndt@192.168.0.110"
PI_REPO = "/home/oberndt/ba-retrofit-gateway"
PI_GATEWAY = PI_REPO + "/gateway/build-release/gateway"
PI_RUNS = "/home/oberndt/measurement-runs"
SLAVE_HOST = "192.168.0.120"
SIM_HOST = "192.168.0.100"  # desktop computer running sim_slaves.py
SIM_BASE_PORT = 5020
OPCUA_URL = "opc.tcp://192.168.0.110:4840"

REPO = Path(__file__).resolve().parents[2]
MEASUREMENTS = REPO / "measurements"


@dataclass(frozen=True)
class RunSpec:
    scenario: str
    slaves: int
    run: int

    @property
    def config_name(self) -> str:
        if self.scenario == "reference":
            return ""
        suffix = "_none" if self.scenario == "none" else ""
        return f"scale_{self.slaves:02d}{suffix}.toml"

    @property
    def policy(self) -> str:
        return "none" if self.scenario == "none" else "rsapss"

    @property
    def duration_s(self) -> float:
        if self.scenario in ("secure", "none"):
            return 310
        if self.scenario.startswith("reliability"):
            return 180
        return 0

    @property
    def rel_dir(self) -> PurePosixPath:
        return PurePosixPath(self.scenario, f"{self.slaves:02d}slaves", f"run{self.run}")


def matrix(scenarios) -> list[RunSpec]:
    specs = []
    for scenario in SCENARIOS:
        if scenario not in scenarios:
            continue
        counts = SLAVE_COUNTS if scenario in ("secure", "none") else (1,)
        specs += [RunSpec(scenario, n, k) for n in counts for k in range(1, RUNS + 1)]
    return specs


def is_complete(run_dir: Path) -> bool:
    meta = Path(run_dir) / "meta.json"
    return meta.exists() and json.loads(meta.read_text(encoding="utf-8")).get("valid") is True
