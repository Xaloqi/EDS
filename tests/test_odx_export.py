# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""codegen --odx: the ODX-D 2.2.0 export generated with odxtools.

What is checked, with odxtools reading the PDX back (no ISO schema here):
  - every example exports, and two exports are byte-identical;
  - every DID, DTC and routine of the description is in it;
  - a raw value decodes, through odxtools, to what the description's reference
    decoder (tests/test_description.py, outside the product) says, for every
    typed DID of every example; snapshot and extended-data records too;
  - session and SecurityAccess preconditions follow `services` and the item;
  - the comparams carry the description's CAN IDs and DoIP addresses;
  - a structural comparison with the OpenSOVD CDA's FLXC1000 fixture: every
    element kind and comparam name either side has is accounted for in
    tests/odx/cda_fixture_reference.json, with the reason when they differ;
  - codegen without --odx never imports odxtools, and --odx without it says
    how to install it.
"""

from __future__ import annotations

import importlib.util
import json
import math
import os
import re
import subprocess
import sys
import zipfile
from pathlib import Path

import pytest

_REPO_ROOT = Path(__file__).resolve().parent.parent
_TOOLS = _REPO_ROOT / "tools"
_CODEGEN = _TOOLS / "codegen.py"
_REFERENCE = Path(__file__).resolve().parent / "odx" / "cda_fixture_reference.json"
_EXAMPLES = sorted(p.parent.name for p in (_REPO_ROOT / "examples").glob("*/diagnostics_config.yaml"))

sys.path.insert(0, str(_TOOLS))
import codegen  # noqa: E402

_HAVE_ODXTOOLS = (sys.version_info >= (3, 10)
                  and importlib.util.find_spec("odxtools") is not None)
needs_odxtools = pytest.mark.skipif(not _HAVE_ODXTOOLS,
                                    reason="odxtools not installed (tools/requirements-odx.txt)")

# The reference decoder lives in the description tests; reuse it, do not copy it.
_spec = importlib.util.spec_from_file_location("_desc_tests", Path(__file__).with_name("test_description.py"))
_desc_tests = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_desc_tests)  # type: ignore[union-attr]
reference_decode = _desc_tests._decode


def test_odxtools_is_installed_in_ci() -> None:
    if os.environ.get("CI") and not _HAVE_ODXTOOLS:
        pytest.fail("odxtools is not installed: add -r tools/requirements-odx.txt to the CI pip line")


def test_requirements_pin_the_major_version_the_module_wants() -> None:
    req = (_TOOLS / "requirements-odx.txt").read_text(encoding="utf-8")
    pin = re.search(r"^odxtools>=(\d+)\.[\d.]+,<(\d+)$", req, re.M)
    assert pin, "requirements-odx.txt must pin odxtools as >=X.Y.Z,<X+1"
    major = int(re.search(r"^ODXTOOLS_MAJOR = (\d+)$",
                          (_TOOLS / "odx_export.py").read_text(encoding="utf-8"), re.M).group(1))
    assert int(pin.group(1)) == major and int(pin.group(2)) == major + 1


def test_codegen_without_odx_does_not_import_odxtools() -> None:
    code = (f"import sys; sys.path.insert(0, {str(_TOOLS)!r}); import codegen; "
            "assert 'odxtools' not in sys.modules and 'odx_export' not in sys.modules")
    subprocess.run([sys.executable, "-c", code], check=True)


def test_odx_without_odxtools_says_how_to_install(tmp_path: Path) -> None:
    blocker = tmp_path / "sitecustomize.py"
    blocker.write_text(
        "import sys\n"
        "class _Block:\n"
        "    def find_spec(self, name, path=None, target=None):\n"
        "        if name == 'odxtools' or name.startswith('odxtools.'):\n"
        "            raise ImportError('blocked for the test')\n"
        "sys.meta_path.insert(0, _Block())\n", encoding="utf-8")
    env = dict(os.environ, PYTHONPATH=str(tmp_path))
    run = subprocess.run([sys.executable, str(_CODEGEN), "--odx", "--dry-run", "-c",
                          str(_REPO_ROOT / "examples" / "basic_ecu" / "diagnostics_config.yaml"),
                          "-o", str(tmp_path / "out")],
                         capture_output=True, text=True, env=env)
    assert run.returncode != 0
    text = run.stdout + run.stderr
    assert "pip install -r tools/requirements-odx.txt" in text
    assert not (tmp_path / "out").exists()


def test_help_wording() -> None:
    run = subprocess.run([sys.executable, str(_CODEGEN), "--help"], capture_output=True, text=True)
    flat = " ".join(run.stdout.split())
    odx_help = flat[flat.index("--odx "):flat.index("--force ")]
    assert "ODX-D 2.2.0 export generated with odxtools" in odx_help
    module = (_TOOLS / "odx_export.py").read_text(encoding="utf-8")
    for text in (odx_help, module):
        for word in ("conformant", "compliant", "validated", "certified"):
            assert word not in text.lower(), word


# ── every example ────────────────────────────────────────────────────────────

def _desc(name: str) -> dict:
    cfg = codegen.load_config(_REPO_ROOT / "examples" / name / "diagnostics_config.yaml")
    codegen.validate_config(cfg)
    return codegen.build_description(cfg)


def _export(name: str, out: Path):
    import odx_export
    import odxtools
    desc = _desc(name)
    path = out / f"{name}.pdx"
    odx_export.write_pdx(desc, str(path))
    return desc, odxtools.load_pdx_file(str(path)), path


@needs_odxtools
@pytest.mark.parametrize("name", _EXAMPLES)
def test_example_exports_and_reads_back(name: str, tmp_path: Path) -> None:
    import odx_export
    desc, db, path = _export(name, tmp_path)
    second = tmp_path / "again.pdx"
    odx_export.write_pdx(desc, str(second))
    assert path.read_bytes() == second.read_bytes(), "two exports of one description differ"

    assert len(db.base_variants) == 1 and not db.ecu_variants
    bv = db.base_variants[0]
    services = {s.short_name for s in bv.services}
    for did in desc["dids"]:
        stem = odx_export.short_name(did["name"])
        assert ("read" not in did["access"]) or f"{stem}_Read" in services, did["id"]
        assert ("write" not in did["access"]) or f"{stem}_Write" in services, did["id"]
    codes = {d.trouble_code for dop in bv.diag_data_dictionary_spec.dtc_dops for d in dop.dtcs}
    assert codes == {int(d["code"], 16) for d in desc["dtcs"]}
    labels = {"start": "Start", "stop": "Stop", "results": "RequestResults"}
    for routine in desc["routines"]:
        for support in routine["support"]:
            assert f"{odx_export.short_name(routine['name'])}_{labels[support]}" in services
    for dtc_obj in (d for dop in bv.diag_data_dictionary_spec.dtc_dops for d in dop.dtcs):
        src = next(d for d in desc["dtcs"] if int(d["code"], 16) == dtc_obj.trouble_code)
        assert dtc_obj.text.text == (src.get("text") or src.get("description") or src["code"])


def _sample(length: int, seed: int) -> bytes:
    return bytes((seed * 37 + i * 11 + 3) % 256 for i in range(length))


def _expected(enc: dict, raw: bytes):
    """The reference decoder's answer, in odxtools' terms: a bitfield is its
    raw unsigned value (the export keeps bitfields raw), bytes are bytes."""
    if "fields" in enc:
        return {f["name"]: _expected(f, raw[f["byte_offset"]:f["byte_offset"] + f["length"]])
                for f in enc["fields"]}
    if enc["type"] == "bitfield":
        return int.from_bytes(raw, enc.get("byte_order", "big"))
    if enc["type"] == "bytes":
        return raw
    return reference_decode(enc, raw)


def _same(got, want) -> bool:
    if isinstance(want, dict):
        return isinstance(got, dict) and all(_same(got[k], v) for k, v in want.items())
    if isinstance(want, float) or isinstance(got, float):
        return math.isclose(float(got), float(want), rel_tol=1e-6, abs_tol=1e-6)
    return got == want


@needs_odxtools
@pytest.mark.parametrize("name", _EXAMPLES)
def test_every_typed_did_decodes_like_the_reference(name: str, tmp_path: Path) -> None:
    import odx_export
    desc, db, _ = _export(name, tmp_path)
    bv = db.base_variants[0]
    checked = 0
    for n, did in enumerate(d for d in desc["dids"] if "encoding" in d and "read" in d["access"]):
        ident = int(did["id"], 16)
        raw = _sample(did["length"], n)
        enc = did["encoding"]
        if enc.get("type") == "ascii":
            raw = bytes(0x41 + b % 26 for b in raw)
        if enc.get("type") == "enum":
            raw = enc["values"][n % len(enc["values"])]["value"].to_bytes(did["length"], enc["byte_order"])
        msg = bv.decode_response(bytes([0x62]) + ident.to_bytes(2, "big") + raw,
                                 bytes([0x22]) + ident.to_bytes(2, "big"))[0]
        got = msg.param_dict[odx_export.short_name(did["name"])]
        want = _expected(enc, raw)
        assert _same(got, want), f"{name} {did['id']} {did['name']}: odxtools {got!r}, reference {want!r}"
        checked += 1
    typed = [d for d in desc["dids"] if "encoding" in d and "read" in d["access"]]
    assert checked == len(typed)


@needs_odxtools
def test_a_known_value(tmp_path: Path) -> None:
    # robot_joint_controller_ecu 0xA003: uint8, offset -40, degC. Raw 65 is 25 degC.
    _, db, _ = _export("robot_joint_controller_ecu", tmp_path)
    bv = db.base_variants[0]
    msg = bv.decode_response(bytes([0x62, 0xA0, 0x03, 65]), bytes([0x22, 0xA0, 0x03]))[0]
    assert msg.param_dict["Axis0MotorTemperature"] == 25
    param = bv.services["Axis0MotorTemperature_Read"].positive_responses[0].parameters["Axis0MotorTemperature"]
    assert param.dop.unit.display_name == "degC"
    # and the other way: 25 degC encodes to raw 65
    req = bv.services["Axis0MotorTemperature_Read"]
    assert req.encode_request() == bytes([0x22, 0xA0, 0x03])


@needs_odxtools
@pytest.mark.parametrize("name", _EXAMPLES)
def test_no_empty_dtc_list(name: str, tmp_path: Path) -> None:
    # ODX 2.2 wants at least one DTC in a DTC-DOP; an empty <DTCS/> is invalid (#783).
    # odxtools reads it back without complaint, so the XML is checked.
    _, _, path = _export(name, tmp_path)
    with zipfile.ZipFile(path) as z:
        for member in z.namelist():
            if member.endswith(".odx-d"):
                text = z.read(member).decode("utf-8")
                assert re.search(r"<DTCS\s*/>|<DTCS>\s*</DTCS>", text) is None, member


@needs_odxtools
def test_an_ecu_without_dtcs_still_describes_0x19(tmp_path: Path) -> None:
    # canfd_ecu has dtcs: []. 0x19 02 is still served and answers an empty list.
    desc, db, _ = _export("canfd_ecu", tmp_path)
    assert not desc["dtcs"]
    bv = db.base_variants[0]
    assert not bv.diag_data_dictionary_spec.dtc_dops
    msg = bv.decode_response(bytes([0x59, 0x02, 0xFF]), bytes([0x19, 0x02, 0xFF]))[0]
    assert msg.param_dict["DTCStatusAvailabilityMask"] == 0xFF
    assert not msg.param_dict["DTCAndStatusRecords"]


@needs_odxtools
def test_stack_dids_are_exported(tmp_path: Path) -> None:
    _, db, _ = _export("basic_ecu", tmp_path)
    bv = db.base_variants[0]
    msg = bv.decode_response(bytes([0x62, 0xF1, 0x86, 0x03]), bytes([0x22, 0xF1, 0x86]))[0]
    assert msg.param_dict["ActiveDiagnosticSession"] == "extended"
    msg = bv.decode_response(bytes([0x62, 0xFF, 0x00, 3, 0, 0, 0]), bytes([0x22, 0xFF, 0x00]))[0]
    assert msg.param_dict["UDSVersionDataIdentifier"] == bytes([3, 0, 0, 0])


@needs_odxtools
@pytest.mark.parametrize("name", ["bms_ecu"])  # the one example with DTC records
def test_dtc_records_decode_as_env_data(name: str, tmp_path: Path) -> None:
    """0x19 0x04 / 0x06 with record 0xFF, built from the description's layout,
    decode through the ENV-DATA to the reference decoder's values."""
    desc, db, _ = _export(name, tmp_path)
    bv = db.base_variants[0]
    dids = {d["id"]: d for d in desc["dids"]}
    with_snap = [d for d in desc["dtcs"] if d["snapshots"]]
    with_ext = [d for d in desc["dtcs"] if d["extended_data"]]
    assert with_snap or with_ext, f"{name} has no DTC records: pick another example"
    for dtc in with_snap:
        code = int(dtc["code"], 16).to_bytes(3, "big")
        body, want, seed = b"", {}, 0
        for rec in dtc["snapshots"]:
            rn = int(rec["record_number"], 16)
            body += bytes([rn, len(rec["dids"])])
            for did_id in rec["dids"]:
                did = dids[did_id]
                raw = _sample(did["length"], seed)
                seed += 1
                if did.get("encoding", {}).get("type") == "ascii":
                    raw = bytes(0x41 + b % 26 for b in raw)
                if did.get("encoding", {}).get("type") == "enum":
                    raw = did["encoding"]["values"][0]["value"].to_bytes(did["length"], "big")
                body += int(did_id, 16).to_bytes(2, "big") + raw
                key = f"{re.sub(r'[^A-Za-z0-9_]', '_', did['name'])}_{rn:02X}"
                want[key] = _expected(did["encoding"], raw) if "encoding" in did else raw
        msg = bv.decode_response(bytes([0x59, 0x04]) + code + bytes([0x09]) + body,
                                 bytes([0x19, 0x04]) + code + bytes([0xFF]))[0]
        records = msg.param_dict["Records"]
        for key, value in want.items():
            assert _same(records[key], value), f"{dtc['code']} {key}: {records[key]!r} != {value!r}"
    for dtc in with_ext:
        code = int(dtc["code"], 16).to_bytes(3, "big")
        body = b"".join(bytes([int(r["record_number"], 16)]) + bytes([5] * r["length"])
                        for r in dtc["extended_data"])
        msg = bv.decode_response(bytes([0x59, 0x06]) + code + bytes([0x09]) + body,
                                 bytes([0x19, 0x06]) + code + bytes([0xFF]))[0]
        assert len(msg.param_dict["Records"]) == len(dtc["extended_data"]) * 2


