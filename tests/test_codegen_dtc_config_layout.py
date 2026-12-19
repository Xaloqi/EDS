"""dtc_config.h context carries the DTC data layout (Xaloqi/EDS-toolchain EDS#769).

The host harness registers the DTCs from dtc_config.h and, since EDS#769, the
snapshot / extended-data layout too, as the generated uds_init.c does. Both
templates are fed the same layout by `_dtc_data_layout()`.

Run:  pytest tests/test_codegen_dtc_config_layout.py -v
"""
from __future__ import annotations

import sys
from pathlib import Path

import yaml

_REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(_REPO_ROOT / "tools"))
import codegen  # noqa: E402


def _cfg(example: str) -> dict:
    return yaml.safe_load((_REPO_ROOT / "examples" / example / "diagnostics_config.yaml").read_text())


def test_dtc_config_context_has_the_layout_uds_init_has() -> None:
    cfg = _cfg("robot_joint_controller_ecu")
    layout = codegen.build_dtc_config_context(cfg)["dtc_data"]
    assert layout is not None
    assert layout == codegen.build_uds_init_context(cfg)["dtc_data"]
    assert layout["snapshots"] and layout["extdata"]


def test_dtc_config_context_has_no_layout_without_records() -> None:
    assert codegen.build_dtc_config_context(_cfg("basic_ecu"))["dtc_data"] is None
