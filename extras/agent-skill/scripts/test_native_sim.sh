#!/usr/bin/env bash
# test_native_sim.sh <EDS checkout> <zephyr.exe> <diagnostics_config.yaml>
# Starts the native_sim ECU on a vcan interface zcan0 and runs the free tester's
# ISO-TP and UDS conformance vectors against it (python-can, SocketCAN).
# Needs the vcan kernel module and either root (with CAP_NET_ADMIN) or
# unprivileged user namespaces (then it re-runs itself under `unshare -rn`).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
. "$HERE/_env.sh" "${1:?usage: test_native_sim.sh <EDS> <zephyr.exe> <config>}"
EXE="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"; CFG="${3:?config}"
if ! ip link show zcan0 >/dev/null 2>&1; then
  if ip link add zcan0 type vcan 2>/dev/null; then ip link set zcan0 up
  elif [ -z "${_IN_NS:-}" ]; then _IN_NS=1 exec unshare -rn "$0" "$@"
  else echo "FAIL: cannot create vcan zcan0 (vcan module loaded? CAP_NET_ADMIN?)"; exit 1; fi
fi
read -r RX TX < <(python3 -c "import sys,yaml; c=yaml.safe_load(open(sys.argv[1]))['can']; print(c['tx_can_id'], c['rx_can_id'])" "$CFG")
LOG="$(dirname "$EXE")/ecu.log"
"$EXE" >"$LOG" 2>&1 </dev/null & ECU=$!
trap 'kill $ECU 2>/dev/null || true' EXIT
sleep 2
python3 -m xaloqi.tester.conformance isotp --interface zcan0 --can-id "$TX"
# uds-sid last: its ECU-reset vector ends the native_sim process.
python3 -m xaloqi.tester.conformance uds-sid --interface zcan0 --rx-id "$RX" --tx-id "$TX"
echo "OK: conformance vectors passed against $EXE"