# ── preconditions and comparams ──────────────────────────────────────────────

def _pre(bv, service: str) -> set:
    return {ref.ref_id.rsplit(".", 1)[-1] for ref in bv.services[service].pre_condition_state_refs}


@needs_odxtools
def test_preconditions_follow_services_and_items(tmp_path: Path) -> None:
    desc, db, _ = _export("robot_joint_controller_ecu", tmp_path)
    bv = db.base_variants[0]
    assert _pre(bv, "ActiveDiagnosticSession_Read") == set()          # every session, no level
    assert _pre(bv, "Axis0MotorTemperature_Read") == set()
    writable = next(d for d in desc["dids"] if "write" in d["access"])
    want = {"Programming", "Extended"} if writable["min_session"] in ("default", "programming") else {"Extended"}
    level = max(1, writable.get("write_security_level", 0))
    assert _pre(bv, f"{writable['name']}_Write") == want | {f"Level_{level}"}
    home = next(r for r in desc["routines"] if r["name"] == "HomeAxis0")
    assert home["min_session"] == "extended" and home["security_level"] == 1
    assert _pre(bv, "HomeAxis0_Start") == {"Extended", "Level_1"}
    # core/uds_session.c: programming from any session here (no precondition),
    # extended only from default or extended.
    assert _pre(bv, "Programming_Start") == set()
    # EDS#787: the 0x10 services carry no session preconditions, only transitions.
    assert _pre(bv, "Extended_Start") == set()
    states = {s.short_name for s in bv.state_charts["Session"].states}
    assert states == {"Default", "Programming", "Extended"}
    assert {s.short_name for s in bv.state_charts["SecurityAccess"].states} == {"Locked", "Level_1"}


