"""Shared command-line and subprocess support for the symbolic solver runners."""

import argparse
import json
import math
from pathlib import Path
import subprocess


BUILD = Path(__file__).resolve().parents[1] / "build"
VERDICTS = {10: "realizable", 20: "unrealizable"}


def positive_int(value):
    number = int(value)
    if number < 1:
        raise argparse.ArgumentTypeError("must be positive")
    return number


def parse_args(*, benchmark):
    description = (
        "Benchmark Knor's symbolic parity game solvers"
        if benchmark else "Check Knor's symbolic parity game solvers"
    )
    parser = argparse.ArgumentParser(description=description, allow_abbrev=False)
    parser.add_argument("--knor", type=Path, default=BUILD / "knor")
    if benchmark:
        parser.add_argument("--repeat", type=positive_int, default=7)
    else:
        parser.add_argument("--aigcheck", type=Path, default=BUILD / "aigcheck")
    parser.add_argument("--all", action="store_true", help="run all symbolic solvers (default)")
    parser.add_argument("inputs", nargs="+", type=Path, metavar="HOA")

    preliminary = argparse.ArgumentParser(add_help=False, allow_abbrev=False)
    preliminary.add_argument("--knor", type=Path, default=BUILD / "knor")
    knor = preliminary.parse_known_args()[0].knor.resolve()
    try:
        listing = subprocess.run(
            [knor, "--sym-solvers"], capture_output=True, text=True, check=True
        ).stdout
        solvers = dict(line.split("\t", 1) for line in listing.splitlines())
        if not solvers:
            raise ValueError("no symbolic solvers listed")
    except (OSError, subprocess.CalledProcessError, ValueError) as error:
        parser.error(f"could not list symbolic solvers from {knor}: {error}")

    solver_ids = sorted(solvers)
    for solver in solver_ids:
        parser.add_argument(
            f"--{solver}", dest=f"solver:{solver}", action="store_true", help=solvers[solver]
        )
    args = parser.parse_args()
    selected = [solver for solver in solver_ids if getattr(args, f"solver:{solver}")]
    args.knor = knor
    args.solvers = solver_ids if args.all or not selected else selected
    args.inputs = [path.resolve() for path in args.inputs]
    return args


def run_knor(knor, source, *, solver=None, stats=None, controller=None):
    command = [knor, "--real" if controller is None else "-a"]
    if solver is not None:
        command.extend(("--sym-solver", solver))
    if stats is not None:
        stats.unlink(missing_ok=True)
        command.extend(("--stats", stats))
    command.append(source)

    if controller is None:
        print(command)
        result = subprocess.run(command, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    else:
        with controller.open("wb") as output:
            result = subprocess.run(command, stdout=output, stderr=subprocess.PIPE)
    if result.returncode not in VERDICTS:
        detail = result.stderr.decode(errors="replace").strip()
        raise ValueError(f"Knor exited with status {result.returncode}: {detail}")

    seconds = None
    if stats is not None:
        try:
            seconds = json.loads(stats.read_text())["times"]["solve"]
            if type(seconds) not in (int, float) or not math.isfinite(seconds) or seconds < 0:
                raise ValueError("invalid solve time")
        except (OSError, KeyError, TypeError, ValueError) as error:
            raise ValueError(f"could not read Knor solve time: {error}") from error
    return VERDICTS[result.returncode], seconds
