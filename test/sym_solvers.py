"""Integration checks for symbolic solver selection and the two runners."""

import json
from pathlib import Path
import shlex
import subprocess
import sys
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[1]
WIN = ROOT / "examples/lilydemo22.tlsf.ehoa"
LOSS = ROOT / "examples/arbiter.tlsf.ehoa"


def run(command, expected=0):
    result = subprocess.run(command, capture_output=True, text=True)
    assert result.returncode == expected, (
        f"{command} exited with {result.returncode}, expected {expected}\n"
        f"{result.stdout}\n{result.stderr}"
    )
    return result


def main():
    knor, aigcheck, selection = sys.argv[1:]
    assert run([knor, "--sym-solvers"]).stdout.split("\t", 1)[0] == "fpi"
    assert run([selection, "--sym-other", "--sym-fpi"]).stdout.strip() == "other"
    assert run([selection, "--sym-fpi", "--sym-other"]).stdout.strip() == "other"
    assert run([selection, "--sym-other", "--sym-solver", "fpi"]).stdout.strip() == "fpi"
    error = run([knor, "--sym-solver", "missing", "missing.hoa"], 255).stderr
    assert "unknown symbolic solver: missing" in error
    run([knor, "--sym-fpi", "--permissive"], 255)

    for flags in (["--sym"], ["--sym-fpi"], ["--sym-solver", "fpi"]):
        assert run([knor, *flags, "--real", WIN], 10).stdout.strip() == "REALIZABLE"
        assert run([knor, *flags, "--real", LOSS], 20).stdout.strip() == "UNREALIZABLE"

    check = [sys.executable, ROOT / "scripts/test_sym_solvers.py", "--aigcheck", aigcheck]
    bench = [sys.executable, ROOT / "scripts/bench_sym_solvers.py", "--repeat", "2"]
    with TemporaryDirectory(prefix="knor-symbolic-test-") as directory:
        temporary = Path(directory)
        controller = temporary / "controller.aag"
        stats = temporary / "stats.json"
        controller.write_text(
            run([knor, "--sym-fpi", "-a", "--stats", stats, WIN], 10).stdout
        )
        run([aigcheck, WIN, controller])
        assert json.loads(stats.read_text())["configuration"]["game"]["symbolic-solver"] == "fpi"

        # Advertise the fixture registry, and let both IDs exercise the real solver.
        fixture = temporary / "knor-two-solvers"
        fixture.write_text(
            '#!/bin/sh\n'
            'if [ "$1" = --sym-solvers ]; then\n'
            f'    exec {shlex.quote(selection)} "$@"\n'
            'fi\n'
            'mode="$1"\n'
            'shift\n'
            'if [ "$1" = --sym-solver ] && [ "$2" = other ]; then\n'
            '    shift 2\n'
            '    set -- --sym-solver fpi "$@"\n'
            'fi\n'
            f'exec {shlex.quote(knor)} "$mode" "$@"\n'
        )
        fixture.chmod(0o700)
        checked = run([*check, "--knor", knor, "--fpi", WIN, LOSS]).stdout
        assert "Failures: 0" in checked
        assert checked.count("[fpi]") == 2
        checked = run([*check, "--knor", fixture, "--all", WIN]).stdout
        assert checked.count("[fpi]") == checked.count("[other]") == 1

        measured = run([*bench, "--knor", knor, "--all", LOSS]).stdout
        assert measured.count("[fpi] trial ") == 2
        assert "median" in measured
        measured = run([*bench, "--knor", fixture, "--other", "--fpi", WIN]).stdout
        assert measured.count("[fpi] trial ") == measured.count("[other] trial ") == 2

        bad_checker = temporary / "bad-checker"
        bad_checker.write_text("#!/bin/sh\nexit 1\n")
        bad_checker.chmod(0o700)
        failed = run([
            sys.executable, ROOT / "scripts/test_sym_solvers.py", "--knor", knor,
            "--aigcheck", bad_checker, "--fpi", WIN,
        ], 1)
        assert "controller verification failed" in failed.stderr


if __name__ == "__main__":
    main()