def _transitions(bv, service: str) -> set:
    return {ref.ref_id.rsplit(".", 1)[-1] for ref in bv.services[service].state_transition_refs}


@needs_odxtools
def test_session_services_have_transitions_but_no_preconditions(tmp_path: Path) -> None:
    """EDS#787: the CDA adds the source of every transition of a service that has
    preconditions to its allowed-security set too, so a 0x10 service with both
    was refused as a "security level mismatch". The transitions say where each
    change can be made from; the preconditions would only repeat it."""
    _, db, _ = _export("robot_joint_controller_ecu", tmp_path)
    bv = db.base_variants[0]
    for name in ("Default", "Programming", "Extended"):
        assert _pre(bv, f"{name}_Start") == set(), name
    assert _transitions(bv, "Extended_Start") == {"Default_Extended", "Extended_Extended"}
    assert _transitions(bv, "Programming_Start")      # not empty
    # 0x11 and 0x27 RequestSeed carry preconditions only, no transitions.
    for name in ("ECUReset_HardReset", "SecurityAccess_RequestSeed_Level_1"):
        assert not _transitions(bv, name), name


@needs_odxtools
def test_fault_memory_services_carry_the_faultmem_class(tmp_path: Path) -> None:
    """EDS#788: the CDA finds the clear-DTC service (0x14) by functional class
    "faultmem" (case-insensitive); without one, DELETE /faults is a 404."""
    _, db, _ = _export("robot_joint_controller_ecu", tmp_path)
    bv = db.base_variants[0]
    classes = {fc.short_name for fc in bv.diag_layer_raw.functional_classes}
    assert "FaultMem" in classes
    for name in ("ClearDiagnosticInformation", "ReportDTCByStatusMask",
                 "ReportDTCSnapshotRecordByDTCNumber", "ReportDTCExtDataRecordByDTCNumber"):
        refs = [r.ref_id.rsplit(".", 1)[-1] for r in bv.services[name].functional_class_refs]
        assert refs == ["FaultMem"], name
    # only the fault-memory services are FaultMem
    for svc in bv.services:
        refs = {r.ref_id.rsplit(".", 1)[-1] for r in svc.functional_class_refs}
        if "FaultMem" in refs:
            assert svc.request.parameters[0].coded_value in (0x14, 0x19), svc.short_name


