#!/usr/bin/env python3
"""Check symbolic verdicts against Oink and verify the synthesized controllers."""

from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from sym_solver_runs import parse_args, run_knor


def main():
    args = parse_args(benchmark=False)
    checker = args.aigcheck.resolve()
    total_seconds = 0.0
    failures = 0
    with TemporaryDirectory(prefix="knor-test-solvers-") as directory:
        stats = Path(directory) / "stats.json"
        controller = Path(directory) / "controller.aag"
        for source in args.inputs:
            try:
                expected, _ = run_knor(args.knor, source)
            except (OSError, ValueError) as error:
                print(f"{source} [Oink]: {error}", file=sys.stderr)
                failures += 1
                continue
            for solver in args.solvers:
                label = f"{source} [{solver}]"
                try:
                    verdict, seconds = run_knor(
                        args.knor, source, solver=solver, stats=stats, controller=controller
                    )
                    total_seconds += seconds
                    print(f"{label}: {verdict}, {seconds:.6f} s", flush=True)
                    if verdict == "realizable":
                        check = subprocess.run(
                            [checker, source, controller], capture_output=True, text=True
                        )
                        if check.returncode != 0:
                            detail = (check.stdout + check.stderr).strip()
                            raise ValueError(f"controller verification failed: {detail}")
                    if verdict != expected:
                        raise ValueError(f"Oink reported {expected}")
                except (OSError, ValueError) as error:
                    print(f"{label}: {error}", file=sys.stderr)
                    failures += 1
    print(f"Total solve time: {total_seconds:.6f} s. Failures: {failures}.")
    return int(failures != 0)


if __name__ == "__main__":
    sys.exit(main())
