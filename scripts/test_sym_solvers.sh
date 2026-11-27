#!/usr/bin/env bash
# Compare symbolic verdicts against explicit TL and check synthesized controllers.
set -eo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
knor=$root/build/knor
aigcheck=$root/build/aigcheck
selection=
all=false
requested=()
inputs=()

fail() { echo "test_sym_solvers: $*" >&2; exit 1; }
while (($#)); do
    case "$1" in
        --knor|--aigcheck|--selection)
            (($# >= 2)) || fail "$1 requires a path"
            case "$1" in
                --knor) knor=$2 ;;
                --aigcheck) aigcheck=$2 ;;
                --selection) selection=$2 ;;
            esac
            shift 2 ;;
        --all) all=true; shift ;;
        -h|--help)
            echo "Usage: bash scripts/test_sym_solvers.sh [--knor PATH] [--aigcheck PATH] [--all | --SOLVER ...] [FILE/DIR ...]"
            exit 0 ;;
        --) shift; inputs+=("$@"); break ;;
        --*) requested+=("${1#--}"); shift ;;
        *) inputs+=("$1"); shift ;;
    esac
done

registry=$("$knor" --sym-solvers) || fail "solver discovery failed"
available=()
while IFS=$'\t' read -r id description; do
    [[ -n $id && -n $description ]] || fail "invalid symbolic solver registry"
    available+=("$id")
done <<< "$registry"
solvers=()
for id in "${available[@]}"; do
    for requested_id in "${requested[@]}"; do
        if [[ $id == "$requested_id" ]]; then solvers+=("$id"); break; fi
    done
done
for id in "${requested[@]}"; do
    found=false
    for solver in "${available[@]}"; do
        if [[ $id == "$solver" ]]; then found=true; break; fi
    done
    "$found" || fail "unknown symbolic solver: $id"
done
if "$all" || (("${#requested[@]}" == 0)); then solvers=("${available[@]}"); fi

if [[ -n $selection ]]; then
    [[ $("$selection" --sym) == fpi ]] || fail "incorrect default symbolic solver"
    [[ $("$selection" --sym-other --sym-fpi) == other ]] || fail "incorrect symbolic flag precedence"
    [[ $("$selection" --sym-fpi --sym-other --sym-solver=fpi) == fpi ]] || fail "incorrect --sym-solver precedence"
    status=0
    "$selection" --sym-solver=unknown >/dev/null 2>&1 || status=$?
    [[ $status == 255 ]] || fail "unknown solver was accepted"
fi

if (("${#inputs[@]}" == 0)); then
    inputs=("$root"/test/acceptance/{true,false,genbuchi_alternate,incomplete_ctrl}.hoa
            "$root/test/controllers/no_outputs.ehoa" "$root/examples/lilydemo22.tlsf.ehoa")
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
count=0
check() {
    local file=$1 code=0 actual solver
    "$knor" --real --tl "$file" >"$work/reference" || code=$?
    [[ $code == 10 || $code == 20 ]] || fail "$file: explicit TL exited $code"
    for solver in "${solvers[@]}"; do
        actual=0
        "$knor" "--sym-solver=$solver" --real "$file" >"$work/verdict" || actual=$?
        [[ $actual == "$code" ]] && cmp -s "$work/reference" "$work/verdict" ||
            fail "$file: $solver verdict differs from explicit TL"
        if [[ $code == 10 ]]; then
            actual=0
            "$knor" "--sym-solver=$solver" -a "$file" >"$work/controller.aag" || actual=$?
            [[ $actual == 10 ]] || fail "$file: $solver synthesis exited $actual"
            "$aigcheck" "$file" "$work/controller.aag" >/dev/null || fail "$file: $solver controller failed verification"
        fi
    done
    count=$((count + 1))
}

for input in "${inputs[@]}"; do
    if [[ -d $input ]]; then
        find "$input" -type f \( -name '*.hoa' -o -name '*.ehoa' \) -print0 >"$work/inputs"
        while IFS= read -r -d '' file; do check "$file"; done <"$work/inputs"
    elif [[ -f $input && ( $input == *.hoa || $input == *.ehoa ) ]]; then
        check "$input"
    else
        fail "expected a HOA/eHOA file or directory: $input"
    fi
done
((count > 0)) || fail "no HOA/eHOA inputs"
echo "Checked ${#solvers[@]} symbolic solvers on $count inputs"
