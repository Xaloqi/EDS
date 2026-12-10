# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""
[EDS#651] DID 0xF186 ActiveDiagnosticSession is served by the stack.

History: as a `source: stub` DID it always read its backing store (0x00,
EDS#636), so the safeboot examples served it from application code. Since
EDS#651 core/uds_core_dids.c answers it in every example, from the session
state. What this file keeps checking, statically:

- no example's YAML declares 0xF186 (codegen refuses it), and
- no example's application code carries an F186 handler any more.

The runtime proof (22 F1 86 in the default, extended and programming sessions
on native_sim) is scripts/e2e_core_dids.py, run by the CI job that builds
examples/basic_ecu; the host unit tests are tests/unit_runnable/test_service_0x22.c
(tc019 to tc021) and tests/test_codegen_identification_dids.py.
"""

from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
EXAMPLES = sorted(p.parent for p in (ROOT / "examples").glob("*/diagnostics_config.yaml"))


def test_examples_exist():
    assert EXAMPLES, "no example found; the glob is wrong"


def test_no_example_declares_f186_in_yaml():
    for example in EXAMPLES:
        cfg = yaml.safe_load((example / "diagnostics_config.yaml").read_text())
        ids = {str(d.get("id", "")).upper() for d in (cfg.get("dids") or [])}
        assert "0XF186" not in ids, (
            f"{example.name}: 0xF186 is served by core (core/uds_core_dids.c); "
            "codegen refuses a YAML entry for it")


def test_no_example_carries_an_f186_handler():
    for example in EXAMPLES:
        for src in (example / "src").glob("*.c"):
            assert "did_read_activediagnosticsession" not in src.read_text(), (
                f"{src.relative_to(ROOT)}: the application no longer implements F186")


def test_core_serves_f186():
    text = (ROOT / "core" / "uds_core_dids.c").read_text()
    assert "uds_session_get_active" in text, "the F186 read must take the session from the session state"
