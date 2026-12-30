#!/usr/bin/env bash
# follow_skill.sh [SKILL.md]: run SKILL.md's ```bash blocks, in order, as one
# script: no agent, no judgement, the steps exactly as written. Exits with the
# first failing command's status.
set -euo pipefail
SKILL_MD="${1:-$(dirname "$0")/../SKILL.md}"
script="$(mktemp)"
{
  echo 'set -euo pipefail'
  awk '/^[[:space:]]*```bash[[:space:]]*$/ {on=1; n++; printf "echo \"=== SKILL.md block %d ===\"\n", n; next}
       /^[[:space:]]*```[[:space:]]*$/ && on {on=0; next}
       on {sub(/^   /, ""); print}' "$SKILL_MD"
} >"$script"
blocks=$(grep -c '^echo "=== SKILL.md block' "$script")
[ "$blocks" -ge 8 ] || { echo "FAIL: only $blocks bash blocks in $SKILL_MD"; exit 1; }
bash "$script"
echo "OK: all $blocks SKILL.md blocks ran"
