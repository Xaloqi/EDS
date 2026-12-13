"""
tests/test_codegen_encoding.py — the optional typed description of a DID,
a routine's parameters/results and a DTC's text.

`encoding:` is description only. These tests pin (1) every refusal, (2) that
each type is accepted, (3) that the C-side builders return the same thing with
and without it, (4) that the shipped examples' encodings are valid and say
what their descriptions already said.

Runs without the commercial templates: validation happens before rendering.

Run:  pytest tests/test_codegen_encoding.py -v
"""

from __future__ import annotations

import copy
import os
import re
import subprocess
import sys
import textwrap
from pathlib import Path

import pytest
import yaml

_REPO_ROOT = Path(__file__).resolve().parent.parent
_CODEGEN = _REPO_ROOT / "tools" / "codegen.py"

sys.path.insert(0, str(_REPO_ROOT / "tools"))
import codegen  # noqa: E402
import config_parser  # noqa: E402


def _cfg(did_extra: dict | None = None, **top) -> dict:
    did = {"id": "0x4200", "name": "Temp", "access": ["read"], "data_length": 1}
    did.update(did_extra or {})
    cfg = {"schema_version": 1, "metadata": {"ecu_name": "E", "version": "1"},
           "dids": [did]}
    cfg.update(top)
    return cfg


def _enc(enc: dict, data_length: int = 1) -> dict:
    return _cfg({"data_length": data_length, "encoding": enc})


def _errors(cfg: dict) -> list:
    return codegen.encoding_errors(cfg)


# ── accepted ─────────────────────────────────────────────────────────────────

@pytest.mark.parametrize("enc,dl", [
    ({"type": "uint8"}, 1),
    ({"type": "uint16"}, 2),
    ({"type": "uint32", "byte_order": "little"}, 4),
    ({"type": "int8", "offset": -40, "unit": "degC"}, 1),
    ({"type": "int16", "scale": 0.01, "unit": "rpm"}, 2),
    ({"type": "int32", "scale": 0.001, "unit": "deg"}, 4),
    ({"type": "float32", "byte_order": "big"}, 4),
    ({"type": "ascii"}, 17),
    ({"type": "bytes"}, 6),
    ({"type": "enum", "values": {0: "IDLE", 1: "RUN"}}, 1),
    ({"type": "enum", "values": {0x100: "BIG"}, "byte_order": "little"}, 2),
    ({"type": "bitfield", "bits": {0: "ENABLED", 2: "FAULT_ACTIVE"}}, 1),
    ({"type": "bitfield", "bits": {15: "TOP"}}, 2),
    ({"fields": [{"name": "a", "type": "uint16", "scale": 0.1, "unit": "V"},
                 {"name": "mode", "type": "enum", "length": 1, "values": {0: "OFF"}},
                 {"name": "tag", "type": "ascii", "length": 3},
                 {"name": "raw", "type": "bytes", "length": 2}]}, 8),
])
def test_valid_encodings(enc: dict, dl: int) -> None:
    cfg = _enc(enc, dl)
    assert _errors(cfg) == []
    assert config_parser.validate_config(cfg) == []


def test_untyped_did_is_unchanged() -> None:
    assert _errors(_cfg()) == []


def test_routine_parameters_and_results_and_dtc_text_accepted() -> None:
    cfg = _cfg(
        routines=[{"id": "0xFF00", "name": "R", "parameters": [
            {"name": "target", "type": "int32", "scale": 0.001, "unit": "deg"}],
            "results": [{"name": "done", "type": "bitfield", "length": 1,
                         "bits": {0: "DONE"}}]}],
        dtcs=[{"code": "0xA00101", "description": "long text", "text": "OverTemp"}],
    )
    assert _errors(cfg) == []


# ── refused ──────────────────────────────────────────────────────────────────