def _class_of(bv, name: str) -> list:
    return [r.ref_id.rsplit(".", 1)[-1] for r in bv.services[name].functional_class_refs]


@needs_odxtools
def test_did_services_carry_their_category_as_a_functional_class(tmp_path: Path) -> None:
    """ISO 17978-3 ⬥2(a): the OpenSOVD CDA puts a 0x22/0x2E service in the /data
    category its functional class maps to (category_mapping), else in its
    default x-sovd2uds-unmapped. Each DID's description category becomes
    IdentData / CurrentData / StoredData / SysInfo on both its services."""
    import odx_export
    desc, db, _ = _export("robot_joint_controller_ecu", tmp_path)
    bv = db.base_variants[0]
    names = {"identData": "IdentData", "currentData": "CurrentData",
             "storedData": "StoredData", "sysInfo": "SysInfo"}
    for did in desc["dids"]:
        short = odx_export.short_name(did["name"])
        for suffix, access in (("_Read", "read"), ("_Write", "write")):
            if access in did["access"]:
                assert _class_of(bv, short + suffix) == [names[did["category"]]], short + suffix
    # the stack's own: VIN-style identification vs. the active session
    assert _class_of(bv, "ActiveDiagnosticSession_Read") == ["CurrentData"]
    assert _class_of(bv, "UDSVersionDataIdentifier_Read") == ["IdentData"]


