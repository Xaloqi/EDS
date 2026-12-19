#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""Export the PDX of every example and run `odx validate --strict` on each.

odx-rs (https://docs.rs/odx-rs, MIT, `cargo install odx-rs`) applies a partial
ISO 22901-1 profile: its own subset of the Annex B checker rules plus PDX
structure checks. It does not run the Annex C schema, so a pass here is not a
schema validation. It complements tests/test_odx_checker_rules.py (our own 20
rules); the two sets overlap on 14 rules and each has rules the other lacks.

Usage: odx_rs_validate.py [--odx PATH]   (needs odxtools: tools/requirements-odx.txt)
Exit status 0 if every PDX reports no error and no warning.
"""
import argparse
import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--odx", default="odx", help="the odx-rs executable")
    args = ap.parse_args()
    import codegen
    import odx_export

    names = sorted(p.parent.name for p in (ROOT / "examples").glob("*/diagnostics_config.yaml"))
    bad = 0
    with tempfile.TemporaryDirectory() as tmp:
        for name in names:
            cfg = codegen.load_config(ROOT / "examples" / name / "diagnostics_config.yaml")
            codegen.validate_config(cfg)
            pdx = pathlib.Path(tmp) / f"{name}.pdx"
            odx_export.write_pdx(codegen.build_description(cfg), str(pdx))
            run = subprocess.run([args.odx, "validate", str(pdx), "--strict"],
                                 capture_output=True, text=True)
            ok = run.returncode == 0
            print(f"{'PASS' if ok else 'FAIL'}: {name}: {run.stdout.strip().splitlines()[-1] if run.stdout.strip() else run.stderr.strip()}")
            if not ok:
                print(run.stdout)
                bad += 1
    print(f"{'PASS' if not bad else 'FAIL'}: {len(names) - bad}/{len(names)} PDX")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
