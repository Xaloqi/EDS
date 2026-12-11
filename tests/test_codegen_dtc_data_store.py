# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#388] dtc_snapshots, dtc_extended_data and per-DTC references in YAML.

EDS#732 added the snapshot / extended-data store (config/dtc_data_store.c) and
its run-time layout check, dtc_data_store_set_layout(). This is the YAML side:
codegen turns the blocks into that layout, computes both pools and the largest
per-DTC capture, and refuses at generation time everything the run-time check
would refuse at boot, plus the YAML mistakes it cannot see (unknown names,
unknown keys, missing update rule).

Record numbers: snapshot 0x01-0xEF and 0xF1-0xFE (ISO 14229-1:2026 Table 318;
0x00 and 0xF0 are legislated, 0xFF means all); extended data 0x01-0x8F
(Annex D.8 Table D.15; EDS has no OBD or regulated records).

Before this change codegen knew none of these keys: it ignored the blocks and
generated an ECU without records.

Runs without the commercial templates: validation happens before rendering.
"""

import os
import subprocess
import sys
import textwrap
from pathlib import Path

import pytest

_REPO_ROOT = Path(__file__).resolve().parent.parent
_CODEGEN = _REPO_ROOT / "tools" / "codegen.py"
sys.path.insert(0, str(_REPO_ROOT / "tools"))
import codegen  # noqa: E402

_HEAD = textwrap.dedent(
    """\
    schema_version: 1
    metadata:
      ecu_name: "DtcEcu"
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
    """
)

_SNAPSHOTS = textwrap.dedent(
    """\
    dtc_snapshots:
      - name: env
        record_number: "0x01"
        update: latest
        dids: ["0x0100", "0x0101"]
    """
)

_EXTDATA = textwrap.dedent(
    """\
    dtc_extended_data:
      - record_number: "0x01"
        content: occurrence_counter
      - record_number: "0x10"
        content: app
        length: 4
    """
)

_DTCS = textwrap.dedent(
    """\
    dtcs:
      - code: "0xC00100"
        description: "a"
        snapshots: [env]
        extended_data: ["0x01", "0x10"]
      - code: "0xC00200"
        description: "b"
    """
)


def _yaml(snapshots: str = _SNAPSHOTS, extdata: str = _EXTDATA, dtcs: str = _DTCS,
          extra: str = "") -> str:
    return _HEAD + snapshots + extdata + dtcs + extra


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


def _layout(text: str, tmp_path: Path):
    cfg = tmp_path / "diagnostics_config.yaml"
    cfg.write_text(text, encoding="utf-8")
    loaded = codegen.load_config(cfg)
    codegen.validate_config(loaded)
    return codegen._dtc_data_layout(loaded)


# ── accepted, and what codegen computes ──────────────────────────────────────

def test_valid_blocks_are_accepted(tmp_path):
    r = _run(tmp_path, _yaml())
    assert r.returncode == 0, r.stdout + r.stderr


def test_layout_packs_records_and_sizes_the_pools(tmp_path):
    lay = _layout(_yaml(), tmp_path)
    assert lay is not None
    # One snapshot (2 + 1 data bytes) and two extended-data records (1 and 4).
    (snap,) = lay["snapshots"]
    assert (snap["dtc_code_int"], snap["record_number"], snap["offset"], snap["length"]) \
        == (0xC00100, 0x01, 0, 3)
    assert snap["dids_array"] == "s_dtc_snap_dids_env"
    assert lay["snapshot_dids"] == [{"c_array": "s_dtc_snap_dids_env",
                                     "dids": ["0x0100U", "0x0101U"]}]
    assert snap["update_rule"] == "DTC_SNAPSHOT_UPDATE_LATEST"
    ext = [(e["record_number"], e["offset"], e["length"], e["content"]) for e in lay["extdata"]]
    assert ext == [(0x01, 0, 1, "DTC_EXTDATA_OCCURRENCE_COUNTER"),
                   (0x10, 2, 4, "DTC_EXTDATA_APP")]
    assert lay["snapshot_pool_bytes"] == 4      # 1 stored byte + 3
    assert lay["extdata_pool_bytes"] == 7       # (1 + 1) + (1 + 4)
    assert lay["capture_bytes"] == 7            # snapshot 3 + app 4; the counter is not captured
    assert lay["snapshots_persist"] and lay["extdata_persist"]
    assert lay["has_app_extdata"]


def test_one_snapshot_definition_serves_several_dtcs(tmp_path):
    dtcs = _DTCS.replace('description: "b"', 'description: "b"\n    snapshots: [env]')
    lay = _layout(_yaml(dtcs=dtcs), tmp_path)
    assert [(s["dtc_code_int"], s["offset"]) for s in lay["snapshots"]] \
        == [(0xC00100, 0), (0xC00200, 4)]
    assert lay["snapshot_pool_bytes"] == 8
    assert len(lay["snapshot_dids"]) == 1      # one DID array, shared

def test_records_of_a_dtc_are_in_ascending_order(tmp_path):
    snaps = _SNAPSHOTS + ('  - name: early\n    record_number: "0x02"\n'
                          '    update: first\n    dids: ["0x0101"]\n')
    dtcs = _DTCS.replace("snapshots: [env]", "snapshots: [early, env]")
    lay = _layout(_yaml(snapshots=snaps, dtcs=dtcs), tmp_path)
    assert [s["record_number"] for s in lay["snapshots"]] == [0x01, 0x02]
    assert lay["snapshots"][1]["update_rule"] == "DTC_SNAPSHOT_UPDATE_FIRST"


def test_no_blocks_means_no_layout(tmp_path):
    lay = _layout(_HEAD + "dtcs:\n  - code: \"0xC00100\"\n    description: \"a\"\n", tmp_path)
    assert lay is None


def test_persist_can_be_turned_off_per_pool(tmp_path):
    lay = _layout(_yaml(extra="dtc_data_persist:\n  extended_data: false\n"), tmp_path)
    assert lay["snapshots_persist"] and not lay["extdata_persist"]


# ── refusals: names, keys and references ─────────────────────────────────────

def test_unknown_did_is_refused(tmp_path):
    _refused(tmp_path, _yaml(snapshots=_SNAPSHOTS.replace("0x0101", "0x0999")),
             "dtc_snapshots[0]", "0x0999", "not declared")


def test_core_served_did_is_refused(tmp_path):
    _refused(tmp_path, _yaml(snapshots=_SNAPSHOTS.replace("0x0101", "0xF186")),
             "0xF186", "served by the stack")


def test_not_readable_did_is_refused(tmp_path):
    _refused(tmp_path, _yaml(snapshots=_SNAPSHOTS.replace("0x0101", "0x0102")),
             "0x0102", "not readable")


def test_did_twice_in_one_snapshot_is_refused(tmp_path):
    _refused(tmp_path, _yaml(snapshots=_SNAPSHOTS.replace("0x0101", "0x0100")),
             "0x0100", "twice")


def test_unknown_snapshot_name_is_refused(tmp_path):
    _refused(tmp_path, _yaml(dtcs=_DTCS.replace("[env]", "[envv]")),
             "dtcs[0]", "envv", "dtc_snapshots")


def test_unknown_extdata_record_is_refused(tmp_path):
    _refused(tmp_path, _yaml(dtcs=_DTCS.replace('"0x10"]', '"0x11"]')),
             "dtcs[0]", "0x11", "dtc_extended_data")


def test_duplicate_snapshot_name_is_refused(tmp_path):
    snaps = _SNAPSHOTS + _SNAPSHOTS.split("\n", 1)[1].replace('"0x01"', '"0x02"')
    _refused(tmp_path, _yaml(snapshots=snaps), "env", "already")


def test_two_snapshots_with_one_record_number_on_a_dtc_are_refused(tmp_path):
    snaps = _SNAPSHOTS + _SNAPSHOTS.split("\n", 1)[1].replace("name: env", "name: env2")
    dtcs = _DTCS.replace("snapshots: [env]", "snapshots: [env, env2]")
    _refused(tmp_path, _yaml(snapshots=snaps, dtcs=dtcs), "dtcs[0]", "0x01", "twice")


def test_duplicate_extdata_record_number_is_refused(tmp_path):
    ext = _EXTDATA.replace('"0x10"', '"0x01"')
    _refused(tmp_path, _yaml(extdata=ext), "dtc_extended_data[1]", "0x01", "already")


def test_unknown_key_is_refused(tmp_path):
    _refused(tmp_path, _yaml(snapshots=_SNAPSHOTS.replace("update:", "updat:")),
             "dtc_snapshots[0]", "updat")
    _refused(tmp_path, _yaml(extra="dtc_data_persist:\n  snapshot: false\n"),
             "dtc_data_persist", "snapshot")


def test_missing_or_bad_update_rule_is_refused(tmp_path):
    _refused(tmp_path, _yaml(snapshots=_SNAPSHOTS.replace("    update: latest\n", "")),
             "dtc_snapshots[0]", "update", "latest", "first")
    _refused(tmp_path, _yaml(snapshots=_SNAPSHOTS.replace("latest", "newest")),
             "dtc_snapshots[0]", "newest")


def test_bad_content_and_length_are_refused(tmp_path):
    _refused(tmp_path, _yaml(extdata=_EXTDATA.replace("content: app", "content: aging")),
             "dtc_extended_data[1]", "aging")
    _refused(tmp_path, _yaml(extdata=_EXTDATA.replace("    length: 4\n", "")),
             "dtc_extended_data[1]", "length")
    _refused(tmp_path,
             _yaml(extdata=_EXTDATA.replace("content: occurrence_counter",
                                            "content: occurrence_counter\n    length: 2")),
             "dtc_extended_data[0]", "occurrence_counter", "1 byte")


def test_references_need_a_list(tmp_path):
    _refused(tmp_path, _yaml(dtcs=_DTCS.replace("[env]", "env")), "dtcs[0]", "snapshots", "list")


# ── refusals: record-number ranges (Table 318, Annex D Table D.15) ───────────

@pytest.mark.parametrize("rec", ["0x00", "0xF0", "0xFF"])
def test_reserved_snapshot_record_numbers_are_refused(tmp_path, rec):
    _refused(tmp_path, _yaml(snapshots=_SNAPSHOTS.replace('"0x01"', f'"{rec}"')),
             "dtc_snapshots[0]", rec, "0x01-0xEF", "0xF1-0xFE")


@pytest.mark.parametrize("rec", ["0xEF", "0xF1", "0xFE"])
def test_manufacturer_snapshot_record_numbers_are_accepted(tmp_path, rec):
    r = _run(tmp_path, _yaml(snapshots=_SNAPSHOTS.replace('"0x01"', f'"{rec}"')))
    assert r.returncode == 0, r.stdout + r.stderr


@pytest.mark.parametrize("rec", ["0x00", "0x90", "0xA0", "0xF0", "0xFE", "0xFF"])
def test_non_manufacturer_extdata_record_numbers_are_refused(tmp_path, rec):
    ext = _EXTDATA.replace('"0x10"', f'"{rec}"')
    dtcs = _DTCS.replace('"0x10"', f'"{rec}"')
    _refused(tmp_path, _yaml(extdata=ext, dtcs=dtcs),
             "dtc_extended_data[1]", rec, "0x01-0x8F")


def test_extdata_0x8f_is_accepted(tmp_path):
    ext = _EXTDATA.replace('"0x10"', '"0x8F"')
    dtcs = _DTCS.replace('"0x10"', '"0x8F"')
    r = _run(tmp_path, _yaml(extdata=ext, dtcs=dtcs))
    assert r.returncode == 0, r.stdout + r.stderr


# ── refusals: sizes ───────────────────────────────────────────────────────────

def test_persisted_pool_over_one_nvm_record_is_refused_with_the_excess(tmp_path):
    # Big (400) + Voltage (2) + Temperature (1) = 403 data bytes per record;
    # two DTCs -> 2 x 404 = 808 bytes, 499 fit one NVM record: 309 over.
    snaps = _SNAPSHOTS.replace('["0x0100", "0x0101"]', '["0x0100", "0x0101", "0x0103"]')
    dtcs = _DTCS.replace('description: "b"', 'description: "b"\n    snapshots: [env]')
    _refused(tmp_path, _yaml(snapshots=snaps, dtcs=dtcs),
             "808", "499", "309 bytes over", "dtc_data_persist")


def test_ram_only_pool_may_exceed_one_nvm_record(tmp_path):
    snaps = _SNAPSHOTS.replace('["0x0100", "0x0101"]', '["0x0100", "0x0101", "0x0103"]')
    dtcs = _DTCS.replace('description: "b"', 'description: "b"\n    snapshots: [env]')
    r = _run(tmp_path, _yaml(snapshots=snaps, dtcs=dtcs,
                             extra="dtc_data_persist:\n  snapshots: false\n"))
    assert r.returncode == 0, r.stdout + r.stderr


def test_capture_over_the_stack_buffer_cap_is_refused(tmp_path):
    # 3 x 400-byte DIDs would be 1200 bytes on the monitor's stack (cap 1024).
    head = _HEAD.replace('data_length: 400', 'data_length: 400\n'
                         '  - id: "0x0104"\n    name: "Big2"\n    access: ["read"]\n'
                         '    min_session: default\n    read_security_level: 0\n'
                         '    write_security_level: 0\n    data_length: 400\n'
                         '  - id: "0x0105"\n    name: "Big3"\n    access: ["read"]\n'
                         '    min_session: default\n    read_security_level: 0\n'
                         '    write_security_level: 0\n    data_length: 400')
    snaps = _SNAPSHOTS.replace('["0x0100", "0x0101"]', '["0x0103", "0x0104", "0x0105"]')
    r = _run(tmp_path, head + snaps + _EXTDATA + _DTCS
             + "dtc_data_persist:\n  snapshots: false\n")
    out = r.stdout + r.stderr
    assert r.returncode == 1, out
    assert "dtcs[0]" in out and "1204" in out and "1024" in out


def test_more_than_sixteen_records_on_one_dtc_is_refused(tmp_path):
    snaps = "dtc_snapshots:\n" + "".join(
        f'  - name: s{i}\n    record_number: "0x{i:02X}"\n    update: latest\n'
        '    dids: ["0x0101"]\n' for i in range(1, 16))
    dtcs = _DTCS.replace("snapshots: [env]",
                         "snapshots: [" + ", ".join(f"s{i}" for i in range(1, 16)) + "]")
    _refused(tmp_path, _yaml(snapshots=snaps, dtcs=dtcs), "dtcs[0]", "17 records", "16")


def test_0x16_response_over_the_payload_is_refused(tmp_path):
    # 0x16 answers across DTCs: 3 + per record (4 + length). Eight DTCs with
    # one 508-byte app record: the pool (8 x 509 = 4072) fits, but
    # 3 + 8 x 512 = 4099 > 4095.
    ext = ('dtc_extended_data:\n  - record_number: "0x20"\n    content: app\n'
           '    length: 508\n')
    dtcs = "dtcs:\n" + "".join(
        f'  - code: "0xC001{i:02X}"\n    description: "d"\n    extended_data: ["0x20"]\n'
        for i in range(8))
    _refused(tmp_path, _yaml(snapshots="", extdata=ext, dtcs=dtcs,
                             extra="dtc_data_persist:\n  extended_data: false\n"),
             "0x16", "4099", "4095")


def test_pool_over_the_kconfig_range_is_refused(tmp_path):
    ext = ('dtc_extended_data:\n  - record_number: "0x20"\n    content: app\n'
           '    length: 500\n')
    dtcs = "dtcs:\n" + "".join(
        f'  - code: "0xC001{i:02X}"\n    description: "d"\n    extended_data: ["0x20"]\n'
        for i in range(9))
    _refused(tmp_path, _yaml(snapshots="", extdata=ext, dtcs=dtcs,
                             extra="dtc_data_persist:\n  extended_data: false\n"),
             "extended-data pool", "4509", "4096")
