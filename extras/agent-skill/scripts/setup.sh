#!/usr/bin/env bash
# setup.sh <EDS checkout>: west workspace (Zephyr + modules), a Python venv with
# west, Zephyr's requirements and the free tester (xaloqi-tester, Apache-2.0).
set -euo pipefail
EDS="$(cd "${1:?usage: setup.sh <EDS checkout>}" && pwd)"
WS="$(dirname "$EDS")"
TESTER="${XALOQI_TESTER_VERSION:-1.9.0}"
cd "$WS"
[ -d .venv ] || python3 -m venv .venv
. .venv/bin/activate
pip install -q --upgrade pip
pip install -q west pyyaml
# XALOQI_TESTER_WHEEL: a local wheel file to install instead of PyPI (CI uses a cached one).
if [ -n "${XALOQI_TESTER_WHEEL:-}" ]; then
  pip install -q "${XALOQI_TESTER_WHEEL}[can]"
else
  pip install -q "xaloqi-tester[can]==${TESTER}"
fi
[ -d .west ] || west init -l "$(basename "$EDS")"
west update --narrow --fetch-opt=--depth=1
west zephyr-export
pip install -q -r zephyr/scripts/requirements-base.txt
echo "OK: workspace $WS, $(python3 -c 'import xaloqi; print("xaloqi-tester", xaloqi.__version__)')"
