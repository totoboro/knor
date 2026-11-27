#!/usr/bin/env bash
set -euo pipefail

bench=$1
knor=$2
data=$3
pty_test=$4
fixture=$(cd "$(dirname "$0")" && pwd)/fake_knor.sh
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
cp "$fixture" fake-knor
chmod +x fake-knor
fake=$PWD/fake-knor
mkdir -p inputs/nested valid/nested
touch inputs/nested/{malformed,mismatch,timeout,safety,crash,terminal,interrupt}.hoa
touch valid/nested/{good.hoa,other.ehoa,ignore.txt}
good=$PWD/valid/nested/good.hoa

fail() { echo "benchmark smoke test: $*" >&2; exit 1; }
run() {
    local expected=$1 code=0
    shift
    "${command_to_run[@]}" "$@" >stdout.log 2>stderr.log || code=$?
    if [[ $code != "$expected" ]]; then
        sed -n '1,80p' stdout.log stderr.log >&2
        fail "expected exit $expected, got $code: $*"
    fi
}
contains() { grep -qE "$2" "$1" || fail "$1 is missing $2"; }
count() {
    local n
    n=$(grep -cF -- "$2" "$1") || true
    [[ $n == "$3" ]] || fail "$1: expected $3 occurrences of $2, got $n"
}

command_to_run=("$knor")
run 10 --real --sym-fpi --stats stats.json "$data/true.hoa"
contains stats.json '"schema": 2'
contains stats.json '"times": .*"solve": [0-9]'
contains stats.json '"peak_rss_bytes": [1-9]'

command_to_run=("$bench")
run 0 --knor "$knor" --quick --jsonl=real.jsonl "$data/true.hoa" "$data/false.hoa"
contains stdout.log 'Benchmark summary'
contains real.jsonl '"event":"reference".*"verdict":10'
contains real.jsonl '"event":"reference".*"verdict":20'

opts=(--knor "$fake" --repeat=2 --warmup=1 --min-solve-time=0 --bench-seed=37 --bisim-game --no-paritize)
run 0 "${opts[@]}" --jsonl=fixed.jsonl --csv=fixed.csv valid "$good"
count fixed.jsonl '"event":"game"' 2
count fixed.jsonl '"event":"reference"' 2
count fixed.jsonl '"event":"sample"' 12
count calls '--bisim-game --no-paritize' 14
awk -F, 'NR > 1 {
    if ($8 != 2 || $9 != ($4 == "fpi" ? .001 : .002) || $20 != .0002 || $26 != 2048) exit 1
} END { if (NR != 5) exit 1 }' fixed.csv || fail "unexpected CSV statistics"
run 3 "${opts[@]}" --jsonl=fixed.jsonl "$good"
contains stderr.log 'already exists'
run 0 "${opts[@]}" --jsonl=again.jsonl valid "$good"
for file in fixed again; do
    sed -nE 's/.*"event":"sample","game_index":([0-9]+),"solver":"([^"]+)".*"round":([0-9]+),"phase":"([^"]+)".*/\1 \2 \3 \4/p' "$file.jsonl" >"$file.order"
done
cmp fixed.order again.order

run 0 --knor "$fake" --fpi --repeat=2 --warmup=0 --max-repeat=4 --min-solve-time=.008 --jsonl=adaptive.jsonl "$good"
contains adaptive.jsonl '"event":"result".*"samples":4.*"mad_seconds":0.*"sampling_capped":true'
run 1 --knor "$fake" --fpi --repeat=2 --warmup=0 --min-solve-time=0 --timeout=.15 --safety-timeout=.5 \
    --artifacts=failed --jsonl=bad.jsonl inputs/nested/{malformed,mismatch,timeout,safety,crash}.hoa
contains bad.jsonl '"event":"result".*malformed\.hoa.*"status":"setup_error","failure_phase":"setup"'
contains bad.jsonl '"event":"result".*mismatch\.hoa.*"status":"invalid_solution","failure_phase":"verification"'
contains bad.jsonl '"event":"result".*timeout\.hoa.*"status":"timeout","failure_phase":"solve".*"solve_timeouts":1,"skipped_timeouts":1'
contains bad.jsonl '"event":"result".*safety\.hoa.*"status":"safety_timeout","failure_phase":"load"'
contains bad.jsonl '"event":"result".*crash\.hoa.*"status":"crash","failure_phase":"solve"'
contains bad.jsonl '"skip_reason":"timeout_limit"'
sed -nE 's/.*"event":"result".*timeout\.hoa.*"par2_seconds":([^,]+).*/\1/p' bad.jsonl |
    awk 'NF == 1 && $1 > .299999 && $1 < .300001 { ok = 1 } END { exit !ok }' || fail "incorrect timeout PAR2"
artifacts=0
for manifest in failed/*/*/failure.json; do
    dir=${manifest%/*}
    [[ -f $dir/stdout.log && -f $dir/stderr.log && -f $dir/protocol.jsonl ]] || fail "missing failure logs"
    find "$dir" -name '*.hoa' | grep -q . || fail "missing failure input"
    artifacts=$((artifacts + 1))
done
[[ $artifacts == 5 ]] || fail "expected five failure artifacts"

: >calls
"$bench" --knor "$fake" --experiment=exp --repeat=3 --warmup=0 --min-solve-time=0 --fpi inputs/nested/interrupt.hoa >interrupt.out 2>&1 &
pid=$!
round=exp/journal/0/round-0.jsonl
for ((attempt=0; attempt<200; ++attempt)); do
    if [[ -f $round ]] && [[ $(wc -l <calls) -ge 3 ]]; then break; fi
    if ! kill -0 "$pid" 2>/dev/null; then fail "experiment exited before interruption"; fi
    sleep .02
done
kill -INT "$pid"
code=0
wait "$pid" || code=$?
[[ $code == 130 && -f $round && ! -f exp/journal/0/round-1.jsonl ]] || fail "unexpected interrupt checkpoint"
cp "$round" first.round
run 0 --resume=exp
cmp first.round "$round"
count exp/results.jsonl '"event":"sample"' 3
(( $(wc -l <calls) == 5 )) || fail "unexpected replayed trial count"
run 0 --resume=exp
(( $(wc -l <calls) == 5 )) || fail "completed experiment ran more trials"
run 3 --resume=exp --repeat=4
cp exp/plan.json original.plan
sed 's/--repeat=3/--repeat=4/' original.plan >exp/plan.json
run 3 --resume=exp
cp original.plan exp/plan.json
touch extra-solver
run 3 --resume=exp
rm extra-solver
printf 'changed\n' >inputs/nested/interrupt.hoa
run 3 --resume=exp
: >inputs/nested/interrupt.hoa
printf '\n# changed executable identity\n' >>"$fake"
run 3 --resume=exp

"$pty_test" "$bench" "$fake" "$PWD"
contains terminal.jsonl '"event":"sample".*"solver":"fpj"'
if grep -qE '"event":"sample".*"solver":"fpi"' terminal.jsonl; then fail "deselected FPI ran"; fi
find out -name '*.hoa' | grep -q . || fail "missing extracted input"
