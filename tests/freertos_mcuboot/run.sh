#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
#
# tests/freertos_mcuboot/run.sh <mcuboot-dir>
#
# [EDS#319] Builds test_trailer.c on the host with MCUboot's
# bootutil_public.c, the FreeRTOS MCUboot binding and the RAM-stub flash
# backend, then runs it. CI: freertos-safeboot-mcuboot.
set -euo pipefail
MCUBOOT="${1:?usage: run.sh <mcuboot-dir>}"
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${TMPDIR:-/tmp}/eds_freertos_mcuboot_trailer"
gcc -std=c11 -Wall -Wextra -Wno-unused-parameter -g -O0 \
    -DUNIT_TEST=1 -DEDS_FREERTOS_MCUBOOT=1 -DEDS_MSG_BUF_MAX_STACK_BYTES=8192 \
    -I"${ROOT}/core" -I"${ROOT}/platform" -I"${ROOT}/platform/freertos" \
    -I"${ROOT}/platform/freertos/mcuboot" \
    -I"${MCUBOOT}/boot/bootutil/include" -I"${MCUBOOT}/boot/bootutil/src" \
    "${ROOT}/tests/freertos_mcuboot/test_trailer.c" \
    "${ROOT}/platform/freertos/freertos_mcuboot.c" \
    "${ROOT}/platform/freertos/freertos_flash_ops.c" \
    "${ROOT}/platform/uds_flash_ops.c" \
    "${ROOT}/platform/uds_image_policy.c" \
    "${ROOT}/platform/uds_mcuboot_image_policy.c" \
    "${ROOT}/platform/uds_mcuboot_image.c" \
    "${ROOT}/platform/uds_sha256.c" \
    "${ROOT}/core/uds_transfer_ctx.c" \
    "${MCUBOOT}/boot/bootutil/src/bootutil_public.c" \
    -o "${OUT}"
"${OUT}"
