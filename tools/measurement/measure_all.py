"""Measure all measurement series and then analyse them: calls series.py, then analyse.py.

Usage (on the desktop computer, in the repository):
  python tools/measurement/measure_all.py [--scenario NAME ...] [--root DIR]
"""
import argparse
import sys
from pathlib import Path

from analyse import analyse
from layout import MEASUREMENTS, SCENARIOS
from series import run_series


def main():
    parser = argparse.ArgumentParser(description="Run all measurements, then analyse them")
    parser.add_argument("--scenario", action="append", choices=SCENARIOS, help="limit to these scenarios")
    parser.add_argument("--root", type=Path, default=MEASUREMENTS)
    args = parser.parse_args()
    if not run_series(args.scenario or list(SCENARIOS), args.root):
        print("not all runs are complete; see the run*_invalid_* folders", file=sys.stderr)
        return 1
    analyse(args.root)
    return 0


if __name__ == "__main__":
    sys.exit(main())