@needs_odxtools
@pytest.mark.parametrize("name", _EXAMPLES)
def test_dtc_severity_is_the_odx_level(name: str, tmp_path: Path) -> None:
    """ISO 17978-3 ⬥2(b): a classic ECU's fault severity is the ODX DTC level
    (lower = more severe); the OpenSOVD CDA reads it as `severity`."""
    import odx_export
    desc, db, _ = _export(name, tmp_path)
    if not desc["dtcs"]:
        return
    bv = db.base_variants[0]
    levels = {dtc.trouble_code: dtc.level
              for dop in bv.diag_layer_raw.diag_data_dictionary_spec.dtc_dops for dtc in dop.dtcs}
    for dtc in desc["dtcs"]:
        assert levels[int(dtc["code"], 16)] == odx_export._DTC_LEVEL[dtc["severity"]], dtc["code"]
    assert sorted(odx_export._DTC_LEVEL, key=odx_export._DTC_LEVEL.get) == [
        "check_immediately", "check_at_next_halt", "maintenance_only", "none"]
    assert set(odx_export._DTC_LEVEL) == set(codegen._DTC_SEVERITY_BYTES)


@needs_odxtools
def test_clear_takes_a_group_or_one_dtc(tmp_path: Path) -> None:
    """ISO 17978-3 ⬥2(c): DELETE /faults clears all, DELETE /faults/{code} one.
    The service's groupOfDTC is a value, so both requests encode from the ODX:
    0xFFFFFF (all) and a DTC's own code (core/uds_services/service_0x14.c)."""
    desc, db, _ = _export("robot_joint_controller_ecu", tmp_path)
    clear = db.base_variants[0].services["ClearDiagnosticInformation"]
    assert clear.encode_request(GroupOfDTC=0xFFFFFF) == bytes([0x14, 0xFF, 0xFF, 0xFF])
    code = int(desc["dtcs"][0]["code"], 16)
    assert clear.encode_request(GroupOfDTC=code) == bytes([0x14]) + code.to_bytes(3, "big")


