# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#734] dtc_stored_data, per-DTC stored_data and dtc_data_persist.stored_data.

Part 1 of EDS#734 adds stored-data records (ReadDTCInformation 0x05) to
config/dtc_data_store.c, in a third pool (CONFIG_EDS_DTC_STORED_DATA_POOL_BYTES,
default 0). This is the YAML side:

- dtc_stored_data lists the records {record_number 0x01-0xFE, update, dids};
  a DTC names the ones it keeps in stored_data. Their numbers are their own
  space (ISO 14229-1:2026 §11.3.1.5 note 1, §11.3.1.6): a snapshot 0x01 and a
  stored-data 0x01 on one DTC are two records.
- codegen refuses what dtc_data_store_set_layout() refuses at boot (0x00,
  0xFF, a record twice, over 16 records on a DTC, a persisted pool over 499
  bytes, a 0x05 response for 0xFF over 4095 bytes) and the YAML mistakes it
  cannot see; it prints the pool size the build needs.
- the layout is in the uds_init.c and dtc_config.h contexts; a template that
  does not emit it is refused (the templates are EDS-toolchain, part 2).
- --description lists a DTC's stored_data (schema 1.3.0, additive).
- config_parser.py applies the same rules (codegen.dtc_stored_data_errors()).

Runs without the commercial templates: validation happens before rendering.
"""

import json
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
import codegen  # noqa: E402
import config_parser  # noqa: E402

_HEAD = textwrap.dedent(
    """\
    schema_version: 1
    metadata:
      ecu_name: "StoredEcu"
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
      - id: "0x0100"
        name: "Voltage"
        access: ["read"]
        min_session: default
        read_security_level: 0
        write_security_level: 0
        data_length: 2
      - id: "0x0101"
        name: "Temperature"
        access: ["read"]
        min_session: default
        read_security_level: 0
        write_security_level: 0
        data_length: 1
      - id: "0x0102"
        name: "WriteOnly"
        access: ["write"]
        min_session: extended
        read_security_level: 0
        write_security_level: 1
        data_length: 1
      - id: "0x0103"
        name: "Big"
        access: ["read"]
        min_session: default
        read_security_level: 0
        write_security_level: 0
        data_length: 400
    dtc_snapshots:
      - name: env
        record_number: "0x01"
        update: latest
        dids: ["0x0100", "0x0101"]
    """
)

_STORED = textwrap.dedent(
    """\
    dtc_stored_data:
      - record_number: "0x01"
        update: first
        dids: ["0x0101"]
      - record_number: "0x20"
        update: latest
        dids: ["0x0100", "0x0101"]
    """
)

_DTCS = textwrap.dedent(
    """\
    dtcs:
      - code: "0xC00100"
        description: "a"
        snapshots: [env]
        stored_data: ["0x20", "0x01"]
      - code: "0xC00200"
        description: "b"
        stored_data: ["0x20"]
      - code: "0xC00300"
        description: "c"
    """
)


def _yaml(stored: str = _STORED, dtcs: str = _DTCS, extra: str = "") -> str:
    return _HEAD + stored + dtcs + extra


def _run(tmp_path: Path, text: str) -> subprocess.CompletedProcess:
    cfg = tmp_path / "diagnostics_config.yaml"
    cfg.write_text(text, encoding="utf-8")
    env = dict(os.environ, XALOQI_LICENSE_SKIP="1")
    return subprocess.run(
        [sys.executable, str(_CODEGEN), "--config", str(cfg),
         "--out", str(tmp_path / "out"), "--dry-run", "--no-manifest"],
        capture_output=True, text=True, cwd=str(_REPO_ROOT), timeout=120, env=env,
    )


def _refused(tmp_path: Path, text: str, *needles: str) -> None:
    r = _run(tmp_path, text)
    out = r.stdout + r.stderr
    assert r.returncode == 1, out
    for n in needles:
        assert n in out, f"{n!r} not in: {out}"


def _cfg(text: str, tmp_path: Path) -> dict:
    path = tmp_path / "diagnostics_config.yaml"
    path.write_text(text, encoding="utf-8")
    loaded = codegen.load_config(path)
    codegen.validate_config(loaded)
    return loaded


def _layout(text: str, tmp_path: Path):
    return codegen._dtc_data_layout(_cfg(text, tmp_path))


def _dtcs_with(record: str, n: int) -> str:
    return "dtcs:\n" + "".join(
        f'  - code: "0xC001{i:02X}"\n    description: "d"\n    stored_data: ["{record}"]\n'
        for i in range(n))


# ── accepted, and what codegen computes ──────────────────────────────────────

def test_valid_blocks_are_accepted_and_the_pool_size_is_printed(tmp_path):
    r = _run(tmp_path, _yaml())
    assert r.returncode == 0, r.stdout + r.stderr
    # 0xC00100: 0x01 (1 + 1) + 0x20 (1 + 3); 0xC00200: 0x20 (1 + 3)
    assert "CONFIG_EDS_DTC_STORED_DATA_POOL_BYTES>=10" in r.stdout
    # capture: the snapshot (3) and both stored-data records (1 + 3) of 0xC00100
    assert "CONFIG_EDS_DTC_CAPTURE_MAX_BYTES>=7" in r.stdout


def test_layout_rows_are_per_dtc_ascending_and_packed(tmp_path):
    lay = _layout(_yaml(), tmp_path)
    rows = [(r["dtc_code_int"], r["record_number"], r["update_rule"], r["did_count"],
             r["dids_array"], r["offset"], r["length"]) for r in lay["stored_data"]]
    assert rows == [
        (0xC00100, 0x01, "DTC_SNAPSHOT_UPDATE_FIRST", 1, "s_dtc_stored_dids_01", 0, 1),
        (0xC00100, 0x20, "DTC_SNAPSHOT_UPDATE_LATEST", 2, "s_dtc_stored_dids_20", 2, 3),
        (0xC00200, 0x20, "DTC_SNAPSHOT_UPDATE_LATEST", 2, "s_dtc_stored_dids_20", 6, 3),
    ]
    assert lay["stored_data_dids"] == [
        {"c_array": "s_dtc_stored_dids_01", "dids": ["0x0101U"]},
        {"c_array": "s_dtc_stored_dids_20", "dids": ["0x0100U", "0x0101U"]},
    ]
    assert lay["stored_data_pool_bytes"] == 10
    assert lay["stored_data_persist"] is True
    assert lay["capture_bytes"] == 7
    # The snapshot pool is unchanged by stored data.
    assert lay["snapshot_pool_bytes"] == 4 and lay["extdata_pool_bytes"] == 0


def test_a_snapshot_and_a_stored_data_record_may_share_a_number(tmp_path):
    # 0xC00100 has snapshot 0x01 (env) and stored-data 0x01: separate spaces.
    lay = _layout(_yaml(), tmp_path)
    assert (0xC00100, 0x01) in [(s["dtc_code_int"], s["record_number"]) for s in lay["snapshots"]]
    assert (0xC00100, 0x01) in [(s["dtc_code_int"], s["record_number"]) for s in lay["stored_data"]]


def test_stored_data_alone_makes_a_layout(tmp_path):
    text = _yaml(dtcs='dtcs:\n  - code: "0xC00100"\n    description: "a"\n'
                      '    stored_data: ["0x01"]\n')
    lay = _layout(text, tmp_path)
    assert lay is not None and not lay["snapshots"] and not lay["extdata"]
    assert lay["stored_data_pool_bytes"] == 2
    assert lay["extdata_pool_bytes"] == 0   # the aging-only placeholder byte is not needed


def test_no_stored_data_keeps_the_keys_empty(tmp_path):
    text = _yaml(stored="", dtcs='dtcs:\n  - code: "0xC00100"\n    description: "a"\n'
                                 '    snapshots: [env]\n')
    lay = _layout(text, tmp_path)
    assert lay["stored_data"] == [] and lay["stored_data_dids"] == []
    assert lay["stored_data_pool_bytes"] == 0


def test_persist_can_be_turned_off(tmp_path):
    lay = _layout(_yaml(extra="dtc_data_persist:\n  stored_data: false\n"), tmp_path)
    assert lay["stored_data_persist"] is False and lay["snapshots_persist"] is True


def test_both_contexts_carry_the_stored_data_layout(tmp_path):
    cfg = _cfg(_yaml(), tmp_path)
    a = codegen.build_uds_init_context(cfg)["dtc_data"]
    b = codegen.build_dtc_config_context(cfg)["dtc_data"]
    assert a == b and len(a["stored_data"]) == 3


# ── refused ──────────────────────────────────────────────────────────────────

@pytest.mark.parametrize("rec", ["0x00", "0xFF"])
def test_reserved_record_numbers_are_refused(tmp_path, rec):
    _refused(tmp_path, _yaml(stored=_STORED.replace('"0x20"', f'"{rec}"'),
                             dtcs=_dtcs_with("0x01", 1)),
             "dtc_stored_data[1]", f"0x{rec[2:]}", "0x01-0xFE")


@pytest.mark.parametrize("rec", ["0x01", "0xF0", "0xFE"])
def test_manufacturer_record_numbers_are_accepted(tmp_path, rec):
    stored = 'dtc_stored_data:\n  - record_number: "%s"\n    update: latest\n' \
             '    dids: ["0x0101"]\n' % rec
    r = _run(tmp_path, _yaml(stored=stored, dtcs=_dtcs_with(rec, 1)))
    assert r.returncode == 0, r.stdout + r.stderr
    assert "CONFIG_EDS_DTC_STORED_DATA_POOL_BYTES>=2" in r.stdout


def test_a_record_declared_twice_is_refused(tmp_path):
    _refused(tmp_path, _yaml(stored=_STORED.replace('"0x20"', '"0x01"'),
                             dtcs=_dtcs_with("0x01", 1)),
             "dtc_stored_data[1]", "already declared by dtc_stored_data[0]")


def test_a_record_twice_on_a_dtc_is_refused(tmp_path):
    _refused(tmp_path, _yaml(dtcs=_DTCS.replace('["0x20", "0x01"]', '["0x20", "0x20"]')),
             "dtcs[0]", "0x20", "listed twice")


def test_an_undeclared_record_is_refused(tmp_path):
    _refused(tmp_path, _yaml(dtcs=_DTCS.replace('["0x20"]', '["0x21"]')),
             "dtcs[1]", "0x21", "not declared in 'dtc_stored_data'")


def test_unknown_keys_and_a_missing_update_are_refused(tmp_path):
    _refused(tmp_path, _yaml(stored=_STORED.replace("update: first", "update: first\n    name: x")),
             "dtc_stored_data[0]", "unknown key(s) ['name']")
    _refused(tmp_path, _yaml(stored=_STORED.replace("    update: first\n", "")),
             "dtc_stored_data[0]", "'update' must be 'latest'", "no default")


@pytest.mark.parametrize("did, needle", [
    ("0x0199", "not declared in 'dids'"),
    ("0x0102", "not readable"),
    ("0xF186", "served by the stack"),
])
def test_unusable_dids_are_refused(tmp_path, did, needle):
    _refused(tmp_path, _yaml(stored=_STORED.replace('dids: ["0x0101"]', f'dids: ["{did}"]')),
             "dtc_stored_data[0]", did.upper().replace("0X", "0x"), needle)


def test_a_did_twice_in_one_record_is_refused(tmp_path):
    _refused(tmp_path, _yaml(stored=_STORED.replace('["0x0100", "0x0101"]', '["0x0101", "0x0101"]')),
             "dtc_stored_data[1]", "0x0101 is listed twice")


def test_references_need_a_list(tmp_path):
    _refused(tmp_path, _yaml(dtcs=_DTCS.replace('["0x20"]', '"0x20"')),
             "dtcs[1]", "'stored_data' must be a list")


def test_bad_persist_key_is_refused(tmp_path):
    _refused(tmp_path, _yaml(extra="dtc_data_persist:\n  stored: false\n"),
             "dtc_data_persist", "stored_data: true|false")


def test_more_than_sixteen_records_on_a_dtc_counts_every_kind(tmp_path):
    # 1 snapshot + 16 stored-data records = 17 on one DTC.
    stored = "dtc_stored_data:\n" + "".join(
        f'  - record_number: "0x{i:02X}"\n    update: latest\n    dids: ["0x0101"]\n'
        for i in range(1, 17))
    refs = ", ".join(f'"0x{i:02X}"' for i in range(1, 17))
    dtcs = f'dtcs:\n  - code: "0xC00100"\n    description: "a"\n    snapshots: [env]\n' \
           f'    stored_data: [{refs}]\n'
    _refused(tmp_path, _yaml(stored=stored, dtcs=dtcs), "dtcs[0]", "17 records", "16")


def test_persisted_pool_over_one_nvm_record_is_refused(tmp_path):
    stored = 'dtc_stored_data:\n  - record_number: "0x01"\n    update: latest\n' \
             '    dids: ["0x0103"]\n'
    # Two DTCs x (1 + 400) = 802 > 499.
    _refused(tmp_path, _yaml(stored=stored, dtcs=_dtcs_with("0x01", 2)),
             "stored-data pool needs 802 bytes", "499", "303 bytes over",
             "dtc_data_persist.stored_data: false")
    r = _run(tmp_path, _yaml(stored=stored, dtcs=_dtcs_with("0x01", 2),
                             extra="dtc_data_persist:\n  stored_data: false\n"))
    assert r.returncode == 0, r.stdout + r.stderr


def test_0x05_response_for_0xff_over_the_payload_is_refused(tmp_path):
    # Per record: pool 1 + 403 = 404, response 6 + 2 x 3 + 403 = 415.
    # Ten DTCs: the pool (4040) fits in RAM, 2 + 4150 = 4152 > 4095.
    stored = 'dtc_stored_data:\n  - record_number: "0x01"\n    update: latest\n' \
             '    dids: ["0x0103", "0x0100", "0x0101"]\n'
    _refused(tmp_path, _yaml(stored=stored, dtcs=_dtcs_with("0x01", 10),
                             extra="dtc_data_persist:\n  stored_data: false\n"),
             "0x05", "0xFF", "4152", "4095")
    # Nine fit: 2 + 9 x 415 = 3737.
    r = _run(tmp_path, _yaml(stored=stored, dtcs=_dtcs_with("0x01", 9),
                             extra="dtc_data_persist:\n  stored_data: false\n"))
    assert r.returncode == 0, r.stdout + r.stderr


def test_pool_over_the_kconfig_range_is_refused(tmp_path):
    stored = 'dtc_stored_data:\n  - record_number: "0x01"\n    update: latest\n' \
             '    dids: ["0x0103"]\n'
    _refused(tmp_path, _yaml(stored=stored, dtcs=_dtcs_with("0x01", 11),
                             extra="dtc_data_persist:\n  stored_data: false\n"),
             "stored-data pool needs 4411 bytes", "4096")


def test_capture_counts_stored_data_bytes(tmp_path):
    # env (3) + 0x0103 three times would be refused; 0x0103 + 0x0100 in two
    # records: 3 + 402 + 402 = 807 fits; with a third record 1209 > 1024.
    stored = "dtc_stored_data:\n" + "".join(
        f'  - record_number: "0x{i:02X}"\n    update: latest\n'
        '    dids: ["0x0103", "0x0100"]\n' for i in (1, 2, 3))
    dtcs = 'dtcs:\n  - code: "0xC00100"\n    description: "a"\n    snapshots: [env]\n' \
           '    stored_data: ["0x01", "0x02", "0x03"]\n'
    _refused(tmp_path, _yaml(stored=stored, dtcs=dtcs,
                             extra="dtc_data_persist:\n  stored_data: false\n"),
             "dtcs[0]", "1209", "1024")


def test_an_unused_definition_is_a_warning_not_an_error(tmp_path):
    r = _run(tmp_path, _yaml(dtcs=_DTCS.replace('["0x20", "0x01"]', '["0x20"]')))
    assert r.returncode == 0, r.stdout + r.stderr
    assert "dtc_stored_data[0] (0x01): no DTC uses it" in r.stdout + r.stderr


# ── templates must emit the layout ───────────────────────────────────────────

def _render(tmp_path: Path, name: str, template: str, text: str) -> Path:
    tdir = tmp_path / "templates"
    tdir.mkdir()
    (tdir / f"{name}.j2").write_text(template, encoding="utf-8")
    codegen.render_and_write(_cfg(text, tmp_path), tdir, tmp_path / "gen")
    return tmp_path / "gen" / name


@pytest.mark.parametrize("name", ["uds_init.c", "dtc_config.h"])
def test_a_template_without_the_stored_data_layout_is_refused(tmp_path, capsys, name):
    with pytest.raises(SystemExit):
        _render(tmp_path, name, "/* an older template */\n", _yaml())
    err = capsys.readouterr().err
    assert "predates EDS#734" in err and name in err


@pytest.mark.parametrize("name, template", [
    ("uds_init.c", "{% for r in dtc_data.stored_data %}{{ r.record_number }}{% endfor %}"
                   "    .stored_data_count = (uint16_t){{ dtc_data.stored_data | length }}U,\n"),
    ("dtc_config.h", "#define GEN_DTC_STORED_DATA_POOL_BYTES "
                     "{{ dtc_data.stored_data_pool_bytes }}U\n"),
], ids=["uds_init.c", "dtc_config.h"])
def test_a_template_with_the_stored_data_layout_renders(tmp_path, name, template):
    out = _render(tmp_path, name, template, _yaml()).read_text(encoding="utf-8")
    assert ("stored_data_count = (uint16_t)3U" in out) if name == "uds_init.c" \
        else ("GEN_DTC_STORED_DATA_POOL_BYTES 10U" in out)


def test_an_older_template_is_fine_without_stored_data(tmp_path):
    text = _yaml(stored="", dtcs='dtcs:\n  - code: "0xC00100"\n    description: "a"\n'
                                 '    snapshots: [env]\n')
    _render(tmp_path, "uds_init.c", "/* an older template */\n", text)


# ── --description ────────────────────────────────────────────────────────────

def test_stored_data_is_in_the_description(tmp_path):
    import jsonschema
    desc = codegen.build_description(_cfg(_yaml(), tmp_path))
    by_code = {d["code"]: d for d in desc["dtcs"]}
    assert by_code["0xC00100"]["stored_data"] == [
        {"record_number": "0x01", "update": "first", "dids": ["0x0101"], "data_length": 1},
        {"record_number": "0x20", "update": "latest", "dids": ["0x0100", "0x0101"],
         "data_length": 3},
    ]
    assert "stored_data" not in by_code["0xC00300"]   # optional key, only when present
    schema = json.loads((_REPO_ROOT / "schema" / "eds_description.schema.json").read_text())
    jsonschema.validate(desc, schema)
    assert "storedData" in schema["$defs"]


# ── config_parser.py applies the same rules ─────────────────────────────────

def test_config_parser_refuses_what_codegen_refuses(tmp_path):
    good = yaml.safe_load(_yaml())
    assert config_parser.validate_config(good) == []
    bad = yaml.safe_load(_yaml(stored=_STORED.replace('"0x20"', '"0xFF"'),
                               dtcs=_dtcs_with("0x01", 1)))
    errors = config_parser.validate_config(bad)
    assert any("0xFF" in e and "0x01-0xFE" in e for e in errors), errors
    assert "stored_data" in config_parser.DTC_ENTRY_SCHEMA["properties"]
    assert "dtc_stored_data" in config_parser.CONFIG_SCHEMA["properties"]
    persist = config_parser.CONFIG_SCHEMA["properties"]["dtc_data_persist"]["properties"]
    assert "stored_data" in persist
