# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#796] examples/max_table/: the table-ceiling configs of the WCET
campaign (docs/PERFORMANCE.md).

* each diagnostics_config.yaml is exactly what tools/gen_max_table_config.py
  writes from its example's own yaml today (a changed example yaml fails
  here until max_table is regenerated);
* it has UDS_MAX_DID_COUNT DIDs and UDS_MAX_DTC_COUNT DTCs, the ceiling of
  core/uds_types.h and tools/codegen.py;
* its committed generated/ is from that yaml: the counts, the ECU name and
  every DID id are in the generated sources.
"""

from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

import pytest
import yaml

ROOT = Path(__file__).resolve().parent.parent
GEN = ROOT / "tools" / "gen_max_table_config.py"
APPS = ["safeboot_ecu", "basic_ecu_doip"]


def _define(text: str, name: str) -> str:
    m = re.search(rf"#define\s+{name}\s+\(?\"?([^\"\)\s]+)", text)
    assert m, f"{name} not in generated_config.h"
    return m.group(1)


def test_ceiling_matches_core_and_codegen() -> None:
    types = (ROOT / "core" / "uds_types.h").read_text(encoding="utf-8")
    codegen = (ROOT / "tools" / "codegen.py").read_text(encoding="utf-8")
    sys.path.insert(0, str(GEN.parent))
    import gen_max_table_config as g
    assert re.search(rf"#define UDS_MAX_DID_COUNT\s+\({g.MAX_DIDS}U\)", types)
    assert re.search(rf"#define UDS_MAX_DTC_COUNT\s+\({g.MAX_DTCS}U\)", types)
    assert re.search(rf"^MAX_DID_COUNT\s*=\s*{g.MAX_DIDS}\b", codegen, re.M)
    assert re.search(rf"^MAX_DTC_COUNT\s*=\s*{g.MAX_DTCS}\b", codegen, re.M)


@pytest.mark.parametrize("app", APPS)
def test_yaml_is_the_generator_output(app: str, tmp_path: Path) -> None:
    out = tmp_path / "max_table" / app / "diagnostics_config.yaml"
    out.parent.mkdir(parents=True)
    r = subprocess.run(
        [sys.executable, str(GEN), "--base", str(ROOT / "examples" / app / "diagnostics_config.yaml"),
         "--out", str(out)],
        capture_output=True, text=True, cwd=ROOT)
    assert r.returncode == 0, r.stderr
    committed = ROOT / "examples" / "max_table" / app / "diagnostics_config.yaml"
    fresh, kept = out.read_text(encoding="utf-8"), committed.read_text(encoding="utf-8")
    # authentication.root_pem is written relative to the output's directory:
    # compare the file it names, then the rest as text.
    pem = re.compile(r"^(\s*root_pem:\s*)(\S+)$", re.M)
    fp, kp = pem.search(fresh), pem.search(kept)
    assert (fp is None) == (kp is None)
    if fp:
        assert (out.parent / fp.group(2)).resolve() == (committed.parent / kp.group(2)).resolve()
        fresh, kept = pem.sub(r"\1-", fresh), pem.sub(r"\1-", kept)
    assert fresh == kept, (
        f"{committed.relative_to(ROOT)} is stale: run tools/gen_max_table_config.py and "
        "regenerate its generated/ (examples/max_table/README.md)")


@pytest.mark.parametrize("app", APPS)
def test_generated_is_from_the_yaml(app: str) -> None:
    d = ROOT / "examples" / "max_table" / app
    cfg = yaml.safe_load((d / "diagnostics_config.yaml").read_text(encoding="utf-8"))
    assert len(cfg["dids"]) == 64 and len(cfg["dtcs"]) == 128
    gen = (d / "generated" / "generated_config.h").read_text(encoding="utf-8")
    assert _define(gen, "GEN_DID_COUNT") == "64U"
    assert _define(gen, "GEN_DTC_COUNT") == "128U"
    assert _define(gen, "GEN_ECU_NAME") == cfg["metadata"]["ecu_name"]
    handlers = (d / "generated" / "did_handlers.c").read_text(encoding="utf-8").upper()
    missing = [x["id"] for x in cfg["dids"] if f"0X{int(str(x['id']), 16):04X}" not in handlers]
    assert not missing, f"DIDs of the yaml not in generated/did_handlers.c: {missing}"