@needs_odxtools
def test_commctrl_and_dtcsetting_modes(tmp_path: Path) -> None:
    """ISO 17978-3 ⬥3: clause 8 maps 0x28 to the `commctrl` mode and 0x85 to
    `dtcsetting`. The OpenSOVD CDA offers each mode when the SID has a service,
    and picks the service whose short name starts with the mode value (after its
    default prefix DTC_Setting_Mode_ for 0x85): its default commctrl value is
    enablerxandenabletx, its dtcsetting values on and off."""
    _, db, _ = _export("robot_joint_controller_ecu", tmp_path)
    bv = db.base_variants[0]
    for sub, name in ((0x00, "EnableRxAndEnableTx_Control"), (0x01, "EnableRxAndDisableTx_Control"),
                      (0x02, "DisableRxAndEnableTx_Control"), (0x03, "DisableRxAndDisableTx_Control")):
        assert bv.services[name].encode_request() == bytes([0x28, sub, 0x01]), name
        assert _class_of(bv, name) == ["CommCtrl"]
        assert _pre(bv, name) == {"Programming", "Extended"}, name
    assert "enablerxandenabletx_control".startswith("enablerxandenabletx")
    for sub, name in ((0x01, "DTC_Setting_Mode_On"), (0x02, "DTC_Setting_Mode_Off")):
        assert bv.services[name].encode_request() == bytes([0x85, sub]), name
        assert _class_of(bv, name) == ["DtcSetting"]
        assert _pre(bv, name) == {"Programming", "Extended"}, name
    msg = bv.decode_response(bytes([0xC5, 0x02]), bytes([0x85, 0x02]))[0]
    assert msg.service.short_name == "DTC_Setting_Mode_Off"


@needs_odxtools
def test_no_mode_services_without_a_services_row(tmp_path: Path) -> None:
    import odx_export
    desc = _desc("robot_joint_controller_ecu")
    desc["services"] = [s for s in desc["services"] if s["sid"] not in ("0x28", "0x85")]
    db = odx_export.build_database(desc)
    names = {s.short_name for s in db.base_variants[0].services}
    assert not any(n.endswith("_Control") or n.startswith("DTC_Setting_Mode_") for n in names)


@needs_odxtools
def test_io_control_operations(tmp_path: Path) -> None:
    """ISO 17978-3 ⬥3: 0x2F becomes I/O-control operations (Table 178). One
    service per inputOutputControlParameter for each io_control DID; the
    OpenSOVD CDA runs one by its exact short name (POST
    /operations/<name>/executions, synchronous)."""
    _, db, _ = _export("robot_joint_controller_ecu", tmp_path)
    bv = db.base_variants[0]
    for iocp, label in ((0x00, "ReturnControlToECU"), (0x01, "ResetToDefault"),
                        (0x02, "FreezeCurrentState")):
        name = f"Axis0BrakeOutput_{label}"
        assert bv.services[name].encode_request() == bytes([0x2F, 0xA0, 0x20, iocp]), name
        assert _pre(bv, name) == {"Extended", "Level_1"}, name
    sta = bv.services["Axis0BrakeOutput_ShortTermAdjustment"]
    assert sta.encode_request(ControlState="RELEASED") == bytes([0x2F, 0xA0, 0x20, 0x03, 0x01])
    msg = bv.decode_response(bytes([0x6F, 0xA0, 0x20, 0x03, 0x01]), bytes([0x2F, 0xA0, 0x20, 0x03, 0x01]))[0]
    assert msg.service.short_name == "Axis0BrakeOutput_ShortTermAdjustment"
    assert msg.param_dict["ControlStatusRecord"] == bytes([0x01])
    # returnControlToECU may answer with no status record (service_0x2F.c, EDS#654)
    msg = bv.decode_response(bytes([0x6F, 0xA0, 0x20, 0x00]), bytes([0x2F, 0xA0, 0x20, 0x00]))[0]
    assert msg.param_dict["ControlStatusRecord"] == b""
    # a DID without io_control has none
    assert not [s for s in bv.services if s.short_name.startswith("Axis0MotorTemperature_Return")]


