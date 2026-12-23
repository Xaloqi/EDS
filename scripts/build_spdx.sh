#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
#
# scripts/build_spdx.sh — build the two reference firmware images with the
# SPDX query enabled and write `west spdx` output for each as a tarball.
# Run from the west workspace root (the directory that holds EDS/ and zephyr/).
#
#   bash EDS/scripts/build_spdx.sh <label> <out-dir>
#
# Writes <out-dir>/eds-<label>-spdx-basic_ecu-nucleo_h743zi.tar.gz and
# <out-dir>/eds-<label>-spdx-basic_ecu_doip-nucleo_h753zi.tar.gz. The images are
# the ones the zephyr-stm32 CI job builds (same boards, overlays, options), plus
# CONFIG_BUILD_OUTPUT_META (west spdx reads the module list from the meta file).
# The query must exist before the first build, so these are separate build
# directories (build-spdx-*), not the CI job's own.
#
# Used by the zephyr-stm32 job on every run, and by release.yml, which attaches the
# tarballs to the GitHub Release (scripts/ci_publish_release.sh).
set -euo pipefail
LABEL="${1:?Usage: build_spdx.sh <label> <out-dir>}"
OUT="$(mkdir -p "${2:?Usage: build_spdx.sh <label> <out-dir>}" && cd "$2" && pwd)"
WS="$PWD"
EDS="$WS/EDS"

build_one() {  # <name> <board> <example> <cmake args...>
  local name="$1" board="$2" example="$3"; shift 3
  local d="build-spdx-$name-$board"
  west spdx --init -d "$d"
  west build --pristine -d "$d" -b "$board" "$EDS/examples/$example" -- \
    -DDIAG_SKIP_CODEGEN=ON -DCONFIG_BUILD_OUTPUT_META=y "$@" > "$d.log" 2>&1 \
    || { tail -40 "$d.log"; return 1; }
  west spdx -d "$d" > "$d.spdx.log" 2>&1 || { cat "$d.spdx.log"; return 1; }
  for f in app build modules-deps zephyr; do
    test -s "$d/spdx/$f.spdx" || { echo "FAIL: $d/spdx/$f.spdx missing or empty"; return 1; }
  done
  tar -C "$d/spdx" -czf "$OUT/eds-$LABEL-spdx-$example-$board.tar.gz" .
  echo "OK: eds-$LABEL-spdx-$example-$board.tar.gz"
}

build_one basic_ecu nucleo_h743zi basic_ecu \
  "-DEXTRA_CONF_FILE=$EDS/boards/nucleo_h743zi/nucleo_h743zi.conf" \
  "-DDTC_OVERLAY_FILE=$EDS/boards/nucleo_h743zi/nucleo_h743zi.overlay"
build_one basic_ecu_doip nucleo_h753zi basic_ecu_doip \
  "-DEXTRA_CONF_FILE=$EDS/examples/basic_ecu_doip/boards/nucleo_h753zi/nucleo_h753zi_doip.conf" \
  "-DDTC_OVERLAY_FILE=$EDS/boards/nucleo_h753zi/nucleo_h753zi.overlay" \
  "-DEXTRA_DTC_OVERLAY_FILE=$EDS/examples/basic_ecu_doip/boards/nucleo_h753zi/nucleo_h753zi_doip.overlay"
