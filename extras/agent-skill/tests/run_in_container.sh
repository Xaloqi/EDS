#!/usr/bin/env bash
# run_in_container.sh <EDS checkout> [wheel dir]: follow SKILL.md in a fresh
# ubuntu:24.04 container (no host state). The checkout is copied in read-only
# from the host. With a wheel dir, the tester is installed from the
# xaloqi_tester-*.whl in it, not from PyPI. The host must have the vcan module
# loaded.
set -euo pipefail
SRC="$(cd "${1:?usage: run_in_container.sh <EDS checkout> [wheel dir]}" && pwd)"
WHEELS=(); WHEEL_ENV=()
if [ -n "${2:-}" ]; then
  W="$(cd "$2" && pwd)"; WHEELS=(-v "$W:/wheels:ro")
  WHEEL_ENV=(-e "XALOQI_TESTER_WHEEL=/wheels/$(cd "$W" && ls xaloqi_tester-*.whl | head -1)")
fi
docker run --rm --cap-add NET_ADMIN -v "$SRC:/src:ro" "${WHEELS[@]}" "${WHEEL_ENV[@]}" \
  -e DEBIAN_FRONTEND=noninteractive ubuntu:24.04 bash -euo pipefail -c '
    mkdir -p /work && cp -a /src /work/EDS && cd /work
    EDS=/work/EDS bash /work/EDS/extras/agent-skill/tests/follow_skill.sh /work/EDS/extras/agent-skill/SKILL.md'
