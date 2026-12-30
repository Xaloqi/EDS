# Sourced by the other scripts: the west workspace is the EDS checkout's parent,
# its Python venv is <workspace>/.venv (made by setup.sh).
EDS="$(cd "${1:?EDS checkout}" && pwd)"
WS="$(dirname "$EDS")"
if [ -f "$WS/.venv/bin/activate" ]; then . "$WS/.venv/bin/activate"; fi
