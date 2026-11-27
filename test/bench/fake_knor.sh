#!/bin/sh
# Knor's benchmark subprocess protocol with deterministic timings and failures.
set -eu

if [ "$#" = 1 ] && [ "$1" = --sym-solvers ]; then
    printf 'fpi\tExample FPI\nfpj\tExample FPJ\n'
    if [ -f extra-solver ]; then printf 'future\tNew solver\n'; fi
    exit 0
fi

[ "$1" = --benchmark-worker ] && [ "$2" = --real ] || exit 127
printf '%s\n' "$*" >>calls
shift 2
reference=false
solve=0.002
input=
for arg; do
    case "$arg" in
        --tl) reference=true ;;
        --sym-solver=fpi) solve=0.001 ;;
        *) input=$arg ;;
    esac
done
name=${input##*/}
name=${name%.*}

if [ "$name" = safety ] && ! "$reference"; then exec sleep 10; fi
printf '{"phase":"setup","parse":0.0001}\n' >&3
if [ "$name" = malformed ]; then exit 104; fi
printf '{"phase":"solve","construct":0.0002,"start_rss":1024}\n' >&3
if ! "$reference"; then
    case "$name" in
        timeout) exec sleep 10 ;;
        crash) kill -KILL "$$" ;;
        terminal) sleep .1 ;;
        interrupt) sleep .5 ;;
    esac
fi
printf '{"phase":"verification"}\n' >&3
verdict=10
word=REALIZABLE
if [ "$name" = mismatch ] && ! "$reference"; then verdict=20; word=UNREALIZABLE; fi
printf '{"verdict":%s,"parse":0.0001,"construct":0.0002,"bisim":-1,"solve":%s,"start_rss":1024,"end_rss":2048,"peak_rss":4096,"total":0.005}\n' "$verdict" "$solve" >&3
printf '%s\n' "$word"
exit "$verdict"