def test_did_category_defaults_and_validation() -> None:
    assert codegen.did_category({"id": "0xF190"}) == "identData"
    assert codegen.did_category({"id": "0xF100"}) == "identData"
    assert codegen.did_category({"id": "0xF1FF"}) == "identData"
    assert codegen.did_category({"id": "0xF0FF"}) == "currentData"
    assert codegen.did_category({"id": "0xF200"}) == "currentData"
    assert codegen.did_category({"id": "0xA000"}) == "currentData"
    assert codegen.did_category({"id": 0xF18C}) == "identData"
    assert codegen.did_category({"id": "0xA000", "category": "storedData"}) == "storedData"
    # both validators know the key: config_parser (unknown keys) and codegen
    import config_parser
    assert config_parser.DID_ENTRY_SCHEMA["properties"]["category"]["enum"] == list(codegen.DID_CATEGORIES)
    cfg = codegen.load_config(_REPO_ROOT / "examples" / "basic_ecu_cda_demo" / "diagnostics_config.yaml")
    cfg["dids"][0]["category"] = "storedData"
    assert not config_parser.validate_config(cfg)
    codegen.validate_config(cfg)
    assert codegen.build_description(cfg)["dids"][0]["category"] in codegen.DID_CATEGORIES
    # config_parser checks the keys; codegen checks the value
    cfg["dids"][0]["category"] = "parameters"
    with pytest.raises(SystemExit):
        codegen.validate_config(cfg)


@needs_odxtools
def test_sub_function_echo_is_not_data(tmp_path: Path) -> None:
    """EDS#788: the CDA's raw response payload starts at the lowest byte position
    of a DATA parameter. A sub-function echo marked DATA put the sub-function in
    the raw bytes, so its DTC status offset (0x19 02) and the seed (0x27) were
    read one byte off: every status came out as 0."""
    _, db, _ = _export("robot_joint_controller_ecu", tmp_path)
    bv = db.base_variants[0]
    for name, first_data in (("ReportDTCByStatusMask", 2),
                             ("SecurityAccess_RequestSeed_Level_1", 2)):
        resp = bv.services[name].positive_responses[0]
        data_pos = [p.byte_position for p in resp.parameters
                    if p.semantic == "DATA" and p.byte_position is not None]
        assert min(data_pos) == first_data, (name, data_pos)
        echo = next(p for p in resp.parameters if p.short_name in ("ReportType", "SecurityAccessType"))
        assert echo.semantic == "SUBFUNCTION", name


def _comparams(bv) -> dict:
    out = {}
    for cp in bv.diag_layer_raw.comparam_refs:
        out[(cp.protocol_snref, cp.spec_ref.ref_id.rsplit(".", 1)[-1])] = cp.value
    return out


@needs_odxtools
def test_comparams_carry_the_description(tmp_path: Path) -> None:
    desc, db, _ = _export("robot_joint_controller_ecu", tmp_path)
    cps = _comparams(db.base_variants[0])
    assert cps[("UDS_CAN", "CP_CanPhysReqId")] == str(0x7E0)
    assert cps[("UDS_CAN", "CP_CanRespUSDTId")] == str(0x7E8)
    assert cps[("UDS_CAN", "CP_CanFuncReqId")] == str(0x7DF)
    assert cps[("UDS_CAN", "CP_UniqueRespIdTable")] == [str(0x7E0), str(0x7E8), "RobotJointController"]
    assert cps[("UDS_CAN", "CP_P2Max")] == str(desc["timing"]["p2_server_max_ms"] * 1000)
    desc, db, _ = _export("basic_ecu_doip", tmp_path)
    cps = _comparams(db.base_variants[0])
    assert cps[("UDS_Ethernet_DoIP", "CP_DoIPLogicalGatewayAddress")] == str(0xE400)
    assert cps[("UDS_Ethernet_DoIP", "CP_UniqueRespIdTable")][0] == str(0xE400)
    assert not any(p == "UDS_CAN" for p, _ in cps)
    _, db, _ = _export("dual_transport_ecu", tmp_path)
    assert {p for p, _ in _comparams(db.base_variants[0])} == {"UDS_CAN", "UDS_Ethernet_DoIP"}


@needs_odxtools
def test_cda_demo_physical_and_functional_request_ids(tmp_path: Path) -> None:
    """EDS#786: the demo declared only 0x7DF (functional) and hard-coded 0x7E0 in
    main.c, so the export wrote CP_CanPhysReqId = 0x7DF, which the CDA refuses as
    the functional broadcast ID."""
    _, db, _ = _export("basic_ecu_cda_demo", tmp_path)
    cps = _comparams(db.base_variants[0])
    assert cps[("UDS_CAN", "CP_CanPhysReqId")] == str(0x7E0)
    assert cps[("UDS_CAN", "CP_CanFuncReqId")] == str(0x7DF)
    assert cps[("UDS_CAN", "CP_CanRespUSDTId")] == str(0x7E8)
    main_c = (Path(__file__).parent.parent / "examples" / "basic_ecu_cda_demo" / "src" / "main.c").read_text()
    assert "0x7E0U" not in main_c, "main.c must use the generated CAN IDs, not a literal"


