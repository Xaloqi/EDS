#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
#
# Mutation run for the host unit suite, 3-file slice (#359).
#
# Builds tests/CMakeLists.txt with clang and the Mull IR plugin, runs
# mull-runner on every CTest executable into one SQLite database, and hands
# it to scripts/mutation_report.py, which merges each mutant's rows (killed
# when any test executable kills it), classifies them per ADR-005 and checks
# the floor. mull-reporter is not used for the merge: see that script.
#
# Every test executable links the whole stack (#151), so every one of them
# carries the slice's mutants. The three slice modules' own tests run first;
# the shared --cache-path then skips a mutant that an earlier executable has
# already killed.
#
# Usage:  bash scripts/mutation_run.sh [OUT_DIR]       (default: build_mutation)
# Env:    LLVM_VERSION (default 18), MULL_PLUGIN (default
#         /usr/lib/mull-ir-frontend-$LLVM_VERSION)
# Exit:   0 pass, 1 fail, 2 blocked (tool missing, nothing mutated, no floor)

set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="$(mkdir -p "${1:-$ROOT/build_mutation}" && cd "${1:-$ROOT/build_mutation}" && pwd)"
LLVM_VERSION="${LLVM_VERSION:-18}"
CC_BIN="clang-$LLVM_VERSION"
MULL_PLUGIN="${MULL_PLUGIN:-/usr/lib/mull-ir-frontend-$LLVM_VERSION}"
BUILD="$OUT/build"
REPORT="$OUT/report"

blocked() { echo "BLOCKED: $*"; exit 2; }

command -v "$CC_BIN" >/dev/null || blocked "$CC_BIN not installed"
[ -f "$MULL_PLUGIN" ] || blocked "Mull plugin $MULL_PLUGIN not installed"
command -v mull-runner >/dev/null || blocked "mull-runner not installed"
command -v cmake >/dev/null || blocked "cmake not installed"

echo "== tools"
"$CC_BIN" --version | head -1
mull-runner --version | head -3

rm -rf "$BUILD" "$REPORT"
mkdir -p "$BUILD" "$REPORT"

# The checked-in config plus the compilation database (Mull's junk
# detection reads it to drop mutants that have no source form, e.g. inside
# macro expansions).
cp "$ROOT/tests/mutation/mull.yml" "$BUILD/mull.yml"
echo "compilationDatabasePath: '$BUILD/compile_commands.json'" >> "$BUILD/mull.yml"
export MULL_CONFIG="$BUILD/mull.yml"

# -O0 keeps one IR instruction per source operation; the coverage flags let
# mull-runner tell a mutant an executable never reaches (NotCovered, with
# --include-not-covered recorded instead of silently dropped) from one that
# runs and survives.
MUT_CFLAGS="-O0 -g -grecord-command-line -fpass-plugin=$MULL_PLUGIN -fprofile-instr-generate -fcoverage-mapping"

echo "== configure + build ($CC_BIN, Mull plugin)"
cmake -S "$ROOT/tests" -B "$BUILD" \
    -DCMAKE_C_COMPILER="$CC_BIN" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
    -DCMAKE_C_FLAGS="$MUT_CFLAGS" \
    -DCMAKE_EXE_LINKER_FLAGS="-fprofile-instr-generate" >"$OUT/configure.log" 2>&1 \
    || { tail -40 "$OUT/configure.log"; echo "FAIL: cmake configure"; exit 1; }
cmake --build "$BUILD" -j"$(nproc)" >"$OUT/build.log" 2>&1 \
    || { grep -E "error|Error" "$OUT/build.log" | head -40; echo "FAIL: build"; exit 1; }

# The unmutated suite must pass first: a failing baseline would make every
# mutant look killed.
echo "== baseline ctest"
ctest --test-dir "$BUILD" --output-on-failure -j"$(nproc)" >"$OUT/ctest.log" 2>&1 \
    || { tail -40 "$OUT/ctest.log"; echo "FAIL: unit suite fails without mutants"; exit 1; }
tail -3 "$OUT/ctest.log"

mapfile -t TESTS < <(ctest --test-dir "$BUILD" -N | sed -nE 's/^ *Test +#[0-9]+: +([^ ]+)$/\1/p')
[ "${#TESTS[@]}" -gt 0 ] || blocked "ctest lists no tests"
ORDERED=(test_uds_server test_uds_session test_uds_security)
# Not run under Mull: test_doip_roe steps about 5 million 1 ms executor ticks
# of virtual time (the 300 s and 1800 s DoIP inactivity budgets). That is
# 0.13 s plain and 6.4 s instrumented, and Mull's warm-up run times out at
# 3 s whatever --minimum-timeout says (run 52356264519, #828). It runs in the
# baseline ctest above. It exercises transport/doip, outside the slice.
SKIP_MULL=(test_doip_roe)
for t in "${TESTS[@]}"; do
    case " ${SKIP_MULL[*]} " in *" $t "*) continue ;; esac
    case " ${ORDERED[*]} " in *" $t "*) ;; *) ORDERED+=("$t") ;; esac
done

# Mull's mutant timeout is max(10 x baseline, --minimum-timeout), and the
# minimum defaults to 30 ms (Mull 0.39.2). The executables here finish in a
# few ms, so the default timed mutants out at 40-114 ms while unmutated runs
# take up to 1.5 s on a busy runner: a slow run counted as a kill. 10 s only
# catches a real hang (CTest's own limit is 30 s).
MIN_TIMEOUT_MS=10000

echo "== mull-runner over ${#ORDERED[@]} test executables"
: > "$OUT/runner.tsv"
for t in "${ORDERED[@]}"; do
    exe="$BUILD/$t"
    [ -x "$exe" ] || { echo "FAIL: $exe missing"; exit 1; }
    start=$(date +%s)
    mull-runner "$exe" \
        --reporters SQLite --report-dir "$REPORT" --report-name eds_mutation \
        --cache-path "$REPORT/mull.cache" --minimum-timeout "$MIN_TIMEOUT_MS" \
        --include-not-covered --allow-surviving --no-output >"$OUT/runner_$t.log" 2>&1
    rc=$?
    secs=$(( $(date +%s) - start ))
    printf '%s\t%s\t%s\n' "$t" "$rc" "$secs" >> "$OUT/runner.tsv"
    printf '  %-45s rc=%s %4ss  %s\n' "$t" "$rc" "$secs" \
        "$(grep -m1 -oE 'Surviving mutants: [0-9]+' "$OUT/runner_$t.log" || echo '-')"
    if [ "$rc" -ne 0 ]; then
        tail -30 "$OUT/runner_$t.log"
        echo "FAIL: mull-runner on $t exited $rc"
        exit 1
    fi
done

echo "== report"
python3 "$ROOT/scripts/mutation_report.py" "$REPORT/eds_mutation.sqlite" \
    --root "$ROOT" --outcomes "$OUT/test-outcomes.json" \
    --commit "$(git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo unknown)"
