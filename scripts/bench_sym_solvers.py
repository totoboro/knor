#!/usr/bin/env python3
"""Measure the solve phase of fresh symbolic solver runs."""

from pathlib import Path
from statistics import median
import sys
from tempfile import TemporaryDirectory

from sym_solver_runs import parse_args, run_knor


def main():
    args = parse_args(benchmark=True)
    failures = 0
    with TemporaryDirectory(prefix="knor-bench-solvers-") as directory:
        stats = Path(directory) / "stats.json"
        for source in args.inputs:
            expected = None
            for solver in args.solvers:
                label = f"{source} [{solver}]"
                samples = []
                try:
                    for trial in range(1, args.repeat + 1):
                        verdict, seconds = run_knor(args.knor, source, solver=solver, stats=stats)
                        print(f"{label} trial {trial}: {verdict}, {seconds:.6f} s", flush=True)
                        if expected is None:
                            expected = verdict
                        elif verdict != expected:
                            raise ValueError(f"verdict disagrees with earlier trial ({expected})")
                        samples.append(seconds)
                    print(f"{label}: median {median(samples):.6f} s ({len(samples)} trials)")
                except (OSError, ValueError) as error:
                    print(f"{label} trial {trial}: {error}", file=sys.stderr)
                    failures += 1
    return int(failures != 0)


if __name__ == "__main__":
    sys.exit(main())
