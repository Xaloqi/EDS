#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
#
# tests/fuzz/run_fuzz_auth_cert.sh [seconds] — [EDS#52 A2] build the
# certificate-parser fuzzer (clang, libFuzzer + ASan + UBSan) and run it for a
# fixed time, seeded with the test PKI's valid and malformed certificates.
# Prints the duration and the number of executions; exit non-zero on any
# crash, sanitizer report or broken invariant (see fuzz_auth_cert.c).
set -euo pipefail
SECS="${1:-60}"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${OUT:-$(mktemp -d)}"
CC="${CC:-clang}"
mkdir -p "$OUT"

"$CC" -g -O1 -std=c11 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all \
  -DUNIT_TEST=1 -DEDS_MSG_BUF_MAX_STACK_BYTES=8192 \
  -I"$ROOT/core" -I"$ROOT/config" -I"$ROOT/transport" -I"$ROOT/platform" \
  -I"$ROOT/examples/basic_ecu/generated" \
  "$ROOT/tests/fuzz/fuzz_auth_cert.c" "$ROOT/core/eds_auth_cert.c" \
  "$ROOT/core/eds_auth_crypto.c" "$ROOT/platform/uds_sha256.c" \
  -o "$OUT/fuzz_auth_cert"

mkdir -p "$OUT/corpus" "$OUT/artifacts"
cp "$ROOT"/tests/auth_cert/valid/*.der "$ROOT"/tests/auth_cert/malformed/*.der "$OUT/corpus/"
seeds=$(ls "$OUT/corpus" | wc -l)

start=$(date +%s)
set +e
"$OUT/fuzz_auth_cert" "$OUT/corpus" \
  -dict="$ROOT/tests/fuzz/auth_cert.dict" \
  -max_total_time="$SECS" -max_len=1200 -timeout=10 -rss_limit_mb=2048 \
  -artifact_prefix="$OUT/artifacts/" -print_final_stats=1 > "$OUT/fuzz.log" 2>&1
rc=$?
set -e
end=$(date +%s)

execs=$(awk '/stat::number_of_executed_units/ {print $2}' "$OUT/fuzz.log" | tail -1)
cov=$(grep -oE 'cov: [0-9]+' "$OUT/fuzz.log" | tail -1 | awk '{print $2}')
corpus=$(ls "$OUT/corpus" | wc -l)
summary="fuzz_auth_cert: ${SECS}s requested, $((end - start))s wall, ${execs:-?} executions, ${cov:-?} coverage edges, corpus ${seeds} seeds -> ${corpus} inputs, exit ${rc}"
echo "$summary"
if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
  echo "### Certificate parser fuzz (EDS#52 A2)" >> "$GITHUB_STEP_SUMMARY"
  echo "$summary" >> "$GITHUB_STEP_SUMMARY"
fi
if [[ $rc -ne 0 ]]; then
  tail -60 "$OUT/fuzz.log"
  ls -l "$OUT/artifacts/"
  exit 1
fi
