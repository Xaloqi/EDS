#!/usr/bin/env python3
"""validate.py <diagnostics_config.yaml>: the checks the free tools can make.

Structure (sections, CAN IDs, DIDs unique and well-formed), then the free
tester builds its simulator from the YAML and runs a campaign made from it
(see make_campaign.py). Codegen's own validation and safety rules are part of
the licensed toolchain (tools/config_parser.py, tools/codegen.py): not run here.
"""
import subprocess
import sys
import tempfile
from pathlib import Path

import yaml

HERE = Path(__file__).resolve().parent
SESSIONS = ("default", "extended", "programming")


def check(cfg: dict) -> list:
    errs = []
    for sec in ("can", "dids"):
        if sec not in cfg:
            errs.append(f"missing section '{sec}:'")
    can = cfg.get("can") or {}
    for key in ("rx_can_id", "tx_can_id"):
        try:
            v = int(str(can.get(key)), 0)
            if not 0 <= v <= 0x7FF:
                errs.append(f"can.{key} {v:#x} is not an 11-bit CAN ID")
        except ValueError:
            errs.append(f"can.{key} missing or not a number: {can.get(key)!r}")
    seen = set()
    for i, d in enumerate(cfg.get("dids") or []):
        where = f"dids[{i}]"
        try:
            did = int(str(d.get("id")), 0)
            if not 0 <= did <= 0xFFFF:
                raise ValueError
        except ValueError:
            errs.append(f"{where}: id {d.get('id')!r} is not a 16-bit number")
            continue
        if did in seen:
            errs.append(f"{where}: DID {did:#06x} defined twice")
        seen.add(did)
        if d.get("min_session", "default") not in SESSIONS:
            errs.append(f"{where}: min_session {d.get('min_session')!r} not one of {SESSIONS}")
        if not set(d.get("access") or []) <= {"read", "write"} or not d.get("access"):
            errs.append(f"{where}: access must be a list of read/write")
    return errs


def main() -> int:
    path = Path(sys.argv[1])
    cfg = yaml.safe_load(path.read_text())
    errs = check(cfg if isinstance(cfg, dict) else {})
    if errs:
        print(f"FAIL: {path}")
        for e in errs:
            print("  " + e)
        return 1
    print(f"OK: structure ({len(cfg['dids'])} DIDs)")
    with tempfile.TemporaryDirectory() as tmp:
        campaign = Path(tmp) / "smoke.yaml"
        subprocess.run([sys.executable, str(HERE / "make_campaign.py"), str(path), str(campaign)], check=True)
        rc = subprocess.run(["testlab-run", "--config", str(path), "--campaign", str(campaign),
                             "--all", "--virtual", "--sim-from-config"]).returncode
    print("OK: the free tester's simulator, built from this YAML, answers every readable DID"
          if rc == 0 else "FAIL: the campaign made from this YAML failed against its simulator")
    return rc


if __name__ == "__main__":
    sys.exit(main())
