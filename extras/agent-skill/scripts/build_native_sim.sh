#!/usr/bin/env bash
# build_native_sim.sh <EDS checkout> <example>: build examples/<example> for
# native_sim with real SocketCAN (host interface zcan0), from its committed
# generated C. Output: <workspace>/build/<example>/zephyr/zephyr.exe
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
. "$HERE/_env.sh" "${1:?usage: build_native_sim.sh <EDS> <example>}"
EX="${2:?example}"; APP="$EDS/examples/$EX"; B="$EDS/boards/native_sim"
if ! ls "$APP"/generated/*.c >/dev/null 2>&1; then
  echo "STOP: $APP has no committed generated C. Generating it from a YAML needs the"
  echo "      licensed codegen (EDS Developer tier, see COMMERCIAL_NOTICE.md)."
  exit 3
fi
cd "$WS"
ZEPHYR_TOOLCHAIN_VARIANT=host west build -p always -b native_sim -d "build/$EX" "$APP" -- \
  -DDIAG_SKIP_CODEGEN=ON \
  "-DEXTRA_CONF_FILE=$B/native_sim_realcan.conf" \
  "-DDTC_OVERLAY_FILE=$B/native_sim_realcan.overlay"
test -x "build/$EX/zephyr/zephyr.exe"
echo "OK: $WS/build/$EX/zephyr/zephyr.exe"
