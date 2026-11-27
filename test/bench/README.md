# Benchmark implementation

The terminal, table, display, statistics and summary code is adapted from
Tom van Dijk's Oink benchmark at revision
`98f6eac0567f21d156a6b787971f162e71c818ad`. The adapted source files retain
their Apache 2.0 notices.

`process.cpp` runs Knor in a fresh process group and consumes the private
JSONL messages on child descriptor 3. The worker emits setup, solve and
verification boundaries, followed by its final timings and verdict. It
also emits the standard verdict on stdout and exits with Knor's usual
verdict status. The benchmark checks that these agree and compares the
result with the input's explicit TL verdict. The worker-side telemetry lives
in [`src/benchmark_telemetry.hpp`](../../src/benchmark_telemetry.hpp).

`main.cpp` schedules trials and publishes reports. Named experiments
commit each reference verdict and each complete round by atomic rename.
On resume these records reconstruct the adaptive schedule and reports.
