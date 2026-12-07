"""Alle Durchläufe der Messreihen nacheinander, nur messen (ruft run.run_once).

Aufruf (auf dem Desktop-Rechner, im Repository):
  python tools/measurement/series.py [--scenario NAME ...] [--root DIR]

Vollständige Durchläufe werden übersprungen, sodass ein Abbruch einfach fortgesetzt wird. Ein
ungültiger oder halb geschriebener Durchlauf wird nach run<k>_invalid_<n> verschoben und
wiederholt; nichts wird gelöscht. Exit 0 nur, wenn danach alle Durchläufe vollständig sind.
"""
import argparse
import sys
from pathlib import Path

from layout import MEASUREMENTS, SCENARIOS, RunSpec, is_complete, matrix
from run import run_once

PRECONDITIONS = (
    "router cable unplugged from the switch",
    "setup on the table, not on the desktop computer",
    "desktop computer has its static IP 192.168.0.100",
    "python tools/sim_slaves.py --count 19 is running on the desktop computer",
)


def retire(run_dir: Path) -> Path:
    """Verschiebt einen ungültigen Durchlauf nach run<k>_invalid_<n> (kleinstes freies n)."""
    n = 1
    while (target := run_dir.with_name(f"{run_dir.name}_invalid_{n}")).exists():
        n += 1
    run_dir.rename(target)
    return target


def pending(specs: list[RunSpec], root: Path) -> list[RunSpec]:
    todo = []
    for spec in specs:
        run_dir = Path(root) / spec.rel_dir
        if is_complete(run_dir):
            continue
        if run_dir.exists():
            retire(run_dir)
        todo.append(spec)
    return todo


def run_series(scenarios: list[str], root: Path = MEASUREMENTS, max_attempts: int = 3) -> bool:
    specs = matrix(scenarios)
    todo = pending(specs, root)
    print(f"{len(specs) - len(todo)} of {len(specs)} runs complete, {len(todo)} to do")
    if todo:
        for condition in PRECONDITIONS:
            input(f"check: {condition} - press Enter ")
    for spec in todo:
        run_dir = Path(root) / spec.rel_dir
        for attempt in range(1, max_attempts + 1):
            print(f"--- {spec.rel_dir} (attempt {attempt} of {max_attempts})", flush=True)
            run_once(spec, root)
            if is_complete(run_dir):
                break
            retire(run_dir)
    return all(is_complete(Path(root) / spec.rel_dir) for spec in specs)


def main():
    parser = argparse.ArgumentParser(description="Run all measurements, resumable")
    parser.add_argument("--scenario", action="append", choices=SCENARIOS, help="limit to these scenarios")
    parser.add_argument("--root", type=Path, default=MEASUREMENTS)
    args = parser.parse_args()
    return 0 if run_series(args.scenario or list(SCENARIOS), args.root) else 1


if __name__ == "__main__":
    sys.exit(main())
