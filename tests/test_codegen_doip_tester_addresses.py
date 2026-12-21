"""ecu.doip.tester_addresses: validation and template context (EDS#773).

Accept-all stays the default. An optional list of tester source addresses or
ranges switches the routing-activation check on (ISO 13400-2:2025 Figure 23,
Table 56, DoIP-059). codegen validates the list and hands the templates a
doip_tester_ranges context: None without a list (and for a CAN-only ECU),
otherwise the inclusive ranges, in the order written.
"""
from __future__ import annotations

import os
import subprocess
import sys
import textwrap
from pathlib import Path

import pytest
import yaml

_REPO_ROOT = Path(__file__).resolve().parent.parent
_CODEGEN = _REPO_ROOT / "tools" / "codegen.py"
sys.path.insert(0, str(_REPO_ROOT / "tools"))

_BASE = textwrap.dedent(
    """\
    schema_version: 1
    metadata:
      ecu_name: "TesterListECU"
      version: "1.0.0"
    timing:
      p2_server_max_ms: 25
      p2_star_server_max_ms: 5000
      s3_server_timeout_ms: 5000
    ecu:
      transport: {transport}
      doip:
        logical_address: "0xE400"
    {testers}
    dids:
      - id: "0xF190"
        name: "Vehicle Identification Number"
        data_length: 17
        access: ["read"]
        min_session: default
        read_security_level: 0
    """
)


def _text(transport: str = "doip", testers: str = "") -> str:
    t = textwrap.indent(testers, "    ") if testers else ""
    return _BASE.format(transport=transport, testers=t)


def _ctx(transport: str = "doip", testers: str = ""):
    import codegen
    cfg = yaml.safe_load(_text(transport, testers))
    return codegen.build_uds_init_context(cfg)["doip_tester_ranges"]


def _codegen(tmp_path: Path, cfg_text: str) -> subprocess.CompletedProcess:
    cfg = tmp_path / "diagnostics_config.yaml"
    cfg.write_text(cfg_text, encoding="utf-8")
    env = dict(os.environ, XALOQI_LICENSE_SKIP="1")
    return subprocess.run(
        [sys.executable, str(_CODEGEN), "--config", str(cfg),
         "--out", str(tmp_path / "out"), "--dry-run", "--no-manifest"],
        capture_output=True, text=True, cwd=str(_REPO_ROOT), timeout=120, env=env,
    )


def test_no_list_is_accept_all() -> None:
    assert _ctx() is None


def test_can_only_ecu_has_no_list() -> None:
    assert _ctx(transport="can") is None


def test_addresses_and_ranges() -> None:
    ctx = _ctx(testers='tester_addresses: ["0x0E00", "0x0E80-0x0EFF", 3584]\n')
    assert ctx == [
        {"first": 0x0E00, "last": 0x0E00},
        {"first": 0x0E80, "last": 0x0EFF},
        {"first": 3584, "last": 3584},
    ]


def test_both_transports_also_get_the_list() -> None:
    assert _ctx(transport="both", testers='tester_addresses: ["0x0E00"]\n') == [
        {"first": 0x0E00, "last": 0x0E00}]


@pytest.mark.parametrize("entries,why", [
    ("[]", "empty"),
    ("\"0x0E00\"", "must be a list"),
    ("[\"0x0E80-0x0E00\"]", "above the last"),
    ("[\"0x10000\"]", "16-bit"),
    ("[\"tester\"]", "not an address"),
    ("[\"0x0E00-0x0E10-0x0E20\"]", "not an address"),
    ("[" + ", ".join(f"\"0x{0x0E00 + i:04X}\"" for i in range(17)) + "]", "at most 16"),
])
def test_bad_lists_are_refused(tmp_path: Path, entries: str, why: str) -> None:
    r = _codegen(tmp_path, _text(testers=f"tester_addresses: {entries}\n"))
    assert r.returncode != 0, r.stdout
    assert "tester_addresses" in (r.stdout + r.stderr)
    assert why in (r.stdout + r.stderr), (why, r.stdout, r.stderr)
