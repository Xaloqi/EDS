# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS-toolchain#335] The YAML side of the fault record (core/eds_fault_record.h).

`fault_record:` names a DTC, its snapshot record and the DIDs that report a fatal
error. codegen refuses a block that names something the config does not declare,
or that core/eds_fault_record.c would answer wrongly at runtime; config_parser.py
applies the same rules. FAULT_RECORD_DIDS must match core's lengths and callbacks.

Runs without the commercial templates: validation happens before rendering.
Base config: examples/robot_joint_controller_ecu.
"""

import copy
import re
import sys
from pathlib import Path

import pytest
import yaml

_REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(_REPO / "tools"))
import codegen  # noqa: E402
import config_parser  # noqa: E402

_ROBOT = yaml.safe_load(
    (_REPO / "examples/robot_joint_controller_ecu/diagnostics_config.yaml").read_text("utf-8"))
_CORE_H = (_REPO / "core/eds_fault_record.h").read_text("utf-8")


@pytest.fixture
def cfg():
    return copy.deepcopy(_ROBOT)


def _did(cfg, did_id):
    return next(d for d in cfg["dids"] if d["id"] == did_id)


def _snap(cfg):
    return next(s for s in cfg["dtc_snapshots"] if s["name"] == "fatal")


def _drop_did(cfg, did_id):
    cfg["dids"].remove(_did(cfg, did_id))


def test_the_robot_example_is_valid_and_gives_the_context(cfg):
    codegen.validate_config(cfg)
    assert config_parser.validate_config(cfg) == []
    expected = {"dtc_code": 0xD00100, "snapshot_record": 0x20, "on_fatal": "reboot",
                "dids": {"class": 0xFD00, "pc": 0xFD01, "thread": 0xFD02,
                         "count": 0xFD03, "cause": 0xFD04}}
    assert codegen.build_uds_init_context(cfg)["fault_record"] == expected
    assert codegen.build_dtc_config_context(cfg)["fault_record"] == expected
    keys = {d["id"]: d["fault_record_key"] for d in codegen._build_did_list(cfg)
            if d["fault_record_key"]}
    assert sorted(keys.values()) == sorted(expected["dids"])


def test_no_block_gives_no_context(cfg):
    del cfg["fault_record"]
    cfg["dids"] = [d for d in cfg["dids"] if d.get("source") != "fault_record"]
    assert codegen.fault_record_errors(cfg) == []
    assert codegen._fault_record(cfg) is None


def test_lengths_and_callbacks_match_core():
    for key, length in codegen.FAULT_RECORD_DIDS.items():
        m = re.search(rf"EDS_FAULT_RECORD_DID_{key.upper()}_LEN\s+\(?(\d+)U?", _CORE_H)
        assert m, f"core/eds_fault_record.h has no length for {key}"
        assert int(m.group(1)) == length
        assert f"eds_fault_record_read_{key}(" in _CORE_H


def _set(path, value):
    def edit(cfg):
        node = cfg
        for p in path[:-1]:
            node = node[p]
        node[path[-1]] = value
    return edit


def _del(path):
    def edit(cfg):
        node = cfg
        for p in path[:-1]:
            node = node[p]
        del node[path[-1]]
    return edit


# name: (edit, text the message must have)
REFUSED = {
    "not-a-mapping": (_set(["fault_record"], "yes"), "must be a mapping"),
    "null": (_set(["fault_record"], None), "must be a mapping"),
    "unknown-key": (_set(["fault_record", "dtcs"], "0xD00100"), "unknown key"),
    "on-fatal": (_set(["fault_record", "on_fatal"], "ignore"), "'reboot' or 'halt'"),
    "no-dids": (_del(["fault_record", "dids"]), "at least 'class'"),
    "no-class": (_del(["fault_record", "dids", "class"]), "at least 'class'"),
    "unknown-did-key": (_set(["fault_record", "dids", "lr"], "0xFD05"), "unknown key"),
    "did-not-hex": (_set(["fault_record", "dids", "pc"], 64769), "4-digit hex"),
    "did-twice": (_set(["fault_record", "dids", "pc"], "0xFD00"), "already used"),
    "did-undeclared": (lambda c: _drop_did(c, "0xFD03"), "0xFD03 is not declared in 'dids'"),
    "did-stub": (lambda c: _did(c, "0xFD01").pop("source"), "needs 'source: fault_record'"),
    "did-writable": (lambda c: _did(c, "0xFD01").update(
        access=["read", "write"], write_security_level=1), "must be read-only"),
    "did-length": (lambda c: _did(c, "0xFD01").update(data_length=4), "needs data_length: 8"),
    "did-not-named": (_del(["fault_record", "dids", "cause"]), "does not name them"),
    "block-removed-dids-left": (_del(["fault_record"]), "there is no 'fault_record' block"),
    "dtc-undeclared": (_set(["fault_record", "dtc"], "0xD00199"), "0xD00199 is not declared in 'dtcs'"),
    "dtc-not-hex": (_set(["fault_record", "dtc"], 13631744), "6-digit hex"),
    "record-0": (_set(["fault_record", "snapshot_record"], 0), "0x01-0xFE"),
    "record-FF": (_set(["fault_record", "snapshot_record"], "0xFF"), "0x01-0xFE"),
    "record-of-another-dtc": (_set(["fault_record", "snapshot_record"], "0x01"),
                              "no snapshot with record number 0x01"),
    "snapshot-first": (lambda c: _snap(c).update(update="first"), "'update: latest'"),
    "snapshot-without-class": (lambda c: _snap(c)["dids"].remove("0xFD00"), "must hold the class DID"),
    "app-did-before-fault-dids": (lambda c: _snap(c)["dids"].insert(0, "0xA003"),
                                  "before any other DID"),
}


@pytest.mark.parametrize("name", REFUSED)
def test_refused_by_both_tools(cfg, name, capsys):
    edit, text = REFUSED[name]
    edit(cfg)
    assert any(text in e for e in codegen.fault_record_errors(cfg)), codegen.fault_record_errors(cfg)
    with pytest.raises(SystemExit) as exc:
        codegen.validate_config(cfg)
    assert exc.value.code == 1
    out = capsys.readouterr()
    assert config_parser.validate_config(cfg), "config_parser.py accepts it"
    assert out.out + out.err


def test_default_value_is_refused_by_both_tools(cfg, capsys):
    _did(cfg, "0xFD00")["default_value"] = "0x00"
    with pytest.raises(SystemExit):
        codegen.validate_config(cfg)
    out = capsys.readouterr()
    assert "remove default_value" in out.out + out.err
    assert any("default_value" in e for e in config_parser.validate_config(cfg))


def test_an_application_did_after_the_fault_dids_is_accepted(cfg):
    _snap(cfg)["dids"].append("0xA003")
    assert codegen.fault_record_errors(cfg) == []


def test_a_did_outside_the_snapshot_is_a_warning(cfg, capsys):
    _snap(cfg)["dids"].remove("0xFD01")
    codegen.validate_config(cfg)
    out = capsys.readouterr()
    assert "0xFD01 is not in" in out.out + out.err


@pytest.mark.parametrize("name", ["uds_init.c", "uds_init.h", "did_handlers.c", "dtc_config.h"])
def test_a_template_that_does_not_know_the_block_is_refused(name, cfg, tmp_path, capsys, monkeypatch):
    """An older did_handlers.c template would answer the DIDs with zeros, a CPU exception."""
    templates = tmp_path / "templates"
    templates.mkdir()
    (templates / f"{name}.j2").write_text("/* an old template */\n")
    monkeypatch.setattr(codegen, "RENDER_PLAN",
                        [p for p in codegen.RENDER_PLAN if p[2] == name])
    if name in ("uds_init.c", "dtc_config.h"):   # the older checks of the same kind come first
        cfg.pop("dtc_stored_data")
        for dtc in cfg["dtcs"]:
            dtc.pop("stored_data", None)
            dtc.pop("aging_threshold", None)
    with pytest.raises(SystemExit) as exc:
        codegen.render_and_write(cfg, templates, tmp_path / "out")
    assert exc.value.code == 1
    out = capsys.readouterr()
    assert f"the {name} template" in out.out + out.err
    assert "predates EDS-toolchain#335" in out.out + out.err
    assert not (tmp_path / "out" / name).exists()
