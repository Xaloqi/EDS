#!/usr/bin/env python3
"""make_campaign.py <diagnostics_config.yaml> <out.yaml>: a smoke campaign from the YAML.

Reads every readable DID in its session: default first, then extended.
Programming-session DIDs are left out (that session usually needs security access).
"""
import sys

import yaml

cfg = yaml.safe_load(open(sys.argv[1]))
by = {"default": [], "extended": []}
for d in cfg.get("dids") or []:
    if "read" in (d.get("access") or []) and d.get("min_session", "default") in by:
        by[d.get("min_session", "default")].append(str(d["id"]))
steps = [{"action": "tester_present"}]
steps += [{"action": "read_did", "did": did} for did in by["default"]]
if by["extended"]:
    steps.append({"action": "session", "value": "extended"})
    steps += [{"action": "read_did", "did": did} for did in by["extended"]]
    steps.append({"action": "session", "value": "default"})
campaign = {"jobs": {"smoke": {"description": "Every readable DID in its session",
                               "on_failure": "continue", "steps": steps}}}
with open(sys.argv[2], "w") as fh:
    yaml.safe_dump(campaign, fh, sort_keys=False)
print(f"campaign: {len(steps)} steps -> {sys.argv[2]}")