_REFUSED = [
    # (id, config, text the message must contain)
    ("width-vs-data_length", _enc({"type": "uint16"}, 4), "data_length is 4"),
    ("width-vs-data_length-float", _enc({"type": "float32"}, 2), "data_length is 2"),
    ("no-data_length", _cfg({"data_length": None, "encoding": {"type": "uint8"}}),
     "needs 'data_length'"),
    ("unknown-type", _enc({"type": "uint64"}, 8), "'type' must be one of"),
    ("missing-type", _enc({"unit": "V"}), "'type' must be one of"),
    ("scale-zero", _enc({"type": "uint8", "scale": 0}), "'scale' is 0"),
    ("scale-bool", _enc({"type": "uint8", "scale": True}), "'scale' must be"),
    ("offset-text", _enc({"type": "uint8", "offset": "40"}), "'offset' must be"),
    ("unit-empty", _enc({"type": "uint8", "unit": " "}), "'unit' must be"),
    ("scale-on-enum", _enc({"type": "enum", "values": {0: "A"}, "scale": 2}),
     "only applies to the numeric types"),
    ("unit-on-ascii", _enc({"type": "ascii", "unit": "V"}, 4),
     "only applies to the numeric types"),
    ("bad-byte-order", _enc({"type": "uint16", "byte_order": "mixed"}, 2),
     "'byte_order' must be"),
    ("byte-order-on-ascii", _enc({"type": "ascii", "byte_order": "big"}, 4),
     "no meaning for ascii"),
    ("enum-value-too-big", _enc({"type": "enum", "values": {256: "X"}}),
     "does not fit in 1 byte"),
    ("enum-value-negative", _enc({"type": "enum", "values": {-1: "X"}}),
     "integer >= 0"),
    ("enum-no-values", _enc({"type": "enum"}), "needs 'values'"),
    ("enum-duplicate-name", _enc({"type": "enum", "values": {0: "A", 1: "A"}}),
     "enum name 'A'"),
    ("enum-wider-than-4", _enc({"type": "enum", "values": {0: "A"}}, 5),
     "1 to 4 bytes"),
    ("bit-index-too-high", _enc({"type": "bitfield", "bits": {8: "X"}}),
     "bit index 8 is outside"),
    ("bit-index-too-high-2byte", _enc({"type": "bitfield", "bits": {16: "X"}}, 2),
     "bit index 16 is outside"),
    ("bits-no-bits", _enc({"type": "bitfield"}), "needs 'bits'"),
    ("bit-duplicate-name", _enc({"type": "bitfield", "bits": {0: "A", 1: "A"}}),
     "bit name 'A'"),
    ("values-on-uint", _enc({"type": "uint8", "values": {0: "A"}}),
     "only applies to type enum"),
    ("fields-sum-short", _enc({"fields": [{"name": "a", "type": "uint8"},
                                          {"name": "b", "type": "uint8"}]}, 3),
     "add up to 2 byte(s) but data_length is 3"),
    ("fields-sum-long", _enc({"fields": [{"name": "a", "type": "uint32"}]}, 2),
     "add up to 4 byte(s) but data_length is 2"),
    ("fields-duplicate-name", _enc({"fields": [{"name": "a", "type": "uint8"},
                                               {"name": "a", "type": "uint8"}]}, 2),
     "duplicate field name 'a'"),
    ("field-no-name", _enc({"fields": [{"type": "uint8"}]}), "'name' must be an identifier"),
    ("field-sized-without-length", _enc({"fields": [{"name": "t", "type": "ascii"}]}, 2),
     "needs 'length'"),
    ("field-length-contradicts-type",
     _enc({"fields": [{"name": "a", "type": "uint16", "length": 4}]}, 4), "'length' is 4"),
    ("fields-empty", _enc({"fields": []}), "non-empty list"),
    ("fields-with-type", _enc({"type": "uint8", "fields": [{"name": "a", "type": "uint8"}]}),
     "cannot be combined"),
    ("nested-fields", _enc({"fields": [{"name": "a", "type": "uint8",
                                        "fields": []}]}), "cannot hold 'fields'"),
    ("unknown-key", _enc({"type": "uint8", "scal": 2}), "unknown key(s) ['scal']"),
    ("name-on-did-encoding", _enc({"type": "uint8", "name": "x"}), "belongs on a field"),
    ("not-a-mapping", _enc("uint8"), "must be a mapping"),
    ("routine-param-bad-type",
     _cfg(routines=[{"id": "0xFF00", "name": "R",
                     "parameters": [{"name": "p", "type": "nope"}]}]),
     "routines[0] (0xFF00): parameters[0]: 'type' must be one of"),
    ("routine-result-dup-name",
     _cfg(routines=[{"id": "0xFF00", "name": "R", "results": [
         {"name": "p", "type": "uint8"}, {"name": "p", "type": "uint8"}]}]),
     "results[1]: duplicate field name"),
    ("routine-params-not-list",
     _cfg(routines=[{"id": "0xFF00", "name": "R", "parameters": {"p": "uint8"}}]),
     "non-empty list"),
    ("dtc-text-empty", _cfg(dtcs=[{"code": "0xA00101", "description": "d", "text": ""}]),
     "'text' must be"),
    ("dtc-text-too-long",
     _cfg(dtcs=[{"code": "0xA00101", "description": "d", "text": "x" * 129}]),
     "'text' must be"),
]


@pytest.mark.parametrize("cfg,needle", [(c, n) for _, c, n in _REFUSED],
                         ids=[i for i, _, _ in _REFUSED])
def test_refused(cfg: dict, needle: str) -> None:
    errors = _errors(cfg)
    assert any(needle in e for e in errors), errors
    # config_parser reports the same problems
    assert any(needle in e for e in config_parser.validate_config(cfg)), errors


