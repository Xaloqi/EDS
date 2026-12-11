# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#651] Codegen and the identification DIDs.

- 0xF186 is served by core (core/uds_core_dids.c); 0xF184 and 0xFF00 are
  reserved for the stack. A YAML entry for any of them is refused.
- 0xF18B, 0xF199, 0xF19B, 0xF19D are year-month-day dates (unsigned numeric,
  ASCII or BCD): a default_value that is no date, or a data_length under 3, is
  refused. Only the month and day are range-checked; the year is not.
- 0xF18F (RxSWIN) is a record of <length><regulation id><space><software id>
  entries in printable ASCII.

The values are chosen so that each is valid or invalid under the rule above and
nothing else; the standard's own year base and field widths are not checked.
"""

import os
import subprocess
import sys
import textwrap
from pathlib import Path

import pytest

_REPO_ROOT = Path(__file__).resolve().parent.parent
_CODEGEN = _REPO_ROOT / "tools" / "codegen.py"

_BASE = textwrap.dedent(
    """\
    schema_version: 1
    metadata:
      ecu_name: "IdEcu"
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
      - id: "0x4200"
        name: "SupplyVoltage_mV"
        data_length: 2
        access: ["read"]
        min_session: default
        read_security_level: 0
        write_security_level: 0
    {extra}
    """
)


def _did(did_id: str, length: int, default: str = "", source: str = "") -> str:
    lines = [
        f'  - id: "{did_id}"',
        f'    name: "Id_{did_id[2:]}"',
        f"    data_length: {length}",
        '    access: ["read"]',
        "    min_session: default",
    ]
    if default:
        lines.append(f'    default_value: "{default}"')
    if source:
        lines.append(f"    source: {source}")
    return "\n".join(lines)


def _run(tmp_path: Path, did_block: str) -> subprocess.CompletedProcess:
    cfg = tmp_path / "diagnostics_config.yaml"
    cfg.write_text(_BASE.format(extra=did_block), encoding="utf-8")
    env = dict(os.environ, XALOQI_LICENSE_SKIP="1")
    return subprocess.run(
        [sys.executable, str(_CODEGEN), "--config", str(cfg),
         "--out", str(tmp_path / "out"), "--dry-run", "--no-manifest"],
        capture_output=True, text=True, cwd=str(_REPO_ROOT), timeout=120, env=env,
    )


def _ok(tmp_path, block):
    r = _run(tmp_path, block)
    assert r.returncode == 0, r.stdout + r.stderr


def _refused(tmp_path, block, *needles):
    r = _run(tmp_path, block)
    out = r.stdout + r.stderr
    assert r.returncode == 1, out
    for n in needles:
        assert n in out, f"{n!r} not in: {out}"


# --- core-served DIDs ------------------------------------------------------

@pytest.mark.parametrize("did_id,length", [("0xF186", 1), ("0xF184", 8), ("0xFF00", 4)])
def test_core_served_did_is_refused(tmp_path, did_id, length):
    _refused(tmp_path, _did(did_id, length), "served by core", did_id)


@pytest.mark.parametrize("source", ["app", "stub"])
def test_f186_is_refused_whatever_its_source(tmp_path, source):
    _refused(tmp_path, _did("0xF186", 1, source=source), "served by core", "0xF186")


def test_f187_is_still_yaml(tmp_path):
    _ok(tmp_path, _did("0xF187", 11))


# --- date DIDs ---------------------------------------------------------------

@pytest.mark.parametrize("did_id", ["0xF18B", "0xF199", "0xF19B", "0xF19D"])
@pytest.mark.parametrize("value,why", [
    ("0x07EA0C09", "numeric, year 2026 in two bytes, month 12, day 9"),
    ("0x1A0C09", "numeric, one-byte year"),
    ("0x3230323631323039", "ASCII 20261209"),
    ("0x20261209", "BCD 2026-12-09"),
])
def test_valid_date_is_accepted(tmp_path, did_id, value, why):
    n = (len(value) - 2) // 2
    _ok(tmp_path, _did(did_id, n, value))


@pytest.mark.parametrize("value", ["0x07EA0D09", "0x07EA0C20", "0x07EA000A", "0x3230323631333039"])
def test_invalid_month_or_day_is_refused(tmp_path, value):
    n = (len(value) - 2) // 2
    _refused(tmp_path, _did("0xF18B", n, value), "year-month-day", "0xF18B")


def test_date_shorter_than_three_bytes_is_refused(tmp_path):
    _refused(tmp_path, _did("0xF199", 2), "year-month-day", "at least 3 bytes")


def test_app_sourced_date_only_needs_a_length(tmp_path):
    _ok(tmp_path, _did("0xF19D", 4, source="app"))


# --- F18F RxSWIN -----------------------------------------------------------

def _entry(text: str) -> bytes:
    return bytes([len(text)]) + text.encode("ascii")


def test_valid_rxswin_record_is_accepted(tmp_path):
    rec = _entry("R156 SW-1.2.3") + _entry("R155 CS-0.9")
    _ok(tmp_path, _did("0xF18F", len(rec), "0x" + rec.hex().upper()))


@pytest.mark.parametrize("rec,why", [
    (_entry("R156SW123"), "no space"),
    (_entry("R156 "), "empty software identification"),
    (_entry(" SW123"), "empty regulation identifier"),
    (bytes([9]) + b"R156 SW\x01\x02", "not printable"),
    (bytes([20]) + b"R156 SW12", "length byte longer than the record"),
    (_entry("R156 SW-1") + b"\x00", "trailing byte"),
])
def test_malformed_rxswin_record_is_refused(tmp_path, rec, why):
    _refused(tmp_path, _did("0xF18F", len(rec), "0x" + rec.hex().upper()),
             "RxSWIN", "0xF18F")


def test_rxswin_shorter_than_one_entry_is_refused(tmp_path):
    _refused(tmp_path, _did("0xF18F", 3), "RxSWIN", "data_length")


def test_app_sourced_rxswin_only_needs_a_length(tmp_path):
    _ok(tmp_path, _did("0xF18F", 24, source="app"))


# --- programming.fingerprint (EDS#651 I2) -----------------------------------
# Before I2 codegen ignored 'programming:' entirely, so every refusal below
# passed through and F184 was never served.

def _fp(body: str) -> str:
    # 'programming' is a top-level key; the {extra} slot sits under dids:, so
    # close that list first with a dedented block.
    return "\nprogramming:\n  fingerprint:\n" + textwrap.indent(textwrap.dedent(body), "    ")


_FP_OK = """\
    write_did: "0xF15A"
    length: 9
    security_level: 1
