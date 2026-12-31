#!/usr/bin/env python3
"""Check that the TestLab campaigns shipped in examples/ still run (EDS#883).

Every YAML under examples/ with a top-level `jobs:` is checked with the installed xaloqi-tester:

  * --dry-run: TestLab accepts every action and key;
  * a campaign inside a diagnostics_config.yaml also runs on the simulator (--virtual --sim-from-config) and must pass.
    Separate campaign files do not: they have their own CI jobs, and some need the firmware.

A campaign with an action that the installed tester does not know is skipped with a warning (the pin is behind it).
--dry-run of a skipped file would say the same thing, so the warning names the actions.

Usage: python3 scripts/check_example_campaigns.py [EDS_ROOT]   Exit 0 when all checked campaigns are good.
"""
import subprocess
import sys
from pathlib import Path

import yaml
from xaloqi.runner import VALID_ACTIONS


def config_for(campaign, examples):
    """The YAML itself if it describes an ECU, else the nearest one above it, else a joint's."""
    if campaign.name == "diagnostics_config.yaml":
        return campaign
    for parent in campaign.parents:
        found = [parent / "diagnostics_config.yaml", *sorted(parent.glob("joint*/diagnostics_config.yaml"))]
        found = [f for f in found if f.is_file()]
        if found:
            return found[0]
        if parent == examples:
            return None


def run(args):
    res = subprocess.run([sys.executable, "-m", "xaloqi.runner", *map(str, args)],
                         capture_output=True, text=True, timeout=120)
    return res.returncode, res.stdout + res.stderr


def main(argv):
    root = Path(argv[1] if len(argv) > 1 else Path(__file__).resolve().parent.parent)
    examples = root / "examples"
    checked, failed = 0, 0
    for path in sorted(examples.rglob("*.yaml")):
        data = yaml.safe_load(path.read_text(encoding="utf-8")) if "\njobs:" in path.read_text(encoding="utf-8") else None
        if not isinstance(data, dict) or not data.get("jobs"):
            continue
        name = path.relative_to(root)
        actions = {s.get("action") for j in data["jobs"].values() for s in j.get("steps", [])}
        # The tester's own list would refuse a typo here too; only actions it may gain later are skipped.
        new = actions & {"inject_fault", "await_ecu"} - set(VALID_ACTIONS)
        if new:
            print(f"::warning::{name}: SKIPPED, the installed xaloqi-tester has no {', '.join(sorted(new))}")
            continue
        config = config_for(path, examples)
        base = ["--config", config, "--all"] + ([] if config == path else ["--campaign", path])
        runs = [["--dry-run"]] + ([["--virtual", "--sim-from-config"]] if config == path else [])
        for extra in runs:
            rc, out = run(base + extra)
            print(f"{'PASS' if rc == 0 else 'FAIL'}  {name}  {' '.join(extra)}")
            if rc != 0:
                failed += 1
                print(out)
        checked += 1
    if not checked:
        print("FAIL: no campaign found under examples/")
    return 1 if failed or not checked else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
