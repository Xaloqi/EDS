# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""The machine-readable description (codegen --description, EDS#748 follow-up).

Covers: the schema file, every example's description validating against it,
determinism, a decode round trip per encoding type with a reference decoder
that lives here and nowhere in the product, the DTC record layout against the
layout the firmware gets, and the CLI flag. The 0x19 0x03 check against the
running ECU is scripts/e2e_description_layout.py (CI: native_sim bms_ecu).
"""

from __future__ import annotations

import copy
import importlib.util
import json
import os
import struct
import subprocess
import sys
from pathlib import Path

import pytest
import yaml

_REPO_ROOT = Path(__file__).resolve().parent.parent
_CODEGEN = _REPO_ROOT / "tools" / "codegen.py"
_SCHEMA_PATH = _REPO_ROOT / "schema" / "eds_description.schema.json"
_EXAMPLES = sorted(p.parent.name for p in
                   (_REPO_ROOT / "examples").glob("*/diagnostics_config.yaml"))

sys.path.insert(0, str(_REPO_ROOT / "tools"))
import codegen  # noqa: E402

_HAVE_JSONSCHEMA = importlib.util.find_spec("jsonschema") is not None


def test_jsonschema_is_installed_in_ci() -> None:
    # Without it the schema tests skip. A CI run must never skip them.
    if os.environ.get("CI") and not _HAVE_JSONSCHEMA:
        pytest.fail("jsonschema is not installed: add it to the CI pip install line")


needs_jsonschema = pytest.mark.skipif(not _HAVE_JSONSCHEMA, reason="jsonschema not installed")


def _load(name: str) -> dict:
    cfg = codegen.load_config(_REPO_ROOT / "examples" / name / "diagnostics_config.yaml")
    codegen.validate_config(cfg)
    return cfg


def _schema() -> dict:
    return json.loads(_SCHEMA_PATH.read_text(encoding="utf-8"))


def _strict(schema: dict) -> dict:
    """A copy with additionalProperties: false on every object schema that
    lists properties. The published schema stays open (a 1.x reader ignores
    unknown keys); the tests are strict, so a key the schema does not document
    fails here."""
    out = copy.deepcopy(schema)

    def walk(node: object) -> None:
        if isinstance(node, dict):
            if "properties" in node and node.get("type") == "object":
                node["additionalProperties"] = False
            for key in ("properties", "$defs"):
                for sub in (node.get(key) or {}).values():
                    walk(sub)
            walk(node.get("items"))
            for sub in node.get("oneOf", []) + node.get("anyOf", []):
                walk(sub)
    walk(out)
    return out


def _validate(desc: dict) -> None:
    import jsonschema
    jsonschema.Draft202012Validator(_strict(_schema())).validate(desc)


# ── the schema file ──────────────────────────────────────────────────────────

@needs_jsonschema
def test_schema_is_valid_2020_12() -> None:
    import jsonschema
    schema = _schema()
    assert schema["$schema"] == "https://json-schema.org/draft/2020-12/schema"
    jsonschema.Draft202012Validator.check_schema(schema)


def test_schema_is_licensed_apache_and_says_so() -> None:
    schema = _schema()
    assert "SPDX-License-Identifier: Apache-2.0" in schema["$comment"]


def test_schema_documents_every_field() -> None:
    missing = []

    def walk(node: object, path: str) -> None:
        if isinstance(node, dict):
            for key, sub in (node.get("properties") or {}).items():
                if not isinstance(sub.get("description"), str) or not sub["description"]:
                    # a $ref carries its own description next to it, so this is exact
                    missing.append(f"{path}.{key}")
                walk(sub, f"{path}.{key}")
            for key, sub in (node.get("$defs") or {}).items():
                if not isinstance(sub.get("description"), str) or not sub["description"]:
                    missing.append(f"{path}.$defs.{key}")
                walk(sub, f"{path}.$defs.{key}")
            walk(node.get("items"), f"{path}[]")
            for sub in node.get("oneOf", []) + node.get("anyOf", []):
                walk(sub, path)
    schema = _schema()
    assert schema.get("description")
    walk(schema, "$")
    assert missing == []


def test_description_version_is_semver_and_matches_the_code() -> None:
    import re
    assert re.fullmatch(r"\d+\.\d+\.\d+", codegen.DESCRIPTION_VERSION)
    assert codegen.DESCRIPTION_VERSION == "1.4.0"


# ── every example ────────────────────────────────────────────────────────────

@needs_jsonschema
@pytest.mark.parametrize("name", _EXAMPLES)
def test_example_description_validates(name: str) -> None:
    desc = codegen.build_description(_load(name))
    _validate(desc)
    assert desc["description_version"] == codegen.DESCRIPTION_VERSION
    configured = [d for d in desc["dids"] if "served_by" not in d]
    assert len(configured) == len(_load(name)["dids"])
    assert {d["id"] for d in desc["dids"] if d.get("served_by") == "stack"} >= {"0xF186", "0xFF00"}


@pytest.mark.parametrize("name", _EXAMPLES)
def test_example_description_is_deterministic(name: str, tmp_path: Path) -> None:
    cfg = _load(name)
    first = codegen.render_description(cfg, tmp_path)
    text = Path(first).read_text(encoding="utf-8")
    Path(codegen.render_description(copy.deepcopy(cfg), tmp_path)).read_text(encoding="utf-8")
    assert Path(first).read_text(encoding="utf-8") == text
    assert text.endswith("\n") and "generated_at" not in text and str(_REPO_ROOT) not in text
    assert json.loads(text) == json.loads(json.dumps(codegen.build_description(cfg)))
    # keys sorted at every level: a reordering of the YAML cannot move them
    assert text == json.dumps(json.loads(text), indent=2, sort_keys=True,
                              ensure_ascii=False) + "\n"


def test_reordering_the_yaml_does_not_change_the_description() -> None:
    cfg = _load("bms_ecu")
    shuffled = copy.deepcopy(cfg)
    for key in ("dids", "dtcs", "routines"):
        shuffled[key].reverse()
    assert codegen.build_description(shuffled) == codegen.build_description(cfg)


def test_untyped_did_has_no_encoding_and_typed_does() -> None:
    robot = {d["id"]: d for d in codegen.build_description(
        _load("robot_joint_controller_ecu"))["dids"]}
    assert "encoding" in robot["0xA000"] and "encoding" in robot["0xA003"]
    assert robot["0xF190"]["encoding"]["type"] == "ascii"          # EDS#749
    canfd = codegen.build_description(_load("canfd_ecu"))     # says nothing: stays raw
    assert not any("encoding" in d for d in canfd["dids"] if "served_by" not in d)


def test_transport_blocks_follow_the_kind() -> None:
    can = codegen.build_description(_load("basic_ecu"))["transport"]
    assert can["kind"] == "can" and "can" in can and "doip" not in can
    doip = codegen.build_description(_load("basic_ecu_doip"))["transport"]
    assert doip["kind"] == "doip" and "doip" not in doip.get("can", {}) and "can" not in doip
    assert doip["doip"]["logical_address"] == "0xE400" and doip["doip"]["port"] == 13400
    both = codegen.build_description(_load("dual_transport_ecu"))["transport"]
    assert both["kind"] == "both" and "can" in both and "doip" in both


def test_can_block_matches_the_yaml() -> None:
    robot = codegen.build_description(_load("robot_joint_controller_ecu"))["transport"]["can"]
    assert robot["request_id"] == "0x7E0" and robot["response_id"] == "0x7E8"
    assert robot["functional_request_id"] == "0x7DF"
    assert robot["periodic_response_id"] == "0x5E8"
    assert robot["fd"] is False and robot["fd_tx_dl"] == 8
    fd = codegen.build_description(_load("canfd_ecu"))["transport"]["can"]
    assert fd["fd"] is True and fd["fd_tx_dl"] == 64


def test_security_levels_and_authentication() -> None:
    desc = codegen.build_description(_load("basic_ecu_doip"))
    assert desc["authentication"]["roles"] == [{"name": "calibration", "level": 1},
                                               {"name": "viewer", "level": 3}]
    levels = {s["level"]: s for s in desc["security_levels"]}
    assert levels[1] == {"level": 1, "request_seed": "0x01", "send_key": "0x02"}
    assert levels[3]["send_key"] == "0x04"
    assert [s["level"] for s in desc["security_levels"]] == sorted(levels)


# ── 1.1.0: services and the DIDs the stack serves ────────────────────────────

def test_services_are_the_default_table() -> None:
    services = {s["sid"]: s for s in codegen.build_description(_load("basic_ecu"))["services"]}
    assert list(services) == sorted(services)
    assert "0x29" not in services            # no authentication in the YAML
    assert services["0x22"] == {"sid": "0x22", "name": "ReadDataByIdentifier",
                                "sessions": ["default", "programming", "extended"],
                                "security_level": 0, "item_access": "did"}
    assert services["0x2E"]["sessions"] == ["programming", "extended"]
    assert services["0x2E"]["security_level"] == 1
    assert services["0x34"]["sessions"] == ["programming"]
    assert services["0x31"]["item_access"] == "routine"
    assert len(services) == 19


def test_safety_session_appears_only_when_enabled() -> None:
    plain = codegen.build_description(_load("basic_ecu"))
    assert not any("safety_system" in s["sessions"] for s in plain["services"])
    cfg = _load("basic_ecu")
    cfg.setdefault("ecu", {}).setdefault("sessions", {})["safety_system"] = True
    safety = {s["sid"]: s for s in codegen.build_description(cfg)["services"]}
    assert safety["0x10"]["sessions"][-1] == "safety_system"
    f186 = {d["id"]: d for d in codegen.build_description(cfg)["dids"]}["0xF186"]
    assert {"value": 4, "name": "safety_system"} in f186["encoding"]["values"]


def test_authentication_lists_0x29_with_its_kconfig() -> None:
    services = {s["sid"]: s for s in codegen.build_description(_load("basic_ecu_doip"))["services"]}
    assert services["0x29"]["kconfig"] == "CONFIG_EDS_AUTH"
    assert services["0x29"]["sessions"] == ["default", "programming", "extended"]
    assert len(services) == 20


def test_response_on_event_follows_the_roe_block() -> None:
    # [EDS#828] Description 1.4.0: 0x86 is listed, with CONFIG_EDS_ROE, only
    # when the YAML sets uds_settings.roe; an example without it is unchanged.
    for name in ("basic_ecu", "basic_ecu_doip"):
        services = {s["sid"] for s in codegen.build_description(_load(name))["services"]}
        assert "0x86" not in services
    cfg = _load("basic_ecu")
    cfg["uds_settings"] = {"roe": {"fifo_depth": 4}}
    desc = codegen.build_description(cfg)
    _validate(desc)
    services = {s["sid"]: s for s in desc["services"]}
    assert services["0x86"] == {"sid": "0x86", "name": "ResponseOnEvent",
                                "sessions": ["default", "programming", "extended"],
                                "security_level": 0, "kconfig": "CONFIG_EDS_ROE"}
    assert len(services) == 20
    # an empty block turns it on too: every setting has its default
    cfg["uds_settings"] = {"roe": {}}
    assert "0x86" in {s["sid"] for s in codegen.build_description(cfg)["services"]}


def test_stack_dids() -> None:
    dids = {d["id"]: d for d in codegen.build_description(_load("basic_ecu"))["dids"]}
    assert dids["0xF186"]["served_by"] == "stack" and dids["0xF186"]["length"] == 1
    assert dids["0xF186"]["encoding"]["type"] == "enum"
    assert dids["0xFF00"]["length"] == 4 and dids["0xFF00"]["access"] == ["read"]
    assert "0xF184" not in dids               # no programming.fingerprint
    safeboot = codegen.load_config(_REPO_ROOT / "examples" / "safeboot_ecu" / "diagnostics_config.yaml")
    codegen.validate_config(safeboot)
    sb = {d["id"]: d for d in codegen.build_description(safeboot)["dids"]}
    fp = safeboot["programming"]["fingerprint"]
    assert sb["0xF184"]["length"] == fp["length"] and sb["0xF184"]["served_by"] == "stack"


def test_stack_did_decodes_like_the_stack_answers() -> None:
    # uds_core_dids.c: F186 is the session byte, FF00 is 03 00 00 00.
    dids = {d["id"]: d for d in codegen.build_description(_load("basic_ecu"))["dids"]}
    assert _decode(dids["0xF186"]["encoding"], bytes([0x03])) == "extended"
    assert _decode(dids["0xFF00"]["encoding"], bytes([3, 0, 0, 0])) == "03000000"


def test_io_control_and_write_range_are_described() -> None:
    robot = {d["id"]: d for d in codegen.build_description(
        _load("robot_joint_controller_ecu"))["dids"]}
    assert robot["0xA020"]["io_control"] == {"security_level": 1}
    assert "write_security_level" not in robot["0xA000"]       # not writable
    assert robot["0xA010"]["write_security_level"] == 1


# ── decode round trip: a reference decoder, in the test only ────────────────

def _decode_value(enc: dict, raw: bytes):
    """What a reader does with an encoding item: nothing but the description."""
    etype = enc["type"]
    if etype in ("ascii",):
        return raw.decode("ascii")
    if etype == "bytes":
        return raw.hex()
    order = ">" if enc.get("byte_order") == "big" else "<"
    if etype == "float32":
        (value,) = struct.unpack(order + "f", raw)
        return value * enc["scale"] + enc["offset"]
    unsigned = int.from_bytes(raw, "big" if enc["byte_order"] == "big" else "little")
    if etype == "enum":
        names = {v["value"]: v["name"] for v in enc["values"]}
        return names.get(unsigned, unsigned)
    if etype == "bitfield":
        return [b["name"] for b in sorted(enc["bits"], key=lambda b: b["bit"])
                if unsigned >> b["bit"] & 1]
    signed = etype.startswith("int")
    value = int.from_bytes(raw, enc["byte_order"], signed=signed)
    return value * enc["scale"] + enc["offset"]


def _decode(enc: dict, raw: bytes):
    if "fields" in enc:
        return {f["name"]: _decode_value(f, raw[f["byte_offset"]:f["byte_offset"] + f["length"]])
                for f in enc["fields"]}
    return _decode_value(enc, raw)


def _one(enc: dict, length: int) -> dict:
    cfg = {"schema_version": 1,
           "metadata": {"ecu_name": "E", "version": "1"},
           "timing": {"p2_server_max_ms": 50, "p2_star_server_max_ms": 5000,
                      "s3_server_timeout_ms": 5000},
           "dids": [{"id": "0x4200", "name": "X", "access": ["read"],
                     "data_length": length, "encoding": enc}]}
    assert codegen.encoding_errors(cfg) == []
    return codegen.build_description(cfg)["dids"][0]["encoding"]


@pytest.mark.parametrize("enc,length,raw,expected", [
    ({"type": "uint8", "offset": -40, "unit": "degC"}, 1, bytes([65]), 25),
    ({"type": "uint8", "offset": -40, "unit": "degC"}, 1, bytes([0]), -40),
    ({"type": "uint8", "offset": -40, "unit": "degC"}, 1, bytes([255]), 215),
    ({"type": "uint8", "scale": 0.4, "unit": "%"}, 1, bytes([250]), 100.0),
    ({"type": "uint16"}, 2, bytes([0x12, 0x34]), 0x1234),
    ({"type": "uint16", "byte_order": "little"}, 2, bytes([0x12, 0x34]), 0x3412),
    ({"type": "uint32"}, 4, bytes([0xFF, 0xFF, 0xFF, 0xFE]), 0xFFFFFFFE),
    ({"type": "int8"}, 1, bytes([0xFF]), -1),
    ({"type": "int16", "scale": 0.01, "unit": "rpm"}, 2, bytes([0xFF, 0x38]), -2.0),
    ({"type": "int32", "scale": 0.001, "unit": "deg"}, 4, bytes([0, 0, 0x27, 0x10]), 10.0),
    ({"type": "int32", "scale": 0.001, "unit": "deg"}, 4, bytes([0xFF, 0xFF, 0xD8, 0xF0]), -10.0),
    ({"type": "float32", "scale": 2, "offset": 1}, 4, struct.pack(">f", 1.5), 4.0),
    ({"type": "float32", "byte_order": "little"}, 4, struct.pack("<f", -0.25), -0.25),
    ({"type": "ascii"}, 4, b"BMS1", "BMS1"),
    ({"type": "bytes"}, 3, bytes([1, 0xAB, 0xFF]), "01abff"),
    ({"type": "enum", "values": {0: "ENGAGED", 1: "RELEASED"}}, 1, bytes([1]), "RELEASED"),
    ({"type": "enum", "values": {0: "ENGAGED", 1: "RELEASED"}}, 1, bytes([7]), 7),
    ({"type": "enum", "values": {0x0102: "TWO_BYTE"}}, 2, bytes([1, 2]), "TWO_BYTE"),
    ({"type": "bitfield", "bits": {0: "ENABLED", 2: "FAULT_ACTIVE", 5: "OVERCURRENT"}},
     1, bytes([0b100101]), ["ENABLED", "FAULT_ACTIVE", "OVERCURRENT"]),
    ({"type": "bitfield", "bits": {0: "A", 9: "B"}}, 2, bytes([0x02, 0x01]), ["A", "B"]),
    ({"type": "bitfield", "bits": {0: "A", 1: "B"}}, 1, bytes([0]), []),
])
def test_round_trip_one_value(enc: dict, length: int, raw: bytes, expected) -> None:
    result = _decode(_one(enc, length), raw)
    if isinstance(expected, float):
        assert result == pytest.approx(expected)
    else:
        assert result == expected


def test_round_trip_fields() -> None:
    enc = {"fields": [{"name": "Major", "type": "uint8"},
                      {"name": "Minor", "type": "uint8"},
                      {"name": "Serial", "type": "ascii", "length": 3},
                      {"name": "Volt", "type": "int16", "scale": 0.1, "unit": "V"},
                      {"name": "Mode", "type": "enum", "length": 1, "values": {2: "RUN"}},
                      {"name": "Blob", "type": "bytes", "length": 2}]}
    desc = _one(enc, 10)
    assert [f["byte_offset"] for f in desc["fields"]] == [0, 1, 2, 5, 7, 8]
    raw = bytes([1, 9]) + b"ABC" + struct.pack(">h", -25) + bytes([2]) + bytes([0xDE, 0xAD])
    assert _decode(desc, raw) == {"Major": 1, "Minor": 9, "Serial": "ABC",
                                  "Volt": pytest.approx(-2.5), "Mode": "RUN",
                                  "Blob": "dead"}


def test_round_trip_on_the_examples() -> None:
    bms = {d["id"]: d for d in codegen.build_description(_load("bms_ecu"))["dids"]}
    assert _decode(bms["0xDD00"]["encoding"], bytes([0x41])) == 25     # boot value of bms_sim.c
    assert _decode(bms["0xDE00"]["encoding"], bytes([0x7D])) == pytest.approx(50.0)
    assert _decode(bms["0xF189"]["encoding"], bytes([1, 2, 3, 4])) == {
        "Major": 1, "Minor": 2, "Patch": 3, "Build": 4}
    robot = {d["id"]: d for d in codegen.build_description(
        _load("robot_joint_controller_ecu"))["dids"]}
    assert _decode(robot["0xA003"]["encoding"], bytes([70])) == 30      # joint_sim.c boots at 30 degC
    assert _decode(robot["0xA020"]["encoding"], bytes([0])) == "ENGAGED"
    motor = {d["id"]: d for d in codegen.build_description(
        _load("motor_controller_ecu"))["dids"]}
    assert _decode(motor["0xE301"]["encoding"], bytes([255])) == 215    # the stated range, uint8
    routines = {r["id"]: r for r in codegen.build_description(
        _load("motor_controller_ecu"))["routines"]}
    assert routines["0xCC10"]["results"][0]["name"] == "ResolverOffset"


# ── DTC records vs the layout the firmware gets ─────────────────────────────

def test_dtc_records_match_the_firmware_layout() -> None:
    cfg = _load("bms_ecu")
    layout = codegen._dtc_data_layout(cfg)
    desc = {d["code"]: d for d in codegen.build_description(cfg)["dtcs"]}
    snaps = {(r["dtc_code_int"], r["record_number"]): r for r in layout["snapshots"]}
    exts = {(r["dtc_code_int"], r["record_number"]): r for r in layout["extdata"]}
    seen_s = seen_e = 0
    for code, dtc in desc.items():
        for s in dtc["snapshots"]:
            row = snaps[(int(code, 16), int(s["record_number"], 16))]
            assert row["did_count"] == len(s["dids"]) and row["length"] == s["data_length"]
            seen_s += 1
        for e in dtc["extended_data"]:
            row = exts[(int(code, 16), int(e["record_number"], 16))]
            assert row["length"] == e["length"]
            seen_e += 1
    assert (seen_s, seen_e) == (len(layout["snapshots"]), len(layout["extdata"]))
    assert seen_s > 0 and seen_e > 0
    d10100 = desc["0xD10100"]
    assert [s["record_number"] for s in d10100["snapshots"]] == ["0x01", "0x02"]
    assert [s["update"] for s in d10100["snapshots"]] == ["latest", "first"]
    assert [e["record_number"] for e in d10100["extended_data"]] == ["0x01", "0x10"]


def test_dtc_without_records_and_text() -> None:
    dtcs = codegen.build_description(_load("robot_joint_controller_ecu"))["dtcs"]
    robot = next(d for d in dtcs if d["code"] == "0xA00201")   # 0xA00101 has records (#756)
    assert robot["snapshots"] == [] and robot["extended_data"] == []
    assert robot["severity"] in ("check_immediately", "check_at_next_halt")
    cfg = _load("robot_joint_controller_ecu")
    cfg["dtcs"][0]["text"] = "MotorOverTemp"
    cfg["dtcs"][0]["severity"] = "immediate_display"           # an alias
    first = next(d for d in codegen.build_description(cfg)["dtcs"] if d["code"] == "0xA00101")
    assert first["text"] == "MotorOverTemp"
    assert first["severity"] == "check_immediately" and first["severity_byte"] == "0x81"


def test_strings_are_the_raw_config_values() -> None:
    # The build_sovd_cda() lesson: json.dumps escapes, nothing pre-escapes.
    cfg = _load("basic_ecu")
    cfg["dids"][0]["name"] = 'A "quoted" \\ name'
    renamed = cfg["dids"][0]["id"]
    got = {d["id"]: d["name"] for d in codegen.build_description(cfg)["dids"]}
    assert got[renamed.upper().replace("0X", "0x")] == 'A "quoted" \\ name'


# ── the CLI ──────────────────────────────────────────────────────────────────

def _run(*args: str) -> subprocess.CompletedProcess:
    env = dict(os.environ, SOURCE_DATE_EPOCH="1700000000", XALOQI_LICENSE_SKIP="1")
    return subprocess.run([sys.executable, str(_CODEGEN), *args], capture_output=True,
                          text=True, env=env, cwd=str(_REPO_ROOT))


def test_help_lists_description_and_marks_sovd_deprecated() -> None:
    out = _run("--help").stdout
    assert "--description" in out and "eds_description.json" in out
    sovd = out[out.index("\n  --sovd "):out.index("\n  --description ")]
    assert "DEPRECATED" in sovd and "--description" in sovd


def test_dry_run_with_description_builds_and_writes_nothing(tmp_path: Path) -> None:
    res = _run("--config", "examples/bms_ecu/diagnostics_config.yaml", "--dry-run",
               "--description", "--out", str(tmp_path / "out"))
    assert res.returncode == 0, res.stdout + res.stderr
    assert "[4E]" in res.stdout and not (tmp_path / "out").exists()


def test_description_refuses_what_the_yaml_refuses(tmp_path: Path) -> None:
    cfg = yaml.safe_load((_REPO_ROOT / "examples" / "bms_ecu" / "diagnostics_config.yaml")
                         .read_text(encoding="utf-8"))
    cfg["dids"][1]["encoding"] = {"type": "uint16"}            # data_length 8
    bad = tmp_path / "bad.yaml"
    bad.write_text(yaml.safe_dump(cfg), encoding="utf-8")
    res = _run("--config", str(bad), "--dry-run", "--description")
    assert res.returncode == 1 and "VALIDATION" in res.stderr + res.stdout


def test_sovd_output_is_unchanged_by_the_new_flag() -> None:
    cfg = _load("basic_ecu_doip")
    sovd = codegen.build_sovd_cda(cfg)
    assert "description_version" not in sovd
    assert sorted(sovd) == ["dataIdentifiers", "diagnosticServices", "dtcs",
                            "ecuIdentification", "edsCdaSchemaVersion", "generatedAt",
                            "generatedBy", "routines", "transportInfo"]


@needs_jsonschema
def test_aging_threshold_is_described_for_dtcs_that_age() -> None:
    # [EDS#827] description 1.3.0: a DTC that ages carries its threshold; one
    # that does not (no threshold, or 0) has no key.
    cfg = copy.deepcopy(_load("bms_ecu"))
    cfg["dtc_settings"] = {"operation_cycle": True, "aging_threshold": 40}
    cfg["dtcs"][0]["aging_threshold"] = 3
    cfg["dtcs"][1]["aging_threshold"] = 0
    codegen.validate_config(cfg)
    desc = codegen.build_description(cfg)
    _validate(desc)
    by_code = {d["code"]: d for d in desc["dtcs"]}
    assert by_code[codegen._normalise_hex(cfg["dtcs"][0]["code"])]["aging_threshold"] == 3
    assert "aging_threshold" not in by_code[codegen._normalise_hex(cfg["dtcs"][1]["code"])]
    assert by_code[codegen._normalise_hex(cfg["dtcs"][2]["code"])]["aging_threshold"] == 40
    assert all("aging_threshold" not in d
               for d in codegen.build_description(_load("bms_ecu"))["dtcs"])