def test_codegen_exits_1_with_the_message(tmp_path: Path) -> None:
    text = textwrap.dedent("""\
        schema_version: 1
        metadata: {ecu_name: "E", version: "1.0.0"}
        timing: {p2_server_max_ms: 25, p2_star_server_max_ms: 5000, s3_server_timeout_ms: 5000}
        dids:
          - id: "0x4200"
            name: "Temp"
            access: ["read"]
            data_length: 4
            encoding: {type: uint16}
        """)
    cfg = tmp_path / "diagnostics_config.yaml"
    cfg.write_text(text, encoding="utf-8")
    env = dict(os.environ, XALOQI_LICENSE_SKIP="1")
    r = subprocess.run(
        [sys.executable, str(_CODEGEN), "--config", str(cfg),
         "--out", str(tmp_path / "out"), "--dry-run", "--no-manifest"],
        capture_output=True, text=True, cwd=str(_REPO_ROOT), timeout=120, env=env)
    out = r.stdout + r.stderr
    assert r.returncode == 1, out
    assert "dids[0] (0x4200): encoding" in out and "data_length is 4" in out, out


# ── the C side does not see it ───────────────────────────────────────────────

def test_c_side_builders_ignore_the_description() -> None:
    plain = _cfg(
        {"data_length": 2, "default_value": "0x0102"},
        timing={"p2_server_max_ms": 25, "p2_star_server_max_ms": 5000,
                "s3_server_timeout_ms": 5000},
        routines=[{"id": "0xFF00", "name": "R", "support": ["start", "results"]}],
        dtcs=[{"code": "0xA00101", "description": "d"}],
    )
    typed = copy.deepcopy(plain)
    typed["dids"][0]["encoding"] = {"type": "uint16", "scale": 0.5, "unit": "V"}
    typed["routines"][0]["parameters"] = [{"name": "p", "type": "uint8"}]
    typed["routines"][0]["results"] = [{"name": "r", "type": "uint8"}]
    typed["dtcs"][0]["text"] = "Short"
    for fn in (codegen._build_did_list, codegen._build_dtc_list,
               codegen._build_routine_list):
        assert fn(plain) == fn(typed), fn.__name__
    assert codegen.build_sovd_cda(plain) == codegen.build_sovd_cda(typed)


# ── the shipped examples ─────────────────────────────────────────────────────

_TYPED_EXAMPLES = ("robot_joint_controller_ecu", "motor_controller_ecu", "bms_ecu",
                   "sensor_ecu", "sensor_ecu_freertos", "basic_ecu", "basic_ecu_freertos",
                   "basic_ecu_doip", "basic_ecu_doip_freertos", "dual_transport_ecu",
                   "basic_ecu_cda_demo", "ardep_ecu")


def _example(name: str) -> dict:
    path = _REPO_ROOT / "examples" / name / "diagnostics_config.yaml"
    return yaml.safe_load(path.read_text(encoding="utf-8"))


def _dids(name: str) -> dict:
    return {d["id"]: d for d in _example(name)["dids"]}


@pytest.mark.parametrize("name", _TYPED_EXAMPLES)
def test_example_encodings_are_valid(name: str) -> None:
    assert _errors(_example(name)) == []
    assert config_parser.validate_config(_example(name)) == []


@pytest.mark.parametrize("name", _TYPED_EXAMPLES)
def test_example_types_some_dids(name: str) -> None:
    assert any("encoding" in d for d in _example(name)["dids"])


# EDS#749: these said nothing about their type; each description now says it
# in one line, and the DID is typed to match.
_ONCE_SILENT = (
    ("motor_controller_ecu", ["0xF190", "0xF18C", "0xF187", "0xF189", "0xE102", "0xE103"]),
    ("bms_ecu", ["0xF190", "0xF187", "0xDC02", "0xDC03", "0xDC04"]),
    ("robot_joint_controller_ecu", ["0xF190", "0xF18C"]),
    ("basic_ecu", ["0xF190", "0xF18C", "0xF187", "0x0C00", "0x0500"]),
)


@pytest.mark.parametrize("name,ids", _ONCE_SILENT)
def test_once_silent_dids_are_described_and_typed(name: str, ids: list) -> None:
    text = (_REPO_ROOT / "examples" / name / "diagnostics_config.yaml").read_text(
        encoding="utf-8")
    dids = _dids(name)
    for did_id in ids:
        assert "encoding" in dids[did_id], (name, did_id)
        block = text[text.index(f'"{did_id}"'):]
        block = block[:block.find("\n  - ", 1)]
        assert "description:" in block or "#" in block, (name, did_id)


