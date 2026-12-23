#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
#
# tests/auth_crypto_psa/run.sh — build and run the SID 0x29 crypto provider
# host test (EDS#52 A1; certificate chain check A2) against mbedTLS 3.6.7 with the FreeRTOS reference
# configuration. Needs an mbedTLS 3.6.7 source tree:
#
#   MBEDTLS_DIR=<west-workspace>/modules/crypto/mbedtls bash tests/auth_crypto_psa/run.sh
#
# CI clones zephyrproject-rtos/mbedtls at the revision the pinned Zephyr commit names
# (the module the Zephyr binding builds against), so both bindings are
# tested against the same mbedTLS.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
: "${MBEDTLS_DIR:?set MBEDTLS_DIR to an mbedTLS 3.6.7 source tree}"
OUT="${OUT:-$(mktemp -d)}"
CC="${CC:-gcc}"

grep -q '#define MBEDTLS_VERSION_STRING *"3.6.7"' "$MBEDTLS_DIR/include/mbedtls/build_info.h" \
  || { echo "FAIL: $MBEDTLS_DIR is not mbedTLS 3.6.7"; exit 1; }

CFG=(-DMBEDTLS_CONFIG_FILE='"eds_mbedtls_config.h"' -DMBEDTLS_MEMORY_DEBUG
     -I"$ROOT/platform/freertos" -I"$MBEDTLS_DIR/include")

# mbedTLS itself: its own warnings are not this test's business.
mkdir -p "$OUT/mbedtls"
for f in "$MBEDTLS_DIR"/library/*.c \
         "$MBEDTLS_DIR"/3rdparty/p256-m/p256-m/p256-m.c \
         "$MBEDTLS_DIR"/3rdparty/p256-m/p256-m_driver_entrypoints.c; do
  "$CC" -O1 -w -c "${CFG[@]}" -I"$MBEDTLS_DIR/library" \
        -I"$MBEDTLS_DIR/3rdparty/p256-m" -I"$MBEDTLS_DIR/3rdparty/p256-m/p256-m" \
        "$f" -o "$OUT/mbedtls/$(basename "$f" .c).o" &
done
wait
ar rcs "$OUT/libmbedtls_eds.a" "$OUT"/mbedtls/*.o

# EDS code: warnings are errors.
"$CC" -O1 -std=c11 -Wall -Wextra -Werror -DUNIT_TEST=1 -DEDS_TEST_HOOKS=1 -DEDS_MSG_BUF_MAX_STACK_BYTES=8192 "${CFG[@]}" \
  -I"$ROOT/core" -I"$ROOT/config" -I"$ROOT/transport" -I"$ROOT/examples/basic_ecu/generated" -I"$ROOT/platform" -I"$ROOT/platform/crypto" -I"$ROOT/tests/auth_crypto_psa" \
  "$ROOT/tests/auth_crypto_psa/test_auth_crypto_psa.c" \
  "$ROOT/core/eds_auth_crypto.c" \
  "$ROOT/core/eds_auth_cert.c" \
  "$ROOT/platform/uds_sha256.c" \
  "$ROOT/platform/crypto/eds_auth_crypto_psa.c" \
  "$ROOT/platform/freertos/freertos_auth_crypto.c" \
  "$OUT/libmbedtls_eds.a" -o "$OUT/test_auth_crypto_psa"
"$OUT/test_auth_crypto_psa"
