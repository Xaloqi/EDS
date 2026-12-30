# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""The ODX export against the ISO 22901-1 Annex B checker rules we can check.

tests/odx_checker_rules.py implements the rules whose elements the export
emits (our wording, rule ids B<n>). Every example's PDX must produce no
finding. This is not a schema validation and not the whole rule list; see the
module docstring. Each rule also has a mutation case here so a rule that stops
firing is noticed.
"""
from __future__ import annotations

import importlib.util
import sys
import zipfile
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import odx_checker_rules as rules  # noqa: E402

_REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(_REPO_ROOT / "tools"))
_EXAMPLES = sorted(p.parent.name for p in (_REPO_ROOT / "examples").glob("*/diagnostics_config.yaml"))
_HAVE_ODXTOOLS = sys.version_info >= (3, 10) and importlib.util.find_spec("odxtools") is not None
needs_odxtools = pytest.mark.skipif(not _HAVE_ODXTOOLS, reason="odxtools not installed (tools/requirements-odx.txt)")


def _wrap(body: str) -> dict[str, bytes]:
    xml = ('<?xml version="1.0"?><ODX xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance">'
           f"<DIAG-LAYER-CONTAINER>{body}</DIAG-LAYER-CONTAINER></ODX>")
    return {"x.odx-d": xml.encode()}


def _ids(files: dict[str, bytes]) -> set[str]:
    return {r for r, _ in rules.check_pdx_files(files)}


def _dop(coded: str, phys: str, cat: str, extra: str = "", name: str = "D") -> str:
    return (f'<DATA-OBJECT-PROP><SHORT-NAME>{name}</SHORT-NAME><COMPU-METHOD><CATEGORY>{cat}</CATEGORY>{extra}</COMPU-METHOD>'
            f'<DIAG-CODED-TYPE BASE-DATA-TYPE="{coded}" xsi:type="STANDARD-LENGTH-TYPE"><BIT-LENGTH>8</BIT-LENGTH></DIAG-CODED-TYPE>'
            f'<PHYSICAL-TYPE BASE-DATA-TYPE="{phys}"/></DATA-OBJECT-PROP>')


@needs_odxtools
@pytest.mark.parametrize("name", _EXAMPLES)
def test_example_pdx_has_no_checker_rule_finding(name: str, tmp_path: Path) -> None:
    import codegen
    import odx_export
    cfg = codegen.load_config(_REPO_ROOT / "examples" / name / "diagnostics_config.yaml")
    codegen.validate_config(cfg)
    path = tmp_path / f"{name}.pdx"
    odx_export.write_pdx(codegen.build_description(cfg), str(path))
    with zipfile.ZipFile(path) as z:
        files = {n: z.read(n) for n in z.namelist() if ".odx" in n}
    assert files
    assert rules.check_pdx_files(files) == []


@needs_odxtools
def test_a_did_with_fields_in_a_snapshot_is_one_structure(tmp_path: Path) -> None:
    """[EDS#875] 0x22 and the DTC snapshot use the same STRUCTURE, not a copy with the same ID."""
    import codegen
    import odx_export
    cfg = codegen.load_config(_REPO_ROOT / "examples" / "bms_ecu" / "diagnostics_config.yaml")
    in_snapshot = {d for s in cfg["dtc_snapshots"] for d in s["dids"]}
    did = next(d for d in cfg["dids"] if d["id"] in in_snapshot and d["data_length"] == 2)
    did["encoding"] = {"fields": [{"name": "A", "type": "uint8"}, {"name": "B", "type": "uint8"}]}
    codegen.validate_config(cfg)
    path = tmp_path / "fields.pdx"
    odx_export.write_pdx(codegen.build_description(cfg), str(path))
    with zipfile.ZipFile(path) as z:
        files = {f: z.read(f) for f in z.namelist() if ".odx" in f}
    name = b"<SHORT-NAME>STRUCT_" + did["name"].encode() + b"</SHORT-NAME>"
    assert sum(data.count(name) for data in files.values()) == 1
    assert rules.check_pdx_files(files) == []


@pytest.mark.parametrize("body,rule", [
    (_dop("A_UINT32", "A_UNICODE2STRING", "IDENTICAL"), "B59"),
    (_dop("A_BYTEFIELD", "A_BYTEFIELD", "LINEAR"), "B60"),
    (_dop("A_UINT32", "A_UINT32", "TEXTTABLE"), "B61"),
    (_dop("A_UINT32", "A_UINT32", "LINEAR",
          "<COMPU-INTERNAL-TO-PHYS><COMPU-SCALES><COMPU-SCALE><COMPU-RATIONAL-COEFFS><COMPU-NUMERATOR>"
          "<V>0</V><V>1</V><V>2</V></COMPU-NUMERATOR></COMPU-RATIONAL-COEFFS></COMPU-SCALE></COMPU-SCALES>"
          "</COMPU-INTERNAL-TO-PHYS>"), "B165"),
    ('<DTC-DOP><SHORT-NAME>T</SHORT-NAME><DIAG-CODED-TYPE BASE-DATA-TYPE="A_UINT32"/>'
     '<PHYSICAL-TYPE BASE-DATA-TYPE="A_INT32"/></DTC-DOP>', "B38"),
    ('<DTC-DOP><SHORT-NAME>T</SHORT-NAME><PHYSICAL-TYPE BASE-DATA-TYPE="A_UINT32"/><DTCS>'
     '<DTC><SHORT-NAME>a</SHORT-NAME><TROUBLE-CODE>1</TROUBLE-CODE></DTC>'
     '<DTC><SHORT-NAME>b</SHORT-NAME><TROUBLE-CODE>1</TROUBLE-CODE></DTC></DTCS></DTC-DOP>', "B18"),
    ('<DIAG-CODED-TYPE BASE-DATA-TYPE="A_BYTEFIELD" IS-HIGHLOW-BYTE-ORDER="true" xsi:type="MIN-MAX-LENGTH-TYPE"/>', "B42"),
    ('<DIAG-CODED-TYPE BASE-DATA-TYPE="A_BYTEFIELD" xsi:type="MIN-MAX-LENGTH-TYPE"><MIN-LENGTH>5</MIN-LENGTH>'
     '<MAX-LENGTH>2</MAX-LENGTH></DIAG-CODED-TYPE>', "B12"),
    ('<COMPU-SCALE><LOWER-LIMIT>5</LOWER-LIMIT><UPPER-LIMIT>2</UPPER-LIMIT></COMPU-SCALE>', "B122"),
    ('<COMPU-SCALE><LOWER-LIMIT INTERVAL-TYPE="OPEN">1</LOWER-LIMIT></COMPU-SCALE>', "B172"),
    ('<PARAM><DIAG-CODED-TYPE BASE-DATA-TYPE="A_UINT32"/><CODED-VALUE>xyz</CODED-VALUE></PARAM>', "B214"),
    ('<BASE-VARIANT><SHORT-NAME>B</SHORT-NAME><STATE-CHART><SEMANTIC>S</SEMANTIC></STATE-CHART>'
     '<STATE-CHART><SEMANTIC>S</SEMANTIC></STATE-CHART></BASE-VARIANT>', "B192"),
    ('<BASE-VARIANT><SHORT-NAME>B</SHORT-NAME></BASE-VARIANT>', "B39"),
    ('<X><PROTOCOL-SNREF SHORT-NAME="missing"/></X>', "B224"),
    ('<DATA-OBJECT-PROP><SHORT-NAME>D</SHORT-NAME><DIAG-CODED-TYPE BASE-DATA-TYPE="A_UINT32"/>'
     '<PHYSICAL-TYPE BASE-DATA-TYPE="A_INT32" DISPLAY-RADIX="HEX"/></DATA-OBJECT-PROP>', "B11"),
    ('<DIAG-CODED-TYPE BASE-DATA-TYPE="A_UINT32" xsi:type="MIN-MAX-LENGTH-TYPE"/>', "B114"),
    ('<DIAG-CODED-TYPE BASE-DATA-TYPE="A_UINT32" CONDENSED="true" xsi:type="STANDARD-LENGTH-TYPE"/>', "B213"),
    ('<ENV-DATA-DESC><ENV-DATA><SHORT-NAME>e</SHORT-NAME></ENV-DATA><ENV-DATA><SHORT-NAME>e</SHORT-NAME></ENV-DATA></ENV-DATA-DESC>', "B217"),
    ('<PARAMS><PARAM><SHORT-NAME>a</SHORT-NAME></PARAM><PARAM><SHORT-NAME>a</SHORT-NAME></PARAM></PARAMS>', "B56"),
    ('<REQUEST><SHORT-NAME>R</SHORT-NAME><PARAMS><PARAM SEMANTIC="SERVICE-ID"/><PARAM SEMANTIC="SERVICE-ID"/></PARAMS></REQUEST>', "B41"),
])
def test_each_rule_fires_on_a_broken_input(body: str, rule: str) -> None:
    assert rule in _ids(_wrap(body))


def test_a_clean_input_has_no_finding() -> None:
    assert rules.check_pdx_files(_wrap(_dop("A_UINT32", "A_UINT32", "IDENTICAL"))) == []
