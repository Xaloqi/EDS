# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""tools/uds_services.yaml against the C it describes.

The data file is what codegen --description and --odx know about the services
served and the DIDs the stack serves itself. The firmware never reads it, so
these tests are what keeps it true: they parse core/uds_access_table.c (the
default table, including rows under #if), service_registration.c and
uds_core_dids.h, and fail on any difference. Each comparison is also run on a
mutated copy of the C, to show that it can fail.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path
from typing import Dict, List, Optional

import pytest
import yaml

_REPO_ROOT = Path(__file__).resolve().parent.parent
_CORE = _REPO_ROOT / "core"
_DATA = _REPO_ROOT / "tools" / "uds_services.yaml"

sys.path.insert(0, str(_REPO_ROOT / "tools"))
import codegen  # noqa: E402

# The C preprocessor gates the data file may name, and their Kconfig option.
_GATES = {"EDS_AUTH_ENABLED": "CONFIG_EDS_AUTH", "EDS_ROE_ENABLED": "CONFIG_EDS_ROE"}

_MASK_SESSIONS = {
    "UDS_ACL_SESSION_DEFAULT": ["default"],
    "UDS_ACL_SESSION_PROGRAMMING": ["programming"],
    "UDS_ACL_SESSION_EXTENDED": ["extended"],
    "UDS_ACL_SESSION_SAFETY": ["safety_system"],
    "UDS_ACL_SESSION_NON_DEFAULT": ["programming", "extended", "safety_system"],
    "UDS_ACL_SESSION_ALL": ["default", "programming", "extended", "safety_system"],
}


def _sid_values(types_h: str) -> Dict[str, int]:
    return {m.group(1): int(m.group(2), 16) for m in re.finditer(
        r"#define\s+(UDS_SID_\w+)\s+\(0x([0-9A-Fa-f]+)U\)", types_h)}


def _security_levels(security_h: str) -> Dict[str, int]:
    return {m.group(1): int(m.group(2), 16) for m in re.finditer(
        r"#define\s+(UDS_SEC_LEVEL_\w+)\s+\(?\s*\(?(?:uint8_t\))?\s*0x([0-9A-Fa-f]+)U", security_h)}


def _gate_of(text: str, pos: int) -> Optional[str]:
    """The #if gate (one level, as the tables use) open at text[pos]."""
    gate = None
    for m in re.finditer(r"^\s*#\s*(if|endif)\b\s*(\w*)", text[:pos], re.M):
        gate = m.group(2) if m.group(1) == "if" else None
    if gate is not None and gate not in _GATES:
        raise AssertionError(f"unknown preprocessor gate {gate!r}: add it to _GATES")
    return _GATES.get(gate) if gate else None


def parse_access_table(table_c: str, sids: Dict[str, int], levels: Dict[str, int]) -> List[dict]:
    body = table_c[table_c.index("k_default_table["):]
    body = body[:body.index("\n};")]
    start = table_c.index("k_default_table[")
    rows = []
    for m in re.finditer(r"\{([^{}]*\.service_id[^{}]*)\}", body):
        fields = dict(re.findall(r"\.(\w+)\s*=\s*([^,]+),", m.group(1)))
        level_raw = fields["required_sec_level"].strip()
        lm = re.search(r"\(uint8_t\)\s*(\d+)U", level_raw)
        level = int(lm.group(1)) if lm else levels[level_raw.split()[0]]
        unlocked = fields["require_unlocked"].strip() == "true"
        rows.append({
            "sid": sids[fields["service_id"].strip()],
            "sessions": _MASK_SESSIONS[fields["session_mask"].strip()],
            "security_level": level if unlocked else 0,
            "kconfig": _gate_of(table_c, start + m.start()),
        })
    return rows


def parse_registration(reg_c: str, sids: Dict[str, int]) -> List[dict]:
    start = reg_c.index("g_uds_service_table[UDS_SERVICE_TABLE_COUNT] = {")
    out = []
    for m in re.finditer(r"\.service_id\s*=\s*(UDS_SID_\w+)", reg_c[start:]):
        out.append({"sid": sids[m.group(1)], "kconfig": _gate_of(reg_c, start + m.start())})
    return out


def parse_core_dids(core_dids_h: str) -> Dict[int, str]:
    return {int(m.group(2), 16): m.group(1) for m in re.finditer(
        r"#define\s+UDS_CORE_DID_(\w+)\s+\(0x([0-9A-Fa-f]{4})U\)", core_dids_h)}


def _c_sources() -> Dict[str, str]:
    return {
        "types": (_CORE / "uds_types.h").read_text(encoding="utf-8"),
        "security": (_CORE / "uds_security.h").read_text(encoding="utf-8"),
        "table": (_CORE / "uds_access_table.c").read_text(encoding="utf-8"),
        "registration": (_CORE / "uds_services" / "service_registration.c").read_text(encoding="utf-8"),
        "core_dids": (_CORE / "uds_core_dids.h").read_text(encoding="utf-8"),
    }


def _data() -> dict:
    return yaml.safe_load(_DATA.read_text(encoding="utf-8"))


def data_vs_c(data: dict, src: Dict[str, str]) -> List[str]:
    """Every difference between the data file and the C, as text. Empty = same."""
    sids = _sid_values(src["types"])
    levels = _security_levels(src["security"])
    table = sorted(parse_access_table(src["table"], sids, levels), key=lambda r: r["sid"])
    reg = sorted(parse_registration(src["registration"], sids), key=lambda r: r["sid"])
    rows = sorted(({"sid": int(s["sid"], 16), "sessions": s["sessions"],
                    "security_level": s["security_level"], "kconfig": s.get("kconfig")}
                   for s in data["services"]), key=lambda r: r["sid"])
    errors = []
    if rows != table:
        errors.append(f"services vs k_default_table:\n  data: {rows}\n  C:    {table}")
    reg_view = [{"sid": r["sid"], "kconfig": r["kconfig"]} for r in rows]
    if reg_view != reg:
        errors.append(f"services vs g_uds_service_table:\n  data: {reg_view}\n  C:    {reg}")
    core = parse_core_dids(src["core_dids"])
    data_dids = {int(d["id"], 16) for d in data["stack_dids"]}
    if data_dids != set(core):
        errors.append(f"stack_dids {sorted(map(hex, data_dids))} vs uds_core_dids.h "
                      f"{sorted(map(hex, core))}")
    return errors


# ── the real files ───────────────────────────────────────────────────────────

def test_parsers_find_every_row() -> None:
    src = _c_sources()
    sids = _sid_values(src["types"])
    table = parse_access_table(src["table"], sids, _security_levels(src["security"]))
    # UDS_ACCESS_TABLE_DEFAULT_COUNT: 19 without 0x29 and 0x86 (EDS#828),
    # one more for each.
    assert len([r for r in table if r["kconfig"] is None]) == 19
    assert len(table) == 21
    assert [r["sid"] for r in table if r["kconfig"]] == [0x29, 0x86]
    assert len(parse_registration(src["registration"], sids)) == 21
    assert set(parse_core_dids(src["core_dids"])) == {0xF184, 0xF186, 0xFF00}


def test_data_file_matches_the_c() -> None:
    errors = data_vs_c(_data(), _c_sources())
    assert not errors, "\n".join(errors) + "\nEdit tools/uds_services.yaml to match the C."


def test_names_are_unique_and_sids_hex() -> None:
    data = _data()
    sids = [s["sid"] for s in data["services"]]
    assert len(set(sids)) == len(sids)
    assert all(re.fullmatch(r"0x[0-9A-F]{2}", s) for s in sids)
    assert len({s["name"] for s in data["services"]}) == len(sids)


def test_stack_dids_match_codegen_refusal_list() -> None:
    # codegen refuses a YAML DID the stack serves (_CORE_SERVED_DIDS, EDS#651):
    # one list, two places, must agree.
    data = {int(d["id"], 16): d["name"] for d in _data()["stack_dids"]}
    assert data == codegen._CORE_SERVED_DIDS


def test_item_access_only_on_the_services_that_apply_it() -> None:
    gated = {s["sid"]: s.get("item_access") for s in _data()["services"] if s.get("item_access")}
    assert gated == {"0x22": "did", "0x2A": "did", "0x2E": "did", "0x2F": "did", "0x31": "routine"}


# ── the comparison can fail ──────────────────────────────────────────────────

@pytest.mark.parametrize("mutate,expect", [
    # a session dropped from a row
    (lambda s: s.replace(
        ".service_id        = UDS_SID_CLEAR_DIAGNOSTIC_INFO,\n        .session_mask      = UDS_ACL_SESSION_ALL,",
        ".service_id        = UDS_SID_CLEAR_DIAGNOSTIC_INFO,\n        .session_mask      = UDS_ACL_SESSION_NON_DEFAULT,"),
     "k_default_table"),
    # a level no longer required
    (lambda s: s.replace(
        ".required_sec_level = UDS_SEC_LEVEL_1_SEED,   /* 0x01 */\n        .require_unlocked   = true,",
        ".required_sec_level = UDS_SEC_LEVEL_1_SEED,   /* 0x01 */\n        .require_unlocked   = false,"),
     "k_default_table"),
    # the 0x29 row moved out of its gate
    (lambda s: s.replace("#if EDS_AUTH_ENABLED\n    /* [EDS#52 A3] 0x29", "    /* [EDS#52 A3] 0x29")
               .replace("    },\n#endif\n};", "    },\n};"),
     "k_default_table"),
])
def test_a_changed_table_fails(mutate, expect: str) -> None:
    src = _c_sources()
    mutated = mutate(src["table"])
    assert mutated != src["table"], "the mutation did not apply: update the test"
    src["table"] = mutated
    errors = data_vs_c(_data(), src)
    assert errors and expect in errors[0]


def test_a_new_registered_service_fails() -> None:
    src = _c_sources()
    src["registration"] = src["registration"].replace(
        ".service_id                    = UDS_SID_TESTER_PRESENT,",
        ".service_id                    = UDS_SID_TESTER_PRESENT,\n    }, {\n"
        "        .service_id = UDS_SID_READ_MEMORY_BY_ADDRESS,", 1)
    errors = data_vs_c(_data(), src)
    assert any("g_uds_service_table" in e for e in errors)


def test_a_new_core_did_fails() -> None:
    src = _c_sources()
    src["core_dids"] += "\n#define UDS_CORE_DID_NEW_ONE (0xF1A0U)\n"
    errors = data_vs_c(_data(), src)
    assert any("stack_dids" in e for e in errors)