@pytest.mark.parametrize("name", ["basic_ecu_freertos", "basic_ecu_doip",
                                  "basic_ecu_doip_freertos", "dual_transport_ecu",
                                  "basic_ecu_cda_demo"])
def test_basic_ecu_variants_type_their_dids_like_basic_ecu(name: str) -> None:
    base = _dids("basic_ecu")
    for did_id, did in _dids(name).items():
        if did_id in base:
            assert did.get("encoding") == base[did_id]["encoding"], (name, did_id)


def test_motor_routine_results_are_typed() -> None:
    routines = {r["id"]: r for r in _example("motor_controller_ecu")["routines"]}
    assert [f["type"] for f in routines["0xCC01"]["results"]] == ["uint8"] * 3
    assert routines["0xCC02"]["results"][0]["bits"] == {
        0: "UH", 1: "UL", 2: "VH", 3: "VL", 4: "WH", 5: "WL"}


def test_robot_joint_encodings_match_the_description() -> None:
    dids = _dids("robot_joint_controller_ecu")
    assert dids["0xA000"]["encoding"] == {"type": "int32", "scale": 0.001, "unit": "deg"}
    assert dids["0xA001"]["encoding"] == {"type": "int16", "scale": 0.01, "unit": "rpm"}
    assert dids["0xA002"]["encoding"] == {"type": "int16", "scale": 0.01, "unit": "Nm"}
    assert set(dids["0xA004"]["encoding"]["bits"].values()) == {
        "ENABLED", "IN_POSITION", "FAULT_ACTIVE", "HOME_COMPLETE", "OVERTEMP",
        "OVERCURRENT"}
    assert dids["0xA020"]["encoding"]["values"] == {0: "ENGAGED", 1: "RELEASED"}


_TEMPERATURE_DIDS = (
    ("robot_joint_controller_ecu", ["0xA003"]),
    ("bms_ecu", ["0xDD00", "0xDD01", "0xDD02", "0xDD03"]),
    ("motor_controller_ecu", ["0xE301", "0xE302", "0xE303", "0xE304", "0xE305"]),
    # EDS#751
    ("sensor_ecu", ["0xD001", "0xD010", "0xD011"]),
    ("sensor_ecu_freertos", ["0xD001", "0xD010", "0xD011"]),
    ("ardep_ecu", ["0x2302"]),
    ("basic_ecu", ["0x0500"]),
)


@pytest.mark.parametrize("name,ids", _TEMPERATURE_DIDS)
def test_offset_encoded_temperatures_are_uint8_minus_40(name: str, ids: list) -> None:
    # EDS#748, decided 2026-12-12: raw 0..255 = -40..+215 degC, which is uint8.
    # The simulators store uint8_t (joint_sim.c, bms_sim.c), and int8 cannot
    # hold the stated range (raw 127 = 87 degC).
    dids = _dids(name)
    for did_id in ids:
        assert dids[did_id]["encoding"] == {"type": "uint8", "offset": -40,
                                            "unit": "degC"}, (name, did_id)


@pytest.mark.parametrize("name,ids", _TEMPERATURE_DIDS)
def test_no_temperature_description_says_int8(name: str, ids: list) -> None:
    text = (_REPO_ROOT / "examples" / name / "diagnostics_config.yaml").read_text(
        encoding="utf-8")
    assert not re.search(r"(?<!u)int8 offset", text), name


def test_motor_and_bms_encodings_match_their_comments() -> None:
    motor = _dids("motor_controller_ecu")
    assert motor["0xE004"]["encoding"]["scale"] == 360 / 65536   # LSB = 360 deg / 65536
    assert motor["0xE203"]["encoding"] == {"type": "uint8", "scale": 0.4, "unit": "%"}
    assert motor["0xE402"]["encoding"]["values"][0xFF] == "SHUTDOWN_FAULT"
    routines = {r["id"]: r for r in _example("motor_controller_ecu")["routines"]}
    assert routines["0xCC10"]["results"] == [{"name": "ResolverOffset", "type": "uint16"}]
    bms = _dids("bms_ecu")
    assert [f["name"] for f in bms["0xF189"]["encoding"]["fields"]] == [
        "Major", "Minor", "Patch", "Build"]
    assert bms["0xF18C"]["encoding"] == {"type": "ascii"}


def test_integration_guide_example_validates() -> None:
    text = (_REPO_ROOT / "docs" / "INTEGRATION_GUIDE.md").read_text(encoding="utf-8")
    start = text.index('```yaml\ndids:\n  - {id: "0xA000", name: Position')
    block = text[start + len("```yaml\n"):text.index("```", start + 8)]
    cfg = yaml.safe_load(block)
    assert len(cfg["dids"]) == 8
    assert _errors(cfg) == []
