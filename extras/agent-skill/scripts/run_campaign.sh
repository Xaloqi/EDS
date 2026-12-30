#!/usr/bin/env bash
# run_campaign.sh <EDS checkout> <diagnostics_config.yaml> [campaign.yaml] [out dir]
# Runs a campaign with the free tester against the simulator it builds from the
# YAML; writes <out>/run.json (and <out>/junit.xml when the tester has --junit). Without a campaign, one is made
# from the YAML (make_campaign.py).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
. "$HERE/_env.sh" "${1:?usage: run_campaign.sh <EDS> <config> [campaign] [out]}"
CFG="${2:?config}"; CAMPAIGN="${3:-}"; OUT="${4:-$WS/reports}"
mkdir -p "$OUT"
if [ -z "$CAMPAIGN" ]; then CAMPAIGN="$OUT/smoke.yaml"; python3 "$HERE/make_campaign.py" "$CFG" "$CAMPAIGN"; fi
JUNIT=()  # --junit arrives with the tester release after 1.8.0
if testlab-run --help | grep -- --junit >/dev/null; then JUNIT=(--junit "$OUT/junit.xml"); fi
testlab-run --config "$CFG" --campaign "$CAMPAIGN" --all --virtual --sim-from-config \
  --json "$OUT/run.json" "${JUNIT[@]}"
