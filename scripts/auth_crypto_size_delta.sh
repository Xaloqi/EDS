#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
#
# scripts/auth_crypto_size_delta.sh — [EDS#52 A1] flash/RAM cost of the SID
# 0x29 crypto provider (CONFIG_EDS_AUTH_CRYPTO_PSA) on one board: builds
# examples/basic_ecu twice, without and with the option, and prints the
# difference from Zephyr's memory report. Run from the west workspace root.
#
#   bash EDS/scripts/auth_crypto_size_delta.sh <board> <board-dir-in-EDS/boards> [extra .conf]
#
# Also lists the data/bss symbols the option adds (scripts/ram_symbol_diff.py), so
# a board-to-board difference in the RAM delta can be explained from the symbols
# [EDS#683]. Writes both to $GITHUB_STEP_SUMMARY when set.
set -euo pipefail
BOARD="$1"; BDIR="$2"; EXTRA="${3:-}"
EDS="$(cd "$(dirname "$0")/.." && pwd)"
AUTHCONF="$(mktemp --suffix=.conf)"
echo "CONFIG_EDS_AUTH_CRYPTO_PSA=y" > "$AUTHCONF"
tag="$(echo "$BDIR" | tr -c 'a-z0-9\n' '_')"

build() {  # <dir> <extra conf list>
  west build --pristine -d "$1" -b "$BOARD" "$EDS/examples/basic_ecu" -- \
    -DDIAG_SKIP_CODEGEN=ON \
    "-DEXTRA_CONF_FILE=$EDS/boards/$BDIR/$BDIR.conf${EXTRA:+;$EXTRA}${2:+;$2}" \
    "-DDTC_OVERLAY_FILE=$EDS/boards/$BDIR/$BDIR.overlay" > "$1.log" 2>&1 \
    || { tail -40 "$1.log"; exit 1; }
}
region() {  # <log> <FLASH|RAM> -> used bytes
  awk -v r="$2:" '$1==r {print $2}' "$1" | tail -1
}
build "build-size-base-$tag" ""
build "build-size-auth-$tag" "$AUTHCONF"
grep -q "CONFIG_EDS_AUTH_CRYPTO_PSA=y" "build-size-auth-$tag/zephyr/.config" \
  || { echo "FAIL: the option did not take effect"; exit 1; }
fb=$(region "build-size-base-$tag.log" FLASH); fa=$(region "build-size-auth-$tag.log" FLASH)
rb=$(region "build-size-base-$tag.log" RAM);   ra=$(region "build-size-auth-$tag.log" RAM)
row="| $BOARD | $fb | $fa | +$((fa - fb)) | $rb | $ra | +$((ra - rb)) |"
echo "| board | flash before | flash after | flash delta | RAM before | RAM after | RAM delta |"
echo "|---|---|---|---|---|---|---|"
echo "$row"
symbols="$(python3 "$EDS/scripts/ram_symbol_diff.py" "build-size-base-$tag" "build-size-auth-$tag")"
echo
echo "RAM symbols the option adds on $BOARD:"
echo "$symbols"
if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
  { echo "### SID 0x29 crypto provider cost (basic_ecu, EDS#52 A1)"
    echo "| board | flash before | flash after | flash delta | RAM before | RAM after | RAM delta |"
    echo "|---|---|---|---|---|---|---|"; echo "$row"
    echo
    echo "RAM symbols the option adds on $BOARD (EDS#683):"
    echo
    echo "$symbols"; } >> "$GITHUB_STEP_SUMMARY"
fi
