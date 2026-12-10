# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#654] `io_control: true` on a YAML DID.

A DID the tester may control with SID 0x2F needs `source: app` (the application
holds the output and implements did_io_control_<name>()), a non-default
min_session and write_security_level 0 or 1 (0x2F is gated on a non-default
session and SecurityAccess level 1 in core/uds_access_table.c, and I/O control
uses the DID's write level), and an explicit data_length (the controlState
length). More io_control DIDs than the stack tracks at once is refused.

Until this change a YAML DID could not be I/O-controllable at all: codegen knew
no such key, so every generated example answered 0x2F with NRC 0x31.

Runs without the commercial templates: validation happens before rendering.
"""

import os
import subprocess
import sys
import textwrap
from pathlib import Path

_REPO_ROOT = Path(__file__).resolve().parent.parent
_CODEGEN = _REPO_ROOT / "tools" / "codegen.py"
sys.path.insert(0, str(_REPO_ROOT / "tools"))
import codegen  # noqa: E402

_BASE = textwrap.dedent(
    """\
    schema_version: 1
    metadata:
      ecu_name: "IoEcu"
      version: "1.0.0"
    timing:
      p2_server_max_ms: 25
      p2_star_server_max_ms: 5000
      s3_server_timeout_ms: 5000
    can:
      interface: vcan0
      rx_can_id: "0x7E0"
      tx_can_id: "0x7E8"
    dids:
    {dids}
    """
)


def _did(n: int = 0, *, io="true", source="app", session="extended", wlevel=1, length=1) -> str:
    lines = [
        f'  - id: "0x{0xA000 + n:04X}"',
        f'    name: "Output{n}"',
        '    access: ["read"]',
        f"    min_session: {session}",
        "    read_security_level: 0",
        f"    write_security_level: {wlevel}",
    ]
    if io is not None:
        lines.append(f"    io_control: {io}")
    if source:
        lines.append(f"    source: {source}")
    if length is not None:
        lines.append(f"    data_length: {length}")
    return "\n".join(lines)


def _run(tmp_path: Path, dids: str) -> subprocess.CompletedProcess:
    cfg = tmp_path / "diagnostics_config.yaml"
    cfg.write_text(_BASE.format(dids=dids), encoding="utf-8")
    env = dict(os.environ, XALOQI_LICENSE_SKIP="1")
    return subprocess.run(
        [sys.executable, str(_CODEGEN), "--config", str(cfg),
         "--out", str(tmp_path / "out"), "--dry-run", "--no-manifest"],
        capture_output=True, text=True, cwd=str(_REPO_ROOT), timeout=120, env=env,
    )


def _refused(tmp_path, dids, *needles):
    r = _run(tmp_path, dids)
    out = r.stdout + r.stderr
    assert r.returncode == 1, out
    for n in needles:
        assert n in out, f"{n!r} not in: {out}"


def test_valid_io_control_did_is_accepted(tmp_path):
    r = _run(tmp_path, _did())
    assert r.returncode == 0, r.stdout + r.stderr


def test_level_zero_and_programming_session_are_accepted(tmp_path):
    for kw in ({"wlevel": 0}, {"session": "programming"}):
        r = _run(tmp_path, _did(**kw))
        assert r.returncode == 0, (kw, r.stdout + r.stderr)


def test_io_control_false_is_a_plain_did(tmp_path):
    r = _run(tmp_path, _did(io="false", source="", session="default", wlevel=0))
    assert r.returncode == 0, r.stdout + r.stderr


def test_stub_source_is_refused(tmp_path):
    _refused(tmp_path, _did(source="stub"), "io_control", "source: app")
    _refused(tmp_path, _did(source=""), "io_control", "source: app")


def test_default_session_is_refused(tmp_path):
    _refused(tmp_path, _did(session="default", wlevel=0), "io_control", "non-default session")


def test_write_level_above_one_is_refused(tmp_path):
    _refused(tmp_path, _did(wlevel=2), "SID 0x2F", "write_security_level")


def test_missing_data_length_is_refused(tmp_path):
    _refused(tmp_path, _did(length=None), "io_control", "data_length")


def test_not_a_boolean_is_refused(tmp_path):
    r = _run(tmp_path, _did(io='"yes"'))
    out = r.stdout + r.stderr
    assert r.returncode == 1, out
    assert "io_control" in out


def test_more_than_the_tracked_maximum_is_refused(tmp_path):
    n = codegen.MAX_IO_CONTROL_DIDS
    ok = "\n".join(_did(i) for i in range(n))
    r = _run(tmp_path, ok)
    assert r.returncode == 0, r.stdout + r.stderr
    _refused(tmp_path, "\n".join(_did(i) for i in range(n + 1)),
             "io_control", str(codegen.MAX_IO_CONTROL_DIDS))


def test_context_carries_the_flag():
    cfg = {"dids": [
        {"id": "0xA000", "name": "A", "access": ["read"], "source": "app", "io_control": True},
        {"id": "0xA001", "name": "B", "access": ["read"]},
    ]}
    assert [d["io_control"] for d in codegen._build_did_list(cfg)] == [True, False]


def test_stack_bound_matches_the_codegen_limit():
    header = (_REPO_ROOT / "core" / "uds_io_control.h").read_text()
    assert f"EDS_IO_CONTROL_MAX_DIDS    ({codegen.MAX_IO_CONTROL_DIDS}U)" in header
