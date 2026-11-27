# Knor

Knor, a symbolic synthesis tool for HOA parity automata.

## Features

| Feature | Description |
|---------|-------------|
| eHOA parser | Reading eHOA files: the [HOA format](https://adl.github.io/hoaf/) extended with `controllable-AP`, using a fast hand-written parser |
| Conversion to parity | Automatically converts deterministic automata to parity: conditions that are parity conditions in disguise (Büchi, co-Büchi, Rabin/Streett with one pair, ...) on the same automaton, and all others (generalized Büchi, Rabin, Streett, Muller, ...) via a product with the Zielonka tree of the condition; `--no-paritize` forbids conversions that require extra states |
| Conversion to game | Three different methods to convert the parity automaton into a parity game: (1) a naive explicit construction, (2) a BDD-supported explicit construction, (3) a fully symbolic construction |
| Explicit solving | Solving the symbolic parity game explicitly using [Oink](https://github.com/trolando/oink/) |
| Symbolic solving | Solving the symbolic parity game symbolically using an internal solver based on [Sylvan](https://github.com/trolando/sylvan/) |
| Bisimulation minimization | Using symbolic bisimulation minimization to reduce the number of states after solving the parity game, similar to [SigrefMC](https://github.com/trolando/sigrefmc/) |
| Translation to controller | Synthesizing the controller as AIG from the strategy BDD either using ITE or ISOP to compute the logic network, and either a logarithmic or a one-hot encoding of the state |
| Post-synthesis compression | Compressing the AIG after synthesis using [ABC](https://github.com/berkeley-abc/abc) |

## Building Knor

Knor depends on the `boost` libraries for C++.

Knor also downloads and builds [Oink](https://github.com/trolando/oink), [Sylvan](https://github.com/trolando/sylvan) and [ABC](https://github.com/berkeley-abc/abc) automatically.

Compile Knor using the following command line:

```
mkdir build
cd build
cmake -DCMAKE_BUILD_TYPE=Release ..
make
```

Run the regression tests (verdicts of all examples, parser, acceptance conditions) with `make test` in the build directory.

For the Docker build, which includes the compiler and dependencies, see [Docker](#docker).

## Docker

The Docker image contains Knor's sources and build dependencies on
`debian:trixie-slim`, for both `linux/amd64` and `linux/arm64`. Docker must
be installed and its daemon running. The image's entrypoint forwards all
arguments directly to Knor, so options can be chosen from the host.

### Pull or build the image

Pull the published image and give it the short local name `knor`:

```bash
docker pull ghcr.io/trolando/knor:encoding
docker tag ghcr.io/trolando/knor:encoding knor
```

The `encoding` tag follows the encoding branch; `latest` follows the default
branch. Published version and `sha-...` tags identify particular builds.
Repeat the pull and tag commands when updating to a newer image.

Alternatively, build the image from this repository, including its submodules:

```bash
git submodule update --init --recursive
docker build --pull -t knor .
```

The commands below use the local name `knor` for either image.
Building the Docker image installs the dependencies and copies the sources;
compile Knor separately on the machine that will run it.

### Compile once and keep the build

Compile a Release binary into a named Docker volume. Docker creates this
volume on first use:

```bash
docker run --rm --entrypoint /bin/bash \
    -v knor-trixie-build:/opt/knor/build \
    knor ./scripts/compile.sh
```

The compiler uses `-march=native` by default for Knor and its bundled
libraries. For a portable build, add `-e KNOR_NATIVE=OFF` before the image
name in the compilation command.

The `--rm` flag removes the temporary container after compilation, while
the named volume keeps the compiled binary. Mount the same volume on each
subsequent run. Repeating the compilation command updates the build
incrementally. Use a fresh build volume after changing the base image,
compiler, architecture or host CPU, and separate volumes for image versions
you want to keep side by side.

### Run Knor from the host

From the directory containing your specification `spec.ehoa`, mount the
input directory read-only and pass the filename as it appears inside the
container:

```bash
docker run --rm -i \
    -v knor-trixie-build:/opt/knor/build:ro \
    -v "${PWD}:/in:ro" \
    knor --auto-encode --compress -a /in/spec.ehoa > controller.aag
```

The host shell writes `controller.aag` in the current directory. Keep the
image's writable working directory for Knor's temporary files; the input
directory only needs to be mounted for reading.

Alternatively, read the specification from stdin, without an input mount:

```bash
docker run --rm -i -v knor-trixie-build:/opt/knor/build:ro \
    knor --auto-encode --compress -a < spec.ehoa > controller.aag
```

All arguments after the image name go to Knor. For example, get help or only
check realizability with:

```bash
docker run --rm -v knor-trixie-build:/opt/knor/build:ro \
    knor --help
docker run --rm -i -v knor-trixie-build:/opt/knor/build:ro \
    knor --real < spec.ehoa
```

Docker preserves Knor's exit codes: **10** for realizable, **20** for
unrealizable. A successful synthesis therefore exits with 10, rather than
0; scripts using `set -e` must handle these verdict codes explicitly.
Other exit codes indicate a Docker startup error or a Knor parsing/runtime error.

### Open a shell

Override the entrypoint to inspect the container or run the build scripts:

```bash
docker run --rm -it --entrypoint /bin/bash \
    -v knor-trixie-build:/opt/knor/build knor
```

The shell starts in `/opt/knor`. `./scripts/knor.sh` forwards arguments
unchanged; `./scripts/knor-synt.sh` is a convenience preset for
`--auto-encode --compress --timeout 1740 -a`. Both also work outside Docker
after building Knor locally.

## Using Knor

Use `knor --help` to get a list of parameters.
With `-v` or `--verbose`, Knor will write some information to standard error, such as the time it takes for each step of the process.
If invoked without a filename, Knor will attempt to read an eHOA file from `stdin`.
Knor returns value 10 if the specification is realizable, and value 20 if the specification is unrealizable.

### Input automata
- The input must be a complete deterministic automaton with a single initial state.
- Acceptance conditions that a priority per edge can express on the same automaton are converted to `parity max even` automatically, for example Büchi, co-Büchi, `t`, `f`, Rabin and Streett with one pair, parity conditions in any notation, and edges in zero or several acceptance sets.
- All other acceptance conditions, such as generalized Büchi or Rabin and Streett with several pairs, are converted automatically by multiplying the automaton with the Zielonka tree automaton of the acceptance condition.
- Use `--no-paritize` to forbid conversions that add acceptance memory. Inputs requiring extra states for parity conversion are then rejected with exit code 104. Parity inputs and conversions that need no extra states still work.

Example command line:
```bash
./knor ../examples/amba_decomposed_arbiter_10.tlsf.ehoa --bisim --onehot --compress -a -v > controller.aag
```

### Game construction
- Use `--naive` for the naive explicit splitting procedure, which is not recommended but possible for the purpose of comparing it with the BDD-based procedures.
- Use `--explicit` for the BDD-supported explicit parity game construction, which is not recommended but possible for the purpose of comparing it with the fully symbolic construction.
- By default, the fully symbolic construction is used.
- **Recommendation**: no option, so the fully symbolic construction is used.

### Printing the game
- Use `--print-game` to print the constructed parity game to standard output, and terminate instead of continuing with solving the parity game.

### Solving the game
- By default, the game is solved by an explicit solver of [Oink](https://github.com/trolando/oink/), tangle learning (`--tl`). You can select another one, e.g., `--npp`, `--fpi`, `--fpj`; see further the documentation of Oink.
- Use `--sym` or `--sym-fpi` to run the symbolic freezing fixpoint solver (DFI/FPI). Use `--sym-solvers` to list available symbolic solvers.
- Use `--sym-fpj` to run symbolic fixpoint iteration using justifications (FPJ).
- Use `--sym-declarative` to synthesize memoryless multistrategies using BDD constraints on winning regions and parity cycles. The solver represents all valid strategy pairs over Knor's reduced arena and selects one inclusion-maximal pair for synthesis. The BDD can grow exponentially, so this solver is intended for small games.
- Knor selects one solver. Among `--sym-<id>` flags, the last ID alphabetically wins. Use `--sym-solver <id>` to override those flags explicitly.
- **Recommendation**: the default.

To add a symbolic solver, give it a `.cpp` and `.hpp` in `src/sym_solvers/`, add its source to CMake, and register its ID, description, and factory in `src/sym_solvers.cpp`.

Use `-v --real --sym-declarative` to profile solver phases and report per-priority reachability BDD sizes. Verbose symbolic runs also report the largest Sylvan table occupancy sampled before garbage collection and the largest live node count sampled after it. A final collection samples the retained result after solving. These figures are sampled maxima, and verbose profiling adds overhead to the solve time.


### Benchmarking symbolic solvers

The benchmark runner lives in [`test/bench/`](test/bench/README.md).

```bash
cmake --build build --target bench_sym_solvers
./build/bench_sym_solvers --quick --fpi --fpj examples/lilydemo22.tlsf.ehoa
./build/bench_sym_solvers -i --bench-seed=42 --jsonl=run.jsonl --csv=run.csv examples/
./build/bench_sym_solvers --experiment=lily-run examples/lilydemo22.tlsf.ehoa
./build/bench_sym_solvers --resume=lily-run
bash scripts/test_sym_solvers.sh --fpi --fpj examples/lilydemo22.tlsf.ehoa
```

The benchmark discovers its default roster from the sibling executable's
`knor --sym-solvers` output. Use `--knor PATH` to select another build.
Directories are searched recursively for `.hoa` and `.ehoa` files. Inputs
are canonicalized and deduplicated. The schedule seed reproduces input and
per-round solver order. Use `--sort` to keep inputs sorted.

Each input gets one explicit TL verdict. Every symbolic warm-up and measured
trial runs `knor --real` in a fresh process and must agree with TL. A failed
reference marks the input as failed for all solvers. The shared
`--bisim-game` and `--no-paritize` options apply to all runs. Rankings use
monotonic wall time around Knor's symbolic solve call.

Defaults are one warm-up, at least seven measured rounds, 10 ms accumulated
solve time, and at most 10,000 measured rounds per solver and input.
`--min-solve-time=0` gives fixed sampling and `--quick` requests a single
measured trial. The solve deadline defaults to 30 s and the safety deadline
for each other phase to 300 s. Zero disables the corresponding deadline.
By default, a measured solve timeout skips the rest of that solver's rounds
on the input. Use `--skip-after-timeouts=0` to keep trying.

In the setup screen, use arrows to select a solver, Space to toggle it, and
Enter to start. Browse the live table with arrows, toggle the heatmap with
`h`, and extract the input and metadata with `e`. Space resumes
measurements and `q` quits. Review adds click or number-key sorting by
solver, `g` to sort by name, and `o` to restore schedule order. Use
`--live`, `--review`, or `--heatmap` to request views directly, and
`--plain` for text output. Ctrl-C interrupts the active trial.

JSONL schema 1 records metadata, inputs, reference verdicts, samples,
results, summaries, extraction events, and an end marker. CSV reports one
row per input and solver with solve statistics, median phase timings, and
maximum RSS for successful measured trials. Process elapsed time includes
launch and exit. RSS measures the process high-water mark in bytes, including
setup. Unavailable values appear as JSON null or blank CSV fields. Use
`--overwrite` to replace existing reports. Failure artifacts contain the
source automaton, logs, and partial metrics under `--artifacts` (default
`benchmark-artifacts`). Extractions go to `--exports` (default
`benchmark-extracts`).

Named experiments store a frozen plan in `plan.json` and reference verdicts
and completed rounds under `journal/`. They publish `results.jsonl`,
`results.csv`, and `status.json`, and save failures under `failures/`.
Resume checks the host, executable and input fingerprints, and solver
registry, then replays completed rounds and reruns any unfinished round.
The benchmark uses POSIX process and terminal controls, with RSS reporting
on Linux and macOS. Exit codes are 0 for success, 1 for trial failures,
130 for interruptions, and 3 for command-line or setup errors.

The separate correctness script compares verdicts against TL and uses
`aigcheck` to validate synthesized controllers on realizable inputs.

### Controller synthesis
- Use `--real` to not do synthesis, only check realizability.
- Use `--bisim` to minimize the state space using bisimulation minimization prior to synthesis.
- Use `--onehot` to encode the states using one-hot encoding instead of logarithmic encoding.
- Use `--isop` to use ZDD covers for the conversion to AIG. By default, a direct conversion based on ITE (Shannon expansion) is used.
- Use `--auto-encode` for a small controller: the multi-strategy of fixpoint iteration (`--multi-fpi`), minimisation of the controller as a Mealy machine with a SAT solver (`--mealy-sat`), encoding with don't cares (`--dc`), and for small controllers a short search over all winning moves. It works with an explicit solver; `--multi-fpj` may replace `--multi-fpi`. With `--compress` it considers only the binary encodings: one-hot ones can be smaller as they are, but ABC compresses the binary ones much further.
- Use `--compress` to compress the AIG after construction using ABC, within 30 minutes; `--compress-time` sets another limit in seconds.
- Use `--timeout` to limit the time of the run in seconds: when it is up, the permissive extension, the SAT minimisation, the encoding search and the compression stop with what they found. Constructing and solving the game are not limited.
- **Recommendation**: `--auto-encode` for the smallest result, optionally with `--compress`; `--bisim --onehot` for a fast result.

### Output of AIG controller
- Use `-a` to write the result to ascii AIGER format.
- Use `-b` to write the result to binary AIGER format.
- **Recommendation**: use `-a` for the SYNTCOMP competition and `-b` for smaller output size.

## Extended HOA

HOA is the [Hanoi Omega Automata](http://adl.github.io/hoaf/) file format that supports finite automata for languages on infinite words.
eHOA is HOA extended to record which atomic propositions are controllable, thus supporting synthesis.
See:
1. Guillermo A. Pérez (2019). The Extended HOA Format for Synthesis. In CoRR, [http://arxiv.org/abs/1912.05793](http://arxiv.org/abs/1912.05793).

## SYNTCOMP

The [Docker workflow](.github/workflows/docker.yml) publishes the image to
`ghcr.io/trolando/knor` on
pushes to `master` and `encoding`, version tags (`v*`), published releases and manual runs.
Pull requests build and test without publishing. CI compiles Knor and checks
synthesized controllers on both architectures with the image's GCC toolchain
before publishing the image.
Pushes to `encoding` publish `ghcr.io/trolando/knor:encoding`; `latest` tracks
the default branch.

For the synthesis configuration, use `--auto-encode --compress --timeout 1740 -a`
(`./scripts/knor-synt.sh`): the controller within 29 minutes.

## License

Knor is licensed under the [Apache License 2.0](LICENSE).
Its dependencies Lace, Sylvan and Oink are licensed under Apache 2.0 as well, ABC under a BSD-style license, and the bundled AIGER library (`src/aiger.c`) and cxxopts (`src/cxxopts.hpp`) under MIT-style licenses.
The third-party test tools in `test/` keep their own licenses, see [test/README.md](test/README.md).
