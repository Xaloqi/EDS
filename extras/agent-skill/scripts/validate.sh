#!/usr/bin/env bash
# validate.sh <EDS checkout> <diagnostics_config.yaml>: validate.py in the workspace venv.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
. "$HERE/_env.sh" "${1:?usage: validate.sh <EDS> <config>}"
exec python3 "$HERE/validate.py" "${2:?config}"