"""


def _run_top(tmp_path, top: str) -> subprocess.CompletedProcess:
    cfg = tmp_path / "diagnostics_config.yaml"
    cfg.write_text(_BASE.format(extra="") + top, encoding="utf-8")
    env = dict(os.environ, XALOQI_LICENSE_SKIP="1")
    return subprocess.run(
        [sys.executable, str(_CODEGEN), "--config", str(cfg),
         "--out", str(tmp_path / "out"), "--dry-run", "--no-manifest"],
        capture_output=True, text=True, cwd=str(_REPO_ROOT), timeout=120, env=env,
    )


def _fp_refused(tmp_path, body, *needles):
    r = _run_top(tmp_path, _fp(body))
    out = r.stdout + r.stderr
    assert r.returncode == 1, out
    for n in needles:
        assert n in out, f"{n!r} not in: {out}"


def test_fingerprint_is_accepted(tmp_path):
    r = _run_top(tmp_path, _fp(_FP_OK))
    assert r.returncode == 0, r.stdout + r.stderr


def test_fingerprint_context(tmp_path):
    sys.path.insert(0, str(_REPO_ROOT / "tools"))
    import codegen
    cfg = tmp_path / "c.yaml"
    cfg.write_text(_BASE.format(extra="") + _fp(_FP_OK), encoding="utf-8")
    loaded = codegen.load_config(cfg)
    codegen.validate_config(loaded)
    assert codegen._programming_fingerprint(loaded) == \
        {"write_did": 0xF15A, "length": 9, "security_level": 1}
    assert codegen.build_uds_init_context(loaded)["fingerprint"]["write_did"] == 0xF15A


@pytest.mark.parametrize("did", ["0xF184", "0xF186", "0xFF00"])
def test_fingerprint_write_did_cannot_be_a_core_did(tmp_path, did):
    _fp_refused(tmp_path, _FP_OK.replace("0xF15A", did), "write_did", did[2:].upper())


def test_fingerprint_write_did_cannot_also_be_a_yaml_did(tmp_path):
    _fp_refused(tmp_path, _FP_OK.replace("0xF15A", "0x4200"), "write_did", "dids[0]")


@pytest.mark.parametrize("length", [0, 256, '"9"'])
def test_fingerprint_length_is_checked(tmp_path, length):
    _fp_refused(tmp_path, _FP_OK.replace("length: 9", f"length: {length}"), "length")


def test_fingerprint_security_level_above_one_is_refused(tmp_path):
    _fp_refused(tmp_path, _FP_OK.replace("security_level: 1", "security_level: 3"),
                "security_level", "level 1")


def test_fingerprint_unknown_key_and_missing_did_are_refused(tmp_path):
    _fp_refused(tmp_path, _FP_OK + "    lenght: 9\n", "unknown key", "lenght")
    _fp_refused(tmp_path, _FP_OK.replace("    write_did: \"0xF15A\"\n", ""), "write_did", "no default")