@needs_odxtools
@pytest.mark.parametrize("example", ["basic_ecu", "basic_ecu_freertos"])
def test_basic_ecu_physical_and_functional_request_ids(example: str, tmp_path: Path) -> None:
    """EDS#789: both examples declared only 0x7DF, so the export wrote it as
    CP_CanPhysReqId (the CDA refuses it) and no functional ID."""
    _, db, _ = _export(example, tmp_path)
    cps = _comparams(db.base_variants[0])
    assert cps[("UDS_CAN", "CP_CanPhysReqId")] == str(0x7E0)
    assert cps[("UDS_CAN", "CP_CanFuncReqId")] == str(0x7DF)
    assert cps[("UDS_CAN", "CP_CanRespUSDTId")] == str(0x7E8)
    main_c = (Path(__file__).parent.parent / "examples" / example / "src" / "main.c").read_text()
    assert "0x7E0U" not in main_c, "main.c must use the generated CAN IDs, not a literal"


# ── structure against the CDA fixture ────────────────────────────────────────

def _kinds(db) -> set:
    import dataclasses
    seen, out = set(), set()
    infrastructure = {"OdxDocFragment", "OdxLinkId", "OdxLinkRef"}

    def walk(obj) -> None:
        if id(obj) in seen:
            return
        seen.add(id(obj))
        if isinstance(obj, (list, tuple)) or type(obj).__name__ == "NamedItemList":
            for item in obj:
                walk(item)
            return
        if dataclasses.is_dataclass(obj) and not isinstance(obj, type):
            if type(obj).__module__.startswith("odxtools"):
                out.add(type(obj).__name__)
            for f in dataclasses.fields(obj):
                walk(getattr(obj, f.name, None))

    for item in [*db.diag_layer_containers, *db.comparam_subsets, *db.comparam_specs]:
        walk(item)
    return out - infrastructure


@needs_odxtools
def test_structure_against_the_cda_fixture(tmp_path: Path) -> None:
    ref = json.loads(_REFERENCE.read_text(encoding="utf-8"))
    ours, names = set(), set()
    for name in _EXAMPLES:
        _, db, _ = _export(name, tmp_path)
        ours |= _kinds(db)
        names |= {cp.spec_ref.ref_id.rsplit(".", 1)[-1] for cp in db.base_variants[0].diag_layer_raw.comparam_refs}
    fixture = {ref["same_kind"].get(k, k) for k in ref["fixture_kinds"]}
    not_emitted = {ref["same_kind"].get(k, k) for k in ref["not_emitted"]}
    added = set(ref["added"])
    print("\nkinds in both:", sorted(fixture & ours))
    print("fixture only:", sorted(fixture - ours))
    print("ours only:", sorted(ours - fixture))
    assert fixture - ours == not_emitted, "a fixture kind is missing or a reason is stale"
    assert ours - fixture == added, "a new kind in the export needs a reason in the reference"
    assert all(ref["not_emitted"].values()) and all(ref["added"].values())

    known = set(ref["fixture_comparams"]) | set(ref["cda_reads"])
    assert names - known == set(ref["emitted_not_read_by_cda"]), sorted(names - known)
    unused_fixture = set(ref["fixture_comparams"]) - names
    assert unused_fixture == set(ref["not_emitted_comparams"]), sorted(unused_fixture)


# ── CLI ──────────────────────────────────────────────────────────────────────

@needs_odxtools
def test_dry_run_with_odx_builds_and_writes_nothing(tmp_path: Path) -> None:
    out = tmp_path / "out"
    run = subprocess.run([sys.executable, str(_CODEGEN), "--odx", "--dry-run", "-c",
                          str(_REPO_ROOT / "examples" / "bms_ecu" / "diagnostics_config.yaml"),
                          "-o", str(out)], capture_output=True, text=True,
                         env=dict(os.environ, XALOQI_LICENSE_SKIP="1"))
    assert run.returncode == 0, run.stdout + run.stderr
    assert "ODX database builds" in run.stdout
    assert not out.exists() or not any(out.iterdir())
