#!/usr/bin/env python3
# SPDX-License-Identifier: LicenseRef-Xaloqi-Commercial
# Copyright (c) 2026 Xaloqi
# Commercial license required. See LICENSE_COMMERCIAL.txt
# File: tools/codegen.py
"""
=============================================================================
Xaloqi EDS
FILE: tools/codegen.py

PURPOSE: Production code generator — reads diagnostics_config.yaml and
         renders Jinja2 templates into deployable C source and header files.

PIPELINE:
    load_config()
      -> validate_config()          (Phase 2A)
        -> validate_safety_config() (Phase 3 — EDS safety rule checks)
          -> build_contexts()
            -> render_templates()
              -> render_safety_wrappers() (Phase 3 — optional --safety-wrappers)
                -> generate_tests()     (Phase 4 — optional --test-gen)
                  -> write_outputs()
                    -> write_manifest()

OUTPUTS (into --out directory):
    generated_config.h      Compile-time constants derived from YAML
    did_handlers.h          DID handler declarations
    did_handlers.c          DID read/write stubs + static DID table
    uds_init.h              uds_generated_init() declaration
    uds_init.c              Full stack initialisation wiring

OPTIONAL (--safety-wrappers, Phase 3):
    safety_config.h         ASIL compile-time macro configuration
    did_safety_wrappers.h   Safe DID access wrappers (session + bounds checked)
    did_safety_wrappers.c   Implementation of generated safety wrappers

OPTIONAL (--test-gen, Phase 4):
    tests/conftest.py           pytest fixtures + full ISO-TP transport layer
    tests/test_services.py      UDS service tests (0x10/0x11/0x19/0x22/0x27/0x2E/0x3E)
    tests/test_did_XXXX.py      Per-DID exhaustive tests (one file per DID)
    tests/pytest.ini            pytest configuration
    tests/requirements_testgen.txt  pip dependencies
    tests/README.md             How to run the generated tests

USAGE:
    # Standard generation (Phase 2A compatible):
    python3 tools/codegen.py \\
        --config examples/basic_ecu/diagnostics_config.yaml \\
        --out    generated/

    # Phase 3 — generate safety wrappers alongside standard outputs:
    python3 tools/codegen.py \\
        --config  examples/basic_ecu/diagnostics_config.yaml \\
        --out     generated/ \\
        --safety-wrappers \\
        --asil-level B

EXIT CODES:
    0  Success — all files written.
    1  Validation error (duplicate DID, invalid ID range, safety constraint, etc.).
    2  I/O or argument error.
    3  Template rendering error.

DEPENDENCIES:
    PyYAML >= 6.0    (pip install pyyaml)
    Jinja2 >= 3.1    (pip install jinja2)

PHASE 3 ADDITIONS:
    - validate_safety_config(): EDS safety rule (ASIL-B-oriented) DID constraint checks.
    - build_safety_config_context(): context for safety_config.h.
    - build_did_safety_wrappers_context(): context for safety wrapper files.
    - render_safety_wrappers(): renders the 3 safety wrapper files.
    - --safety-wrappers CLI flag: opt-in safety wrapper generation.
    - --asil-level CLI flag: sets ASIL level macro in safety_config.h.
    - write_manifest() updated to Phase 3 naming and safety flag tracking.

=============================================================================
"""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

try:
    import yaml
except ImportError:
    print("ERROR: PyYAML is required.  pip install pyyaml", file=sys.stderr)
    sys.exit(2)

try:
    from jinja2 import Environment, FileSystemLoader, StrictUndefined, TemplateError
except ImportError:
    print("ERROR: Jinja2 is required.  pip install jinja2", file=sys.stderr)
    sys.exit(2)

__version__ = "1.39.0"

# =============================================================================
# Constants
# =============================================================================

SESSION_MAP: Dict[str, str] = {
    "default":       "UDS_SESSION_DEFAULT",
    "extended":      "UDS_SESSION_EXTENDED",
    "programming":   "UDS_SESSION_PROGRAMMING",
    "safety_system": "UDS_SESSION_SAFETY_SYSTEM",
}

SESSION_ORDINAL: Dict[str, int] = {
    "default":       1,
    "extended":      3,
    "programming":   2,
    "safety_system": 4,
}

# Who owns a DID's value (dids[].source, EDS-toolchain#201): generated stub
# backing store, or the application's own did_read_*/did_write_* functions.
# [EDS-toolchain#335] 'fault_record': core/eds_fault_record.c holds the value
# (the DIDs that 'fault_record.dids' names).
DID_SOURCES = ("stub", "app", "fault_record")

#: [EDS-toolchain#335] fault_record.dids: key -> data length, the
#: EDS_FAULT_RECORD_DID_*_LEN of core/eds_fault_record.h. The key is also the
#: suffix of the read callback eds_fault_record_read_<key>().
FAULT_RECORD_DIDS = {"class": 1, "pc": 8, "thread": 12, "count": 2, "cause": 4}
FAULT_RECORD_ON_FATAL = ("reboot", "halt")

# The data categories of ISO 17978-3 (Table 70) a DID's optional `category`
# may name; the description carries one per DID and --odx turns it into a
# FUNCT-CLASS a SOVD server's adapter can map. Default: identData for the
# ISO 14229-1 identification ranges 0xF100-0xF1FF, currentData otherwise.
DID_CATEGORIES = ("identData", "currentData", "storedData", "sysInfo")

# [EDS#654] DIDs with `io_control: true` the stack tracks at once: the default
# of EDS_IO_CONTROL_MAX_DIDS in core/uds_io_control.h.
MAX_IO_CONTROL_DIDS = 16

# Who implements a routine (routines[].source, EDS#613): generated stub
# callbacks, or the application's own routine_start_*/stop_*/results_*.
ROUTINE_SOURCES = ("stub", "app")

# A file in the output directory carrying this marker holds hand-written code
# (the pre-EDS#613 way to give a generated handler a real body). Codegen
# refuses to overwrite it unless --force is given.
APP_HOOK_MARKER = "[APP HOOK]"

# =============================================================================
# SOVD CDA — static service list (all 14 EDS services)
# =============================================================================

#: Static list of all 14 UDS services implemented by EDS.
#: Used in SOVD CDA generation (--sovd flag).  Same for every ECU.
SOVD_DIAGNOSTIC_SERVICES: List[Dict[str, str]] = [
    {"sid": "0x10", "name": "DiagnosticSessionControl"},
    {"sid": "0x11", "name": "ECUReset"},
    {"sid": "0x14", "name": "ClearDiagnosticInformation"},
    {"sid": "0x19", "name": "ReadDTCInformation"},
    {"sid": "0x22", "name": "ReadDataByIdentifier"},
    {"sid": "0x23", "name": "ReadMemoryByAddress"},
    {"sid": "0x27", "name": "SecurityAccess"},
    {"sid": "0x28", "name": "CommunicationControl"},
    {"sid": "0x2A", "name": "ReadDataByPeriodicIdentifier"},
    {"sid": "0x2E", "name": "WriteDataByIdentifier"},
    {"sid": "0x2F", "name": "InputOutputControlByIdentifier"},
    {"sid": "0x31", "name": "RoutineControl"},
    {"sid": "0x34", "name": "RequestDownload"},
    {"sid": "0x35", "name": "RequestUpload"},
    {"sid": "0x36", "name": "TransferData"},
    {"sid": "0x37", "name": "RequestTransferExit"},
    {"sid": "0x3D", "name": "WriteMemoryByAddress"},
    {"sid": "0x3E", "name": "TesterPresent"},
    {"sid": "0x85", "name": "ControlDTCSetting"},
]

# =============================================================================
# Phase 3 — ASIL level configuration
# =============================================================================

#: Valid ASIL target levels accepted by --asil-level
VALID_ASIL_LEVELS: List[str] = ["QM", "A", "B", "C", "D"]

#: Maximum data_length for a DID in ASIL-B builds (static buffer limit).
ASIL_B_MAX_DID_DATA_LEN: int = 64

#: Maximum DID count for ASIL-B builds (compile-time array bound).
ASIL_B_MAX_DID_COUNT: int = 64

#: Minimum number of DIDs expected in a properly configured ASIL build.
ASIL_B_MIN_DID_COUNT: int = 1

#: The EDS safety rules require every DID to have an explicit min_session declaration.
ASIL_B_REQUIRE_EXPLICIT_SESSION: bool = True

#: The EDS safety rules require every write-capable DID to have a write_security_level > 0.
#:
#: [HIGH-1 FIX] Set to True — write_security_level=0 on a write-capable DID is
#: now a hard fatal error under ASIL-B, not an advisory warning.
#:
#: RATIONALE: A write-capable DID with no security gate allows any tester in an
#: Extended session to overwrite safety-relevant calibration data without any
#: security challenge (SID 0x27 SecurityAccess is bypassed entirely).  Under
#: the EDS safety rules (ASIL-B-oriented) this is unacceptable — unauthenticated
#: write access to ECU parameters must be blocked.
#:
#: TO OVERRIDE (requires formal safety deviation record):
#:   Set write_security_level >= 1 in the YAML for each write-capable DID, OR
#:   set ASIL_B_REQUIRE_WRITE_SECURITY = False here with a documented deviation
#:   record referencing the specific DID IDs and justification per ISO 26262-8 §7.
#:   Do NOT set it False globally without per-DID justification.
ASIL_B_REQUIRE_WRITE_SECURITY: bool = True  # [HIGH-1 FIX] Hard error, not advisory.

#: The EDS safety rules require the CAN addressing section to be declared explicitly.
#:
#: [#226 FIX] Set to True — an ASIL build with no explicit rx_can_id/tx_can_id
#: is now a hard fatal error, not an advisory warning. This aligns check 5 with
#: checks 3 and 4 in validate_safety_config(), which were already fatal; it was
#: the only ASIL check that merely warned.
#:
#: RATIONALE: the fallback is rx=0x7DF, the ISO 15765-4 *functional* (broadcast)
#: request ID, answered on tx=0x7E8 (physical response, ECU address 0). Silently
#: defaulting a safety-relevant ECU to those means (a) it services diagnostic
#: requests broadcast to every ECU on the bus rather than ones physically
#: addressed to it, and (b) any second ECU that also defaulted answers on the
#: same 0x7E8, so two ECUs collide on one response ID. Neither is detectable
#: from the generated code — it surfaces as bus misbehaviour during
#: integration. An ECU's diagnostic addressing under the EDS safety rules must be a deliberate,
#: reviewed decision, not a fallback nobody chose.
#:
#: TO OVERRIDE (requires formal safety deviation record):
#:   Declare can.rx_can_id and can.tx_can_id in the YAML, OR set
#:   ASIL_B_REQUIRE_EXPLICIT_CAN_IDS = False here with a documented deviation
#:   record justifying reliance on the defaults per ISO 26262-8 §7.
ASIL_B_REQUIRE_EXPLICIT_CAN_IDS: bool = True  # [#226 FIX] Hard error, not advisory.

_DID_PATTERN = re.compile(r"^0[xX][0-9A-Fa-f]{4}$")

# [EDS#651] Identification DIDs the stack serves itself
# (core/uds_core_dids.c). A YAML entry would be shadowed or, worse,
# mis-sourced (EDS#636: a stub F186 always read 0x00), so codegen refuses it.
_CORE_SERVED_DIDS = {
    0xF186: "ActiveDiagnosticSession",
    0xF184: "ApplicationSoftwareFingerprint",   # with programming.fingerprint
    0xFF00: "UDSVersionDataIdentifier",
}

# [EDS#651] Date identification DIDs: year-month-day, as unsigned numeric, ASCII
# or BCD (ISO 14229-1:2026 Annex C; identification-DIDs note section 7).
_DATE_DIDS = {
    0xF18B: "ECUManufacturingDate",
    0xF199: "ProgrammingDate",
    0xF19B: "CalibrationDate",
    0xF19D: "ECUInstallationDate",
}

_RXSWIN_DID = 0xF18F   # RxSWIN, 2026 edition (was reserved in earlier editions)


def _date_plausible(month: int, day: int) -> bool:
    return 1 <= month <= 12 and 1 <= day <= 31


def _date_value_ok(value: bytes) -> bool:
    """True when @p value reads as year-month-day in any of the three encodings.

    The year may be any width in front of the month and day: numeric
    [year...][month][day], ASCII digits ...MMDD, BCD digits ...MMDD. Only the
    month (1-12) and day (1-31) are range-checked; the year is not (the
    standard's year base is not checked here).
    """
    n = len(value)
    if n >= 3 and _date_plausible(value[n - 2], value[n - 1]):
        return True                                   # unsigned numeric
    if n >= 6 and all(0x30 <= b <= 0x39 for b in value):   # ASCII digits
        d = value.decode("ascii")
        if _date_plausible(int(d[-4:-2]), int(d[-2:])):
            return True
    if n >= 3 and all((b >> 4) <= 9 and (b & 0x0F) <= 9 for b in value):   # BCD
        d = "".join(f"{b:02X}" for b in value)
        if _date_plausible(int(d[-4:-2]), int(d[-2:])):
            return True
    return False


def _rxswin_record_error(value: bytes) -> Optional[str]:
    """None when @p value is a well-formed RxSWIN record, else why not.

    Entries back to back: a length byte, then that many bytes of
    <regulation identifier> <ASCII space> <software identification>, printable
    ASCII only, both parts non-empty. The length byte counts the bytes after it.
    """
    i = 0
    n = len(value)
    if n == 0:
        return "the record is empty"
    while i < n:
        length = value[i]
        body = value[i + 1:i + 1 + length]
        if length < 3 or len(body) != length:
            return (f"the entry at byte {i} announces {length} byte(s) but "
                    f"{len(body)} remain (or fewer than 3)")
        if not all(0x20 <= b <= 0x7E for b in body):
            return f"the entry at byte {i} holds a byte that is not printable ASCII"
        text = body.decode("ascii")
        reg, sep, sw = text.partition(" ")
        if not sep or not reg or not sw:
            return (f"the entry at byte {i} is not <regulation identifier> "
                    "<space> <software identification>")
        i += 1 + length
    return None
_DTC_PATTERN = re.compile(r"^0[xX][0-9A-Fa-f]{6}$")

# [EDS#145] DTC `severity` -> DTCSeverity byte (ISO 14229-1:2026 Annex D.3,
# Tables D.10-D.12; unchanged in substance from 2013, January scoping note
# §5.1 B1): bits 7-5 the severity (0x20 maintenanceOnly, 0x40
# checkAtNextHalt, 0x80 checkImmediately), bits 4-0 the DTC class, one class
# bit set; EDS DTCs are not WWH-OBD classified, so DTCClass_0 (0x01,
# "unclassified", the class to report without class information). Reported by 0x19 0x08/0x09
# and matched by 0x07/0x08. Before EDS#145 the templates wrote 0x20 for
# check_at_next_halt and 0x40 for anything else, which nothing read.
_DTC_SEVERITY_BYTES: Dict[str, int] = {
    "none":               0x01,
    "maintenance_only":   0x21,
    "check_at_next_halt": 0x41,
    "check_immediately":  0x81,
}
# Synonyms earlier docs, example YAMLs and the VS Code extension used;
# accepted as equivalent.
_DTC_SEVERITY_ALIASES: Dict[str, str] = {
    "immediate_display":            "check_immediately",
    "check_at_next_halt_ecu_reset": "check_at_next_halt",
    # The VS Code extension's former vocabulary, by its own descriptions.
    "critical":                     "check_immediately",
    "high":                         "check_at_next_halt",
    "medium":                       "maintenance_only",
    "low":                          "none",
    "no_sub_function":              "none",
}
_DTC_SEVERITY_DEFAULT = "check_at_next_halt"


def _dtc_severity_byte(severity: str) -> int:
    """DTCSeverity byte for a validated `severity` value (aliases resolved)."""
    return _DTC_SEVERITY_BYTES[_DTC_SEVERITY_ALIASES.get(severity, severity)]


# [EDS#388] DTC snapshot and extended-data records (config/dtc_data_store.h).
# The YAML blocks dtc_snapshots / dtc_extended_data / dtc_data_persist and the
# per-DTC references become the const layout uds_init.c registers with
# dtc_data_store_set_layout(). These mirror that function's checks, so a
# layout codegen accepts is never refused at boot.
_DTC_SNAPSHOT_UPDATES = {
    "latest": "DTC_SNAPSHOT_UPDATE_LATEST",   # every testFailed 0 -> 1 overwrites
    "first":  "DTC_SNAPSHOT_UPDATE_FIRST",    # keep the first capture until 0x14
}
_DTC_EXTDATA_CONTENTS = {
    "occurrence_counter": "DTC_EXTDATA_OCCURRENCE_COUNTER",  # 1 byte, stack-owned
    "app":                "DTC_EXTDATA_APP",                 # dtc_extdata_app_read()
    # [EDS#827] 1 byte, read live from the aging counter: no pool bytes.
    "aging_counter":      "DTC_EXTDATA_AGING_COUNTER",
}
_DTC_RECORD_PATTERN = re.compile(r"^0[xX][0-9A-Fa-f]{2}$")
_DTC_SNAPSHOT_NAME_PATTERN = re.compile(r"^[A-Za-z][A-Za-z0-9_]{0,31}$")
#: Kconfig EDS_DTC_SNAPSHOT_POOL_BYTES / EDS_DTC_EXTDATA_POOL_BYTES range top.
DTC_DATA_POOL_MAX_BYTES = 4096
#: NVM_MAX_RECORD_BYTES (512) - DTC_DATA_STORE_NVM_OVERHEAD (13): one NVM record.
DTC_DATA_NVM_POOL_MAX_BYTES = 512 - 13
#: DTC_DATA_STORE_MAX_RECORDS_PER_DTC.
DTC_DATA_MAX_RECORDS_PER_DTC = 16
#: Kconfig EDS_DTC_CAPTURE_MAX_BYTES range top. The configured value (default
#: 64) is checked by the generated uds_init.c at compile time.
DTC_DATA_CAPTURE_MAX_BYTES = 1024
#: UDS_MAX_PAYLOAD_LEN (core/uds_types.h): the largest response. ISO 14229-1:2026
#: Table 336 has no NRC 0x14 for 0x19, so records are sized at build time.
UDS_MAX_PAYLOAD_LEN = 4095
#: [EDS#827] DTC_AGING_THRESHOLD_MAX and DTC_AGING_MAX_DTCS (config/dtc_database.h):
#: the largest aging threshold, and the most DTCs with one (NVM_KEY_DTC_AGING
#: holds 9 + 4 x 125 = 509 bytes).
DTC_AGING_THRESHOLD_MAX = 254
DTC_AGING_MAX_DTCS = 125

# [EDS#828] uds_settings.roe (SID 0x86 ResponseOnEvent). Each key is a
# compile-time setting of core (core/uds_roe.h, core/uds_exec.h): the macro,
# its Kconfig option, the core default and the range core accepts. The
# generated uds_init.c stops the build when the build's value differs.
ROE_MAX_CLIENTS = 2          # EDS_ROE_MAX_CLIENTS: sources 0..1 are clients
ROE_SETTINGS = (
    # key,               macro,                       default, lo, hi
    ("scheduler_rate_ms", "EDS_ROE_SCHEDULER_RATE_MS", 10, 1, 65535),
    ("max_strt_response", "EDS_ROE_MAX_STRT_RESPONSE", 7, 3, 16),
    ("fifo_depth",        "EDS_ROE_FIFO_DEPTH",        8, 1, 255),
    ("event_ttl_ms",      "EDS_EXEC_EVENT_TTL_MS",     50, 1, 65535),
)
ROE_CLIENT_MASK_DEFAULT = 0xFF   # EDS_ROE_CLIENT_MASK: every source
_RID_PATTERN = re.compile(r"^0[xX][0-9A-Fa-f]{4}$")  # RID is 16-bit like DID
_CAN_ID_PATTERN = re.compile(r"^0[xX][0-9A-Fa-f]{1,8}$")

SUPPORTED_SCHEMA_VERSION = 1

# ISO 14229-1 DID constraints
MAX_DID_COUNT     = 64
MAX_DTC_COUNT     = 128
MAX_ROUTINE_COUNT = 32
CAN_ID_11BIT_MAX = 0x7FF

#: [EDS#557] Valid CAN FD data lengths for can.fd_tx_dl (ISO 11898-1).
CAN_FD_TX_DLS = (8, 12, 16, 20, 24, 32, 48, 64)

#: ISO 15765-4 functional request ID. Default for can.functional_rx_can_id
#: (EDS-toolchain#165).
FUNCTIONAL_RX_CAN_ID_DEFAULT = 0x7DF
CAN_ID_29BIT_MAX = 0x1FFFFFFF

# =============================================================================
# Typed encoding (optional `encoding:` on DIDs, routine parameters/results;
# optional `text` on DTCs). Description only: nothing here reaches the C
# templates, so the generated firmware is byte-identical with or without it.
# The check lives in codegen.py because the toolchain copies codegen.py alone
# into its build directories; config_parser.py calls it from here.
# =============================================================================

#: type name -> width in bytes, for the types whose width is fixed.
ENCODING_FIXED_WIDTH = {
    "uint8": 1, "uint16": 2, "uint32": 4,
    "int8": 1, "int16": 2, "int32": 4,
    "float32": 4,
}
#: Types whose width comes from data_length (a DID) or `length` (a field).
ENCODING_SIZED_TYPES = ("ascii", "bytes", "enum", "bitfield")
ENCODING_TYPES = tuple(ENCODING_FIXED_WIDTH) + ENCODING_SIZED_TYPES
ENCODING_BYTE_ORDERS = ("big", "little")
#: enum and bitfield are unsigned integers of 1 to 4 bytes.
ENCODING_MAX_INT_WIDTH = 4
_ENCODING_FIELD_NAME = re.compile(r"^[A-Za-z][A-Za-z0-9_]{0,63}$")
_ENCODING_KEYS = frozenset({"type", "byte_order", "scale", "offset", "unit",
                            "values", "bits", "fields", "length", "name"})
_DTC_TEXT_MAX = 128


def _enc_is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _enc_is_num(value: Any) -> bool:
    return isinstance(value, (int, float)) and not isinstance(value, bool) \
        and value == value and value not in (float("inf"), float("-inf"))


def _check_encoding_item(spec: Any, where: str, *, data_length: Optional[int],
                         as_field: bool) -> Tuple[List[str], Optional[int]]:
    """Check one type description. Returns (errors, width in bytes or None).

    A DID's top-level encoding takes its width from data_length; a field
    (inside `fields`, or a routine parameter/result) carries `length` for the
    sized types.
    """
    errors: List[str] = []
    if not isinstance(spec, dict):
        return [f"{where}: must be a mapping, got {spec!r}"], None

    unknown = sorted(set(spec) - _ENCODING_KEYS)
    if unknown:
        errors.append(f"{where}: unknown key(s) {unknown}. Keys: "
                      "type, byte_order, scale, offset, unit, values, bits"
                      + (", name, length." if as_field else ", fields."))
    if not as_field:
        for key in ("name", "length"):
            if key in spec:
                errors.append(f"{where}: '{key}' belongs on a field inside "
                              "'fields', not on a DID's own encoding "
                              "(the width is data_length).")
    if as_field and "fields" in spec:
        errors.append(f"{where}: a field cannot hold 'fields' (one level only).")

    etype = spec.get("type")
    if etype not in ENCODING_TYPES:
        errors.append(f"{where}: 'type' must be one of {', '.join(ENCODING_TYPES)}, "
                      f"got: {etype!r}")
        return errors, None

    # ── width ────────────────────────────────────────────────────────────────
    width: Optional[int] = None
    length = spec.get("length")
    if etype in ENCODING_FIXED_WIDTH:
        width = ENCODING_FIXED_WIDTH[etype]
        if "length" in spec and length != width:
            errors.append(f"{where}: {etype} is {width} byte(s); 'length' is "
                          f"{length!r} (leave it out).")
        if not as_field and data_length is not None and data_length != width:
            errors.append(f"{where}: {etype} is {width} byte(s) but data_length "
                          f"is {data_length}.")
    elif as_field:
        if not _enc_is_int(length) or length < 1:
            errors.append(f"{where}: type {etype} needs 'length' (bytes, an "
                          f"integer >= 1), got: {length!r}")
        else:
            width = length
    else:
        width = data_length
    if etype in ("enum", "bitfield") and width is not None \
            and not 1 <= width <= ENCODING_MAX_INT_WIDTH:
        errors.append(f"{where}: {etype} is an unsigned integer of 1 to "
                      f"{ENCODING_MAX_INT_WIDTH} bytes, got {width}. Use "
                      "'fields' or 'bytes' for a wider record.")
        width = None

    # ── byte_order / scale / offset / unit ───────────────────────────────────
    numeric = etype in ENCODING_FIXED_WIDTH
    if "byte_order" in spec:
        if etype in ("ascii", "bytes"):
            errors.append(f"{where}: 'byte_order' has no meaning for {etype}.")
        elif spec["byte_order"] not in ENCODING_BYTE_ORDERS:
            errors.append(f"{where}: 'byte_order' must be 'big' or 'little', "
                          f"got: {spec['byte_order']!r}")
    for key in ("scale", "offset", "unit"):
        if key in spec and not numeric:
            errors.append(f"{where}: '{key}' only applies to the numeric types "
                          f"(uint8..int32, float32), not {etype}.")
    if numeric:
        if "scale" in spec:
            if not _enc_is_num(spec["scale"]):
                errors.append(f"{where}: 'scale' must be a finite number, "
                              f"got: {spec['scale']!r}")
            elif spec["scale"] == 0:
                errors.append(f"{where}: 'scale' is 0, so every raw value would "
                              "map to the same physical value.")
        if "offset" in spec and not _enc_is_num(spec["offset"]):
            errors.append(f"{where}: 'offset' must be a finite number, "
                          f"got: {spec['offset']!r}")
        if "unit" in spec and (not isinstance(spec["unit"], str)
                               or not spec["unit"].strip()):
            errors.append(f"{where}: 'unit' must be a non-empty string, "
                          f"got: {spec['unit']!r}")

    # ── enum values / bitfield bits ──────────────────────────────────────────
    for key, owner in (("values", "enum"), ("bits", "bitfield")):
        if key in spec and etype != owner:
            errors.append(f"{where}: '{key}' only applies to type {owner}.")
    if etype == "enum":
        values = spec.get("values")
        if not isinstance(values, dict) or not values:
            errors.append(f"{where}: type enum needs 'values' "
                          "({<raw value>: \"NAME\", ...}), a non-empty mapping.")
        else:
            seen: Dict[str, Any] = {}
            for raw, label in values.items():
                if not _enc_is_int(raw) or raw < 0:
                    errors.append(f"{where}: enum value {raw!r} must be an "
                                  "integer >= 0.")
                elif width is not None and raw >= 256 ** width:
                    errors.append(f"{where}: enum value {raw} does not fit in "
                                  f"{width} byte(s) (max {256 ** width - 1}).")
                if not isinstance(label, str) or not label.strip():
                    errors.append(f"{where}: enum value {raw!r} needs a "
                                  f"non-empty name, got: {label!r}")
                elif label in seen:
                    errors.append(f"{where}: enum name {label!r} is used for "
                                  f"both {seen[label]!r} and {raw!r}.")
                else:
                    seen[label] = raw
    if etype == "bitfield":
        bits = spec.get("bits")
        if not isinstance(bits, dict) or not bits:
            errors.append(f"{where}: type bitfield needs 'bits' "
                          "({<bit index>: \"NAME\", ...}), a non-empty mapping. "
                          "Bit 0 is the least significant bit of the value.")
        else:
            seen = {}
            for idx, label in bits.items():
                if not _enc_is_int(idx) or idx < 0:
                    errors.append(f"{where}: bit index {idx!r} must be an "
                                  "integer >= 0.")
                elif width is not None and idx >= width * 8:
                    errors.append(f"{where}: bit index {idx} is outside the "
                                  f"{width * 8}-bit value (bits 0..{width * 8 - 1}).")
                if not isinstance(label, str) or not label.strip():
                    errors.append(f"{where}: bit {idx!r} needs a non-empty "
                                  f"name, got: {label!r}")
                elif label in seen:
                    errors.append(f"{where}: bit name {label!r} is used for "
                                  f"both bit {seen[label]!r} and bit {idx!r}.")
                else:
                    seen[label] = idx
    return errors, width


def _check_encoding_fields(fields: Any, where: str,
                           total: Optional[int]) -> List[str]:
    """Check a `fields:` list. `total` is data_length for a DID, else None."""
    if not isinstance(fields, list) or not fields:
        return [f"{where}: must be a non-empty list of fields "
                "[{name, type, ...}, ...]"]
    errors: List[str] = []
    names: Dict[str, int] = {}
    widths: List[Optional[int]] = []
    for i, item in enumerate(fields):
        fwhere = f"{where}[{i}]"
        item_errors, width = _check_encoding_item(
            item, fwhere, data_length=None, as_field=True)
        errors.extend(item_errors)
        widths.append(width)
        if not isinstance(item, dict):
            continue
        name = item.get("name")
        if not isinstance(name, str) or not _ENCODING_FIELD_NAME.match(name):
            errors.append(f"{fwhere}: 'name' must be an identifier "
                          f"([A-Za-z][A-Za-z0-9_]*), got: {name!r}")
        elif name in names:
            errors.append(f"{fwhere}: duplicate field name {name!r} "
                          f"(also {where}[{names[name]}]).")
        else:
            names[name] = i
    if total is not None and all(w is not None for w in widths):
        got = sum(w for w in widths if w is not None)
        if got != total:
            errors.append(f"{where}: fields add up to {got} byte(s) but "
                          f"data_length is {total}.")
    return errors


def encoding_errors(cfg: Dict[str, Any]) -> List[str]:
    """Every problem with the optional typed-description keys of `cfg`.

    Covers dids[].encoding, routines[].parameters / .results and dtcs[].text.
    An empty list means valid (or nothing typed). Messages carry no
    "VALIDATION:" prefix; callers add their own.
    """
    errors: List[str] = []

    for idx, did in enumerate(cfg.get("dids") or []):
        if not isinstance(did, dict) or "encoding" not in did:
            continue
        where = f"dids[{idx}] ({did.get('id')}): encoding"
        enc = did["encoding"]
        dl = did.get("data_length")
        if not _enc_is_int(dl):
            errors.append(f"{where}: needs 'data_length' (the encoding is "
                          "checked against it).")
            dl = None
        if not isinstance(enc, dict):
            errors.append(f"{where}: must be a mapping, got {enc!r}")
        elif "fields" in enc:
            extra = sorted(set(enc) - {"fields"})
            if extra:
                errors.append(f"{where}: 'fields' cannot be combined with "
                              f"{extra}; put them on the fields.")
            errors.extend(_check_encoding_fields(enc["fields"], f"{where}.fields", dl))
        else:
            errors.extend(_check_encoding_item(
                enc, where, data_length=dl, as_field=False)[0])

    for idx, routine in enumerate(cfg.get("routines") or []):
        if not isinstance(routine, dict):
            continue
        for key in ("parameters", "results"):
            if key in routine:
                errors.extend(_check_encoding_fields(
                    routine[key], f"routines[{idx}] ({routine.get('id')}): {key}", None))

    for idx, dtc in enumerate(cfg.get("dtcs") or []):
        if isinstance(dtc, dict) and "text" in dtc:
            text = dtc["text"]
            if not isinstance(text, str) or not text.strip() or len(text) > _DTC_TEXT_MAX:
                errors.append(f"dtcs[{idx}] ({dtc.get('code')}): 'text' must be a "
                              f"non-empty string of at most {_DTC_TEXT_MAX} "
                              f"characters, got: {text!r}")
    return errors



# =============================================================================
# Utilities
# =============================================================================

def _fatal(message: str, code: int = 1) -> None:
    """Print formatted error to stderr and terminate with exit code."""
    print(f"\n[codegen] ERROR: {message}", file=sys.stderr)
    print(f"[codegen] Exit code: {code}", file=sys.stderr)
    sys.exit(code)


def _fatal_no_templates(template_dir: "Path") -> None:
    """Fatal exit when the Jinja2 templates are absent.

    The templates are the commercial deliverable, so their absence in a
    community clone is a licensing boundary, not a bug — say so plainly, or
    a GPL user reads 'template directory not found' as broken software.
    """
    _fatal(
        f"Code generator templates not found: {template_dir}\n"
        "       The templates are part of the Xaloqi EDS Developer license.\n"
        "       The runtime stack and the committed example outputs "
        "(examples/*/generated/) are fully GPL and free to use; the code\n"
        "       generator itself requires a license. See COMMERCIAL_NOTICE.md,\n"
        "       or https://xaloqi.com to obtain a Developer or Professional license.\n"
        "       (Already licensed? Extract the toolchain ZIP into the repo root, "
        "or pass --template-dir to point at your templates.)",
        code=2,
    )


def _warn(message: str) -> None:
    """Print a non-fatal warning to stderr."""
    print(f"[codegen] WARN: {message}", file=sys.stderr)


def _now_utc() -> str:
    """Return current time in ISO 8601 UTC format.

    Honours SOURCE_DATE_EPOCH (https://reproducible-builds.org/specs/source-date-epoch/,
    the widely-adopted reproducible-builds convention) when set, so that
    identical (generator version + YAML + templates + flags) input produces
    byte-identical output -- see issue #224. Every generated-file timestamp
    ("Generated :", "generated", "generatedAt", "generated_at" fields) flows
    through this single function.
    """
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if epoch:
        try:
            when = datetime.fromtimestamp(int(epoch), tz=timezone.utc)
        except ValueError:
            _warn(
                f"SOURCE_DATE_EPOCH={epoch!r} is not a valid integer Unix "
                "timestamp -- ignoring, using current time instead."
            )
            when = datetime.now(timezone.utc)
    else:
        when = datetime.now(timezone.utc)
    return when.strftime("%Y-%m-%dT%H:%M:%SZ")


def _c_identifier(name: str) -> str:
    """
    Convert a human-readable name into a safe lowercase C identifier.

    Examples:
        "Engine Speed"         -> "engine_speed"
        "CoolantTemp (degC)"   -> "coolanttemp_degc"
        "0xF190 — VIN"         -> "0xf190_vin"
    """
    s = name.lower()
    s = re.sub(r"[^a-z0-9]+", "_", s)
    return s.strip("_")


def _c_safe_text(value: str) -> str:
    """
    Make a config-supplied string safe to embed in generated source.

    Names and descriptions come from `diagnostics_config.yaml`, which is often
    machine-produced — `arxml_parser.py` copies AUTOSAR SHORT-NAME/LONG-NAME
    straight through, and those are uncontrolled input. The same value is
    emitted into two contexts by the templates:

        /* Stub backing store for DID 0x3005 — {{ did.name }}. */
        .description = "{{ did.name }}"

    Before this function existed, neither was escaped, and codegen exited 0
    while writing C that does not compile:

      - `*/` inside a name terminated the block comment early
        ("error: unknown type name 'Comment'")
      - `"` inside a name closed the string literal early
        ("error: expected '}' before 'Hello'")

    Both were reachable from a valid ARXML import: `arxml_parser.py` escapes
    correctly for YAML (EDS-toolchain#34), so hostile text round-tripped
    cleanly into codegen and broke at the C layer instead.

    The transformation is deliberately safe in *both* contexts at once rather
    than context-specific, because the same value feeds 63 template sites
    across two repos and a per-site filter would have to be applied correctly
    at every one of them. It is the identity function for every name that does
    not contain a backslash, a double quote, a comment terminator or a control
    character — so real configs generate byte-identical output.

    Escaping is also valid for the generated *Python* test files, which embed
    the same value in string literals with the same syntax.
    """
    if not isinstance(value, str):
        return value
    s = value.replace("\\", "\\\\").replace('"', '\\"')
    # Neutralise the C block-comment terminator without losing the characters.
    s = s.replace("*/", "* /")
    # Newlines and other control characters break comments and literals alike.
    s = "".join(ch if (ch.isprintable() or ch == " ") else " " for ch in s)
    return s


def _normalise_hex(raw: str) -> str:
    """Normalise a hex string to uppercase '0x' prefix form: '0xF190'."""
    return "0x" + raw[2:].upper()


def _hex_bytes_to_c_init(raw: str) -> str:
    """
    Convert a '0x...' hex-byte string (even number of hex digits) into a C
    brace-initializer body, e.g. '0xFF0000' -> '0xFFU, 0x00U, 0x00U'.
    """
    digits = raw[2:]
    byte_vals = [digits[i:i + 2] for i in range(0, len(digits), 2)]
    return ", ".join(f"0x{b.upper()}U" for b in byte_vals)


def _parse_can_id(raw: str, field_name: str) -> int:
    """
    Parse and validate a CAN ID string from YAML.

    Accepts 11-bit (0x000–0x7FF) and 29-bit (0x00000000–0x1FFFFFFF) IDs.

    Returns:
        Integer CAN ID value.
    Raises:
        SystemExit(1): if the ID is out of valid range or malformed.
    """
    if not isinstance(raw, str) or not _CAN_ID_PATTERN.match(raw):
        _fatal(
            f"VALIDATION: {field_name} must be a hex string "
            f"(e.g. '0x7DF'), got: {raw!r}"
        )
    val = int(raw, 16)
    if val > CAN_ID_29BIT_MAX:
        _fatal(
            f"VALIDATION: {field_name} value {raw} (={val}) exceeds "
            f"maximum 29-bit CAN ID (0x{CAN_ID_29BIT_MAX:08X})."
        )
    return val


# =============================================================================
# STEP 1 — Load
# =============================================================================

def _list_len(value: Any) -> int:
    """len() of a list, 0 for anything else (validation reports non-lists)."""
    return len(value) if isinstance(value, list) else 0


def load_config(config_path: Path) -> Dict[str, Any]:
    """
    Load and parse a YAML configuration file.

    Args:
        config_path: Absolute path to the YAML file.

    Returns:
        Parsed configuration dictionary.

    Raises:
        SystemExit(2): on file-not-found or YAML parse failure.
    """
    if not config_path.is_file():
        _fatal(f"Configuration file not found: {config_path}", code=2)

    with config_path.open("r", encoding="utf-8") as fh:
        try:
            cfg: Any = yaml.safe_load(fh)
        except yaml.YAMLError as exc:
            _fatal(f"YAML parse error in '{config_path}': {exc}", code=2)

    if not isinstance(cfg, dict):
        _fatal(f"Configuration root must be a YAML mapping: {config_path}", code=2)

    # [EDS#52 A4] authentication.root_pem is relative to this file.
    cfg["_config_dir"] = str(config_path.resolve().parent)
    return cfg  # type: ignore[return-value]


# =============================================================================
# STEP 2 — Validate
# =============================================================================

def _safety_session_enabled(cfg: Dict[str, Any]) -> bool:
    """True if ecu.sessions.safety_system is true [EDS#494].

    safetySystemDiagnosticSession (0x04) is optional in ISO 14229-1:2026 and
    off unless the ECU enables it: the stack answers 0x04 with NRC 0x12 until
    the generated init calls uds_session_set_safety_system_enabled().
    """
    ecu = cfg.get("ecu", {}) or {}
    sessions = ecu.get("sessions", {}) or {}
    return sessions.get("safety_system", False) is True


def _parse_did_id(raw: str) -> Optional[int]:
    """DID id as an int, or None when it is not 0xNNNN (validated elsewhere)."""
    return int(raw, 16) if _DID_PATTERN.match(raw) else None


def validate_config(cfg: Dict[str, Any]) -> None:
    """
    Validate the loaded configuration against schema and constraint rules.

    Validation scope:
      - Required top-level sections: metadata, timing, dids.
      - metadata.ecu_name and metadata.version: non-empty strings.
      - timing: p2_server_max_ms, p2_star_server_max_ms, s3_server_timeout_ms
                are positive integers; P2 < P2* (ISO 14229-1 constraint).
      - can (optional): rx_can_id and tx_can_id are valid hex CAN IDs.
      - dids: no duplicates, 4-digit hex IDs, valid session/access values,
              data_length in [1, 4095], count <= MAX_DID_COUNT.
      - dtcs (optional): no duplicates, 6-digit hex codes, count <= MAX_DTC_COUNT.
      - service_ids (optional): each value in [0x10, 0xFE].

    Raises:
        SystemExit(1): on any validation failure, with a descriptive message.
    """

    # ── schema_version ───────────────────────────────────────────────────────
    schema_ver = cfg.get("schema_version")
    if not isinstance(schema_ver, int):
        _fatal(
            f"VALIDATION: 'schema_version' must be an integer, got: {schema_ver!r}. "
            f"Add 'schema_version: {SUPPORTED_SCHEMA_VERSION}' at the top of your config."
        )
    if schema_ver != SUPPORTED_SCHEMA_VERSION:
        _fatal(
            f"VALIDATION: schema_version {schema_ver} is not supported. "
            f"This code generator supports schema_version {SUPPORTED_SCHEMA_VERSION} only."
        )

    # ── Required sections ────────────────────────────────────────────────────
    for section in ("metadata", "timing", "dids"):
        if section not in cfg:
            _fatal(f"VALIDATION: Missing required section '{section}'.")

    # ── metadata ─────────────────────────────────────────────────────────────
    meta = cfg["metadata"]
    if not isinstance(meta, dict):
        _fatal("VALIDATION: 'metadata' must be a YAML mapping.")
    for field in ("ecu_name", "version"):
        val = meta.get(field)
        if not isinstance(val, str) or not val.strip():
            _fatal(f"VALIDATION: metadata.{field} must be a non-empty string.")

    # Validate ecu_name is a valid C identifier base
    if not re.match(r"^[A-Za-z][A-Za-z0-9_]*$", meta["ecu_name"]):
        _warn(
            f"metadata.ecu_name '{meta['ecu_name']}' contains characters that "
            "may not be suitable for a C macro name. Consider using only "
            "alphanumeric characters and underscores."
        )

    # ── timing ───────────────────────────────────────────────────────────────
    timing = cfg["timing"]
    if not isinstance(timing, dict):
        _fatal("VALIDATION: 'timing' must be a YAML mapping.")

    for key in ("p2_server_max_ms", "p2_star_server_max_ms", "s3_server_timeout_ms"):
        val = timing.get(key)
        if not isinstance(val, int) or val <= 0:
            _fatal(
                f"VALIDATION: timing.{key} must be a positive integer, got: {val!r}"
            )

    if timing["p2_server_max_ms"] >= timing["p2_star_server_max_ms"]:
        _fatal(
            "VALIDATION: timing.p2_server_max_ms must be strictly less than "
            "timing.p2_star_server_max_ms (ISO 14229-1 §6.2.3 constraint)."
        )

    # ── can (optional) ───────────────────────────────────────────────────────
    can_cfg = cfg.get("can", {})
    if can_cfg:
        if not isinstance(can_cfg, dict):
            _fatal("VALIDATION: 'can' must be a YAML mapping.")
        for field in ("rx_can_id", "tx_can_id", "functional_rx_can_id", "periodic_tx_can_id"):
            raw = can_cfg.get(field)
            if field in ("functional_rx_can_id", "periodic_tx_can_id") and str(raw).lower() == "none":
                continue
            if raw is not None:
                val = _parse_can_id(raw, f"can.{field}")
                if val > CAN_ID_11BIT_MAX:
                    # [EDS#766] Refused until real 29-bit support exists: ISO-TP
                    # never sets the extended-ID flag on a frame it sends, so the
                    # ECU would build and then answer nothing.
                    _fatal(
                        f"VALIDATION: can.{field} = {raw} is a 29-bit CAN ID. "
                        "29-bit CAN IDs are not supported: INTEGRATION_GUIDE §1.2 "
                        "(Extended addressing, out of scope). Use an 11-bit ID "
                        "(0x000-0x7FF)."
                    )
        rx = can_cfg.get("rx_can_id")
        tx = can_cfg.get("tx_can_id")
        if rx is not None and tx is not None and rx == tx:
            _fatal(
                f"VALIDATION: can.rx_can_id and can.tx_can_id must be different "
                f"(both are {rx})."
            )
        fn = can_cfg.get("functional_rx_can_id")
        if fn is not None and str(fn).lower() != "none":
            for other, name in ((rx, "rx_can_id"), (tx, "tx_can_id")):
                if other is not None and int(fn, 16) == int(other, 16):
                    _fatal(
                        f"VALIDATION: can.functional_rx_can_id must differ from "
                        f"can.{name} (both are {fn}). Use \"none\" to turn "
                        f"functional addressing off."
                    )

        # [EDS#546] periodic_tx_can_id: the CAN ID of SID 0x2A's periodic
        # messages (ISO 14229-3:2022 §8.5, Table 3: "a different CAN identifier
        # for periodic transmission"). No default.
        pt = can_cfg.get("periodic_tx_can_id")
        if pt is not None and str(pt).lower() != "none":
            for other, name in (
                (rx, "rx_can_id"), (tx, "tx_can_id"),
                (can_cfg.get("functional_rx_can_id"), "functional_rx_can_id"),
            ):
                if other is not None and str(other).lower() != "none" \
                        and int(pt, 16) == int(other, 16):
                    _fatal(
                        f"VALIDATION: can.periodic_tx_can_id must differ from "
                        f"can.{name} (both are {pt}): periodic messages use a CAN "
                        f"ID of their own (ISO 14229-3 Table 3)."
                    )

        # [EDS#557] CAN FD channel: can.fd (bool), can.fd_tx_dl (TX_DL, default
        # 64), can.fd_brs (bit rate switch, default false). The data bit rate
        # belongs to the platform (Zephyr: devicetree bus-speed-data).
        fd = can_cfg.get("fd", False)
        if not isinstance(fd, bool):
            _fatal("VALIDATION: can.fd must be true or false.")
        for key in ("fd_tx_dl", "fd_brs"):
            if key in can_cfg and not fd:
                _fatal(f"VALIDATION: can.{key} needs can.fd: true.")
        if "fd_tx_dl" in can_cfg:
            tx_dl = can_cfg["fd_tx_dl"]
            if isinstance(tx_dl, bool) or tx_dl not in CAN_FD_TX_DLS:
                _fatal(
                    f"VALIDATION: can.fd_tx_dl = {tx_dl!r} is not a CAN FD data length; "
                    f"use one of {', '.join(str(v) for v in CAN_FD_TX_DLS)}."
                )
        if "fd_brs" in can_cfg and not isinstance(can_cfg["fd_brs"], bool):
            _fatal("VALIDATION: can.fd_brs must be true or false.")

    # ── dids ─────────────────────────────────────────────────────────────────
    dids: List[Any] = cfg.get("dids", [])

    if not isinstance(dids, list) or len(dids) == 0:
        _fatal("VALIDATION: 'dids' must be a non-empty list.")

    if len(dids) > MAX_DID_COUNT:
        _fatal(f"VALIDATION: {len(dids)} DIDs exceed maximum of {MAX_DID_COUNT}.")

    seen_dids: Dict[str, int] = {}
    # Maps the generated C identifier back to the dids[] index that claimed
    # it. Distinct names can normalise to one identifier (see the check below).
    seen_did_c_names: Dict[str, int] = {}

    for idx, did in enumerate(dids):
        pfx = f"VALIDATION: dids[{idx}]"

        if not isinstance(did, dict):
            _fatal(f"{pfx}: each DID entry must be a YAML mapping.")

        # id — must be 4-digit hex
        did_id: Optional[str] = did.get("id")
        if not isinstance(did_id, str) or not _DID_PATTERN.match(did_id):
            _fatal(
                f"{pfx}: 'id' must be a 4-digit hex string like 0xF190, "
                f"got: {did_id!r}"
            )
        assert did_id is not None
        key = _normalise_hex(did_id)

        # Duplicate check
        if key in seen_dids:
            _fatal(
                f"{pfx}: DID {key} is already declared at dids[{seen_dids[key]}]. "
                "Each DID must be declared exactly once."
            )
        seen_dids[key] = idx

        # Reserved DID range check (ISO 14229-1 §B.2)
        did_val = int(did_id, 16)
        if did_val in (0x0000, 0xFFFF):
            _fatal(
                f"{pfx}: DID {key} is reserved by ISO 14229-1 §B.2 "
                "and must not be used."
            )

        # [EDS#651] DIDs the stack serves itself, or has reserved to serve.
        if did_val in _CORE_SERVED_DIDS:
            core_name = _CORE_SERVED_DIDS[did_val]
            _fatal(
                f"{pfx}: DID {key} ({core_name}) is served by core "
                "(core/uds_core_dids.c), "
                "so a YAML entry for it is refused: it would be shadowed, or "
                "answer with a value that is not the stack's. "
                "FIX: remove the entry from 'dids'."
            )

        # name — non-empty string
        if not isinstance(did.get("name"), str) or not did["name"].strip():
            _fatal(f"{pfx}: 'name' must be a non-empty string.")

        # name — must yield a usable, unique C identifier.
        #
        # _c_identifier() lowercases and collapses every run of non-alphanumeric
        # characters to "_", so names that differ only by separator ("Foo-Bar",
        # "Foo_Bar", "Foo Bar") all become "foo_bar". Codegen used to accept
        # them and emit C with duplicate definitions:
        #     error: redefinition of 's_mock_foo_bar'
        #     error: redefinition of 'did_read_foo_bar'
        # — exit 0, broken build. Reachable from an ARXML import, where
        # SHORT-NAMEs come from different AUTOSAR packages. 2026-10-03 campaign.
        did_c_name = _c_identifier(did["name"])
        if not did_c_name:
            _fatal(
                f"{pfx}: 'name' {did['name']!r} contains no alphanumeric "
                "characters, so it yields an empty C identifier. Give the DID "
                "a name containing at least one letter or digit."
            )
        if did_c_name in seen_did_c_names:
            other = seen_did_c_names[did_c_name]
            _fatal(
                f"{pfx}: 'name' {did['name']!r} and dids[{other}] "
                f"{dids[other]['name']!r} both generate the C identifier "
                f"'{did_c_name}', which would emit duplicate definitions "
                "(did_read_*, s_mock_*) that do not compile. Names must be "
                "unique after lowercasing and replacing non-alphanumeric "
                "characters with '_'."
            )
        seen_did_c_names[did_c_name] = idx

        # access — list of 'read' / 'write'
        access = did.get("access", [])
        if not isinstance(access, list) or len(access) == 0:
            _fatal(f"{pfx}: 'access' must be a non-empty list.")
        for acc in access:
            if acc not in ("read", "write"):
                _fatal(
                    f"{pfx}: invalid access value '{acc}'. "
                    "Must be 'read', 'write', or both."
                )

        # min_session
        min_sess = did.get("min_session", "default")
        if min_sess not in SESSION_MAP:
            _fatal(
                f"{pfx}: unknown min_session '{min_sess}'. "
                f"Valid values: {sorted(SESSION_MAP.keys())}"
            )

        # security levels
        for field in ("read_security_level", "write_security_level"):
            lvl = did.get(field, 0)
            if not isinstance(lvl, int) or not (0 <= lvl <= 0xFF):
                _fatal(
                    f"{pfx}: '{field}' must be an integer in [0, 255], "
                    f"got: {lvl!r}"
                )
            # Odd values only valid for non-zero levels (matches 0x27 sub-function)
            if lvl > 0 and (lvl % 2) == 0:
                _warn(
                    f"dids[{idx}].{field} = {lvl} is even. "
                    "ISO 14229-1 §10.4: SecurityAccess sub-function values "
                    "for requestSeed use odd numbers. "
                    "Ensure this matches your 0x27 handler configuration."
                )

        # A writable DID must be writable on the stack this config generates
        # for. SID 0x2E is gated at service level before any DID check
        # (core/uds_access_table.c, row [7]): a non-default session and
        # SecurityAccess level 1 exactly (uds_security_is_unlocked compares
        # active_level == 1). So a DID declaring default-session writes, or a
        # write level above 1, can never be written: the config would document
        # behaviour the ECU refuses with 0x7F or 0x33. Founder decision
        # 2026-10-16: hard error (2026-10-16 validation campaign, F7/F14).
        if "write" in access:
            if min_sess == "default":
                _fatal(
                    f"{pfx}: DID has write access with min_session 'default', but "
                    "WriteDataByIdentifier (0x2E) is only accepted in a non-default "
                    "session (core/uds_access_table.c), so this DID can never be "
                    "written. FIX: set min_session to 'extended' (or 'programming')."
                )
            wlvl = did.get("write_security_level", 0)
            if isinstance(wlvl, int) and wlvl > 1:
                _fatal(
                    f"{pfx}: write_security_level = {wlvl}, but "
                    "WriteDataByIdentifier (0x2E) requires SecurityAccess level 1 "
                    "to be the active level (core/uds_access_table.c), so a DID that "
                    f"also demands level {wlvl} can never be written. "
                    "FIX: set write_security_level to 1."
                )

        # write DIDs must declare data_length explicitly (REQ-SAFE-006)
        if "write" in access and "data_length" not in did:
            _fatal(
                f"{pfx}: DID has write access but 'data_length' is not declared. "
                "REQ-SAFE-006 requires an explicit data_length for writable DIDs "
                "to prevent buffer overruns in the 0x2E WriteDataByIdentifier handler."
            )

        # data_length
        data_len = did.get("data_length", 1)
        if not isinstance(data_len, int) or not (1 <= data_len <= 4095):
            _fatal(
                f"{pfx}: 'data_length' must be in [1, 4095], "
                f"got: {data_len!r}"
            )

        # default_value (optional) — fixed compile-time backing-store value,
        # instead of the usual all-zero stub. Byte count must match
        # data_length exactly: silently truncating or zero-padding a
        # mismatch would make the generated C disagree with what the YAML
        # says it initializes.
        if "default_value" in did:
            default_value = did["default_value"]
            if not isinstance(default_value, str) or not re.match(
                r"^0x([0-9A-Fa-f]{2})+$", default_value
            ):
                _fatal(
                    f"{pfx}: 'default_value' must be a '0x'-prefixed, "
                    f"even-length hex byte string (e.g. '0xFF0000'), "
                    f"got: {default_value!r}"
                )
            dv_byte_count = (len(default_value) - 2) // 2
            if dv_byte_count != data_len:
                _fatal(
                    f"{pfx}: 'default_value' has {dv_byte_count} byte(s) "
                    f"but data_length is {data_len}."
                )

        # [EDS#651] Identification DIDs with a defined format.
        if did_val in _DATE_DIDS:
            dv_bytes = (bytes.fromhex(did["default_value"][2:])
                        if "default_value" in did else None)
            if data_len < 3:
                _fatal(
                    f"{pfx}: DID {key} ({_DATE_DIDS[did_val]}) is a year-month-day "
                    f"date (unsigned numeric, ASCII or BCD), which needs at least 3 "
                    f"bytes; data_length is {data_len}."
                )
            if dv_bytes is not None and not _date_value_ok(dv_bytes):
                _fatal(
                    f"{pfx}: DID {key} ({_DATE_DIDS[did_val]}) default_value "
                    f"{did['default_value']} is not a year-month-day date in any of "
                    "the three encodings (unsigned numeric [year..][month][day], "
                    "ASCII digits ending MMDD, BCD digits ending MMDD): the month "
                    "must be 1-12 and the day 1-31."
                )
        if did_val == _RXSWIN_DID:
            if data_len < 4:
                _fatal(
                    f"{pfx}: DID {key} (RxSWIN) holds entries of a length byte and "
                    f"at least 3 bytes; data_length is {data_len}."
                )
            if "default_value" in did:
                why = _rxswin_record_error(bytes.fromhex(did["default_value"][2:]))
                if why is not None:
                    _fatal(
                        f"{pfx}: DID {key} (RxSWIN) default_value is not a valid "
                        f"record: {why}. Entries are <length byte><regulation "
                        "identifier><space><software identification>, printable ASCII."
                    )

        # write_range (optional) — [EDS-toolchain#257] emitted into the DID
        # table and enforced by uds_safety_check_write_range(), which reads the
        # value as a uint32_t; did_database_register() refuses a bad range at
        # boot, so catch it here instead.
        if "write_range" in did:
            wr = did["write_range"]
            ok = (isinstance(wr, dict) and set(wr) == {"min", "max"}
                  and all(isinstance(wr[k], int) and not isinstance(wr[k], bool)
                          and wr[k] >= 0 for k in wr))
            if not ok:
                _fatal(f"{pfx}: 'write_range' must be {{min: <int >= 0>, max: <int >= 0>}}.")
            if "write" not in access:
                _fatal(f"{pfx}: 'write_range' needs 'write' in 'access'.")
            if data_len > 4:
                _fatal(f"{pfx}: 'write_range' needs data_length 1 to 4 (the value "
                       f"is checked as a 32-bit integer); it is {data_len}.")
            if wr["min"] > wr["max"]:
                _fatal(f"{pfx}: 'write_range' min {wr['min']} is above max {wr['max']}.")
            if wr["max"] >= 256 ** data_len:
                _fatal(f"{pfx}: 'write_range' max {wr['max']} does not fit in "
                       f"data_length {data_len} byte(s).")

        # source (optional) — who owns the DID's value (EDS-toolchain#201).
        # 'stub' (default): codegen emits a backing store and handler bodies.
        # 'app': the application implements did_read_<name>() (and
        # did_write_<name>() if writable); codegen emits only the prototypes,
        # the did_entry_t row and the safety wrappers, so UDS gating is
        # unchanged and a missing implementation is a link error.
        source = did.get("source", "stub")
        if source not in DID_SOURCES:
            _fatal(
                f"{pfx}: invalid 'source' value {source!r}. "
                f"Valid values: {list(DID_SOURCES)}"
            )
        if source == "app" and "default_value" in did:
            _fatal(
                f"{pfx}: 'default_value' with 'source: app': an app-owned DID has "
                "no generated backing store, so the value would be dropped. "
                "FIX: remove default_value and initialise the value in the "
                "application's did_read_* implementation."
            )
        if source == "fault_record" and "default_value" in did:
            _fatal(f"{pfx}: 'default_value' with 'source: fault_record': the value "
                   "is the last fault's. FIX: remove default_value.")

    # category (optional): one of DID_CATEGORIES.
    for idx, did in enumerate(dids):
        if "category" in did and did["category"] not in DID_CATEGORIES:
            _fatal(f"VALIDATION: dids[{idx}] ({did.get('name', '?')}): invalid 'category' "
                   f"{did['category']!r}. Valid values: {list(DID_CATEGORIES)}")

    # [EDS#654] io_control: true — a DID controllable with SID 0x2F.
    io_dids = 0
    for idx, did in enumerate(dids):
        if "io_control" not in did:
            continue
        pfx = f"VALIDATION: dids[{idx}] ({did.get('id')})"
        if not isinstance(did["io_control"], bool):
            _fatal(f"{pfx}: 'io_control' must be true or false, got: {did['io_control']!r}")
        if not did["io_control"]:
            continue
        io_dids += 1
        if did.get("source", "stub") != "app":
            _fatal(
                f"{pfx}: 'io_control: true' needs 'source: app'. A generated stub "
                "has no output to hold; the application implements "
                "did_io_control_<name>() and owns the actuator. "
                "FIX: add 'source: app' and implement the callback."
            )
        if did.get("min_session", "default") == "default":
            _fatal(
                f"{pfx}: 'io_control: true' with min_session 'default', but "
                "InputOutputControlByIdentifier (0x2F) is only accepted in a "
                "non-default session (core/uds_access_table.c), so this DID can "
                "never be controlled. FIX: set min_session to 'extended' (or 'programming')."
            )
        wlvl = did.get("write_security_level", 0)
        if isinstance(wlvl, int) and wlvl > 1:
            _fatal(
                f"{pfx}: write_security_level = {wlvl}, but SID 0x2F requires "
                "SecurityAccess level 1 to be the active level "
                "(core/uds_access_table.c), and I/O control uses the DID's "
                f"write_security_level: a DID demanding level {wlvl} can never be "
                "controlled. FIX: set write_security_level to 1 (or 0)."
            )
        if "data_length" not in did:
            _fatal(
                f"{pfx}: 'io_control: true' needs an explicit 'data_length': it is "
                "the length of the shortTermAdjustment controlState and of the "
                "status record the callback returns."
            )
    if io_dids > MAX_IO_CONTROL_DIDS:
        _fatal(
            f"VALIDATION: {io_dids} DIDs have 'io_control: true', above the maximum of "
            f"{MAX_IO_CONTROL_DIDS} the stack tracks at once (EDS_IO_CONTROL_MAX_DIDS, "
            "core/uds_io_control.h). Raise the macro with a compile definition and "
            "this limit with it, or control fewer outputs."
        )

    # [EDS#546] Periodic DIDs (0xF200-0xF2FF, SID 0x2A). A periodic message is an
    # unsegmented UUDT frame, [pDID, data], on its own CAN ID (ISO 14229-3:2022
    # §8.5, Table 3, REQ 7.5): the ID must be configured, and the record must
    # fit one frame of TX_DL with the pDID byte: 7 bytes on classic CAN,
    # TX_DL - 1 (up to 63) on a CAN FD channel [EDS#557].
    can_for_periodic = cfg.get("can", {}) or {}
    pt_raw = can_for_periodic.get("periodic_tx_can_id")
    periodic_tx_dl = (can_for_periodic.get("fd_tx_dl", 64)
                      if can_for_periodic.get("fd", False) is True else 8)
    for idx, did in enumerate(dids):
        did_id = _parse_did_id(did["id"]) if isinstance(did.get("id"), str) else None
        if did_id is None or not (0xF200 <= did_id <= 0xF2FF):
            continue
        pfx = f"VALIDATION: dids[{idx}] ({did['id']})"
        if pt_raw is None or str(pt_raw).lower() == "none":
            _fatal(
                f"{pfx}: a periodic DID (0xF200-0xF2FF) needs can.periodic_tx_can_id: "
                "periodic messages are sent on a CAN ID of their own "
                "(ISO 14229-3:2022 Table 3) and there is no default. "
                "FIX: add e.g. `periodic_tx_can_id: \"0x5E8\"` under `can:`."
            )
        if did.get("data_length", 1) > periodic_tx_dl - 1:
            _fatal(
                f"{pfx}: data_length {did.get('data_length')} does not fit a periodic "
                "message: [pDID, data] is one unsegmented CAN frame of TX_DL bytes, so "
                f"a periodic DID's record is at most {periodic_tx_dl - 1} bytes here "
                "(ISO 14229-3:2022 REQ 7.5; 7 on classic CAN, up to 63 with can.fd)."
            )

    # ── dtcs ─────────────────────────────────────────────────────────────────
    dtcs: List[Any] = cfg.get("dtcs", [])

    if not isinstance(dtcs, list):
        _fatal("VALIDATION: 'dtcs' must be a list (can be empty).")

    if len(dtcs) > MAX_DTC_COUNT:
        _fatal(f"VALIDATION: {len(dtcs)} DTCs exceed maximum of {MAX_DTC_COUNT}.")

    seen_dtcs: Dict[str, int] = {}

    for idx, dtc in enumerate(dtcs):
        pfx = f"VALIDATION: dtcs[{idx}]"

        if not isinstance(dtc, dict):
            _fatal(f"{pfx}: each DTC entry must be a YAML mapping.")

        dtc_code: Optional[str] = dtc.get("code")
        if not isinstance(dtc_code, str) or not _DTC_PATTERN.match(dtc_code):
            _fatal(
                f"{pfx}: 'code' must be a 6-digit hex string like 0xC00100, "
                f"got: {dtc_code!r}"
            )
        assert dtc_code is not None
        key = _normalise_hex(dtc_code)
        if key in seen_dtcs:
            _fatal(
                f"{pfx}: DTC {key} already declared at dtcs[{seen_dtcs[key]}]. "
                "Each DTC code must be declared exactly once."
            )
        seen_dtcs[key] = idx

        # description is optional but recommended
        if not dtc.get("description"):
            _warn(f"dtcs[{idx}] ({key}): no 'description' provided.")

        # [EDS#145] severity: one of _DTC_SEVERITY_BYTES, or a legacy alias.
        sev = dtc.get("severity", _DTC_SEVERITY_DEFAULT)
        if (sev not in _DTC_SEVERITY_BYTES) and (sev not in _DTC_SEVERITY_ALIASES):
            _fatal(
                f"{pfx}: 'severity' must be one of "
                f"{', '.join(sorted(_DTC_SEVERITY_BYTES) + sorted(_DTC_SEVERITY_ALIASES))}, "
                f"got: {sev!r}"
            )


    # ── routines (optional) ───────────────────────────────────────────────────
    routines: List[Any] = cfg.get("routines", [])

    if not isinstance(routines, list):
        _fatal("VALIDATION: 'routines' must be a list (can be empty).")

    if len(routines) > MAX_ROUTINE_COUNT:
        _fatal(f"VALIDATION: {len(routines)} routines exceed maximum of {MAX_ROUTINE_COUNT}.")

    seen_rids: Dict[str, int] = {}
    # See the matching DID check: distinct names can collapse to one
    # C identifier (routine_start_*, routine_results_*).
    seen_routine_c_names: Dict[str, int] = {}

    for idx, routine in enumerate(routines):
        pfx = f"VALIDATION: routines[{idx}]"

        if not isinstance(routine, dict):
            _fatal(f"{pfx}: each routine entry must be a YAML mapping.")

        rid_raw = routine.get("id")
        if not rid_raw:
            _fatal(f"{pfx}: 'id' field is required.")

        if not isinstance(rid_raw, str) or not _RID_PATTERN.match(rid_raw):
            _fatal(
                f"{pfx}: 'id' must be a 4-digit hex string (e.g. '0xFF00'), "
                f"got: {rid_raw!r}"
            )

        key = rid_raw.upper()
        if key in seen_rids:
            _fatal(
                f"{pfx}: RID {key} already declared at routines[{seen_rids[key]}]. "
                "Each routine ID must be declared exactly once."
            )
        seen_rids[key] = idx

        if not routine.get("name"):
            _fatal(f"{pfx}: 'name' field is required.")

        routine_c_name = _c_identifier(routine["name"])
        if not routine_c_name:
            _fatal(
                f"{pfx}: 'name' {routine['name']!r} contains no alphanumeric "
                "characters, so it yields an empty C identifier."
            )
        if routine_c_name in seen_routine_c_names:
            other = seen_routine_c_names[routine_c_name]
            _fatal(
                f"{pfx}: 'name' {routine['name']!r} and routines[{other}] "
                f"{routines[other]['name']!r} both generate the C identifier "
                f"'{routine_c_name}', which would emit duplicate "
                "routine_start_*/routine_results_* definitions that do not "
                "compile."
            )
        seen_routine_c_names[routine_c_name] = idx

        session = routine.get("min_session", "default")
        if session not in SESSION_MAP:
            _fatal(
                f"{pfx}: 'min_session' must be one of "
                f"{list(SESSION_MAP.keys())}, got: {session!r}"
            )

        sec = routine.get("security_level", 0)
        if not isinstance(sec, int) or sec < 0:
            _fatal(f"{pfx}: 'security_level' must be a non-negative integer, got: {sec!r}")

        support = routine.get("support", ["start"])
        if not isinstance(support, list) or not support:
            _fatal(f"{pfx}: 'support' must be a non-empty list (e.g. ['start', 'stop']).")
        for s in support:
            if s not in ("start", "stop", "results"):
                _fatal(
                    f"{pfx}: 'support' values must be 'start', 'stop', or 'results', "
                    f"got: {s!r}"
                )
        if "start" not in support:
            _fatal(f"{pfx}: 'start' must always be in 'support' — it is mandatory per ISO 14229-1.")

        # source (optional) — who implements the callbacks (EDS#613), as for
        # DIDs: 'app' means codegen emits the prototypes and the registration
        # row only, and a missing implementation is a link error.
        source = routine.get("source", "stub")
        if source not in ROUTINE_SOURCES:
            _fatal(
                f"{pfx}: invalid 'source' value {source!r}. "
                f"Valid values: {list(ROUTINE_SOURCES)}"
            )

    # ── ecu.sessions (optional) — safetySystemDiagnosticSession opt-in ───────
    # [EDS#494] 0x04 is off unless enabled; a DID or routine gated on it while
    # it is off could never be reached.
    ecu_sessions = (cfg.get("ecu", {}) or {}).get("sessions")
    if ecu_sessions is not None:
        if not isinstance(ecu_sessions, dict):
            _fatal("VALIDATION: 'ecu.sessions' must be a mapping, e.g. "
                   "'sessions: {safety_system: true}'.")
        for key, value in ecu_sessions.items():
            if key != "safety_system":
                _fatal(f"VALIDATION: unknown 'ecu.sessions.{key}'. The only optional "
                       "session is 'safety_system' (0x04); default, extended and "
                       "programming are always supported.")
            if not isinstance(value, bool):
                _fatal(f"VALIDATION: 'ecu.sessions.safety_system' must be true or "
                       f"false, got: {value!r}")
    if not _safety_session_enabled(cfg):
        gated = [f"dids {d.get('id')}" for d in (cfg.get("dids") or [])
                 if d.get("min_session") == "safety_system"]
        gated += [f"routines {r.get('id')}" for r in (cfg.get("routines") or [])
                  if r.get("min_session") == "safety_system"]
        if gated:
            _fatal(f"VALIDATION: {', '.join(gated)} use min_session 'safety_system', "
                   "but the safety-system session (0x04) is not enabled, so the ECU "
                   "answers it NRC 0x12 and they could never be reached. "
                   "FIX: set 'ecu: {sessions: {safety_system: true}}' (EDS#494).")

    # ── ecu.doip.discovery (optional) — vehicle discovery over UDP [EDS#392] ──
    _doip_discovery(cfg)

    # ── ecu.doip.tester_addresses (optional) — known tester addresses [EDS#773] ──
    _doip_tester_ranges(cfg)

    # ── wwh_obd.functional_group (optional) — 0x19 sub-function 0x55 [EDS#602] ──
    _wwh_obd_functional_group(cfg)

    # ── dtc_snapshots / dtc_extended_data (optional) — 0x19 records [EDS#388] ──
    _dtc_data_layout(cfg, warn=True)

    # ── dtc_settings / aging_threshold (optional) — operation cycles [EDS#827] ──
    _dtc_aging(cfg)

    # ── programming.fingerprint (optional) — 0x2E latch, F184 [EDS#651] ──
    _programming_fingerprint(cfg)

    # ── uds_settings.roe (optional) — SID 0x86 ResponseOnEvent [EDS#828] ──
    _roe(cfg)

    # ── fault_record (optional) — a fatal error becomes a DTC [EDS-toolchain#335] ──
    _fault_record(cfg, warn=True)

    # ── authentication (optional) — SID 0x29 configuration [EDS#52 A4] ──
    _authentication(cfg)

    # ── typed description: encoding / parameters / results / text ───────────
    # Description only; none of it reaches the C templates.
    enc_errors = encoding_errors(cfg)
    if enc_errors:
        _fatal("VALIDATION: " + "\n       VALIDATION: ".join(enc_errors))

    # ── service_ids (optional override list) ─────────────────────────────────
    service_ids: List[Any] = cfg.get("service_ids", [])
    for idx, sid in enumerate(service_ids):
        if not isinstance(sid, int) or not (0x10 <= sid <= 0xFE):
            _fatal(
                f"VALIDATION: service_ids[{idx}]: value {sid!r} must be an "
                "integer in [0x10, 0xFE]."
            )


# =============================================================================
# STEP 3 — Build template contexts
# =============================================================================

def _security_level_label(level: int) -> str:
    """
    Return a human-readable, audit-accurate label for a YAML security level
    integer as it will appear in the generated C wrapper comments.

    FIX [H4]: The previous template emitted only the raw integer
    (e.g. "Security level >= 1"), which was ambiguous: readers and auditors
    could not tell whether "1" referred to the YAML configuration field, the
    UDS sub-function byte, or some other encoding.  A previous iteration of
    the template incorrectly added 1 to the YAML value before emitting it,
    producing "Security level >= 2" for write_security_level:1 — a
    documentation off-by-one that would mislead a security reviewer into
    thinking Level 2 authentication was required when only Level 1 was.

    Mapping (ISO 14229-1 §10.4.2, uds_security.h UDS_SEC_LEVEL_* defines):
      YAML level 0 → UDS_SEC_LEVEL_UNLOCKED (0x00) — no authentication required
      YAML level 1 → UDS_SEC_LEVEL_1_SEED   (0x01) — Level 1 seed sub-function
      YAML level 2 → UDS_SEC_LEVEL_1_KEY    (0x02) — Level 1 key sub-function
      YAML level 3 → UDS_SEC_LEVEL_2_SEED   (0x03) — Level 2 seed sub-function
      YAML level 4 → UDS_SEC_LEVEL_2_KEY    (0x04) — Level 2 key sub-function

    Runtime correspondence: entry->write_access_level (or read_access_level)
    stores the YAML integer directly.  uds_safety_validate_did_access() calls
    uds_security_is_unlocked(ctx, required_security_level, &is_unlocked), which
    compares ctx->active_level == required_security_level.  ctx->active_level is
    set from the seed sub-function byte passed in the UDS 0x27 PDU — so for
    Level 1, active_level == 0x01 == UDS_SEC_LEVEL_1_SEED.  The YAML integer
    is therefore the exact byte value compared at runtime, with no offset.

    Args:
        level: YAML security level integer (0 = unlocked, 1..N = authenticated).

    Returns:
        String suitable for embedding in a generated C comment.
    """
    # Mapping of YAML integer → UDS_SEC_LEVEL_* constant name
    _CONST_MAP: Dict[int, str] = {
        0: "UDS_SEC_LEVEL_UNLOCKED",
        1: "UDS_SEC_LEVEL_1_SEED",
        2: "UDS_SEC_LEVEL_1_KEY",
        3: "UDS_SEC_LEVEL_2_SEED",
        4: "UDS_SEC_LEVEL_2_KEY",
    }
    const_name = _CONST_MAP.get(level, f"0x{level:02X}")
    if level == 0:
        return f"0 ({const_name} — no authentication required)"
    return f"{level} ({const_name} = 0x{level:02X})"


def _build_did_list(cfg: Dict[str, Any]) -> List[Dict[str, Any]]:
    """
    Enrich raw YAML DID entries with computed fields for template consumption.

    Returns a list of dictionaries, one per DID, with:
      id, id_int, name, c_name,
      access_read, access_write,
      min_session (C constant string), min_session_ordinal,
      read_security_level,  read_security_level_label,
      write_security_level, write_security_level_label,
      data_length, default_value_c_init,
      app_owned (source: app — the application implements the handlers),
      write_range ({min, max} or None; EDS-toolchain#257).

    The *_label fields are pre-computed human-readable strings used by
    did_safety_wrappers.h.j2 to emit unambiguous security level annotations
    in generated wrapper documentation (fix H4).
    """
    result = []
    fault_record = _fault_record(cfg)
    fault_record_keys = {v: k for k, v in fault_record["dids"].items()} if fault_record else {}
    for did in cfg.get("dids", []):
        raw_id  = did["id"]
        norm_id = _normalise_hex(raw_id)
        c_name  = _c_identifier(did["name"])
        r_level = did.get("read_security_level",  0)
        w_level = did.get("write_security_level", 0)

        result.append({
            "id":                         norm_id,
            "id_int":                     int(raw_id, 16),
            "name":                       _c_safe_text(did["name"]),
            # Unescaped original, for consumers that are NOT C/CAPL/Python —
            # notably generate_gui_types(), which emits TypeScript via
            # json.dumps and would otherwise double-escape. See the
            # "structured output" note on _c_safe_text().
            "name_raw":                   did["name"],
            "c_name":                     c_name,
            "access_read":                "read"  in did.get("access", []),
            "access_write":               "write" in did.get("access", []),
            "min_session":                SESSION_MAP.get(
                                              did.get("min_session", "default"),
                                              "UDS_SESSION_DEFAULT"),
            "min_session_ordinal":        SESSION_ORDINAL.get(
                                              did.get("min_session", "default"), 1),
            "read_security_level":        r_level,
            "read_security_level_label":  _security_level_label(r_level),
            "write_security_level":       w_level,
            "write_security_level_label": _security_level_label(w_level),
            "data_length":                did.get("data_length", 4),
            "default_value_c_init":       (
                _hex_bytes_to_c_init(did["default_value"])
                if "default_value" in did else "0U"
            ),
            "app_owned":                  did.get("source", "stub") == "app",
            # [EDS-toolchain#335] source: fault_record: the suffix of the core
            # callback eds_fault_record_read_<key>(), else None.
            "fault_record_key":           fault_record_keys.get(int(raw_id, 16)),
            # [EDS#654] controllable with SID 0x2F; the application implements
            # did_io_control_<name>() (source: app only, checked in validation).
            "io_control":                 bool(did.get("io_control", False)),
            # [EDS-toolchain#257] enforced by uds_safety_check_write_range().
            "write_range":                did.get("write_range"),
        })
    return result


def _build_dtc_list(cfg: Dict[str, Any]) -> List[Dict[str, Any]]:
    """
    Enrich raw YAML DTC entries with computed fields for template consumption.
    """
    result = []
    for dtc in cfg.get("dtcs", []):
        raw_code = dtc["code"]
        norm     = _normalise_hex(raw_code)
        result.append({
            "code":        norm,
            "code_int":    int(raw_code, 16),
            "description": _c_safe_text(dtc.get("description", "")),
            "severity":    dtc.get("severity", _DTC_SEVERITY_DEFAULT),
            # [EDS#145] C literal of the DTCSeverity byte, e.g. "0x41U".
            "severity_byte": "0x{:02X}U".format(
                _dtc_severity_byte(dtc.get("severity", _DTC_SEVERITY_DEFAULT))),
        })
    return result



def _build_routine_list(cfg: Dict[str, Any]) -> List[Dict[str, Any]]:
    """
    Enrich raw YAML routine entries with computed fields for template consumption.

    Returns a list of dicts, one per routine, with:
      id, id_int, name, c_name,
      min_session, min_session_ordinal,
      security_level, security_level_label,
      support_start, support_stop, support_results,
      support_flags_c  (C bitfield expression for routine_database_register)
      app_owned        (source: app — the application implements the callbacks)
    """
    result = []
    for routine in cfg.get("routines", []):
        raw_id  = routine["id"]
        norm_id = _normalise_hex(raw_id)
        c_name  = _c_identifier(routine["name"])
        sec     = routine.get("security_level", 0)
        support = routine.get("support", ["start"])

        flags_parts = []
        if "start"   in support: flags_parts.append("ROUTINE_SUPPORT_START")
        if "stop"    in support: flags_parts.append("ROUTINE_SUPPORT_STOP")
        if "results" in support: flags_parts.append("ROUTINE_SUPPORT_RESULTS")

        result.append({
            "id":                      norm_id,
            "id_int":                  int(raw_id, 16),
            "name":                    _c_safe_text(routine["name"]),
            # Unescaped original — see the matching note in _build_did_list().
            "name_raw":                routine["name"],
            "description_raw":         routine.get("description", ""),
            "c_name":                  c_name,
            "min_session":             SESSION_MAP.get(
                                           routine.get("min_session", "extended"),
                                           "UDS_SESSION_EXTENDED"),
            "min_session_ordinal":     SESSION_ORDINAL.get(
                                           routine.get("min_session", "extended"), 3),
            "security_level":          sec,
            "security_level_label":    _security_level_label(sec),
            "support_start":           "start"   in support,
            "support_stop":            "stop"    in support,
            "support_results":         "results" in support,
            "support":                 list(support),           # [NEW-H2 FIX] preserve original
                                                                # list so generate_gui_types()
                                                                # can read r.get("support") and
                                                                # emit the correct TS support array.
                                                                # Without this key the dict lookup
                                                                # always returned the default
                                                                # ["start"], silently truncating
                                                                # routines that include "results"
                                                                # or "stop" sub-functions.
            "support_flags_c":         " | ".join(flags_parts) if flags_parts
                                       else "ROUTINE_SUPPORT_START",
            "description":             _c_safe_text(routine.get("description", "")),
            "app_owned":               routine.get("source", "stub") == "app",
        })
    return result

def _build_can_context(cfg: Dict[str, Any]) -> Dict[str, Any]:
    """
    Extract CAN addressing from config, applying defaults if not present.

    Defaults:
        rx_can_id: 0x7E0  (ISO 15765-4 physical request, ECU address 0)
        tx_can_id: 0x7E8  (ISO 15765-4 physical response, ECU address 0)
        functional_rx_can_id: 0x7DF  (ISO 15765-4 functional request)

    functional_rx_can_id (EDS-toolchain#165) becomes
    isotp_cfg_t.functional_rx_can_id. The string "none" turns functional
    addressing off (value 0). It is also off when the key is absent and
    rx_can_id is 29-bit (0x7DF is an 11-bit ID, no partner for a 29-bit
    physical ID) or is still 0x7DF (an older config, where that ID was the
    physical request ID; it stays so).
    """
    can_cfg = cfg.get("can", {}) or {}
    rx_raw  = can_cfg.get("rx_can_id", "0x7E0")
    tx_raw  = can_cfg.get("tx_can_id", "0x7E8")
    rx_val  = int(rx_raw, 16)
    tx_val  = int(tx_raw, 16)

    if "functional_rx_can_id" in can_cfg:
        fn_raw = can_cfg["functional_rx_can_id"]
        fn_val = 0 if str(fn_raw).lower() == "none" else int(fn_raw, 16)
    elif rx_val > CAN_ID_11BIT_MAX or rx_val == FUNCTIONAL_RX_CAN_ID_DEFAULT:
        fn_val = 0
    else:
        fn_val = FUNCTIONAL_RX_CAN_ID_DEFAULT

    pt_raw = can_cfg.get("periodic_tx_can_id")
    pt_val = 0 if (pt_raw is None or str(pt_raw).lower() == "none") else int(pt_raw, 16)

    fd = can_cfg.get("fd", False) is True

    return {
        "rx_can_id":       _normalise_hex(rx_raw),
        "tx_can_id":       _normalise_hex(tx_raw),
        "rx_can_id_int":   rx_val,
        "tx_can_id_int":   tx_val,
        "rx_is_extended":  rx_val > CAN_ID_11BIT_MAX,
        "tx_is_extended":  tx_val > CAN_ID_11BIT_MAX,
        "functional_rx_can_id":     "none" if fn_val == 0 else f"0x{fn_val:03X}",
        "functional_rx_can_id_int": fn_val,
        # [EDS#546] No default: 0 = not configured (SID 0x2A then answers 0x22).
        "periodic_tx_can_id":       "none" if pt_val == 0 else _normalise_hex(pt_raw),
        "periodic_tx_can_id_int":   pt_val,
        # [EDS#557] CAN FD channel; templates emit FD settings only when true.
        "fd":                       fd,
        "fd_tx_dl":                 int(can_cfg.get("fd_tx_dl", 64)) if fd else 8,
        "fd_brs":                   bool(can_cfg.get("fd_brs", False)) if fd else False,
    }


# =============================================================================
# SOVD CDA — context builder and renderer
# =============================================================================

def build_sovd_cda(cfg):
    """
    DEPRECATED: use build_description() / --description. Kept, with unchanged
    output, until nothing reads sovd_cda.json (TestLab's examples first).

    Build an EDS CDA (Capability Description and Advertisement) dict from a
    loaded diagnostics_config.yaml: a flat JSON summary of one ECU's DIDs,
    DTCs, routines and transport info, using SOVD-inspired field names.

    This is NOT a conformant ASAM SOVD / ISO 17978-3 "capability
    description". In ISO 17978-3 (clause 6.3, Table 21) a capability
    description is an OpenAPI description of a SOVD server's API (online,
    served per entity or resource, or offline, one static document for a
    whole vehicle or server), not an inventory of one ECU's diagnostics.
    Where field-level concepts do overlap (e.g. SOVD's `Fault` schema vs.
    this dict's `dtcs`), the vocabulary still diverges: SOVD's Fault uses
    `fault_name` and an integer severity (lower = more severe; for a classic
    ECU it resembles the ODX level), this dict uses `description` and EDS's
    own UDS-derived severity enum.
    See xaloqi-knowledge campaigns/2026-10-11-sovd-cda-vs-iso-17978-3.md for
    the full comparison. Do not describe this output as "OpenSOVD" or
    "ISO 17978-3" anywhere public — see README.md's SOVD CDA row.

    Serialised with json.dumps(indent=2) into generated/sovd_cda.json.
    Building a Python dict avoids JSON escaping issues that a Jinja2
    template would introduce for JSON output.

    Every string below is the **raw** config value. json.dumps owns the
    escaping; pre-escaping with _c_safe_text() (a C-source escaper) doubles
    every backslash and quote, so an OEM SOVD client reads a name that does
    not match the ECU's own configuration. That defect shipped in the DID
    name, DTC description and routine name until 2026-10-03 — while
    ecuIdentification, three lines apart, was always correct. Guarded by
    tests/test_codegen_structured_output_fidelity.py.
    """
    meta       = cfg["metadata"]
    ecu_block  = cfg.get("ecu", {}) or {}
    transport  = ecu_block.get("transport", "can").lower()
    doip_block = ecu_block.get("doip", {}) or {}
    is_doip    = transport in ("doip", "both")

    # DID entries — use semantic session names, not internal C constants
    did_entries = []
    for did in cfg.get("dids", []):
        access = did.get("access", [])
        entry = {
            "id":              _normalise_hex(did["id"]),
            "name":            did["name"],
            "dataLengthBytes": did.get("data_length", 4),
            "access":          list(access),
            "minSession":      did.get("min_session", "default"),
            "readSecurityLevel":  did.get("read_security_level", 0),
            "writeSecurityLevel": did.get("write_security_level", 0)
                                  if "write" in access else None,
        }
        did_entries.append(entry)

    dtc_entries = []
    for dtc in cfg.get("dtcs", []):
        dtc_entries.append({
            "code":        _normalise_hex(dtc["code"]),
            "description": dtc.get("description", ""),
            "severity":    dtc.get("severity", _DTC_SEVERITY_DEFAULT),
        })

    routine_entries = []
    for routine in cfg.get("routines", []):
        support = list(routine.get("support", ["start"]))
        routine_entries.append({
            "id":                    _normalise_hex(routine["id"]),
            "name":                  routine["name"],
            "minSession":            routine.get("min_session", "extended"),
            "securityLevel":         routine.get("security_level", 0),
            "supportedSubFunctions": support,
        })

    cda = {
        "edsCdaSchemaVersion": "1.0.0",
        "generatedBy": f"Xaloqi EDS codegen v{__version__}",
        "generatedAt": _now_utc(),
        "ecuIdentification": {
            "name":    meta["ecu_name"],
            "version": meta["version"],
        },
        "transportInfo": {
            "protocol": "DoIP" if is_doip else "ISO-TP",
        },
        "dataIdentifiers":    did_entries,
        "dtcs":               dtc_entries,
        "routines":           routine_entries,
        "diagnosticServices": SOVD_DIAGNOSTIC_SERVICES,
    }

    if is_doip:
        cda["ecuIdentification"]["logicalAddress"] = doip_block.get(
            "logical_address", "0xE400"
        )
        cda["ecuIdentification"]["sourceAddress"] = doip_block.get(
            "source_address", "0x0E00"
        )
        cda["transportInfo"]["port"] = int(doip_block.get("port", 13400))

    return cda


def render_sovd_cda(cfg, output_dir):
    """
    Render a SOVD CDA JSON file into output_dir/sovd_cda.json.

    Returns the absolute path string of the written file.
    """
    cda      = build_sovd_cda(cfg)
    out_path = output_dir / "sovd_cda.json"
    out_path.write_text(json.dumps(cda, indent=2) + "\n", encoding="utf-8")
    print(f"  [OK]     {out_path}")
    return str(out_path.resolve())


# =============================================================================
# Machine-readable description — context builder and renderer (--description)
# =============================================================================

#: Semver of the eds_description.json FORMAT (not of EDS). A new optional key
#: is a minor bump, a removed or re-typed key a major bump.
DESCRIPTION_VERSION = "1.4.0"
DESCRIPTION_FILENAME = "eds_description.json"
#: The JSON Schema of the format, relative to the repository root.
DESCRIPTION_SCHEMA_PATH = "schema/eds_description.schema.json"
#: The services served and the DIDs the stack serves itself, as data
#: (description 1.1.0). tests/test_uds_services_data.py keeps it equal to
#: core/uds_access_table.c, service_registration.c and uds_core_dids.h.
UDS_SERVICES_PATH = Path(__file__).resolve().parent / "uds_services.yaml"

_DESCRIPTION_SUPPORT_ORDER = ("start", "stop", "results")


def _hex2(value: int) -> str:
    return f"0x{value:02X}"


def _description_item(spec: Dict[str, Any], width: int) -> Dict[str, Any]:
    """One typed value of the description, defaults filled in.

    physical = raw * scale + offset, with scale 1 and offset 0 where the YAML
    says nothing, so a reader needs no knowledge of the YAML's defaults.
    `values` (enum) and `bits` (bitfield) become sorted lists: JSON object
    keys are strings, and a list keeps the raw value a number.
    """
    etype = spec["type"]
    item: Dict[str, Any] = {"type": etype, "length": width}
    if etype not in ("ascii", "bytes"):
        item["byte_order"] = spec.get("byte_order", "big")
    if etype in ENCODING_FIXED_WIDTH:
        item["scale"] = spec.get("scale", 1)
        item["offset"] = spec.get("offset", 0)
        if "unit" in spec:
            item["unit"] = spec["unit"]
    elif etype == "enum":
        item["values"] = [{"value": int(raw), "name": name}
                          for raw, name in sorted(spec["values"].items())]
    elif etype == "bitfield":
        item["bits"] = [{"bit": int(bit), "name": name}
                        for bit, name in sorted(spec["bits"].items())]
    return item


def _description_fields(fields: List[Dict[str, Any]]) -> List[Dict[str, Any]]:
    """A `fields:` list: each field gets its byte offset in the record."""
    out: List[Dict[str, Any]] = []
    position = 0
    for field in fields:
        width = ENCODING_FIXED_WIDTH.get(field["type"]) or field["length"]
        item = _description_item(field, width)
        item["name"] = field["name"]
        item["byte_offset"] = position
        out.append(item)
        position += width
    return out


def _description_encoding(enc: Dict[str, Any], data_length: int) -> Dict[str, Any]:
    if "fields" in enc:
        return {"length": data_length, "fields": _description_fields(enc["fields"])}
    return _description_item(enc, data_length)


def _description_security_levels(cfg: Dict[str, Any]) -> List[int]:
    """Every 0x27 level (the requestSeed value) the config refers to."""
    levels = set()
    for did in cfg.get("dids", []) or []:
        access = did.get("access", [])
        if "read" in access:
            levels.add(did.get("read_security_level", 0))
        if "write" in access or did.get("io_control") is True:
            levels.add(did.get("write_security_level", 0))
    for routine in cfg.get("routines", []) or []:
        levels.add(routine.get("security_level", 0))
    auth = cfg.get("authentication") or {}
    if auth.get("enabled", True) is True:
        levels.update((auth.get("roles") or {}).values())
    return sorted(lvl for lvl in levels if isinstance(lvl, int) and lvl > 0)


def _description_dtc_records(cfg: Dict[str, Any]) -> Dict[str, Dict[str, Any]]:
    """Per DTC code: its snapshot and extended-data records (EDS#388).

    Same sources and the same refusals as the layout the firmware gets:
    _dtc_data_layout() validates the blocks first, and a DTC lists its records
    by record number, the order the stack answers 0x19 0x04 / 0x06 in.
    """
    _dtc_data_layout(cfg)
    dids = {_normalise_hex(d["id"]): d for d in cfg.get("dids", []) or []}
    snap_defs = {s["name"]: s for s in cfg.get("dtc_snapshots") or []}
    ext_defs = {_dtc_record_number(e["record_number"], "dtc_extended_data"): e
                for e in cfg.get("dtc_extended_data") or []}
    out: Dict[str, Dict[str, Any]] = {}
    for dtc in cfg.get("dtcs", []) or []:
        snapshots = []
        for name in dtc.get("snapshots", []) or []:
            snap = snap_defs[name]
            ids = [_normalise_hex(d) for d in snap["dids"]]
            snapshots.append({
                "record_number": _hex2(_dtc_record_number(snap["record_number"], name)),
                "name": name,
                "update": snap["update"],
                "dids": ids,
                "data_length": sum(dids[i].get("data_length", 4) for i in ids),
            })
        extended = []
        for raw in dtc.get("extended_data", []) or []:
            rec = _dtc_record_number(raw, "extended_data")
            ext = ext_defs[rec]
            extended.append({
                "record_number": _hex2(rec),
                "content": ext["content"],
                "length": (1 if ext["content"] in ("occurrence_counter", "aging_counter")
                           else ext["length"]),
            })
        out[_normalise_hex(dtc["code"])] = {
            "snapshots": sorted(snapshots, key=lambda r: r["record_number"]),
            "extended_data": sorted(extended, key=lambda r: r["record_number"]),
        }
    # [EDS#734] Stored-data records (0x19 0x05), by record number.
    stored_defs, stored_per_dtc, _ = _dtc_stored_data_check(cfg)
    for idx, rows in stored_per_dtc.items():
        dtc = (cfg.get("dtcs") or [])[idx]
        out[_normalise_hex(dtc["code"])]["stored_data"] = [{
            "record_number": _hex2(r["record_number"]),
            "update": "first" if r["update"] == _DTC_SNAPSHOT_UPDATES["first"] else "latest",
            "dids": [f"0x{x:04X}" for x in r["dids"]],
            "data_length": r["length"],
        } for r in rows]
    return out


def load_uds_services() -> Dict[str, Any]:
    """tools/uds_services.yaml: {services: [...], stack_dids: [...]}."""
    try:
        return yaml.safe_load(UDS_SERVICES_PATH.read_text(encoding="utf-8"))
    except OSError as exc:
        _fatal(f"{UDS_SERVICES_PATH}: {exc}. It ships next to codegen.py; restore it "
               "from the EDS repository.")
        raise  # unreachable: _fatal exits


def _description_sessions(cfg: Dict[str, Any]) -> List[str]:
    names = ["default", "programming", "extended"]
    if _safety_session_enabled(cfg):
        names.append("safety_system")
    return names


def _auth_enabled(cfg: Dict[str, Any]) -> bool:
    auth = cfg.get("authentication")
    return isinstance(auth, dict) and auth.get("enabled", True) is True


def _description_services(cfg: Dict[str, Any], data: Dict[str, Any]) -> List[Dict[str, Any]]:
    """The services the ECU serves, from the default access table.

    A row compiled only under a Kconfig option (0x29: CONFIG_EDS_AUTH, 0x86:
    CONFIG_EDS_ROE) is listed when the YAML configures it (`authentication:`
    enabled, `uds_settings.roe` set) and carries the option, since the build
    decides: the YAML cannot see prj.conf or auth.conf.
    Sessions the ECU does not enable (safety_system) are left out of a row.
    """
    present = set(_description_sessions(cfg))
    out = []
    for row in data["services"]:
        kconfig = row.get("kconfig")
        if kconfig == "CONFIG_EDS_AUTH" and not _auth_enabled(cfg):
            continue
        if kconfig == "CONFIG_EDS_ROE" and _roe(cfg) is None:
            # [EDS#828] Listed when the YAML sets uds_settings.roe.
            continue
        entry: Dict[str, Any] = {
            "sid": row["sid"],
            "name": row["name"],
            "sessions": [s for s in row["sessions"] if s in present],
            "security_level": row["security_level"],
        }
        if kconfig:
            entry["kconfig"] = kconfig
        if row.get("item_access"):
            entry["item_access"] = row["item_access"]
        out.append(entry)
    return sorted(out, key=lambda r: r["sid"])


def did_category(did: Dict[str, Any]) -> str:
    """A YAML DID's data category: its `category`, else identData for the
    ISO 14229-1 identification ranges 0xF100-0xF1FF (manufacturer, ISO and
    supplier identification options), else currentData."""
    if "category" in did:
        return did["category"]
    ident = int(str(did["id"]), 16) if isinstance(did["id"], str) else int(did["id"])
    return "identData" if 0xF100 <= ident <= 0xF1FF else "currentData"


def _description_stack_dids(cfg: Dict[str, Any], data: Dict[str, Any]) -> List[Dict[str, Any]]:
    """The DIDs core/uds_core_dids.c serves, in the shape of a YAML DID entry."""
    fingerprint = _programming_fingerprint(cfg)
    out = []
    for row in data["stack_dids"]:
        if row.get("when") == "fingerprint" and fingerprint is None:
            continue
        length = fingerprint["length"] if row["length"] == "fingerprint" else row["length"]
        enc = dict(row["encoding"])
        if enc["type"] == "enum":
            enc["values"] = {k: v for k, v in enc["values"].items()
                             if v in _description_sessions(cfg)}
        out.append({
            "id": row["id"],
            "name": row["name"],
            "length": length,
            "access": ["read"],
            "min_session": "default",
            "read_security_level": 0,
            "served_by": "stack",
            "category": row["category"],
            "encoding": _description_encoding(enc, length),
        })
    return out


def build_description(cfg: Dict[str, Any]) -> Dict[str, Any]:
    """Build the machine-readable ECU description from a validated config.

    The format is documented by schema/eds_description.schema.json (JSON Schema
    2020-12, Apache-2.0) and versioned by `description_version`. It is the
    master from which other descriptions are derived; it is not ODX, not an
    ASAM SOVD capability description.

    The output is a pure function of the YAML and the codegen version: no
    timestamps, no paths, and every list whose order carries no meaning (DIDs,
    DTCs, routines, levels) is sorted, so CI can diff two runs. Lists whose
    order is the byte layout (fields, a snapshot's DIDs) keep the YAML order.

    1.1.0 adds `services` (the default access table) and the DIDs the stack
    serves itself (`served_by: "stack"`), both from tools/uds_services.yaml.
    1.2.0 adds each DID's `category` (did_category()).
    1.3.0 adds each DTC's `aging_threshold`, when it ages (EDS#827), and its
    `stored_data` records, when it has any (EDS#734).
    1.4.0 lists 0x86 ResponseOnEvent, with its Kconfig option, when the YAML
    sets `uds_settings.roe` (EDS#828).

    Every string is the raw config value; json.dumps owns the escaping (the
    build_sovd_cda() lesson, tests/test_codegen_structured_output_fidelity.py).
    """
    meta = cfg["metadata"]
    ecu_block = cfg.get("ecu", {}) or {}
    kind = str(ecu_block.get("transport", "can")).lower()
    timing = cfg["timing"]

    transport: Dict[str, Any] = {"kind": kind}
    if kind in ("can", "both"):
        can = _build_can_context(cfg)
        transport["can"] = {
            "request_id": can["rx_can_id"],
            "response_id": can["tx_can_id"],
            "request_id_extended": can["rx_is_extended"],
            "response_id_extended": can["tx_is_extended"],
            "functional_request_id": (None if can["functional_rx_can_id_int"] == 0
                                      else can["functional_rx_can_id"]),
            "periodic_response_id": (None if can["periodic_tx_can_id_int"] == 0
                                     else can["periodic_tx_can_id"]),
            "fd": can["fd"],
            "fd_tx_dl": can["fd_tx_dl"],
            "fd_brs": can["fd_brs"],
        }
    if kind in ("doip", "both"):
        doip_block = ecu_block.get("doip", {}) or {}
        disc = _doip_discovery(cfg) or {}
        transport["doip"] = {
            "logical_address": _normalise_hex(str(doip_block.get("logical_address", "0xE400"))),
            "source_address": _normalise_hex(str(doip_block.get("source_address", "0x0E00"))),
            "port": int(doip_block.get("port", 13400)),
            "discovery": {
                "enabled": disc.get("enabled", True),
                "announce": disc.get("announce", True),
                "vin_did": disc.get("vin_did_id"),
                "further_action": disc.get("further_action", 0),
            },
        }

    sessions = [{"name": name, "id": _hex2(SESSION_ORDINAL[name])}
                for name in _description_sessions(cfg)]

    did_entries = []
    for did in cfg.get("dids", []) or []:
        access = [a for a in ("read", "write") if a in did.get("access", [])]
        length = did.get("data_length", 4)
        entry: Dict[str, Any] = {
            "id": _normalise_hex(did["id"]),
            "name": did["name"],
            "length": length,
            "access": access,
            "min_session": did.get("min_session", "default"),
            "category": did_category(did),
        }
        if did.get("description"):
            entry["description"] = did["description"].strip()
        if "read" in access:
            entry["read_security_level"] = did.get("read_security_level", 0)
        if "write" in access:
            entry["write_security_level"] = did.get("write_security_level", 0)
        if did.get("io_control") is True:
            entry["io_control"] = {"security_level": did.get("write_security_level", 0)}
        if "write_range" in did:
            entry["write_range"] = {"min": did["write_range"]["min"],
                                    "max": did["write_range"]["max"]}
        if "encoding" in did:
            entry["encoding"] = _description_encoding(did["encoding"], length)
        did_entries.append(entry)

    services_data = load_uds_services()
    did_entries.extend(_description_stack_dids(cfg, services_data))

    records = _description_dtc_records(cfg)
    aging = _dtc_aging(cfg)
    aging_thresholds = {t["code"]: t["threshold"]
                        for t in (aging["thresholds"] if aging else [])}
    dtc_entries = []
    for dtc in cfg.get("dtcs", []) or []:
        code = _normalise_hex(dtc["code"])
        severity = dtc.get("severity", _DTC_SEVERITY_DEFAULT)
        severity = _DTC_SEVERITY_ALIASES.get(severity, severity)
        entry = {
            "code": code,
            "description": dtc.get("description", ""),
            "severity": severity,
            "severity_byte": _hex2(_dtc_severity_byte(severity)),
            "snapshots": records[code]["snapshots"],
            "extended_data": records[code]["extended_data"],
        }
        if "text" in dtc:
            entry["text"] = dtc["text"]
        if code in aging_thresholds:   # [EDS#827] description 1.3.0
            entry["aging_threshold"] = aging_thresholds[code]
        if records[code].get("stored_data"):   # [EDS#734] description 1.3.0
            entry["stored_data"] = records[code]["stored_data"]
        dtc_entries.append(entry)

    routine_entries = []
    for routine in cfg.get("routines", []) or []:
        support = list(routine.get("support", ["start"]))
        entry = {
            "id": _normalise_hex(routine["id"]),
            "name": routine["name"],
            "min_session": routine.get("min_session", "extended"),
            "security_level": routine.get("security_level", 0),
            "support": [s for s in _DESCRIPTION_SUPPORT_ORDER if s in support],
        }
        if routine.get("description"):
            entry["description"] = routine["description"].strip()
        for key in ("parameters", "results"):
            if key in routine:
                entry[key] = _description_fields(routine[key])
        routine_entries.append(entry)

    desc: Dict[str, Any] = {
        "description_version": DESCRIPTION_VERSION,
        "generator": {"name": "Xaloqi EDS codegen", "version": __version__},
        "ecu": {"name": meta["ecu_name"], "version": meta["version"]},
        "transport": transport,
        "timing": {
            "p2_server_max_ms": timing["p2_server_max_ms"],
            "p2_star_server_max_ms": timing["p2_star_server_max_ms"],
            "s3_server_timeout_ms": timing["s3_server_timeout_ms"],
        },
        "sessions": sessions,
        "security_levels": [
            {"level": lvl, "request_seed": _hex2(lvl), "send_key": _hex2(lvl + 1)}
            for lvl in _description_security_levels(cfg)],
        "dids": sorted(did_entries, key=lambda d: d["id"]),
        "dtcs": sorted(dtc_entries, key=lambda d: d["code"]),
        "routines": sorted(routine_entries, key=lambda r: r["id"]),
        "services": _description_services(cfg, services_data),
    }
    if meta.get("description"):
        desc["ecu"]["description"] = meta["description"].strip()
    auth = cfg.get("authentication") or {}
    if auth.get("enabled", True) is True and auth.get("roles"):
        desc["authentication"] = {"roles": [
            {"name": name, "level": level}
            for name, level in sorted(auth["roles"].items(), key=lambda kv: (kv[1], kv[0]))]}
    return desc


def render_description(cfg: Dict[str, Any], output_dir: Path) -> str:
    """Write eds_description.json into output_dir; return its absolute path.

    sort_keys: JSON object key order carries no meaning, so a fixed order is
    what keeps two runs byte-identical for CI.
    """
    out_path = output_dir / DESCRIPTION_FILENAME
    out_path.write_text(
        json.dumps(build_description(cfg), indent=2, sort_keys=True,
                   ensure_ascii=False) + "\n",
        encoding="utf-8")
    print(f"  [OK]     {out_path}")
    return str(out_path.resolve())


# =============================================================================
# ODX-D export (--odx): generated with odxtools, from the description
# =============================================================================

#: Optional dependency of --odx, pinned to the odxtools major version.
ODX_REQUIREMENTS_PATH = "tools/requirements-odx.txt"


def load_odx_export() -> Any:
    """Import tools/odx_export.py, which imports odxtools. Only --odx calls
    this, so codegen without --odx never needs odxtools. Exits with the
    install command when it is missing or the wrong major version."""
    if sys.version_info < (3, 10):
        _fatal(f"--odx needs Python 3.10 or newer (odxtools does); this is "
               f"{sys.version_info.major}.{sys.version_info.minor}. The other outputs work on 3.9.")
    tools_dir = str(Path(__file__).resolve().parent)
    if tools_dir not in sys.path:
        sys.path.insert(0, tools_dir)
    try:
        import odx_export  # noqa: WPS433 (deliberately lazy)
    except ImportError as exc:
        _fatal(f"--odx needs odxtools, which is not installed ({exc}).\n"
               f"         Install it with: pip install -r {ODX_REQUIREMENTS_PATH}\n"
               "         Codegen without --odx does not need it.")
    problem = odx_export.check_odxtools_version()
    if problem:
        _fatal(problem)
    return odx_export


def render_odx(cfg: Dict[str, Any], output_dir: Path, odx_export: Any) -> str:
    """Write <out>/<ecu>.pdx (ODX-D 2.2.0, generated with odxtools) from the
    description; return its absolute path. Byte-identical for one config."""
    desc = build_description(cfg)
    out_path = output_dir / f"{odx_export.short_name(desc['ecu']['name'])}.pdx"
    odx_export.write_pdx(desc, str(out_path))
    print(f"  [OK]     {out_path}")
    return str(out_path.resolve())


def build_generated_config_context(cfg: Dict[str, Any]) -> Dict[str, Any]:
    """Build the template context for generated_config.h."""
    timing = cfg["timing"]
    meta   = cfg["metadata"]
    dids   = cfg.get("dids", [])
    dtcs   = cfg.get("dtcs", [])
    can    = _build_can_context(cfg)
    return {
        "ecu_name":              _c_safe_text(meta["ecu_name"]),
        "version":               _c_safe_text(meta["version"]),
        "generated":             _now_utc(),
        "p2_server_max_ms":      timing["p2_server_max_ms"],
        "p2_star_server_max_ms": timing["p2_star_server_max_ms"],
        "s3_server_timeout_ms":  timing["s3_server_timeout_ms"],
        "did_count":             len(dids),
        "dtc_count":             len(dtcs),
        "can_rx_id":             can["rx_can_id"],
        "can_tx_id":             can["tx_can_id"],
        "can_rx_id_int":         can["rx_can_id_int"],
        "can_tx_id_int":         can["tx_can_id_int"],
        "can_rx_is_extended":    can["rx_is_extended"],
        "can_tx_is_extended":    can["tx_is_extended"],
        "can_functional_rx_id":     can["functional_rx_can_id"],
        "can_functional_rx_id_int": can["functional_rx_can_id_int"],
        "can_periodic_tx_id":       can["periodic_tx_can_id"],
        "can_periodic_tx_id_int":   can["periodic_tx_can_id_int"],
        "can_fd":                   can["fd"],
        "can_fd_tx_dl":             can["fd_tx_dl"],
        "can_fd_brs":               can["fd_brs"],
    }


def build_did_handlers_context(cfg: Dict[str, Any]) -> Dict[str, Any]:
    """Build the template context for did_handlers.h and did_handlers.c."""
    meta = cfg["metadata"]
    return {
        "ecu_name":  _c_safe_text(meta["ecu_name"]),
        "version":   _c_safe_text(meta["version"]),
        "generated": _now_utc(),
        "dids":      _build_did_list(cfg),
    }


def build_dtc_config_context(cfg: Dict[str, Any]) -> Dict[str, Any]:
    """
    Build the template context for dtc_config.h (Professional-tier template,
    tools/templates/dtc_config.h.j2 — this example's DTCs exposed as an
    X-macro list so harness/harness_ecu.c can register them generically
    instead of the two hardcoded basic_ecu literals it used before #158).
    Reuses the same _build_dtc_list() enrichment uds_init.c.j2's Step 5
    registration loop already relies on, so the two stay in lockstep by
    construction rather than by convention.
    """
    meta = cfg["metadata"]
    return {
        "ecu_name":  _c_safe_text(meta["ecu_name"]),
        "version":   _c_safe_text(meta["version"]),
        "generated": _now_utc(),
        "dtcs":      _build_dtc_list(cfg),
        # [EDS#602] the harness sets it as uds_init.c does (Step 5).
        "wwh_obd_functional_group": _wwh_obd_functional_group(cfg),
        # [EDS#769] the harness sets the snapshot / extended-data layout as
        # uds_init.c does (Step 5.4); same builder, so the two cannot differ.
        "dtc_data": _dtc_data_layout(cfg),
        # [EDS#827] the harness turns on operation cycles and sets the aging
        # thresholds as uds_init.c does (Step 5.3); same builder.
        "dtc_aging": _dtc_aging(cfg),
        # [EDS#828] build_harness.sh builds 0x86 in with the YAML's settings.
        "roe": _roe(cfg),
        # [EDS-toolchain#335] build_harness.sh links core/eds_fault_record.c.
        "fault_record": _fault_record(cfg),
    }


_DISCOVERY_KEYS = ("enabled", "announce", "vin_did", "eid", "gid", "further_action")


def _discovery_id6(value: Any, key: str) -> Optional[List[int]]:
    """A 6-byte EID/GID from "02:00:5e:00:53:31", "02005E005331" or null."""
    if value is None:
        return None
    text = str(value).replace(":", "").replace("-", "")
    if not re.fullmatch(r"[0-9A-Fa-f]{12}", text):
        _fatal(f"VALIDATION: 'ecu.doip.discovery.{key}' must be 6 bytes of hex, "
               f"e.g. \"02:00:5e:00:53:31\", or null; got: {value!r}")
    return [int(text[i:i + 2], 16) for i in range(0, 12, 2)]


def _dtc_record_number(raw: Any, where: str) -> int:
    """A record number written as a 2-digit hex string, e.g. "0x01"."""
    if not isinstance(raw, str) or not _DTC_RECORD_PATTERN.match(raw):
        _fatal(f"VALIDATION: {where}: 'record_number' must be a hex byte such as "
               f"\"0x01\", got: {raw!r}")
    return int(raw, 16)


#: [EDS#734] Keys of one dtc_stored_data entry.
_DTC_STORED_DATA_KEYS = ("record_number", "update", "dids")


def _dtc_stored_data_check(cfg: Dict[str, Any]) -> Tuple[Dict[int, Dict[str, Any]],
                                                        Dict[int, List[Dict[str, Any]]],
                                                        List[str]]:
    """Stored-data records [EDS#734]: (definitions, per-DTC rows, problems).

    YAML:
      dtc_stored_data:           [{record_number, update: latest|first, dids: [...]}]
      dtcs[].stored_data:        ["0x01", ...]
      dtc_data_persist.stored_data: true    (default true, as the other pools)

    A stored-data record is captured as a snapshot is (testFailed 0 -> 1, the
    same read_cb thread contract) and answered by 0x19 0x05, but its record
    numbers are their own space (ISO 14229-1:2026 §11.3.1.5 note 1, §11.3.1.6):
    a snapshot 0x01 and a stored-data 0x01 are two records. Numbers 0x01-0xFE:
    0x00 is the legislated record (EDS has none) and 0xFF means all.

    Definitions are keyed by record number; per-DTC rows (by DTC index in
    'dtcs') are in ascending record order. Refused here, with the
    dtc_data_store_set_layout() rules that need nothing else: unknown keys, a
    number outside 0x01-0xFE or declared twice, no 'update', a DID that is not
    a declared readable DID or is served by the stack, a DID twice in one
    record, an undeclared reference or one listed twice, a pool over the
    Kconfig range or (persisted) over one NVM record, and a 0x05 response for
    0xFF over UDS_MAX_PAYLOAD_LEN. The per-DTC limits shared with snapshots and
    extended data (records, capture bytes) are _dtc_data_layout()'s.
    Messages carry no "VALIDATION:" prefix.
    """
    errors: List[str] = []
    defs: Dict[int, Dict[str, Any]] = {}
    per_dtc: Dict[int, List[Dict[str, Any]]] = {}
    raw = cfg.get("dtc_stored_data")
    if raw is None:
        raw = []
    if not isinstance(raw, list):
        return defs, per_dtc, ["'dtc_stored_data' must be a list."]

    dids_by_id: Dict[int, Dict[str, Any]] = {}
    for did in cfg.get("dids") or []:
        if isinstance(did, dict) and isinstance(did.get("id"), str) \
                and _DID_PATTERN.match(did["id"]):
            dids_by_id[int(did["id"], 16)] = did

    def record_number(value: Any, where: str) -> Optional[int]:
        if not isinstance(value, str) or not _DTC_RECORD_PATTERN.match(value):
            errors.append(f"{where}: record number must be a hex byte such as "
                          f"\"0x01\", got: {value!r}")
            return None
        return int(value, 16)

    # ── definitions ─────────────────────────────────────────────────────────
    for idx, rec_def in enumerate(raw):
        where = f"dtc_stored_data[{idx}]"
        if not isinstance(rec_def, dict):
            errors.append(f"{where}: each stored-data record must be a YAML mapping.")
            continue
        unknown = set(rec_def) - set(_DTC_STORED_DATA_KEYS)
        if unknown:
            errors.append(f"{where}: unknown key(s) {sorted(unknown)}. "
                          f"Keys: {', '.join(_DTC_STORED_DATA_KEYS)}.")
        rec = record_number(rec_def.get("record_number"), where)
        if rec is None:
            continue
        if rec in (0x00, 0xFF):
            errors.append(f"{where}: stored-data record number 0x{rec:02X} is not "
                          "available: 0x00 is the legislated record and 0xFF means all "
                          "records (ISO 14229-1:2026 Table 318). Use 0x01-0xFE.")
            continue
        if rec in defs:
            errors.append(f"{where}: stored-data record number 0x{rec:02X} is already "
                          f"declared by dtc_stored_data[{defs[rec]['idx']}].")
            continue
        update = rec_def.get("update")
        if update not in _DTC_SNAPSHOT_UPDATES:
            errors.append(f"{where}: 'update' must be 'latest' (each new failure "
                          "overwrites) or 'first' (keep the first capture until 0x14), "
                          f"got: {update!r}. The standard leaves the choice to the "
                          "manufacturer, so there is no default.")
        dids = rec_def.get("dids")
        did_ints: List[int] = []
        length = 0
        if not isinstance(dids, list) or not dids:
            errors.append(f"{where}: 'dids' must be a non-empty list of DIDs.")
            dids = []
        elif len(dids) > 255:
            errors.append(f"{where}: {len(dids)} DIDs; a stored-data record holds at "
                          "most 255.")
        for d in dids:
            if not isinstance(d, str) or not _DID_PATTERN.match(d):
                errors.append(f"{where}: DID {d!r} must be a 4-digit hex string such "
                              "as \"0x0100\".")
                continue
            did_int = int(d, 16)
            label = f"0x{did_int:04X}"
            entry = dids_by_id.get(did_int)
            if did_int in did_ints:
                errors.append(f"{where}: DID {label} is listed twice.")
            elif did_int in _CORE_SERVED_DIDS:
                errors.append(f"{where}: DID {label} is served by the stack "
                              "(core/uds_core_dids.c), not from the DID table, so a "
                              "stored-data record cannot read it.")
            elif entry is None:
                errors.append(f"{where}: DID {label} is not declared in 'dids'.")
            elif "read" not in (entry.get("access") or []):
                errors.append(f"{where}: DID {label} is not readable (no 'read' in its "
                              "access); a stored-data record reads it at capture.")
            else:
                did_ints.append(did_int)
                length += int(entry.get("data_length", 1))
        defs[rec] = {"idx": idx, "record_number": rec,
                     "c_array": f"s_dtc_stored_dids_{rec:02x}",
                     "update": _DTC_SNAPSHOT_UPDATES.get(update, ""),
                     "dids": did_ints, "length": length, "used": False}

    # ── per-DTC references ──────────────────────────────────────────────────
    for idx, dtc in enumerate(cfg.get("dtcs") or []):
        if not isinstance(dtc, dict) or "stored_data" not in dtc:
            continue
        where = f"dtcs[{idx}] ({dtc.get('code')})"
        refs = dtc["stored_data"]
        if not isinstance(refs, list):
            errors.append(f"{where}: 'stored_data' must be a list, got: {refs!r}")
            continue
        rows: List[Dict[str, Any]] = []
        for ref in refs:
            rec = record_number(ref, f"{where} stored_data")
            if rec is None:
                continue
            if rec not in defs:
                errors.append(f"{where}: stored-data record 0x{rec:02X} is not declared "
                              "in 'dtc_stored_data'.")
            elif any(r is defs[rec] for r in rows):
                errors.append(f"{where}: stored-data record 0x{rec:02X} is listed twice.")
            else:
                rows.append(defs[rec])
        if len(rows) > DTC_DATA_MAX_RECORDS_PER_DTC:
            errors.append(f"{where}: {len(rows)} stored-data records; one DTC may have "
                          f"at most {DTC_DATA_MAX_RECORDS_PER_DTC} records (snapshot + "
                          "extended data + stored data).")
        for r in rows:
            r["used"] = True
        per_dtc[idx] = sorted(rows, key=lambda r: r["record_number"])

    # ── pool and the 0x05 response for 0xFF ─────────────────────────────────
    persist_raw = cfg.get("dtc_data_persist")
    persist = persist_raw.get("stored_data", True) if isinstance(persist_raw, dict) else True
    all_rows = [r for rows in per_dtc.values() for r in rows]
    pool = sum(1 + r["length"] for r in all_rows)
    if pool > DTC_DATA_POOL_MAX_BYTES:
        errors.append(f"the stored-data pool needs {pool} bytes; the most "
                      "CONFIG_EDS_DTC_STORED_DATA_POOL_BYTES allows is "
                      f"{DTC_DATA_POOL_MAX_BYTES}.")
    elif persist is True and pool > DTC_DATA_NVM_POOL_MAX_BYTES:
        errors.append(f"the stored-data pool needs {pool} bytes; a persisted pool is one "
                      f"NVM record and holds at most {DTC_DATA_NVM_POOL_MAX_BYTES} "
                      f"({pool - DTC_DATA_NVM_POOL_MAX_BYTES} bytes over). Drop records, "
                      "or set dtc_data_persist.stored_data: false to keep this pool in "
                      "RAM only.")
    rsp_05 = 2 + sum(6 + 2 * len(r["dids"]) + r["length"] for r in all_rows)
    if rsp_05 > UDS_MAX_PAYLOAD_LEN:
        errors.append(f"the 0x19 0x05 response for all records (0xFF) could be {rsp_05} "
                      f"bytes, over the {UDS_MAX_PAYLOAD_LEN}-byte maximum (no NRC 0x14 "
                      "for 0x19, ISO 14229-1:2026 Table 336). Drop records or DIDs.")
    return defs, per_dtc, errors


def dtc_stored_data_errors(cfg: Dict[str, Any]) -> List[str]:
    """Every problem with dtc_stored_data / stored_data [EDS#734], for
    config_parser.py. An empty list means valid."""
    return _dtc_stored_data_check(cfg)[2]


def _dtc_data_layout(cfg: Dict[str, Any], warn: bool = False) -> Optional[Dict[str, Any]]:
    """Validate the DTC record blocks and build the store layout [EDS#388].

    YAML:
      dtc_snapshots:      [{name, record_number, update: latest|first, dids: [...]}]
      dtc_extended_data:  [{record_number, content: occurrence_counter|app|aging_counter, length}]
      dtc_data_persist:   {snapshots: true, extended_data: true, stored_data: true}
                          (all default true)
      dtc_stored_data:    [{record_number, update, dids}]   [EDS#734], see
                          _dtc_stored_data_check()
      dtcs[].snapshots:      [<snapshot name>, ...]
      dtcs[].extended_data:  ["0x01", ...]
      dtcs[].stored_data:    ["0x01", ...]                   [EDS#734]

    warn: report definitions no DTC uses (validate_config() only, so the
    warning is printed once). Returns None when no DTC references a record (no store: the ECU answers
    0x19 as without EDS#388). Otherwise the template context: the snapshot
    and extended-data layout rows, per DTC contiguous and in ascending record
    order, offsets packed from 0 (each record is 1 "stored" byte + data);
    both pool sizes, the largest per-DTC capture and the persist flags.
    [EDS#734] The same for stored-data records (third pool); the keys are
    always there ([] / 0 without stored data).

    Refuses everything dtc_data_store_set_layout() refuses at boot, and the
    YAML mistakes it cannot see. Record numbers: snapshot 0x01-0xEF and
    0xF1-0xFE (ISO 14229-1:2026 Table 318); extended data 0x01-0x8F (Annex D.8
    Table D.15, the manufacturer's range: EDS has no OBD or regulated records).
    """
    snaps_raw = cfg.get("dtc_snapshots") or []
    ext_raw = cfg.get("dtc_extended_data") or []
    persist_raw = cfg.get("dtc_data_persist")
    dtcs = cfg.get("dtcs") or []

    if not isinstance(snaps_raw, list):
        _fatal("VALIDATION: 'dtc_snapshots' must be a list.")
    if not isinstance(ext_raw, list):
        _fatal("VALIDATION: 'dtc_extended_data' must be a list.")

    persist = {"snapshots": True, "extended_data": True, "stored_data": True}
    if persist_raw is not None:
        if not isinstance(persist_raw, dict) or not set(persist_raw) <= set(persist) \
                or not all(isinstance(v, bool) for v in persist_raw.values()):
            _fatal("VALIDATION: 'dtc_data_persist' must be {snapshots: true|false, "
                   "extended_data: true|false, stored_data: true|false}, "
                   f"got: {persist_raw!r}")
        persist.update(persist_raw)

    dids_by_id: Dict[int, Dict[str, Any]] = {}
    for did in cfg.get("dids") or []:
        if isinstance(did, dict) and isinstance(did.get("id"), str):
            dids_by_id[int(did["id"], 16)] = did

    # ── snapshot definitions ────────────────────────────────────────────────
    snap_defs: Dict[str, Dict[str, Any]] = {}
    for idx, snap in enumerate(snaps_raw):
        where = f"dtc_snapshots[{idx}]"
        if not isinstance(snap, dict):
            _fatal(f"VALIDATION: {where}: each snapshot must be a YAML mapping.")
        unknown = set(snap) - {"name", "record_number", "update", "dids"}
        if unknown:
            _fatal(f"VALIDATION: {where}: unknown key(s) {sorted(unknown)}. "
                   "Keys: name, record_number, update, dids.")
        name = snap.get("name")
        if not isinstance(name, str) or not _DTC_SNAPSHOT_NAME_PATTERN.match(name):
            _fatal(f"VALIDATION: {where}: 'name' must be a letter followed by up to 31 "
                   f"letters, digits or '_', got: {name!r}")
        clash = [n for n in snap_defs if n.lower() == name.lower()]
        if clash:
            _fatal(f"VALIDATION: {where}: snapshot name {name!r} is already used by "
                   f"dtc_snapshots[{snap_defs[clash[0]]['idx']}] (names are compared "
                   "without case: they become C identifiers).")
        rec = _dtc_record_number(snap.get("record_number"), where)
        if rec in (0x00, 0xF0, 0xFF):
            _fatal(f"VALIDATION: {where}: snapshot record number 0x{rec:02X} is not "
                   "available: 0x00 and 0xF0 are for legislated use and 0xFF means "
                   "all records (ISO 14229-1:2026 Table 318). Use 0x01-0xEF or 0xF1-0xFE.")
        update = snap.get("update")
        if update not in _DTC_SNAPSHOT_UPDATES:
            _fatal(f"VALIDATION: {where}: 'update' must be 'latest' (each new failure "
                   "overwrites) or 'first' (keep the first capture until 0x14), "
                   f"got: {update!r}. The standard leaves the choice to the manufacturer, "
                   "so there is no default.")
        dids = snap.get("dids")
        if not isinstance(dids, list) or not dids:
            _fatal(f"VALIDATION: {where}: 'dids' must be a non-empty list of DIDs.")
        if len(dids) > 255:
            _fatal(f"VALIDATION: {where}: {len(dids)} DIDs; a snapshot holds at most 255.")
        did_ints: List[int] = []
        length = 0
        for d in dids:
            if not isinstance(d, str) or not _DID_PATTERN.match(d):
                _fatal(f"VALIDATION: {where}: DID {d!r} must be a 4-digit hex string "
                       "such as \"0x0100\".")
            did_int = int(d, 16)
            label = f"0x{did_int:04X}"
            if did_int in did_ints:
                _fatal(f"VALIDATION: {where}: DID {label} is listed twice.")
            if did_int in _CORE_SERVED_DIDS:
                _fatal(f"VALIDATION: {where}: DID {label} is served by the stack "
                       "(core/uds_core_dids.c), not from the DID table, so a snapshot "
                       "cannot read it.")
            entry = dids_by_id.get(did_int)
            if entry is None:
                _fatal(f"VALIDATION: {where}: DID {label} is not declared in 'dids'.")
            if "read" not in (entry.get("access") or []):
                _fatal(f"VALIDATION: {where}: DID {label} is not readable "
                       "(no 'read' in its access); a snapshot reads it at capture.")
            did_ints.append(did_int)
            length += int(entry.get("data_length", 1))
        snap_defs[name] = {"idx": idx, "record_number": rec,
                           "c_array": f"s_dtc_snap_dids_{name.lower()}",
                           "update": _DTC_SNAPSHOT_UPDATES[update],
                           "dids": did_ints, "length": length, "used": False}

    # ── extended-data definitions ───────────────────────────────────────────
    ext_defs: Dict[int, Dict[str, Any]] = {}
    for idx, ext in enumerate(ext_raw):
        where = f"dtc_extended_data[{idx}]"
        if not isinstance(ext, dict):
            _fatal(f"VALIDATION: {where}: each record must be a YAML mapping.")
        unknown = set(ext) - {"record_number", "content", "length"}
        if unknown:
            _fatal(f"VALIDATION: {where}: unknown key(s) {sorted(unknown)}. "
                   "Keys: record_number, content, length.")
        rec = _dtc_record_number(ext.get("record_number"), where)
        if not 0x01 <= rec <= 0x8F:
            _fatal(f"VALIDATION: {where}: extended-data record number 0x{rec:02X} is "
                   "outside the manufacturer range 0x01-0x8F (ISO 14229-1:2026 Annex D.8, "
                   "Table D.15: 0x90-0xEF are OBD and regulated records, 0xF0-0xFD "
                   "reserved, 0xFE/0xFF mean all OBD / all records).")
        if rec in ext_defs:
            _fatal(f"VALIDATION: {where}: record number 0x{rec:02X} is already "
                   f"declared by dtc_extended_data[{ext_defs[rec]['idx']}].")
        content = ext.get("content")
        if content not in _DTC_EXTDATA_CONTENTS:
            _fatal(f"VALIDATION: {where}: 'content' must be one of "
                   f"{sorted(_DTC_EXTDATA_CONTENTS)}, got: {content!r}.")
        if content == "aging_counter" and \
                (cfg.get("dtc_settings") or {}).get("operation_cycle") is not True:
            # [EDS#827] The counter exists only in the operation-cycle build.
            _fatal(f"VALIDATION: {where}: content 'aging_counter' needs "
                   "'dtc_settings: {operation_cycle: true}' (EDS#827): without "
                   "operation cycles there is no aging counter to read.")
        if content in ("occurrence_counter", "aging_counter"):
            if "length" in ext and ext["length"] != 1:
                _fatal(f"VALIDATION: {where}: an {content} is 1 byte; "
                       f"drop 'length' (got {ext.get('length')!r}).")
            length = 1
        else:
            length = ext.get("length")
            if not isinstance(length, int) or isinstance(length, bool) \
                    or not 1 <= length <= DTC_DATA_CAPTURE_MAX_BYTES:
                _fatal(f"VALIDATION: {where}: content 'app' needs 'length', 1 to "
                       f"{DTC_DATA_CAPTURE_MAX_BYTES} bytes, got: {length!r}")
        ext_defs[rec] = {"idx": idx, "record_number": rec,
                         "content": _DTC_EXTDATA_CONTENTS[content],
                         "app": content == "app", "aging": content == "aging_counter",
                         "length": length, "used": False}

    # ── [EDS#734] stored-data definitions and references ────────────────────
    stored_defs, stored_per_dtc, stored_errors = _dtc_stored_data_check(cfg)
    if stored_errors:
        _fatal("VALIDATION: " + "\n       VALIDATION: ".join(stored_errors))

    # ── per-DTC references -> layout rows ───────────────────────────────────
    snapshots: List[Dict[str, Any]] = []
    extdata: List[Dict[str, Any]] = []
    stored_data: List[Dict[str, Any]] = []
    snap_off = 0
    ext_off = 0
    stored_off = 0
    capture_max = 0
    for idx, dtc in enumerate(dtcs):
        if not isinstance(dtc, dict):
            continue
        where = f"dtcs[{idx}] ({dtc.get('code')})"
        code = int(dtc["code"], 16)
        refs = {}
        for key in ("snapshots", "extended_data"):
            val = dtc.get(key, [])
            if not isinstance(val, list):
                _fatal(f"VALIDATION: {where}: '{key}' must be a list, got: {val!r}")
            refs[key] = val

        rows_s = []
        for name in refs["snapshots"]:
            if name not in snap_defs:
                _fatal(f"VALIDATION: {where}: snapshot {name!r} is not declared in "
                       "'dtc_snapshots'.")
            rows_s.append(snap_defs[name])
        nums = [r["record_number"] for r in rows_s]
        for n in nums:
            if nums.count(n) > 1:
                _fatal(f"VALIDATION: {where}: snapshot record number 0x{n:02X} is used "
                       "twice by this DTC (two snapshots, or one listed twice).")

        rows_e = []
        for raw in refs["extended_data"]:
            rec = _dtc_record_number(raw, f"{where} extended_data")
            if rec not in ext_defs:
                _fatal(f"VALIDATION: {where}: extended-data record 0x{rec:02X} is not "
                       "declared in 'dtc_extended_data'.")
            if any(r is ext_defs[rec] for r in rows_e):
                _fatal(f"VALIDATION: {where}: extended-data record 0x{rec:02X} is "
                       "listed twice.")
            rows_e.append(ext_defs[rec])
        rows_e.sort(key=lambda r: r["record_number"])

        rows_d = stored_per_dtc.get(idx, [])   # [EDS#734]
        n_records = len(rows_s) + len(rows_e) + len(rows_d)
        if n_records > DTC_DATA_MAX_RECORDS_PER_DTC:
            _fatal(f"VALIDATION: {where}: {n_records} records; one DTC may have at most "
                   f"{DTC_DATA_MAX_RECORDS_PER_DTC} (snapshot + extended data + stored data).")
        capture = sum(r["length"] for r in rows_s) + sum(r["length"] for r in rows_e if r["app"]) \
            + sum(r["length"] for r in rows_d)
        if capture > DTC_DATA_CAPTURE_MAX_BYTES:
            _fatal(f"VALIDATION: {where}: one capture is {capture} bytes on the monitor's "
                   f"stack; the most CONFIG_EDS_DTC_CAPTURE_MAX_BYTES allows is "
                   f"{DTC_DATA_CAPTURE_MAX_BYTES}. Drop DIDs or app bytes.")
        capture_max = max(capture_max, capture)
        rsp_04 = 6 + sum(2 + 2 * len(r["dids"]) + r["length"] for r in rows_s)
        rsp_06 = 6 + sum(1 + r["length"] for r in rows_e)
        for sf, size in (("0x04", rsp_04), ("0x06", rsp_06)):
            if size > UDS_MAX_PAYLOAD_LEN:
                _fatal(f"VALIDATION: {where}: the 0x19 {sf} response for all records "
                       f"(0xFF) would be {size} bytes, over the {UDS_MAX_PAYLOAD_LEN}-byte "
                       "maximum (no NRC 0x14 for 0x19, ISO 14229-1:2026 Table 336).")

        for r in sorted(rows_s, key=lambda r: r["record_number"]):
            r["used"] = True
            snapshots.append({
                "dtc_code_int": code, "record_number": r["record_number"],
                "update_rule": r["update"], "did_count": len(r["dids"]),
                "dids_array": r["c_array"],
                "offset": snap_off, "length": r["length"],
            })
            snap_off += 1 + r["length"]
        for r in rows_e:
            r["used"] = True
            # [EDS#827] An aging counter is read live: offset 0, no pool bytes.
            extdata.append({
                "dtc_code_int": code, "record_number": r["record_number"],
                "content": r["content"],
                "offset": 0 if r["aging"] else ext_off, "length": r["length"],
            })
            if not r["aging"]:
                ext_off += 1 + r["length"]
        for r in rows_d:
            stored_data.append({
                "dtc_code_int": code, "record_number": r["record_number"],
                "update_rule": r["update"], "did_count": len(r["dids"]),
                "dids_array": r["c_array"],
                "offset": stored_off, "length": r["length"],
            })
            stored_off += 1 + r["length"]

    for name, d in snap_defs.items():
        if warn and not d["used"]:
            _warn(f"dtc_snapshots[{d['idx']}] ({name}): no DTC uses it.")
    for rec, d in ext_defs.items():
        if warn and not d["used"]:
            _warn(f"dtc_extended_data[{d['idx']}] (0x{rec:02X}): no DTC uses it.")
    for rec, d in stored_defs.items():
        if warn and not d["used"]:
            _warn(f"dtc_stored_data[{d['idx']}] (0x{rec:02X}): no DTC uses it.")

    if not snapshots and not extdata and not stored_data:
        return None
    if snap_off == 0 and ext_off == 0 and stored_off == 0:
        # [EDS#827] Only aging counters: they take no pool bytes, but the store
        # (and so 0x19 06) is compiled in only with a pool (dtc_data_store.h
        # EDS_DTC_DATA_STORE_ENABLED). One byte keeps it in; nothing uses it.
        ext_off = 1

    # ── pools and responses across DTCs ─────────────────────────────────────
    for label, used, key in (("snapshot", snap_off, "snapshots"),
                             ("extended-data", ext_off, "extended_data")):
        if used > DTC_DATA_POOL_MAX_BYTES:
            _fatal(f"VALIDATION: the {label} pool needs {used} bytes; the most "
                   f"CONFIG_EDS_DTC_*_POOL_BYTES allows is {DTC_DATA_POOL_MAX_BYTES}.")
        if persist[key] and used > DTC_DATA_NVM_POOL_MAX_BYTES:
            _fatal(f"VALIDATION: the {label} pool needs {used} bytes; a persisted pool is "
                   f"one NVM record and holds at most {DTC_DATA_NVM_POOL_MAX_BYTES} "
                   f"({used - DTC_DATA_NVM_POOL_MAX_BYTES} bytes over). Drop records, or "
                   f"set dtc_data_persist.{key}: false to keep this pool in RAM only.")
    across = (
        ("0x03", 2 + 4 * len(snapshots)),
        ("0x16", 3 + sum(4 + e["length"] for e in extdata)),
        ("0x1A", 4 + 4 * len(extdata)),
    )
    for sf, size in across:
        if size > UDS_MAX_PAYLOAD_LEN:
            _fatal(f"VALIDATION: the 0x19 {sf} response across all DTCs could be {size} "
                   f"bytes, over the {UDS_MAX_PAYLOAD_LEN}-byte maximum (no NRC 0x14 for "
                   "0x19, ISO 14229-1:2026 Table 336). Drop records.")

    # One const DID array per snapshot definition a DTC uses, in YAML order.
    snapshot_dids = [
        {"c_array": d["c_array"], "dids": [f"0x{x:04X}U" for x in d["dids"]]}
        for d in snap_defs.values() if d["used"]
    ]
    # [EDS#734] One const DID array per stored-data definition a DTC uses.
    stored_data_dids = [
        {"c_array": d["c_array"], "dids": [f"0x{x:04X}U" for x in d["dids"]]}
        for d in stored_defs.values() if d["used"]
    ]
    return {
        "snapshot_dids":       snapshot_dids,
        "snapshots":           snapshots,
        "extdata":             extdata,
        "snapshot_pool_bytes": snap_off,
        "extdata_pool_bytes":  ext_off,
        "capture_bytes":       capture_max,
        "snapshots_persist":   persist["snapshots"],
        "extdata_persist":     persist["extended_data"],
        "has_app_extdata":     any(e["content"] == "DTC_EXTDATA_APP" for e in extdata),
        # [EDS#734] stored-data records (0x19 0x05), the third pool.
        "stored_data_dids":       stored_data_dids,
        "stored_data":            stored_data,
        "stored_data_pool_bytes": stored_off,
        "stored_data_persist":    persist["stored_data"],
    }


_FINGERPRINT_KEYS = ("write_did", "length", "security_level")


def _programming_fingerprint(cfg: Dict[str, Any]) -> Optional[Dict[str, int]]:
    """programming.fingerprint as {write_did, length, security_level} [EDS#651].

    The DID the tester writes the application software fingerprint to with
    0x2E in the programming session; the stack latches it and commits it when
    0x37 accepts the download, and serves it as 0xF184 (core/uds_core_dids.h).
    None when not declared (F184 is then not served).
    """
    prog = cfg.get("programming")
    if prog is None:
        return None
    if not isinstance(prog, dict) or set(prog) - {"fingerprint"}:
        _fatal("VALIDATION: 'programming' must be {fingerprint: {write_did, length, "
               f"security_level}}}}, got keys: {sorted(prog) if isinstance(prog, dict) else prog!r}")
    fp = prog.get("fingerprint")
    if fp is None:
        return None
    where = "VALIDATION: programming.fingerprint"
    if not isinstance(fp, dict):
        _fatal(f"{where} must be a mapping {{write_did, length, security_level}}.")
    unknown = set(fp) - set(_FINGERPRINT_KEYS)
    if unknown:
        _fatal(f"{where}: unknown key(s) {sorted(unknown)}. Keys: {', '.join(_FINGERPRINT_KEYS)}.")
    did_raw = fp.get("write_did")
    if not isinstance(did_raw, str) or not _DID_PATTERN.match(did_raw):
        _fatal(f"{where}.write_did must be a 4-digit hex string such as \"0xF15A\" "
               f"(no default: the number is the vehicle manufacturer's), got: {did_raw!r}")
    did = int(did_raw, 16)
    if did in _CORE_SERVED_DIDS:
        _fatal(f"{where}.write_did 0x{did:04X} is a DID the stack serves itself "
               f"({_CORE_SERVED_DIDS[did][0]}); the tester reads the fingerprint as 0xF184 "
               "and writes it to another DID.")
    for idx, d in enumerate(cfg.get("dids") or []):
        if isinstance(d, dict) and isinstance(d.get("id"), str) \
                and _DID_PATTERN.match(d["id"]) and int(d["id"], 16) == did:
            _fatal(f"{where}.write_did 0x{did:04X} is also dids[{idx}]: the stack owns the "
                   "fingerprint write DID (0x2E latches it for the download), so a YAML "
                   "entry would never be reached. FIX: remove dids[{idx}].".replace("{idx}", str(idx)))
    length = fp.get("length")
    if not isinstance(length, int) or isinstance(length, bool) or not 1 <= length <= 255:
        _fatal(f"{where}.length must be 1 to 255 bytes (the layout is the vehicle "
               f"manufacturer's; EDS stores the bytes as written), got: {length!r}")
    level = fp.get("security_level", 1)
    if level not in (0, 1) or isinstance(level, bool):
        _fatal(f"{where}.security_level must be 0 or 1, got: {level!r}. WriteDataByIdentifier "
               "(0x2E) is accepted only at SecurityAccess level 1 (core/uds_access_table.c).")
    return {"write_did": did, "length": length, "security_level": level}


def _dtc_aging_check(cfg: Dict[str, Any]) -> Tuple[Optional[Dict[str, Any]], List[str]]:
    """Operation cycles and aging [EDS#827]: (context or None, problems).

    YAML:
      dtc_settings:
        operation_cycle: true    # default false: the build is as before
        aging_threshold: 40      # optional default for every DTC; 0 = never
      dtcs[].aging_threshold: 3  # 0..254; overrides the default

    With operation_cycle the build needs CONFIG_EDS_DTC_OPERATION_CYCLE=y; core
    then derives status bits 1, 4, 5, 6 and the application starts cycles with
    dtc_database_operation_cycle_start(). The context is {"thresholds":
    [{"code": "0x..", "threshold": n}]} for the DTCs that age, in YAML order:
    uds_init.c calls dtc_database_set_aging_threshold() for each, before
    dtc_mirror_load(). None when operation_cycle is not true.

    Refused: an aging_threshold without operation_cycle: true (nothing would
    count the cycles), and more than DTC_AGING_MAX_DTCS DTCs that age (their
    counters are one NVM record). Messages carry no "VALIDATION:" prefix.
    """
    errors: List[str] = []
    settings = cfg.get("dtc_settings")
    if settings is None:
        settings = {}
    if not isinstance(settings, dict):
        return None, ["'dtc_settings' must be a mapping, e.g. "
                      "'dtc_settings: {operation_cycle: true, aging_threshold: 40}'."]
    unknown = set(settings) - {"operation_cycle", "aging_threshold"}
    if unknown:
        errors.append(f"dtc_settings: unknown key(s) {sorted(unknown)}. "
                      "Keys: operation_cycle, aging_threshold.")
    enabled = settings.get("operation_cycle", False)
    if not isinstance(enabled, bool):
        errors.append(f"dtc_settings.operation_cycle must be true or false, "
                      f"got: {enabled!r}")
        enabled = False

    def threshold(raw: Any, where: str) -> int:
        if not isinstance(raw, int) or isinstance(raw, bool) \
                or not 0 <= raw <= DTC_AGING_THRESHOLD_MAX:
            errors.append(f"{where}: 'aging_threshold' must be an integer 1 to "
                          f"{DTC_AGING_THRESHOLD_MAX} (operation cycles), or 0 for "
                          f"never, got: {raw!r}")
            return 0
        return raw

    default = 0
    declared: List[str] = []
    if "aging_threshold" in settings:
        default = threshold(settings["aging_threshold"], "dtc_settings")
        declared.append("dtc_settings")
    thresholds: List[Dict[str, Any]] = []
    for idx, dtc in enumerate(cfg.get("dtcs") or []):
        if not isinstance(dtc, dict):
            continue
        where = f"dtcs[{idx}] ({dtc.get('code')})"
        value = default
        if "aging_threshold" in dtc:
            value = threshold(dtc["aging_threshold"], where)
            declared.append(where)
        if value > 0 and isinstance(dtc.get("code"), str):
            thresholds.append({"code": _normalise_hex(dtc["code"]), "threshold": value})

    if declared and not enabled:
        errors.append(f"{', '.join(declared)} set 'aging_threshold', but "
                      "dtc_settings.operation_cycle is not true: without operation "
                      "cycles nothing counts the cycles, so the DTC would never age. "
                      "FIX: set 'dtc_settings: {operation_cycle: true}' (EDS#827), or "
                      "drop the thresholds.")
    if len(thresholds) > DTC_AGING_MAX_DTCS:
        errors.append(f"{len(thresholds)} DTCs have an aging threshold; at most "
                      f"{DTC_AGING_MAX_DTCS} can (their counters are one NVM record, "
                      "NVM_KEY_DTC_AGING). Set aging_threshold: 0 on the others.")
    if errors or not enabled:
        return None, errors
    return {"thresholds": thresholds}, errors


def _roe_check(cfg: Dict[str, Any]) -> Tuple[Optional[Dict[str, Any]], List[str]]:
    """uds_settings.roe, SID 0x86 ResponseOnEvent [EDS#828]: (context or None, problems).

    YAML (every key optional; the block itself turns the service on):
      uds_settings:
        roe:
          clients: [0, 1]        # request sources that may use 0x86; default all
          scheduler_rate_ms: 10  # ResponseOnEventSchedulerRate
          max_strt_response: 7   # longest STRT response sent; longer -> 7F <sid> 14
          fifo_depth: 8          # MaxNumberOfStoredDTCStatusChangedEvents per client
          event_ttl_ms: 50       # an event no producer takes is dropped (executor)

    The build needs CONFIG_EDS_ROE=y and, for a value that is not the
    default, its CONFIG_ option (codegen prints them). The context is
    {"macros": [{"name", "value", "kconfig", "default", "hex"}], "max_client"}:
    the generated uds_init.c checks each against the build. A client source must be below
    EDS_ROE_MAX_CLIENTS (ROE_MAX_CLIENTS): core has no logic for another, so
    it would answer NRC 0x11. Messages carry no "VALIDATION:" prefix.
    """
    errors: List[str] = []
    settings = cfg.get("uds_settings")
    if settings is None:
        return None, errors
    if not isinstance(settings, dict):
        return None, ["'uds_settings' must be a mapping, e.g. 'uds_settings: {roe: {}}'."]
    unknown = set(settings) - {"roe"}
    if unknown:
        errors.append(f"uds_settings: unknown key(s) {sorted(unknown)}. Keys: roe.")
    if "roe" not in settings:
        return None, errors
    roe = settings["roe"]
    if roe is None:
        roe = {}
    if not isinstance(roe, dict):
        return None, errors + ["uds_settings.roe must be a mapping (it may be empty: "
                               "'roe: {}' turns SID 0x86 on with the defaults)."]
    keys = {"clients"} | {k for k, _, _, _, _ in ROE_SETTINGS}
    unknown = set(roe) - keys
    if unknown:
        errors.append(f"uds_settings.roe: unknown key(s) {sorted(unknown)}. "
                      f"Keys: {', '.join(sorted(keys))}.")

    def is_int(v: Any) -> bool:
        return isinstance(v, int) and not isinstance(v, bool)

    mask = ROE_CLIENT_MASK_DEFAULT
    if "clients" in roe:
        clients = roe["clients"]
        if not isinstance(clients, list) or not clients \
                or not all(is_int(c) for c in clients) or len(set(clients)) != len(clients):
            errors.append("uds_settings.roe.clients must be a non-empty list of distinct "
                          f"request sources (integers), got: {clients!r}")
        else:
            bad = [c for c in clients if not 0 <= c < ROE_MAX_CLIENTS]
            if bad:
                errors.append(f"uds_settings.roe.clients: source(s) {bad} not below "
                              f"EDS_ROE_MAX_CLIENTS ({ROE_MAX_CLIENTS}): core keeps one event "
                              f"logic per source 0..{ROE_MAX_CLIENTS - 1} and answers any other "
                              "NRC 0x11.")
            else:
                mask = 0
                for c in clients:
                    mask |= 1 << c
    macros = [{"name": "EDS_ROE_CLIENT_MASK", "value": mask, "kconfig": "CONFIG_EDS_ROE_CLIENT_MASK",
               "default": ROE_CLIENT_MASK_DEFAULT, "hex": True}]
    for key, macro, default, lo, hi in ROE_SETTINGS:
        value = roe.get(key, default)
        if not is_int(value) or not lo <= value <= hi:
            errors.append(f"uds_settings.roe.{key} must be an integer {lo} to {hi}, got: {value!r}")
            value = default
        macros.append({"name": macro, "value": value, "kconfig": "CONFIG_" + macro,
                       "default": default, "hex": False})
    if errors:
        return None, errors
    sources = roe.get("clients", list(range(ROE_MAX_CLIENTS)))
    return {"macros": macros, "max_client": max(sources)}, errors


def roe_errors(cfg: Dict[str, Any]) -> List[str]:
    """Every problem with uds_settings.roe [EDS#828], for config_parser.py.
    An empty list means valid."""
    return _roe_check(cfg)[1]


def _roe(cfg: Dict[str, Any]) -> Optional[Dict[str, Any]]:
    """_roe_check()'s context; exits on the first problem."""
    context, errors = _roe_check(cfg)
    if errors:
        _fatal("VALIDATION: " + "\n       VALIDATION: ".join(errors))
    return context


def _roe_kconfig_lines(roe: Dict[str, Any]) -> List[str]:
    """The prj.conf lines a build with this uds_settings.roe needs."""
    lines = ["CONFIG_EDS_ROE=y"]
    for m in roe["macros"]:
        if m["value"] != m["default"]:
            value = f"0x{m['value']:02X}" if m["hex"] else str(m["value"])
            lines.append(f"{m['kconfig']}={value}")
    return lines


def _fault_record_check(cfg: Dict[str, Any]) -> Tuple[Optional[Dict[str, Any]],
                                                      List[str], List[str]]:
    """fault_record [EDS-toolchain#335]: (context or None, problems, warnings).

    YAML (core/eds_fault_record.h, CONFIG_EDS_FAULT_RECORD, Zephyr only):
      fault_record:
        dtc: "0xD00100"        # the one fault DTC
        snapshot_record: 0x20  # its snapshot record that holds the DIDs
        dids: {class: "0xFD00", pc: "0xFD01", thread: "0xFD02",
               count: "0xFD03", cause: "0xFD04"}   # class required
        on_fatal: reboot       # reboot (default) | halt

    The block only names things: the DTC is in 'dtcs', the record in
    'dtc_snapshots' (and in the DTC's 'snapshots'), each DID in 'dids' with
    'source: fault_record'. So everything the ECU can report is in the lists
    that the description, the simulator and the tests are built from, and each
    DID has its own session and security level.

    Checked here: the DIDs are read-only, distinct and of core's length; the
    snapshot is 'latest' and has the fault DIDs, class included, before any
    other. (After an interrupted commit they refuse the read, which ends the
    capture before it calls an application DID.) A DID with this source that
    the block does not name is refused, so removing the block cannot leave a
    DID that answers a fault nobody recorded.
    """
    errors: List[str] = []
    warnings: List[str] = []
    dids = [d for d in (cfg.get("dids") or []) if isinstance(d, dict)]

    def hex_int(value: Any, pattern: "re.Pattern[str]") -> Optional[int]:
        return int(value, 16) if isinstance(value, str) and pattern.match(value) else None

    by_id = {hex_int(d.get("id"), _DID_PATTERN): d for d in dids}
    sourced = {i for i, d in by_id.items() if i is not None and d.get("source") == "fault_record"}

    if "fault_record" not in cfg:
        if sourced:
            errors.append(f"DID(s) {', '.join(f'0x{i:04X}' for i in sorted(sourced))} have "
                          "'source: fault_record', but there is no 'fault_record' block.")
        return None, errors, warnings

    block = cfg["fault_record"]
    if not isinstance(block, dict):
        return None, ["'fault_record' must be a mapping with the keys dtc, snapshot_record, "
                      "dids and, optionally, on_fatal."], warnings
    unknown = set(block) - {"dtc", "snapshot_record", "dids", "on_fatal"}
    if unknown:
        errors.append(f"fault_record: unknown key(s) {sorted(map(str, unknown))}. "
                      "Keys: dtc, snapshot_record, dids, on_fatal.")

    on_fatal = block.get("on_fatal", "reboot")
    if on_fatal not in FAULT_RECORD_ON_FATAL:
        errors.append(f"fault_record.on_fatal must be 'reboot' or 'halt', got: {on_fatal!r}")

    # ── the DIDs ────────────────────────────────────────────────────────────
    named: Dict[str, int] = {}
    raw_dids = block.get("dids")
    if not isinstance(raw_dids, dict) or "class" not in raw_dids:
        errors.append("fault_record.dids must be a mapping with at least 'class', e.g. "
                      "{class: \"0xFD00\", pc: \"0xFD01\", thread: \"0xFD02\", "
                      "count: \"0xFD03\", cause: \"0xFD04\"}.")
        raw_dids = {}
    for key, raw in raw_dids.items():
        where = f"fault_record.dids.{key}"
        if key not in FAULT_RECORD_DIDS:
            errors.append(f"{where}: unknown key. Keys: {', '.join(FAULT_RECORD_DIDS)}.")
            continue
        did_id = hex_int(raw, _DID_PATTERN)
        if did_id is None:
            errors.append(f"{where} must be a 4-digit hex string such as \"0xFD00\", got: {raw!r}")
            continue
        label = f"0x{did_id:04X}"
        if did_id in named.values():
            errors.append(f"{where}: DID {label} is already used by another key of "
                          "fault_record.dids.")
            continue
        named[key] = did_id
        entry = by_id.get(did_id)
        length = FAULT_RECORD_DIDS[key]
        if entry is None:
            errors.append(f"{where}: DID {label} is not declared in 'dids'. Add it with "
                          f"access: [read], data_length: {length}, source: fault_record.")
            continue
        if entry.get("source") != "fault_record":
            errors.append(f"{where}: DID {label} needs 'source: fault_record' in 'dids'.")
        if entry.get("access") != ["read"]:
            errors.append(f"{where}: DID {label} must be read-only (access: [read]), "
                          f"got: {entry.get('access')!r}")
        if entry.get("data_length") != length:
            errors.append(f"{where}: DID {label} needs data_length: {length} "
                          f"(core/eds_fault_record.h), got: {entry.get('data_length')!r}")
    stray = sourced - set(named.values())
    if stray:
        errors.append(f"DID(s) {', '.join(f'0x{i:04X}' for i in sorted(stray))} have "
                      "'source: fault_record', but fault_record.dids does not name them.")

    # ── the DTC and its snapshot record ─────────────────────────────────────
    dtc_code = hex_int(block.get("dtc"), _DTC_PATTERN)
    dtc = None
    if dtc_code is None:
        errors.append("fault_record.dtc must be a 6-digit hex string such as \"0xD00100\", "
                      f"got: {block.get('dtc')!r}")
    else:
        dtc = next((d for d in (cfg.get("dtcs") or []) if isinstance(d, dict)
                    and hex_int(d.get("code"), _DTC_PATTERN) == dtc_code), None)
        if dtc is None:
            errors.append(f"fault_record.dtc: DTC 0x{dtc_code:06X} is not declared in 'dtcs'.")

    raw_rec = block.get("snapshot_record")
    record = raw_rec if isinstance(raw_rec, int) and not isinstance(raw_rec, bool) \
        else hex_int(raw_rec, _DTC_RECORD_PATTERN)
    if record is None or not 0x01 <= record <= 0xFE:
        errors.append("fault_record.snapshot_record must be the record number (0x01-0xFE) of a "
                      f"'dtc_snapshots' entry, got: {raw_rec!r}")
    elif dtc is not None:
        refs = dtc.get("snapshots") or []
        snap = next((s for s in (cfg.get("dtc_snapshots") or []) if isinstance(s, dict)
                     and s.get("name") in refs
                     and hex_int(s.get("record_number"), _DTC_RECORD_PATTERN) == record), None)
        if snap is None:
            errors.append(f"fault_record.snapshot_record: DTC 0x{dtc_code:06X} has no snapshot "
                          f"with record number 0x{record:02X}. Declare it in 'dtc_snapshots' "
                          "and name it in the DTC's 'snapshots'.")
        else:
            where = f"dtc_snapshots '{snap['name']}'"
            if snap.get("update") != "latest":
                errors.append(f"{where} is the fault record's snapshot and needs "
                              "'update: latest': the DIDs answer the last fault.")
            ids = [hex_int(d, _DID_PATTERN) for d in (snap.get("dids") or [])]
            ours = [i in named.values() for i in ids]
            if "class" in named and named["class"] not in ids:
                errors.append(f"{where} must hold the class DID 0x{named['class']:04X} "
                              "(fault_record.dids.class).")
            if ours != sorted(ours, reverse=True):
                errors.append(f"{where}: list the fault_record DIDs before any other DID. "
                              "After an interrupted commit they refuse the read, so that no "
                              "application DID is called again.")
            for key, did_id in named.items():
                if key != "class" and did_id not in ids:
                    warnings.append(f"fault_record.dids.{key}: DID 0x{did_id:04X} is not in "
                                    f"{where}, so 0x22 answers it only until the next reboot.")
    if errors:
        return None, errors, warnings
    return {"dtc_code": dtc_code, "snapshot_record": record, "dids": named,
            "on_fatal": on_fatal}, errors, warnings


def fault_record_errors(cfg: Dict[str, Any]) -> List[str]:
    """Every problem with fault_record [EDS-toolchain#335], for
    config_parser.py. An empty list means valid."""
    return _fault_record_check(cfg)[1]


def _fault_record(cfg: Dict[str, Any], warn: bool = False) -> Optional[Dict[str, Any]]:
    """_fault_record_check()'s context; exits on a problem."""
    context, errors, warnings = _fault_record_check(cfg)
    if errors:
        _fatal("VALIDATION: " + "\n       VALIDATION: ".join(errors))
    for text in warnings if warn else []:
        _warn(text)
    return context


def dtc_aging_errors(cfg: Dict[str, Any]) -> List[str]:
    """Every problem with dtc_settings / aging_threshold [EDS#827], for
    config_parser.py. An empty list means valid."""
    return _dtc_aging_check(cfg)[1]


def _dtc_aging(cfg: Dict[str, Any]) -> Optional[Dict[str, Any]]:
    """_dtc_aging_check()'s context; exits on the first problem."""
    context, errors = _dtc_aging_check(cfg)
    if errors:
        _fatal("VALIDATION: " + "\n       VALIDATION: ".join(errors))
    return context


def _wwh_obd_functional_group(cfg: Dict[str, Any]) -> Optional[int]:
    """wwh_obd.functional_group as an int, or None when not declared [EDS#602].

    The ECU's one FunctionalGroupIdentifier, 0x00..0xFE (ISO 14229-1:2026
    Table 315). uds_init.c passes it to dtc_database_set_functional_group();
    0x19 sub-function 0x55 answers for it and refuses any other group.
    """
    block = cfg.get("wwh_obd")
    if block is None:
        return None
    if not isinstance(block, dict) or set(block) != {"functional_group"}:
        _fatal("VALIDATION: 'wwh_obd' must be {functional_group: \"0x00\".. \"0xFE\"}.")
    raw = block["functional_group"]
    if not isinstance(raw, str) or not re.fullmatch(r"0x[0-9A-Fa-f]{2}", raw) \
            or int(raw, 16) == 0xFF:
        _fatal(f"VALIDATION: wwh_obd.functional_group must be a hex byte "
               f"\"0x00\" to \"0xFE\" (0xFF is outside ISO 14229-1 Table 315), got {raw!r}.")
    return int(raw, 16)


def _doip_discovery(cfg: Dict[str, Any]) -> Optional[Dict[str, Any]]:
    """Validate ecu.doip.discovery and return its template context [EDS#392].

    None for a CAN-only ECU. Defaults: enabled, announce, VIN from 0xF190
    when that DID exists, is readable and is 17 bytes (otherwise no VIN),
    EID from the interface MAC, GID = EID, further action 0x00. An explicit
    vin_did must name such a DID; null means no VIN.
    """
    ecu = cfg.get("ecu", {}) or {}
    if str(ecu.get("transport", "can")).lower() not in ("doip", "both"):
        return None
    disc = (ecu.get("doip", {}) or {}).get("discovery", {})
    if disc is None:
        disc = {}
    if not isinstance(disc, dict):
        _fatal("VALIDATION: 'ecu.doip.discovery' must be a mapping, e.g. "
               "'discovery: {enabled: false}'.")
    for key in disc:
        if key not in _DISCOVERY_KEYS:
            _fatal(f"VALIDATION: unknown 'ecu.doip.discovery.{key}'. Known keys: "
                   f"{', '.join(_DISCOVERY_KEYS)}.")
    for key in ("enabled", "announce"):
        if not isinstance(disc.get(key, True), bool):
            _fatal(f"VALIDATION: 'ecu.doip.discovery.{key}' must be true or false, "
                   f"got: {disc[key]!r}")

    dids = {str(d.get("id", "")).upper().replace("0X", "0x"): d for d in (cfg.get("dids") or [])}

    def vin_capable(d: Dict[str, Any]) -> bool:
        return "read" in d.get("access", []) and int(d.get("data_length", 0)) == 17

    vin_did = None
    if "vin_did" in disc:
        if disc["vin_did"] is not None:
            want = str(disc["vin_did"]).upper().replace("0X", "0x")
            d = dids.get(want)
            if d is None or not vin_capable(d):
                _fatal(f"VALIDATION: 'ecu.doip.discovery.vin_did' {disc['vin_did']} must "
                       "name a readable DID with data_length 17 in 'dids'. "
                       "FIX: point it at your VIN DID, or set it to null for no VIN.")
            vin_did = d
    elif "0xF190" in dids and vin_capable(dids["0xF190"]):
        vin_did = dids["0xF190"]

    fa = disc.get("further_action", 0)
    try:
        fa_int = int(str(fa), 0) if isinstance(fa, str) else int(fa)
    except ValueError:
        fa_int = -1
    if not 0 <= fa_int <= 0xFF:
        _fatal(f"VALIDATION: 'ecu.doip.discovery.further_action' must be a byte "
               f"(0x00 = no further action), got: {fa!r}")

    return {
        "enabled":        disc.get("enabled", True),
        "announce":       disc.get("announce", True),
        "vin_c_name":     _c_identifier(vin_did["name"]) if vin_did else None,
        "vin_did_id":     (str(vin_did["id"]).upper().replace("0X", "0x") if vin_did else None),
        "eid":            _discovery_id6(disc.get("eid"), "eid"),
        "gid":            _discovery_id6(disc.get("gid"), "gid"),
        "further_action": fa_int,
    }


#: Most entries ecu.doip.tester_addresses takes; the stack's table is this big
#: (DOIP_TESTER_RANGES_MAX in transport/doip/doip_server.h).
_TESTER_RANGES_MAX = 16


def _doip_tester_ranges(cfg: Dict[str, Any]) -> Optional[List[Dict[str, int]]]:
    """Validate ecu.doip.tester_addresses and return its template context [EDS#773].

    None when no list is configured (every source address may activate
    routing, the default) and for a CAN-only ECU. Otherwise the inclusive
    ranges in the order written: each entry is an address ("0x0E00" or an
    integer) or a range "0x0E80-0x0EFF". A routing activation request from an
    address outside the list gets response code 0x00 and the socket is closed
    (ISO 13400-2:2025 Figure 23, Table 56, DoIP-059).
    """
    ecu = cfg.get("ecu", {}) or {}
    if str(ecu.get("transport", "can")).lower() not in ("doip", "both"):
        return None
    doip = ecu.get("doip", {}) or {}
    if "tester_addresses" not in doip or doip["tester_addresses"] is None:
        return None
    raw = doip["tester_addresses"]
    fix = ("FIX: list the tester source addresses, e.g. "
           "'tester_addresses: [\"0x0E00\", \"0x0E80-0x0EFF\"]', or remove the key to "
           "accept every address.")
    if not isinstance(raw, list):
        _fatal(f"VALIDATION: 'ecu.doip.tester_addresses' must be a list, got: {raw!r}. {fix}")
    if not raw:
        _fatal("VALIDATION: 'ecu.doip.tester_addresses' is empty, which would refuse every "
               f"tester. {fix}")
    if len(raw) > _TESTER_RANGES_MAX:
        _fatal(f"VALIDATION: 'ecu.doip.tester_addresses' has {len(raw)} entries, at most "
               f"{_TESTER_RANGES_MAX} are supported (DOIP_TESTER_RANGES_MAX). Merge them into ranges.")

    def one(text: str) -> int:
        try:
            value = int(text.strip(), 0)
        except ValueError:
            _fatal(f"VALIDATION: 'ecu.doip.tester_addresses' entry {raw_item!r} is not an "
                   f"address or a range. {fix}")
        if not 0 <= value <= 0xFFFF:
            _fatal(f"VALIDATION: 'ecu.doip.tester_addresses' entry {raw_item!r} is outside "
                   "the 16-bit DoIP address range.")
        return value

    ranges: List[Dict[str, int]] = []
    for raw_item in raw:
        text = str(raw_item)
        parts = text.split("-")
        if len(parts) > 2:
            _fatal(f"VALIDATION: 'ecu.doip.tester_addresses' entry {raw_item!r} is not an "
                   f"address or a range. {fix}")
        first = one(parts[0])
        last = one(parts[1]) if len(parts) == 2 else first
        if first > last:
            _fatal(f"VALIDATION: 'ecu.doip.tester_addresses' entry {raw_item!r}: the first "
                   "address is above the last one.")
        ranges.append({"first": first, "last": last})
    return ranges


_AUTH_KEYS = ("enabled", "root_pem", "role_oid", "roles")
_EC_PUBKEY_OID = bytes.fromhex("2a8648ce3d0201")
_P256_OID = bytes.fromhex("2a8648ce3d030107")


def _der_take(buf: bytes, pos: int, tag: int) -> Tuple[int, int]:
    """One DER TLV with the expected tag -> (content start, end)."""
    if pos + 2 > len(buf) or buf[pos] != tag:
        raise ValueError(f"expected DER tag 0x{tag:02x} at offset {pos}")
    l0, hdr = buf[pos + 1], 2
    if l0 & 0x80:
        n = l0 & 0x7F
        if n == 0 or n > 3 or pos + 2 + n > len(buf):
            raise ValueError("bad DER length")
        length, hdr = int.from_bytes(buf[pos + 2:pos + 2 + n], "big"), 2 + n
    else:
        length = l0
    if pos + hdr + length > len(buf):
        raise ValueError("DER element runs past the end")
    return pos + hdr, pos + hdr + length


def _auth_root_from_pem(text: str) -> Tuple[bytes, Optional[bytes]]:
    """(65-byte P-256 point, subject Name TLV or None) from a PUBLIC KEY or
    CERTIFICATE PEM. Same rules as scripts/gen_auth_root_key.py (A2's build
    step); kept here because codegen.py ships on its own in the toolchain
    ZIP. tests/test_codegen_authentication.py checks that both agree."""
    import base64
    m = re.search(r"-----BEGIN (PUBLIC KEY|CERTIFICATE)-----(.*?)-----END \1-----", text, re.S)
    if not m:
        raise ValueError("no PUBLIC KEY or CERTIFICATE block in the PEM")
    der = base64.b64decode("".join(m.group(2).split()))
    subject = None
    if m.group(1) == "PUBLIC KEY":
        p = 0
    else:
        c0, _ = _der_take(der, 0, 0x30)
        p, _ = _der_take(der, c0, 0x30)
        if der[p] == 0xA0:
            p = _der_take(der, p, 0xA0)[1]
        for i, tag in enumerate((0x02, 0x30, 0x30, 0x30, 0x30)):  # serial, alg, issuer, validity, subject
            nxt = _der_take(der, p, tag)[1]
            if i == 4:
                subject = der[p:nxt]
            p = nxt
    s0, _ = _der_take(der, p, 0x30)
    a0, a1 = _der_take(der, s0, 0x30)
    o0, o1 = _der_take(der, a0, 0x06)
    if der[o0:o1] != _EC_PUBKEY_OID:
        raise ValueError("not an EC public key (id-ecPublicKey)")
    c0, c1 = _der_take(der, o1, 0x06)
    if der[c0:c1] != _P256_OID:
        raise ValueError("not a P-256 (prime256v1) key")
    b0, b1 = _der_take(der, a1, 0x03)
    bits = der[b0:b1]
    if len(bits) != 66 or bits[0] != 0 or bits[1] != 0x04:
        raise ValueError("not an uncompressed 65-byte point")
    return bits[1:], subject


def _oid_content(dotted: str) -> bytes:
    """DER content bytes of an OBJECT IDENTIFIER in dotted form."""
    if not re.fullmatch(r"[0-9]+(\.[0-9]+)+", dotted):
        raise ValueError("not a dotted OID")
    arcs = [int(a) for a in dotted.split(".")]
    if arcs[0] > 2 or (arcs[0] < 2 and arcs[1] > 39):
        raise ValueError("first two arcs out of range")
    out = bytearray()
    for v in [arcs[0] * 40 + arcs[1]] + arcs[2:]:
        chunk = [v & 0x7F]
        v >>= 7
        while v:
            chunk.append(0x80 | (v & 0x7F))
            v >>= 7
        out += bytes(reversed(chunk))
    return bytes(out)


def _authentication(cfg: Dict[str, Any]) -> Optional[Dict[str, Any]]:
    """Validate `authentication:` and return its template context [EDS#52 A4].

    None when the block is absent or `enabled: false`: the generated code is
    then byte-identical to before. When enabled, uds_init.c calls
    eds_auth_configure() inside `#if EDS_AUTH_ENABLED`, so the same generated
    files build with and without CONFIG_EDS_AUTH.
    """
    auth = cfg.get("authentication")
    if auth is None:
        return None
    if not isinstance(auth, dict):
        _fatal("VALIDATION: 'authentication' must be a mapping (see docs/INTEGRATION_GUIDE.md, SID 0x29).")
    for key in auth:
        if key not in _AUTH_KEYS:
            _fatal(f"VALIDATION: unknown 'authentication.{key}'. Known keys: {', '.join(_AUTH_KEYS)}.")
    enabled = auth.get("enabled", True)
    if not isinstance(enabled, bool):
        _fatal(f"VALIDATION: 'authentication.enabled' must be true or false, got: {enabled!r}")
    if not enabled:
        return None

    pem = auth.get("root_pem")
    if not isinstance(pem, str) or not pem:
        _fatal("VALIDATION: 'authentication.root_pem' is required: the path (relative to this "
               "file) of the root's PUBLIC KEY or CERTIFICATE PEM, P-256.")
    pem_path = Path(cfg.get("_config_dir", ".")) / pem
    try:
        point, subject = _auth_root_from_pem(pem_path.read_text(encoding="ascii"))
    except (OSError, ValueError, IndexError) as exc:
        _fatal(f"VALIDATION: 'authentication.root_pem' {pem}: {exc}")

    oid = auth.get("role_oid")
    try:
        oid_bytes = _oid_content(str(oid)) if isinstance(oid, str) else b""
    except ValueError as exc:
        _fatal(f"VALIDATION: 'authentication.role_oid' {oid!r}: {exc}")
    if not 1 <= len(oid_bytes) <= 32:
        _fatal("VALIDATION: 'authentication.role_oid' must be a dotted OID of 1..32 encoded "
               "bytes, as a string, e.g. \"2.25.312377264427627816602938339680700398068\".")

    roles = auth.get("roles")
    if not isinstance(roles, dict) or not roles:
        _fatal("VALIDATION: 'authentication.roles' must map each certificate role to the 0x27 "
               "level it is equivalent to, e.g. 'roles: {calibration: 1}'.")
    out_roles = []
    for name, level in roles.items():
        if not isinstance(name, str) or not re.fullmatch(r"[\x20-\x7E]{1,32}", name) or \
                '"' in name or "\\" in name:
            _fatal(f"VALIDATION: 'authentication.roles' name {name!r} must be 1..32 printable "
                   "ASCII characters without quotes or backslashes.")
        if isinstance(level, bool) or not isinstance(level, int) or not 1 <= level <= 0x7D \
                or level % 2 == 0:
            _fatal(f"VALIDATION: 'authentication.roles.{name}' must be an odd 0x27 level "
                   f"(the requestSeed value, 1..0x7D), got: {level!r}")
        out_roles.append({"name": name, "level": level})

    return {
        "root_pem":     pem,
        "root_pubkey":  list(point),
        "root_subject": list(subject) if subject is not None else None,
        "role_oid":     str(oid),
        "role_oid_bytes": list(oid_bytes),
        "roles":        out_roles,
    }


def build_uds_init_context(cfg: Dict[str, Any]) -> Dict[str, Any]:
    """Build the template context for uds_init.h and uds_init.c."""
    timing = cfg["timing"]
    meta   = cfg["metadata"]
    can    = _build_can_context(cfg)

    # SafeBoot — optional MCUboot DFU integration
    safeboot_block   = cfg.get("safeboot", {}) or {}
    safeboot_enabled = bool(safeboot_block.get("enabled", False))
    safeboot_platform = safeboot_block.get("platform", "zephyr")
    safeboot_max_block = int(safeboot_block.get("max_block_length", 256))

    return {
        "ecu_name":              _c_safe_text(meta["ecu_name"]),
        "version":               _c_safe_text(meta["version"]),
        "generated":             _now_utc(),
        "p2_server_max_ms":      timing["p2_server_max_ms"],
        "p2_star_server_max_ms": timing["p2_star_server_max_ms"],
        "s3_server_timeout_ms":  timing["s3_server_timeout_ms"],
        "can_rx_id":             can["rx_can_id"],
        "can_tx_id":             can["tx_can_id"],
        "can_fd":                can["fd"],
        "can_fd_tx_dl":          can["fd_tx_dl"],
        "can_fd_brs":            can["fd_brs"],
        "dids":                  _build_did_list(cfg),
        "dtcs":                  _build_dtc_list(cfg),
        "routines":              _build_routine_list(cfg),
        "safeboot_enabled":      safeboot_enabled,
        "safeboot_platform":     safeboot_platform,
        "safeboot_max_block":    safeboot_max_block,
        # [EDS#494] uds_init.c enables 0x04 only when the YAML asks for it.
        "safety_system_session": _safety_session_enabled(cfg),
        # [EDS#392] None for CAN-only; otherwise the vehicle discovery config.
        "doip_discovery":        _doip_discovery(cfg),
        # [EDS#773] None unless the YAML lists ecu.doip.tester_addresses.
        "doip_tester_ranges":    _doip_tester_ranges(cfg),
        # [EDS#602] None unless the YAML declares wwh_obd.functional_group.
        "wwh_obd_functional_group": _wwh_obd_functional_group(cfg),
        # [EDS#388] None unless a DTC references a snapshot or extended-data record.
        "dtc_data":              _dtc_data_layout(cfg),
        # [EDS#827] None unless dtc_settings.operation_cycle is true.
        "dtc_aging":             _dtc_aging(cfg),
        # [EDS#651] None unless the YAML declares programming.fingerprint.
        "fingerprint":           _programming_fingerprint(cfg),
        # [EDS#52 A4] None unless the YAML enables 'authentication:' (SID 0x29).
        "authentication":        _authentication(cfg),
        # [EDS#828] None unless the YAML sets uds_settings.roe (SID 0x86).
        "roe":                   _roe(cfg),
        # [EDS-toolchain#335] None unless the YAML has a fault_record: block.
        "fault_record":          _fault_record(cfg),
    }


# =============================================================================
# Phase 3 — EDS safety rule validation, ASIL-B-oriented (Step 2B)
# =============================================================================

def validate_safety_config(cfg: Dict[str, Any], asil_level: str = "B") -> None:
    """
    Perform ASIL-B-oriented safety validation on the loaded configuration.

    This function runs in addition to validate_config() when --safety-wrappers
    or --asil-level is specified.  It enforces stricter constraints suited
    to safety-relevant ECU software:

      1. Every DID must have data_length <= ASIL_B_MAX_DID_DATA_LEN.
         (Prevents unbounded static buffer requirements.)
      2. DID count must not exceed ASIL_B_MAX_DID_COUNT.
         (Compile-time array sizing constraint.)
      3. Every write-capable DID is encouraged to have write_security_level > 0.
         (Advisory: ASIL_B_REQUIRE_WRITE_SECURITY controls whether this is fatal.)
      4. Timing constraints must meet minimum EDS safety rule response headroom:
         p2_server_max_ms >= 10 ms (below 10 ms is unrealistic).
      5. CAN addressing (rx_can_id + tx_can_id) must be declared explicitly
         in ASIL builds — no silent fallback to 0x7DF / 0x7E8.
         (ASIL_B_REQUIRE_EXPLICIT_CAN_IDS controls whether this is fatal.)

    Args:
        cfg:        Validated configuration dictionary (validate_config passed).
        asil_level: ASIL target level string ("QM", "A", "B", "C", "D").

    Raises:
        SystemExit(1): on any EDS safety rule violation.
    """
    if asil_level == "QM":
        # No additional constraints for QM builds.
        return

    _warn(f"EDS safety rules active (ASIL-{asil_level}-oriented checks).")

    dids   = cfg.get("dids", [])
    timing = cfg["timing"]

    # ── 1. DID count upper bound ─────────────────────────────────────────────
    if len(dids) > ASIL_B_MAX_DID_COUNT:
        _fatal(
            f"SAFETY: {len(dids)} DIDs exceed the EDS safety rule maximum of "
            f"{ASIL_B_MAX_DID_COUNT}.  Increase ASIL_B_MAX_DID_COUNT or "
            "split into multiple diagnostic configurations."
        )

    # ── 2. Per-DID data_length bound ─────────────────────────────────────────
    for idx, did in enumerate(dids):
        data_len = did.get("data_length", 1)
        if data_len > ASIL_B_MAX_DID_DATA_LEN:
            _fatal(
                f"SAFETY: dids[{idx}] (id={did.get('id', '?')!r}) "
                f"data_length={data_len} exceeds the EDS safety rule maximum of "
                f"{ASIL_B_MAX_DID_DATA_LEN} bytes.  "
                "Large DID data should be split into multiple DIDs or "
                "handled via upload/download services."
            )

        # ── 3. Write security advisory ────────────────────────────────────────
        access = did.get("access", [])
        write_sec = did.get("write_security_level", 0)
        if "write" in access and write_sec == 0:
            if ASIL_B_REQUIRE_WRITE_SECURITY:
                _fatal(
                    f"SAFETY [HIGH-1]: dids[{idx}] (id={did.get('id', '?')!r}) "
                    f"'{did.get('name', '')}' has write access but "
                    "write_security_level=0.  "
                    "The EDS safety rules (ASIL-B-oriented) require that every write-capable "
                    "DID is protected by a SecurityAccess challenge. "
                    "FIX: set write_security_level >= 1 in diagnostics_config.yaml "
                    "for this DID.  "
                    "OVERRIDE (requires formal deviation record per ISO 26262-8 §7): "
                    "set ASIL_B_REQUIRE_WRITE_SECURITY = False in tools/codegen.py "
                    "with a documented justification referencing the DID ID and "
                    "the risk assessment that permits unauthenticated write access."
                )
            else:
                _warn(
                    f"SAFETY ADVISORY: dids[{idx}] (id={did.get('id', '?')!r}) "
                    "has write access but write_security_level=0. "
                    "Consider setting write_security_level >= 1 (EDS safety rule)."
                )

    # ── 4. Timing headroom ───────────────────────────────────────────────────
    p2 = timing["p2_server_max_ms"]
    if p2 < 10:
        _fatal(
            f"SAFETY: timing.p2_server_max_ms={p2} ms is below the EDS safety "
            "rule minimum of 10 ms.  Values below 10 ms are impractical for "
            "interrupt-driven CAN controllers and create protocol violations."
        )

    # ── 5. CAN section must be explicit in ASIL builds ───────────────────────
    # Both IDs must be declared, not merely the section: a config carrying only
    # rx_can_id still silently inherits tx=0x7E8, which is the half that makes
    # two defaulted ECUs collide on one response ID.
    can_cfg = cfg.get("can") or {}
    missing_ids = [k for k in ("rx_can_id", "tx_can_id") if not can_cfg.get(k)]
    if missing_ids:
        if not can_cfg:
            what = "No 'can' section found in config"
        else:
            what = f"'can' section does not declare {' and '.join(missing_ids)}"

        if ASIL_B_REQUIRE_EXPLICIT_CAN_IDS:
            _fatal(
                f"SAFETY [#226]: {what}.  "
                "ASIL builds must declare CAN diagnostic addressing explicitly "
                "rather than inheriting the defaults (rx=0x7DF, tx=0x7E8).  "
                "0x7DF is the ISO 15765-4 functional (broadcast) request ID, so "
                "a defaulted ECU answers requests addressed to every ECU on the "
                "bus, and any second defaulted ECU responds on the same 0x7E8.  "
                "FIX: set can.rx_can_id and can.tx_can_id in "
                "diagnostics_config.yaml for this ECU.  "
                "OVERRIDE (requires formal deviation record per ISO 26262-8 §7): "
                "set ASIL_B_REQUIRE_EXPLICIT_CAN_IDS = False in tools/codegen.py "
                "with a documented justification for relying on the defaults."
            )
        else:
            _warn(
                f"SAFETY ADVISORY: {what}. "
                "ASIL builds should explicitly declare rx_can_id and tx_can_id "
                "rather than relying on defaults (0x7DF / 0x7E8)."
            )


# =============================================================================
# Phase 3 — Safety context builders
# =============================================================================

def build_safety_config_context(
    cfg:        Dict[str, Any],
    asil_level: str = "B",
) -> Dict[str, Any]:
    """
    Build the template context for the generated safety_config.h header.

    safety_config.h emits compile-time macros that control which safety
    check categories are active at build time:
      - GEN_ASIL_LEVEL               Numeric ASIL level (QM=0, A=1, B=2, C=3, D=4)
      - GEN_SAFETY_ENABLE_*          Feature-gate macros matching uds_safety.h
      - GEN_SAFETY_MAX_DID_DATA_LEN  DID buffer bound from YAML validation
      - GEN_SAFETY_DTC_SUPPORT_MASK  DTC status availability mask

    The context also carries ``stack_version`` (the codegen tool's own
    ``__version__``, distinct from ``version``, which is the ECU config's
    own ``metadata.version``) so templates such as safety_config.h.j2 can
    derive e.g. UDS_STACK_VERSION from a single source of truth instead of
    a hand-maintained literal (see issue #163).

    Args:
        cfg:        Validated configuration dictionary.
        asil_level: ASIL target level string.

    Returns:
        Dictionary suitable for rendering the safety_config.h.j2 template.
    """
    asil_map: Dict[str, int] = {"QM": 0, "A": 1, "B": 2, "C": 3, "D": 4}
    asil_numeric = asil_map.get(asil_level.upper(), 2)

    # All safety checks active at ASIL-A and above; QM has no mandatory checks.
    checks_active = (asil_numeric >= 1)

    meta   = cfg["metadata"]
    timing = cfg["timing"]
    dids   = cfg.get("dids", [])

    # Compute the maximum data_length across all DIDs for buffer sizing.
    max_did_data_len = max(
        (d.get("data_length", 1) for d in dids),
        default=1,
    )

    return {
        "ecu_name":                   _c_safe_text(meta["ecu_name"]),
        "version":                    _c_safe_text(meta["version"]),
        "stack_version":              __version__,
        "generated":                  _now_utc(),
        "asil_level":                 asil_level.upper(),
        "asil_level_numeric":         asil_numeric,
        "enable_session_checks":      (1 if checks_active else 0),
        "enable_security_checks":     (1 if checks_active else 0),
        "enable_bounds_checks":       (1 if checks_active else 0),
        "enable_null_checks":         (1 if checks_active else 0),
        "max_did_data_len":           max_did_data_len,
        "dtc_support_mask":           0xFF,
        "p2_server_max_ms":           timing["p2_server_max_ms"],
        "did_count":                  len(dids),
    }


def build_did_safety_wrappers_context(
    cfg:        Dict[str, Any],
    asil_level: str = "B",
) -> Dict[str, Any]:
    """
    Build the template context for did_safety_wrappers.h and .c.

    Generates a per-DID safe accessor wrapper function for each DID declared
    in the config.  Each wrapper:
      1. Calls uds_safety_check_null_ptr() on all pointer arguments.
      2. Calls uds_safety_find_did() to verify the DID is registered.
      3. Calls uds_safety_validate_did_access() with session + security contexts.
      4. Calls uds_safety_check_did_data_length() against buf_len (read), or
         uds_safety_check_write_data_length() and
         uds_safety_check_write_range() (write; EDS-toolchain#257).
      5. Invokes the underlying DID read/write callback.

    This allows service handlers (service_0x22.c, service_0x2E.c) to call a
    single safe accessor rather than assembling the check sequence inline.

    Args:
        cfg:        Validated configuration dictionary.
        asil_level: ASIL target level string.

    Returns:
        Dictionary suitable for rendering did_safety_wrappers.h/.c templates.
    """
    meta = cfg["metadata"]
    dids = _build_did_list(cfg)

    return {
        "ecu_name":    _c_safe_text(meta["ecu_name"]),
        "version":     _c_safe_text(meta["version"]),
        "generated":   _now_utc(),
        "asil_level":  asil_level.upper(),
        "dids":        dids,
    }


# =============================================================================
# STEP 4 — Render templates and write outputs
# =============================================================================

# (template_name, context_builder, output_filename)
RENDER_PLAN: List[Tuple[str, Any, str]] = [
    ("generated_config.h.j2", build_generated_config_context, "generated_config.h"),
    ("did_handlers.h.j2",     build_did_handlers_context,     "did_handlers.h"),
    ("did_handlers.c.j2",     build_did_handlers_context,     "did_handlers.c"),
    ("uds_init.h.j2",         build_uds_init_context,         "uds_init.h"),
    ("uds_init.c.j2",         build_uds_init_context,         "uds_init.c"),
    # Professional-tier only (harness/ consumer) — render_and_write() already
    # skips a missing template with a warning rather than failing, so this is
    # a no-op on a public checkout without tools/templates/dtc_config.h.j2.
    ("dtc_config.h.j2",       build_dtc_config_context,       "dtc_config.h"),
]


def render_and_write(
    cfg:          Dict[str, Any],
    template_dir: Path,
    output_dir:   Path,
) -> List[str]:
    """
    Render all templates from RENDER_PLAN and write to output_dir.

    Args:
        cfg:          Validated configuration dictionary.
        template_dir: Directory containing Jinja2 .j2 template files.
        output_dir:   Directory to write generated output files into.

    Returns:
        List of paths (as strings) for all successfully written files.

    Raises:
        SystemExit(3): on any Jinja2 rendering error (StrictUndefined enforces
                       that every template variable must be present in the context).
        SystemExit(2): if the template directory does not exist.
    """
    if not template_dir.is_dir():
        _fatal_no_templates(template_dir)

    output_dir.mkdir(parents=True, exist_ok=True)

    env = Environment(
        loader=FileSystemLoader(str(template_dir)),
        undefined=StrictUndefined,
        autoescape=False,
        trim_blocks=True,
        lstrip_blocks=True,
        keep_trailing_newline=True,
    )

    written: List[str] = []
    skipped: List[str] = []

    for template_name, context_fn, output_name in RENDER_PLAN:
        template_path = template_dir / template_name

        if not template_path.exists():
            _warn(f"Template not found, skipping: {template_name}")
            skipped.append(template_name)
            continue

        try:
            template = env.get_template(template_name)
            context  = context_fn(cfg)
            rendered = template.render(**context)
        except TemplateError as exc:
            _fatal(
                f"Jinja2 render error in template '{template_name}': {exc}\n"
                "       This usually means a variable referenced in the template "
                "is not present in the context. Check the context builder function.",
                code=3
            )

        # [EDS#827] Templates older than the aging thresholds render without
        # them, and the ECU would never age: refuse instead.
        aging = context.get("dtc_aging") if isinstance(context, dict) else None
        if output_name == "uds_init.c" and aging and aging["thresholds"] \
                and "dtc_database_set_aging_threshold" not in rendered:
            _fatal("VALIDATION: the YAML sets aging thresholds, but the uds_init.c "
                   f"template in {template_dir} does not set them (it predates "
                   "EDS#827). Update the toolchain templates.")
        # [EDS#734] Likewise stored-data records: a template that leaves them
        # out builds an ECU that answers 0x19 0x05 with NRC 0x12 or 0x31 to
        # records its YAML declares (uds_init.c), or a harness whose layout
        # differs from the firmware's (dtc_config.h).
        dtc_data = context.get("dtc_data") if isinstance(context, dict) else None
        stored_marker = {"uds_init.c": "stored_data_count",
                         "dtc_config.h": "GEN_DTC_STORED_DATA_POOL_BYTES"}.get(output_name)
        if stored_marker and dtc_data and dtc_data.get("stored_data") \
                and stored_marker not in rendered:
            _fatal("VALIDATION: the YAML declares DTC stored-data records "
                   f"(dtc_stored_data), but the {output_name} template in {template_dir} "
                   "does not emit them (it predates EDS#734). Update the toolchain "
                   "templates.")

        # [EDS-toolchain#335] Likewise the fault record: an older did_handlers.c
        # template would answer its DIDs with zeros, a CPU exception.
        fault_marker = {"uds_init.c": "eds_fault_record_cfg_t",
                        "uds_init.h": "uds_generated_fault_record",
                        "did_handlers.c": "eds_fault_record_read_class",
                        "dtc_config.h": "GEN_FAULT_RECORD"}.get(output_name)
        if fault_marker and fault_marker not in rendered and _fault_record(cfg) is not None:
            _fatal("VALIDATION: the YAML has a fault_record block, but the "
                   f"{output_name} template in {template_dir} does not know it (it "
                   "predates EDS-toolchain#335). Update the toolchain templates.")

        out_path = output_dir / output_name
        out_path.write_text(rendered, encoding="utf-8")
        written.append(str(out_path.resolve()))
        print(f"  [OK]     {out_path}")

    if skipped:
        print(f"\n  [WARN]   Skipped {len(skipped)} template(s): {skipped}")

    return written


# =============================================================================
# STEP 4B — Phase 3: Render safety wrapper files
# =============================================================================

#: Safety-specific render plan — only emitted when --safety-wrappers is set.
#: Each entry: (template_filename, context_builder, output_filename)
SAFETY_RENDER_PLAN: List[Tuple[str, Any, str]] = [
    (
        "safety_config.h.j2",
        build_safety_config_context,
        "safety_config.h",
    ),
    (
        "did_safety_wrappers.h.j2",
        build_did_safety_wrappers_context,
        "did_safety_wrappers.h",
    ),
    (
        "did_safety_wrappers.c.j2",
        build_did_safety_wrappers_context,
        "did_safety_wrappers.c",
    ),
]


def render_safety_wrappers(
    cfg:          Dict[str, Any],
    template_dir: Path,
    output_dir:   Path,
    asil_level:   str = "B",
) -> List[str]:
    """
    Render Phase 3 safety wrapper templates and write to output_dir.

    Generates three files using SAFETY_RENDER_PLAN:
      safety_config.h        Compile-time ASIL feature-gate macros.
      did_safety_wrappers.h  Per-DID safe accessor declarations.
      did_safety_wrappers.c  Per-DID safe accessor implementations.

    If a safety template file is not found (e.g. when running with a Phase 2A
    template directory), a warning is printed and the file is skipped rather
    than causing a fatal error.  This preserves backward compatibility.

    Args:
        cfg:          Validated configuration dictionary.
        template_dir: Directory containing Jinja2 .j2 template files.
        output_dir:   Directory to write generated output files into.
        asil_level:   ASIL target level string (default: "B").

    Returns:
        List of paths for all successfully written safety files.

    Raises:
        SystemExit(3): on any Jinja2 rendering error.
    """
    if not template_dir.is_dir():
        _fatal_no_templates(template_dir)

    output_dir.mkdir(parents=True, exist_ok=True)

    env = Environment(
        loader=FileSystemLoader(str(template_dir)),
        undefined=StrictUndefined,
        autoescape=False,
        trim_blocks=True,
        lstrip_blocks=True,
        keep_trailing_newline=True,
    )

    written: List[str] = []

    for template_name, context_fn, output_name in SAFETY_RENDER_PLAN:
        template_path = template_dir / template_name

        if not template_path.exists():
            # Safety templates are optional — skip gracefully.
            # The inline fallback writer (below) generates them without a template.
            _warn(
                f"Safety template '{template_name}' not found — "
                "generating inline fallback."
            )
            fallback_path = _write_safety_fallback(
                output_dir, output_name, cfg, asil_level, context_fn
            )
            if fallback_path:
                written.append(str(fallback_path.resolve()))
                print(f"  [OK]     {fallback_path}  (inline fallback)")
            continue

        try:
            ctx_fn   = context_fn
            # Inject asil_level into context builders that accept it.
            import inspect
            sig = inspect.signature(ctx_fn)
            if "asil_level" in sig.parameters:
                context = ctx_fn(cfg, asil_level=asil_level)
            else:
                context = ctx_fn(cfg)
            template = env.get_template(template_name)
            rendered = template.render(**context)
        except TemplateError as exc:
            _fatal(
                f"Jinja2 render error in safety template '{template_name}': {exc}",
                code=3
            )

        out_path = output_dir / output_name
        out_path.write_text(rendered, encoding="utf-8")
        written.append(str(out_path.resolve()))
        print(f"  [OK]     {out_path}")

    return written


def _write_safety_fallback(
    output_dir:  Path,
    output_name: str,
    cfg:         Dict[str, Any],
    asil_level:  str,
    context_fn:  Any,
) -> Optional[Path]:
    """
    Generate a safety file inline when the Jinja2 template is absent.

    Produces minimal-but-correct C source files that allow the project to
    compile with safety checks enabled even without the full template set.

    Returns the written Path, or None if the file could not be generated.
    """
    import inspect
    sig = inspect.signature(context_fn)
    if "asil_level" in sig.parameters:
        ctx = context_fn(cfg, asil_level=asil_level)
    else:
        ctx = context_fn(cfg)

    dids     = ctx.get("dids", [])
    ecu_name = ctx.get("ecu_name", "ECU")
    ts       = ctx.get("generated", _now_utc())
    asil     = ctx.get("asil_level", "B")
    asil_num = ctx.get("asil_level_numeric", 2)

    lines: List[str] = []

    if output_name == "safety_config.h":
        lines = [
            "// File: generated/safety_config.h",
            "// GENERATED — do NOT edit manually.",
            f"// ECU: {ecu_name}  ASIL-{asil}  Generated: {ts}",
            "",
            "#ifndef SAFETY_CONFIG_H",
            "#define SAFETY_CONFIG_H",
            "",
            "/* =======================================================",
            " * ASIL compile-time configuration",
            " * Generated by tools/codegen.py Phase 3",
            " * ======================================================= */",
            "",
            f"#define GEN_ASIL_LEVEL                    ({asil_num}U)",
            f"#define GEN_ASIL_LEVEL_STRING             \"{asil}\"",
            "",
            f"#define GEN_SAFETY_ENABLE_SESSION_CHECKS  ({1 if asil_num >= 1 else 0}U)",
            f"#define GEN_SAFETY_ENABLE_SECURITY_CHECKS ({1 if asil_num >= 1 else 0}U)",
            f"#define GEN_SAFETY_ENABLE_BOUNDS_CHECKS   ({1 if asil_num >= 1 else 0}U)",
            f"#define GEN_SAFETY_ENABLE_NULL_CHECKS     ({1 if asil_num >= 1 else 0}U)",
            "",
            f"#define GEN_SAFETY_MAX_DID_DATA_LEN       ({ctx.get('max_did_data_len', 64)}U)",
            f"#define GEN_SAFETY_DTC_SUPPORT_MASK       (0x{ctx.get('dtc_support_mask', 0xFF):02X}U)",
            f"#define GEN_SAFETY_DID_COUNT              ({ctx.get('did_count', 0)}U)",
            "",
            "/* Override uds_safety.h compile-time gates with generated values. */",
            "#ifndef UDS_SAFETY_ENABLE_SESSION_CHECKS",
            "#define UDS_SAFETY_ENABLE_SESSION_CHECKS   GEN_SAFETY_ENABLE_SESSION_CHECKS",
            "#endif",
            "#ifndef UDS_SAFETY_ENABLE_SECURITY_CHECKS",
            "#define UDS_SAFETY_ENABLE_SECURITY_CHECKS  GEN_SAFETY_ENABLE_SECURITY_CHECKS",
            "#endif",
            "#ifndef UDS_SAFETY_ENABLE_BOUNDS_CHECKS",
            "#define UDS_SAFETY_ENABLE_BOUNDS_CHECKS    GEN_SAFETY_ENABLE_BOUNDS_CHECKS",
            "#endif",
            "#ifndef UDS_SAFETY_ENABLE_NULL_CHECKS",
            "#define UDS_SAFETY_ENABLE_NULL_CHECKS      GEN_SAFETY_ENABLE_NULL_CHECKS",
            "#endif",
            "",
            "#endif /* SAFETY_CONFIG_H */",
            "",
        ]

    elif output_name == "did_safety_wrappers.h":
        lines = [
            "// File: generated/did_safety_wrappers.h",
            "// GENERATED — do NOT edit manually.",
            f"// ECU: {ecu_name}  ASIL-{asil}  Generated: {ts}",
            "",
            "#ifndef DID_SAFETY_WRAPPERS_H",
            "#define DID_SAFETY_WRAPPERS_H",
            "",
            "#include \"uds_types.h\"",
            "#include \"uds_safety.h\"",
            "#include \"did_database.h\"",
            "",
            "/* ================================================================",
            " * Per-DID safe accessor declarations (ASIL-" + asil + ")",
            " * Each wrapper performs NULL checks, session, security, and",
            " * bounds validation before invoking the DID callback.",
            " * ================================================================ */",
            "",
            "#ifdef __cplusplus",
            'extern "C" {',
            "#endif",
            "",
        ]
        for did in dids:
            c_name = did["c_name"]
            did_id = did["id"]
            if did.get("access_read"):
                lines += [
                    f"/* Safe read accessor for DID {did_id} — {did['name']} */",
                    f"uds_status_t did_safe_read_{c_name}(",
                    "    const uds_session_ctx_t  *session_ctx,",
                    "    const uds_security_ctx_t *security_ctx,",
                    "    uint8_t                  *buf,",
                    "    uint16_t                  buf_len,",
                    "    uint16_t                 *out_len",
                    ");",
                    "",
                ]
            if did.get("access_write"):
                lines += [
                    f"/* Safe write accessor for DID {did_id} — {did['name']} */",
                    f"uds_status_t did_safe_write_{c_name}(",
                    "    const uds_session_ctx_t  *session_ctx,",
                    "    const uds_security_ctx_t *security_ctx,",
                    "    const uint8_t            *buf,",
                    "    uint16_t                  len",
                    ");",
                    "",
                ]
        lines += [
            "#ifdef __cplusplus",
            "}",
            "#endif",
            "",
            "#endif /* DID_SAFETY_WRAPPERS_H */",
            "",
        ]

    elif output_name == "did_safety_wrappers.c":
        lines = [
            "// File: generated/did_safety_wrappers.c",
            "// GENERATED — do NOT edit manually.",
            f"// ECU: {ecu_name}  ASIL-{asil}  Generated: {ts}",
            "",
            "#include \"did_safety_wrappers.h\"",
            "#include \"did_handlers.h\"",
            "",
            "/* ================================================================",
            " * Per-DID safe accessor implementations (ASIL-" + asil + ")",
            " *",
            " * Each function:",
            " *   1. NULL-checks all pointer arguments (REQ-SAFE-004).",
            " *   2. Resolves the DID in the database (REQ-SAFE-001).",
            " *   3. Validates session + security access (REQ-SAFE-002/003).",
            " *   4. Checks buffer length against DID data_length (REQ-SAFE-006)",
            " *      and, on write, the value against write_range (REQ-SAFE-008).",
            " *   5. Invokes the DID read/write callback.",
            " *   A write runs the 0x2E handler's order (ISO 14229-1:2026 Figure 27, EDS#763):",
            " *   NULL, DID + session, length, security, value, callback.",
            " * ================================================================ */",
            "",
        ]
        for did in dids:
            c_name   = did["c_name"]
            did_id   = did["id"]
            did_id_u = f"(uint16_t){did['id_int']}U"

            if did.get("access_read"):
                lines += [
                    f"uds_status_t did_safe_read_{c_name}(",
                    "    const uds_session_ctx_t  *session_ctx,",
                    "    const uds_security_ctx_t *security_ctx,",
                    "    uint8_t                  *buf,",
                    "    uint16_t                  buf_len,",
                    "    uint16_t                 *out_len)",
                    "{",
                    "    uds_safety_result_t sr;",
                    "    const did_entry_t  *entry = NULL;",
                    "",
                    f"    /* DID {did_id} — {did['name']} */",
                    "    UDS_SAFETY_RETURN_IF_ERR(uds_safety_check_null_ptr(session_ctx,  \"session_ctx\"));",
                    "    UDS_SAFETY_RETURN_IF_ERR(uds_safety_check_null_ptr(security_ctx, \"security_ctx\"));",
                    "    UDS_SAFETY_RETURN_IF_ERR(uds_safety_check_null_ptr(buf,          \"buf\"));",
                    "    UDS_SAFETY_RETURN_IF_ERR(uds_safety_check_null_ptr(out_len,      \"out_len\"));",
                    f"    UDS_SAFETY_RETURN_IF_ERR(uds_safety_find_did({did_id_u}, &entry));",
                    "    UDS_SAFETY_RETURN_IF_ERR(uds_safety_validate_did_access(",
                    "        entry, session_ctx, security_ctx, UDS_SAFETY_ACCESS_READ));",
                    "    UDS_SAFETY_RETURN_IF_ERR(uds_safety_check_did_data_length(entry, buf_len));",
                    "",
                    f"    return did_read_{c_name}(buf, buf_len, out_len);",
                    "}",
                    "",
                ]
            if did.get("access_write"):
                lines += [
                    f"uds_status_t did_safe_write_{c_name}(",
                    "    const uds_session_ctx_t  *session_ctx,",
                    "    const uds_security_ctx_t *security_ctx,",
                    "    const uint8_t            *buf,",
                    "    uint16_t                  len)",
                    "{",
                    "    const did_entry_t  *entry = NULL;",
                    "",
                    f"    /* DID {did_id} — {did['name']} */",
                    "    UDS_SAFETY_RETURN_IF_ERR(uds_safety_check_null_ptr(session_ctx,  \"session_ctx\"));",
                    "    UDS_SAFETY_RETURN_IF_ERR(uds_safety_check_null_ptr(security_ctx, \"security_ctx\"));",
                    "    UDS_SAFETY_RETURN_IF_ERR(uds_safety_check_null_ptr(buf,          \"buf\"));",
                    f"    UDS_SAFETY_RETURN_IF_ERR(uds_safety_find_did({did_id_u}, &entry));",
                    "    /* [EDS#763] The 0x2E handler's order: session, length, security, value. */",
                    "#if UDS_SAFETY_ENABLE_SESSION_CHECKS",
                    "    UDS_SAFETY_RETURN_IF_ERR(uds_safety_validate_session(",
                    "        session_ctx, (uds_session_type_t)entry->min_session));",
                    "#endif",
                    "    UDS_SAFETY_RETURN_IF_ERR(uds_safety_check_write_data_length(entry, len));",
                    "    UDS_SAFETY_RETURN_IF_ERR(uds_safety_validate_did_access(",
                    "        entry, session_ctx, security_ctx, UDS_SAFETY_ACCESS_WRITE));",
                    "    UDS_SAFETY_RETURN_IF_ERR(uds_safety_check_write_range(entry, buf, len));",
                    "",
                    f"    return did_write_{c_name}(buf, len);",
                    "}",
                    "",
                ]
        lines.append("")

    else:
        return None

    out_path = output_dir / output_name
    out_path.write_text("\n".join(lines), encoding="utf-8")
    return out_path



#: Routine-specific render plan — emitted when routines: section present in YAML.
ROUTINE_RENDER_PLAN: List[Tuple[str, Any, str]] = [
    (
        "routine_handlers.c.j2",
        lambda cfg: {
            "ecu_name":  _c_safe_text(cfg["metadata"]["ecu_name"]),
            "version":   _c_safe_text(cfg["metadata"]["version"]),
            "generated": _now_utc(),
            "routines":  _build_routine_list(cfg),
        },
        "routine_handlers.c",
    ),
    (
        "routine_handlers.h.j2",
        lambda cfg: {
            "ecu_name":  _c_safe_text(cfg["metadata"]["ecu_name"]),
            "version":   _c_safe_text(cfg["metadata"]["version"]),
            "generated": _now_utc(),
            "routines":  _build_routine_list(cfg),
        },
        "routine_handlers.h",
    ),
]


def render_routine_handlers(
    cfg:          Dict[str, Any],
    template_dir: Path,
    output_dir:   Path,
) -> List[str]:
    """
    Render routine_handlers.h/.c when routines: section is present in YAML.
    Falls back to inline generation if templates are absent.
    """
    # Always emitted, including for a config with no routines: at all.
    #
    # This used to `return []` on an empty routine list, but uds_init.c
    # includes routine_handlers.h and CMakeLists.txt compiles
    # routine_handlers.c unconditionally — so skipping emission produced C
    # that does not build, while codegen exited 0 printing "Generation
    # complete."  Worse, on a regeneration it left the *previous* config's
    # routine table on disk, so RoutineControl identifiers the engineer had
    # just removed from the YAML still shipped in the image.
    # The templates render a correct empty routine table; 2026-09-19 campaign.
    routines = _build_routine_list(cfg)

    output_dir.mkdir(parents=True, exist_ok=True)

    env = Environment(
        loader=FileSystemLoader(str(template_dir)),
        undefined=StrictUndefined,
        autoescape=False,
        trim_blocks=True,
        lstrip_blocks=True,
        keep_trailing_newline=True,
    )

    written: List[str] = []
    ecu_name  = _c_safe_text(cfg["metadata"]["ecu_name"])
    version   = _c_safe_text(cfg["metadata"]["version"])
    timestamp = _now_utc()

    for template_name, context_fn, output_name in ROUTINE_RENDER_PLAN:
        template_path = template_dir / template_name
        out_path      = output_dir / output_name

        if template_path.exists():
            try:
                tmpl     = env.get_template(template_name)
                ctx      = context_fn(cfg)
                rendered = tmpl.render(**ctx)
                out_path.write_text(rendered, encoding="utf-8")
            except TemplateError as exc:
                _fatal(f"Jinja2 render error in '{template_name}': {exc}", code=3)
        else:
            # Inline fallback — generate without template
            _write_routine_handlers_inline(
                out_path, output_name, routines, ecu_name, version, timestamp
            )

        written.append(str(out_path.resolve()))
        print(f"  [OK]     {out_path}")

    return written


def _write_routine_handlers_inline(
    out_path:   "Path",
    filename:   str,
    routines:   List[Dict],
    ecu_name:   str,
    version:    str,
    timestamp:  str,
) -> None:
    """Generate routine_handlers.h or .c inline without a Jinja2 template."""
    lines: List[str] = []

    if filename == "routine_handlers.h":
        lines = [
            "// File: generated/routine_handlers.h",
            "// GENERATED — do NOT edit manually.",
            f"// ECU: {ecu_name}  v{version}  Generated: {timestamp}",
            "",
            "#ifndef ROUTINE_HANDLERS_H",
            "#define ROUTINE_HANDLERS_H",
            "",
            '#include "uds_types.h"',
            '#include "routine_database.h"',
            "",
            "/* Register all routines from diagnostics_config.yaml */",
            "uds_status_t routine_handlers_register_all(void);",
            "",
        ]
        for r in routines:
            lines.append(f"/* RID {r['id']} — {r['name']} */")
            lines.append(
                f"uds_status_t routine_start_{r['c_name']}("
                "const uint8_t *opt_buf, uint8_t opt_len, "
                "uint8_t *result_buf, uint8_t result_buf_len, uint8_t *result_len);"
            )
            if r["support_stop"]:
                lines.append(
                    f"uds_status_t routine_stop_{r['c_name']}("
                    "const uint8_t *opt_buf, uint8_t opt_len, "
                    "uint8_t *result_buf, uint8_t result_buf_len, uint8_t *result_len);"
                )
            if r["support_results"]:
                lines.append(
                    f"uds_status_t routine_results_{r['c_name']}("
                    "uint8_t *result_buf, uint8_t result_buf_len, uint8_t *result_len);"
                )
            lines.append("")
        lines += ["#endif /* ROUTINE_HANDLERS_H */", ""]

    elif filename == "routine_handlers.c":
        lines = [
            "// File: generated/routine_handlers.c",
            "// GENERATED — do NOT edit manually.",
            f"// ECU: {ecu_name}  v{version}  Generated: {timestamp}",
            "",
            '#include "routine_handlers.h"',
            '#include "routine_database.h"',
            '#include "uds_types.h"',
            "",
        ]
        if not routines or any(not r["app_owned"] for r in routines):
            lines += [
                "/* =============================================================",
                " * Routine callback stubs",
                " * Replace each stub body with your ECU application logic.",
                " * ============================================================= */",
                "",
            ]
        app_owned = [r for r in routines if r["app_owned"]]
        if app_owned:
            lines += [
                "/* Defined by the application (source: app), not here:",
            ]
            for r in app_owned:
                fns = [f"routine_start_{r['c_name']}()"]
                if r["support_stop"]:
                    fns.append(f"routine_stop_{r['c_name']}()")
                if r["support_results"]:
                    fns.append(f"routine_results_{r['c_name']}()")
                lines.append(f" *   RID {r['id']} — {r['name']}: {', '.join(fns)}")
            lines += [" */", ""]
        for r in routines:
            if r["app_owned"]:
                continue
            rid  = r["id"]
            name = r["name"]
            cn   = r["c_name"]
            # start callback
            lines += [
                f"/* RID {rid} — {name} : startRoutine stub */",
                f"uds_status_t routine_start_{cn}(",
                "    const uint8_t *opt_buf, uint8_t opt_len,",
                "    uint8_t *result_buf, uint8_t result_buf_len, uint8_t *result_len)",
                "{",
                "    (void)opt_buf; (void)opt_len; (void)result_buf;",
                "    (void)result_buf_len;",
                "    *result_len = 0U;",
                "    /* TODO: implement routine logic */",
                "    return UDS_STATUS_OK;",
                "}",
                "",
            ]
            if r["support_stop"]:
                lines += [
                    f"/* RID {rid} — {name} : stopRoutine stub */",
                    f"uds_status_t routine_stop_{cn}(",
                    "    const uint8_t *opt_buf, uint8_t opt_len,",
                    "    uint8_t *result_buf, uint8_t result_buf_len, uint8_t *result_len)",
                    "{",
                    "    (void)opt_buf; (void)opt_len; (void)result_buf;",
                    "    (void)result_buf_len;",
                    "    *result_len = 0U;",
                    "    /* TODO: implement stop logic */",
                    "    return UDS_STATUS_OK;",
                    "}",
                    "",
                ]
            if r["support_results"]:
                lines += [
                    f"/* RID {rid} — {name} : requestRoutineResults stub */",
                    f"uds_status_t routine_results_{cn}(",
                    "    uint8_t *result_buf, uint8_t result_buf_len, uint8_t *result_len)",
                    "{",
                    "    (void)result_buf; (void)result_buf_len;",
                    "    *result_len = 0U;",
                    "    /* TODO: return routine results */",
                    "    return UDS_STATUS_OK;",
                    "}",
                    "",
                ]

        # register_all
        lines += [
            "/* Register all routines with routine_database */",
            "uds_status_t routine_handlers_register_all(void)",
            "{",
        ]
        if routines:
            # [EDS#557] With `routines: []` these were unused (-Wunused-variable).
            lines += [
                "    uds_status_t status;",
                "    routine_entry_t entry;",
                "",
            ]
        for r in routines:
            cn = r["c_name"]
            lines += [
                f"    /* RID {r['id']} — {r['name']} */",
                "    entry.rid            = (uint16_t)" + str(r["id_int"]) + "U;",
                "    entry.support_flags  = (uint8_t)(" + r["support_flags_c"] + ");",
                "    entry.min_session    = (uint8_t)" + r["min_session"] + ";",
                "    entry.security_level = (uint8_t)" + str(r["security_level"]) + "U;",
                f"    entry.start_cb       = routine_start_{cn};",
                f"    entry.stop_cb        = " + (f"routine_stop_{cn};" if r["support_stop"] else "NULL;"),
                f"    entry.results_cb     = " + (f"routine_results_{cn};" if r["support_results"] else "NULL;"),
                f'    entry.description    = "{r["name"]}";',
                "    status = routine_database_register(&entry);",
                "    if (status != UDS_STATUS_OK) { return status; }",
                "",
            ]
        lines += [
            "    return UDS_STATUS_OK;",
            "}",
            "",
        ]

    out_path.write_text("\n".join(lines), encoding="utf-8")

# =============================================================================
# STEP 5 — Manifest
# =============================================================================

#: Every manifest filename codegen has ever written into an output directory.
#: Exactly one of these may exist in a directory after a run.
MANIFEST_FILENAMES: Tuple[str, ...] = (
    "generated_files_phase3.json",
    "generated_files_phase2A.json",
)


def _manifest_path_str(path: Path, output_dir: Path) -> str:
    """Render a path for the manifest: relative to output_dir, else its name.

    The previous implementation was ``relative_to(output_dir.parent.parent
    .parent)`` — a hard-coded three-levels-up that only made sense for the
    repo's own ``examples/*/generated/`` layout. Anywhere else it recorded an
    unresolvable fragment or fell back to an absolute path, which is how three
    committed example manifests came to carry a developer-machine path into
    the public repo. Relative-to-output_dir is well-defined everywhere, and is
    what makes the manifest usable as the reconciliation key below.
    """
    try:
        return path.resolve().relative_to(output_dir.resolve()).as_posix()
    except ValueError:
        return path.name


def _read_previous_manifest(output_dir: Path) -> List[Path]:
    """Absolute paths recorded by the most recent run in this directory.

    Tolerates manifests written by older codegen versions, whose ``files``
    entries may be absolute or relative to some other root: an entry that does
    not resolve inside output_dir is retried as a bare filename. Entries that
    still do not resolve are ignored — pruning must never act on a guess.
    """
    out = output_dir.resolve()
    recorded: List[Path] = []
    for name in MANIFEST_FILENAMES:
        manifest_path = output_dir / name
        if not manifest_path.is_file():
            continue
        try:
            data = json.loads(manifest_path.read_text(encoding="utf-8"))
        except (json.JSONDecodeError, OSError):
            continue          # unreadable manifest: reconcile nothing
        for entry in data.get("files", []):
            if not isinstance(entry, str):
                continue
            candidate = (out / entry) if not Path(entry).is_absolute() else Path(entry)
            if not candidate.is_file():
                candidate = out / Path(entry).name
            if candidate.is_file():
                recorded.append(candidate.resolve())
    return recorded


def find_app_hook_targets(
    output_dir: Path,
    test_gen:   bool = False,
    sovd:       bool = False,
    description: bool = False,
) -> List[Path]:
    """Files this run would overwrite or prune that contain APP_HOOK_MARKER.

    The candidates are every file name the render plans write, tests/ when
    --test-gen is given, sovd_cda.json with --sovd, eds_description.json with
    --description, and whatever the previous
    manifest recorded (reconcile_output_dir() may delete those). A file
    codegen never writes is not a candidate: hand-written code next to the
    generated files is left alone, as reconcile_output_dir() leaves it.
    """
    if not output_dir.is_dir():
        return []
    names = [n for _, _, n in RENDER_PLAN + SAFETY_RENDER_PLAN + ROUTINE_RENDER_PLAN]
    if sovd:
        names.append("sovd_cda.json")
    if description:
        names.append(DESCRIPTION_FILENAME)
    candidates = {(output_dir / n).resolve() for n in names}
    tests_dir = output_dir / "tests"
    if test_gen and tests_dir.is_dir():
        candidates.update(p.resolve() for p in tests_dir.rglob("*") if p.is_file())
    candidates.update(_read_previous_manifest(output_dir))

    hooked: List[Path] = []
    for path in sorted(candidates):
        try:
            if APP_HOOK_MARKER in path.read_text(encoding="utf-8", errors="replace"):
                hooked.append(path)
        except OSError:
            continue
    return hooked


def reconcile_output_dir(
    written_files: List[str],
    output_dir:    Path,
) -> List[Path]:
    """Delete files a previous run generated here that this run did not write.

    Codegen's output is meant to be a pure function of the configuration, but
    the output directory is persistent: conditional outputs (``tests/`` via
    --test-gen, ``sovd_cda.json`` via --sovd, ``eds_description.json`` via
    --description, the GUI catalog via --gui-types)
    survived a later run that no longer produced them, and were then compiled
    or executed as if current. 2026-09-19 campaign.

    Only files recorded in this directory's own previous manifest are ever
    removed, and only if they still resolve inside output_dir — a hand-written
    or hand-edited file that codegen never claimed is left alone.
    """
    out = output_dir.resolve()
    kept = {Path(f).resolve() for f in written_files}
    removed: List[Path] = []

    for stale in _read_previous_manifest(output_dir):
        if stale in kept:
            continue
        try:
            stale.relative_to(out)      # never delete outside --out
        except ValueError:
            continue
        try:
            stale.unlink()
            removed.append(stale)
        except OSError:
            continue

    # Drop directories the pruning emptied (generated/tests/ is the live case).
    for parent in sorted({p.parent for p in removed}, key=lambda p: -len(p.parts)):
        if parent == out:
            continue
        try:
            if parent.is_dir() and not any(parent.iterdir()):
                parent.rmdir()
        except OSError:
            continue

    return removed


def write_manifest(
    written_files:  List[str],
    config_path:    Path,
    output_dir:     Path,
    safety_enabled: bool = False,
    asil_level:     str  = "QM",
) -> Path:
    """
    Write the generation manifest JSON into the output directory.

    Phase 3 additions:
      - "safety_wrappers": bool indicating if safety files were generated.
      - "asil_level": ASIL level string from --asil-level flag.
      - Manifest filename updated to generated_files_phase3.json when
        safety_enabled is True, otherwise generated_files_phase2A.json
        for backward compatibility.

    Args:
        written_files:  List of absolute paths written during generation.
        config_path:    Source YAML configuration file path.
        output_dir:     Output directory for generated files.
        safety_enabled: True if --safety-wrappers was specified.
        asil_level:     ASIL level string ("QM", "A", "B", "C", "D").

    Returns:
        Path to the written manifest file.
    """
    manifest_filename = (
        "generated_files_phase3.json"
        if safety_enabled
        else "generated_files_phase2A.json"
    )
    manifest_path = output_dir / manifest_filename

    manifest = {
        "phase":            "Phase 3" if safety_enabled else "Phase 2A",
        "generated_at":     _now_utc(),
        "config_source":    _manifest_path_str(config_path, output_dir),
        "safety_wrappers":  safety_enabled,
        "asil_level":       asil_level.upper(),
        "files": sorted(
            {_manifest_path_str(Path(f), output_dir) for f in written_files}
        ),
        "generator":        "tools/codegen.py",
    }

    manifest_path.write_text(
        json.dumps(manifest, indent=2) + "\n",
        encoding="utf-8"
    )

    # Only one manifest may describe a directory. Switching --safety-wrappers
    # between runs used to leave Phase 2A and Phase 3 manifests side by side,
    # disagreeing about what the directory contains.
    for other in MANIFEST_FILENAMES:
        if other != manifest_filename:
            (output_dir / other).unlink(missing_ok=True)

    print(f"  [OK]     {manifest_path}")
    return manifest_path


# =============================================================================
# Entry point
# =============================================================================

def generate_gui_types(cfg: Dict[str, Any], gui_out_dir: "Path") -> List[str]:
    """
    Generate gui/src/generated/catalog.ts from diagnostics_config.yaml.

    Produces TypeScript constants DID_CATALOG and ROUTINE_CATALOG that mirror
    the YAML configuration, eliminating the manual sync between the YAML file
    and gui/src/types/index.ts (P2-2 fix).

    The generated file is imported by the GUI components instead of the
    hand-maintained constants in types/index.ts.

    Returns a list of written file paths.
    """
    meta    = cfg.get("metadata", {})
    ecu     = meta.get("ecu_name", "ECU")
    version = meta.get("version", "0.0.0")
    now     = _now_utc()

    dids     = _build_did_list(cfg)
    routines = _build_routine_list(cfg)

    # ── Build DID_CATALOG entries ────────────────────────────────────────────
    did_entries: List[str] = []
    for d in dids:
        access    = d.get("access", ["read"])
        writeable = "write" in access
        did_type  = "ascii" if d.get("data_type") == "ascii" else \
                    "numeric" if d.get("data_length", 1) <= 4 else "hex"
        # Heuristic: VIN / serial / part numbers → ascii
        name_lc = d.get("name", "").lower()
        if any(k in name_lc for k in ("vin", "serial", "part", "number", "name")):
            did_type = "ascii"

        min_sess = d.get("min_session", "default")
        # Normalise: strip any UDS_SESSION_ prefix that may come from older YAML
        if min_sess.startswith("UDS_SESSION_"):
            min_sess = min_sess[len("UDS_SESSION_"):].lower()
        sess_map = {"default": 1, "extended": 3, "programming": 2}
        sess_num = sess_map.get(min_sess, 1)

        fields: List[str] = [
            f"hex: '{d['id']}'",
            f"name: {json.dumps(d.get('name_raw', d.get('name', d['id'])))}",
            f"length: {d.get('data_length', 1)}",
            f"type: '{did_type}'",
        ]
        if writeable:
            fields.append("writeable: true")
        if sess_num > 1:
            fields.append(f"sessionRequired: {sess_num}")

        entry = "  { " + ", ".join(fields) + " },"
        did_entries.append(entry)

    # ── Build ROUTINE_CATALOG entries ────────────────────────────────────────
    routine_entries: List[str] = []
    for r in routines:
        support_list = r.get("support", ["start"])
        support_ts   = ", ".join(f"'{s}'" for s in support_list)
        r_min_sess = r.get("min_session", "default")
        if r_min_sess.startswith("UDS_SESSION_"):
            r_min_sess = r_min_sess[len("UDS_SESSION_"):].lower()
        fields = [
            f"id: '{r['id']}'",
            f"name: {json.dumps(r.get('name_raw', r.get('name', r['id'])))}",
            f"description: {json.dumps(r.get('description_raw', r.get('description', '')))}",
            f"minSession: '{r_min_sess}'",
            f"securityLevel: {r.get('security_level', 0)}",
            f"support: [{support_ts}]",
        ]
        entry = "  { " + ", ".join(fields) + " },"
        routine_entries.append(entry)

    did_block     = "\n".join(did_entries)     if did_entries     else "  // No DIDs configured"
    routine_block = "\n".join(routine_entries) if routine_entries else "  // No routines configured"

    ts_content = (
        "// =============================================================================\n"
        "// GENERATED — DO NOT EDIT MANUALLY\n"
        "//\n"
        f"// Source  : diagnostics_config.yaml "
        f"(ECU: {_c_safe_text(ecu)}, version: {_c_safe_text(version)})\n"
        "// Tool    : tools/codegen.py --gui-types\n"
        f"// Generated: {now}\n"
        "//\n"
        "// This file is regenerated automatically whenever diagnostics_config.yaml\n"
        "// changes. It replaces the hand-maintained DID_CATALOG and ROUTINE_CATALOG\n"
        "// constants in gui/src/types/index.ts (P2-2 automation fix).\n"
        "//\n"
        "// Import in components:\n"
        "//   import { DID_CATALOG, ROUTINE_CATALOG } from '../generated/catalog';\n"
        "// =============================================================================\n"
        "\n"
        "import type { DidInfo, RoutineInfo } from '../types';\n"
        "\n"
        "/**\n"
        " * DID catalogue derived from diagnostics_config.yaml.\n"
        " * Generated by codegen.py --gui-types. Do not edit manually.\n"
        " */\n"
        "export const DID_CATALOG: DidInfo[] = [\n"
        f"{did_block}\n"
        "];\n"
        "\n"
        "/**\n"
        " * Routine catalogue derived from diagnostics_config.yaml.\n"
        " * Generated by codegen.py --gui-types. Do not edit manually.\n"
        " */\n"
        "export const ROUTINE_CATALOG: RoutineInfo[] = [\n"
        f"{routine_block}\n"
        "];\n"
        "\n"
        "/** ECU metadata from diagnostics_config.yaml. */\n"
        "export const ECU_META = {\n"
        f"  name:    {json.dumps(ecu)},\n"
        f"  version: {json.dumps(version)},\n"
        "} as const;\n"
    )

    gui_out_dir.mkdir(parents=True, exist_ok=True)
    out_path = gui_out_dir / "catalog.ts"
    out_path.write_text(ts_content, encoding="utf-8")
    print(f"  [OK]     {out_path}")
    return [str(out_path)]


def main() -> None:
    parser = argparse.ArgumentParser(
        prog="codegen.py",
        description=(
            "Xaloqi EDS — Code Generator (Phase 3).\n"
            "Generates C source from diagnostics_config.yaml.  "
            "Pass --safety-wrappers to enforce the EDS safety rules (ASIL-B-oriented) on the config."
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=(
            "Examples:\n"
            "  # Standard generation (Phase 2A compatible):\n"
            "  python3 tools/codegen.py \\\n"
            "      --config examples/basic_ecu/diagnostics_config.yaml \\\n"
            "      --out    generated/\n"
            "\n"
            "  # Phase 3 — ASIL-B-oriented safety wrappers:\n"
            "  python3 tools/codegen.py \\\n"
            "      --config         examples/basic_ecu/diagnostics_config.yaml \\\n"
            "      --out            generated/ \\\n"
            "      --safety-wrappers \\\n"
            "      --asil-level     B\n"
            "\n"
            "  # Phase 4 — generate integration tests alongside C code:\n"
            "  python3 tools/codegen.py \\\n"
            "      --config         examples/basic_ecu/diagnostics_config.yaml \\\n"
            "      --out            generated/ \\\n"
            "      --safety-wrappers \\\n"
            "      --test-gen\n"
            "\n"
            "  # Run generated tests (no hardware required):\n"
            "  cd generated/tests && pytest . -v\n"
            "\n"
            "  # Dry-run (validate YAML only, no file output):\n"
            "  python3 tools/codegen.py \\\n"
            "      --config examples/basic_ecu/diagnostics_config.yaml \\\n"
            "      --dry-run\n"
        ),
    )

    # ── Existing flags (Phase 2A) ────────────────────────────────────────────
    parser.add_argument(
        "--config", "-c",
        required=True,
        metavar="YAML",
        help="Path to diagnostics_config.yaml",
    )
    parser.add_argument(
        "--out", "-o",
        required=False,
        default="generated",
        metavar="DIR",
        help="Output directory for generated files (default: generated/)",
    )
    parser.add_argument(
        "--template-dir", "-t",
        required=False,
        default=None,
        metavar="DIR",
        help=(
            "Jinja2 template directory "
            "(default: <this script's directory>/templates/)"
        ),
    )
    parser.add_argument(
        "--no-manifest",
        action="store_true",
        default=False,
        help="Skip writing the JSON manifest file.",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        default=False,
        help=(
            "Parse and validate config (including safety checks if "
            "--safety-wrappers is set), but do not write any output files."
        ),
    )

    # ── Phase 3 flags ────────────────────────────────────────────────────────
    parser.add_argument(
        "--safety-wrappers",
        action="store_true",
        default=False,
        help=(
            "Enforce ASIL safety validation of the configuration (Step 2B) "
            "and report the run as Phase 3. The safety files themselves "
            "(safety_config.h, did_safety_wrappers.h, did_safety_wrappers.c) "
            "are always emitted, because uds_init.h includes safety_config.h "
            "and the build compiles did_safety_wrappers.c unconditionally."
        ),
    )
    parser.add_argument(
        "--asil-level",
        required=False,
        default="B",
        metavar="LEVEL",
        choices=VALID_ASIL_LEVELS,
        help=(
            "ASIL target level for safety wrapper macros.  "
            f"One of: {', '.join(VALID_ASIL_LEVELS)}.  "
            "Default: B.  Has no effect without --safety-wrappers."
        ),
    )

    # ── Phase 4 flags ────────────────────────────────────────────────────────
    parser.add_argument(
        "--test-gen",
        action="store_true",
        default=False,
        help=(
            "Generate pytest integration tests into <out>/tests/. "
            "Produces conftest.py (ISO-TP transport fixture), test_services.py "
            "(SID 0x10/0x11/0x19/0x22/0x27/0x2E/0x3E), and one test_did_XXXX.py "
            "per configured DID. Tests run in simulator mode with no hardware. "
            "See generated/tests/README.md for all modes."
        ),
    )

    # ── P2-2: GUI TypeScript catalog generation ───────────────────────────────
    parser.add_argument(
        "--gui-types",
        action="store_true",
        default=False,
        help=(
            "Generate gui/src/generated/catalog.ts containing DID_CATALOG and "
            "ROUTINE_CATALOG TypeScript constants derived from the YAML config. "
            "Eliminates the manual sync between diagnostics_config.yaml and "
            "gui/src/types/index.ts. Requires --out to point to the project root "
            "or pass --gui-out to specify the GUI generated directory explicitly."
        ),
    )
    parser.add_argument(
        "--gui-out",
        default=None,
        metavar="GUI_GENERATED_DIR",
        help=(
            "Output directory for --gui-types. Defaults to <out>/../gui/src/generated/ "
            "when --gui-types is active. Override if your GUI lives elsewhere."
        ),
    )

    # ── SOVD flag ────────────────────────────────────────────────────────────
    parser.add_argument(
        "--sovd",
        action="store_true",
        default=False,
        help=(
            "DEPRECATED, use --description. Generate an EDS CDA JSON file "
            "(sovd_cda.json) alongside C "
            "output.  Describes ECU diagnostic capabilities (DIDs, DTCs, routines, "
            "transport) using SOVD-inspired field names — NOT a conformant ASAM "
            "SOVD / ISO 17978-3 capability description.  "
            "Output: <out>/sovd_cda.json (unchanged until it is removed in a "
            "later release)"
        ),
    )
    parser.add_argument(
        "--description",
        action="store_true",
        default=False,
        help=(
            f"Generate the machine-readable ECU description ({DESCRIPTION_FILENAME}) "
            "alongside C output: identity, transport, timing, sessions, security "
            "levels, DIDs with typed encodings, DTCs with their snapshot and "
            "extended-data records, routines with typed parameters. Deterministic "
            "(no timestamp). Format: "
            f"{DESCRIPTION_SCHEMA_PATH}. Output: <out>/{DESCRIPTION_FILENAME}"
        ),
    )
    parser.add_argument(
        "--odx",
        action="store_true",
        default=False,
        help=(
            "Generate <out>/<ecu>.pdx: an ODX-D 2.2.0 export generated with odxtools "
            "from the machine-readable description (one base variant: sessions and "
            "levels as state charts, 0x10/0x11/0x3E/0x27/0x14/0x19/0x22/0x2E/0x31, "
            "DOPs from the encodings, DTCs, snapshot records as ENV-DATA, CAN/DoIP "
            "comparams). Needs Python >= 3.10 and pip install -r "
            f"{ODX_REQUIREMENTS_PATH}; codegen without --odx does not."
        ),
    )
    parser.add_argument(
        "--force",
        action="store_true",
        default=False,
        help=(
            f"Overwrite output files that contain the {APP_HOOK_MARKER} marker "
            "(hand-written code in generated/). Without it codegen refuses and "
            "exits 1. Move that code to the application with 'source: app' "
            "instead (EDS#613)."
        ),
    )

    args = parser.parse_args()
    # --odx: fail before anything is written when odxtools is missing.
    odx_module = load_odx_export() if args.odx else None

    config_path  = Path(args.config).resolve()
    output_dir   = Path(args.out).resolve()
    template_dir = (
        Path(args.template_dir).resolve()
        if args.template_dir
        else Path(__file__).parent / "templates"
    )
    asil_level      = args.asil_level.upper()
    safety_wrappers = args.safety_wrappers
    test_gen        = args.test_gen
    gui_types       = args.gui_types

    # ── Banner ───────────────────────────────────────────────────────────────
    print("=" * 72)
    print(f"  Xaloqi EDS — Code Generator v{__version__}")
    print("=" * 72)
    print(f"  Config   : {config_path}")
    print(f"  Templates: {template_dir}")
    print(f"  Output   : {output_dir}")
    if safety_wrappers:
        print(f"  Safety   : ENABLED  (ASIL-{asil_level})")
    else:
        print("  Safety   : disabled  (pass --safety-wrappers to enable)")
    if test_gen:
        print(f"  TestGen  : ENABLED  → {output_dir / 'tests'}")
    else:
        print("  TestGen  : disabled  (pass --test-gen to enable)")
    if gui_types:
        _gui_out_default = output_dir.parent / "gui" / "src" / "generated"
        _gui_out_dir = Path(args.gui_out).resolve() if args.gui_out else _gui_out_default
        print(f"  GUITypes : ENABLED  → {_gui_out_dir}")
    else:
        print("  GUITypes : disabled  (pass --gui-types to enable)")
    if args.sovd:
        print(f"  SOVD     : ENABLED  → {output_dir / 'sovd_cda.json'}")
    else:
        print("  SOVD     : disabled  (pass --sovd to enable)")
    if args.description:
        print(f"  Descr.   : ENABLED  → {output_dir / DESCRIPTION_FILENAME}")
    else:
        print("  Descr.   : disabled  (pass --description to enable)")
    if args.odx:
        print(f"  ODX      : ENABLED  → {output_dir}/<ecu>.pdx (generated with odxtools)")
    else:
        print("  ODX      : disabled  (pass --odx to enable)")
    if args.dry_run:
        print("  Mode     : DRY RUN (no files will be written)")
    print()

    # ── License check ────────────────────────────────────────────────────────
    # _license.py is a private module delivered with Developer/Professional
    # license ZIPs. It is NOT present in the public repository.
    # If absent → print purchase URL and exit 1.
    # If present but key missing/invalid/expired → exit 1 (or warn on grace).
    #
    # CI allowance, deliberately narrow: XALOQI_LICENSE_SKIP=1 is honoured ONLY
    # in a checkout that has neither _license.py nor the commercial Jinja2
    # template set. That is a plain public clone, where codegen cannot emit
    # anything regardless — it exits 2 at the render step — so the allowance
    # grants no commercial capability. It exists so this repo's CI can exercise
    # codegen's argument and validation paths with no licence installed.
    #
    # A licensed install has both, so the licence check below is MANDATORY
    # there and no environment variable can waive it. Deleting _license.py to
    # re-enable the allowance does not work: the templates are still present, so
    # the condition stays false. Deleting the templates as well loses the
    # generator, which is the thing being protected.
    #
    # Before this (O-47), the variable waived the check unconditionally, and it
    # was documented in this repo — including in INSTALL.md's CI recipe — so a
    # licensed install could run with no key by following our own docs.
    try:
        import importlib.util as _ilu_gate
        _have_license_mod = _ilu_gate.find_spec("_license") is not None
    except (ImportError, ValueError):
        _have_license_mod = False
    _have_templates = template_dir.is_dir() and any(template_dir.glob("*.j2"))
    _license_skip = (
        not _have_license_mod
        and not _have_templates
        and os.environ.get("XALOQI_LICENSE_SKIP") == "1"
    )

    _lic_result = None
    if not _license_skip:
        try:
            import _license as _lic_mod
            _lic_result = _lic_mod.check()
        except ImportError:
            print(
                "╔══════════════════════════════════════════════════════════════════╗",
                file=sys.stderr,
            )
            print(
                "║  Xaloqi EDS — Commercial License Required                       ║",
                file=sys.stderr,
            )
            print(
                "╠══════════════════════════════════════════════════════════════════╣",
                file=sys.stderr,
            )
            print(
                "║  Code generation requires a Developer or Professional license.  ║",
                file=sys.stderr,
            )
            print(
                "║                                                                  ║",
                file=sys.stderr,
            )
            print(
                "║  Purchase at: https://xaloqi.com                                ║",
                file=sys.stderr,
            )
            print(
                "║                                                                  ║",
                file=sys.stderr,
            )
            print(
                "║  After purchase you will receive:                               ║",
                file=sys.stderr,
            )
            print(
                "║    • A license key (JWT)                                         ║",
                file=sys.stderr,
            )
            print(
                "║    • A ZIP containing the Jinja2 templates + _license.py         ║",
                file=sys.stderr,
            )
            print(
                "║                                                                  ║",
                file=sys.stderr,
            )
            print(
                "║  Activate: python3 tools/activate.py --key <YOUR_KEY>           ║",
                file=sys.stderr,
            )
            print(
                "╚══════════════════════════════════════════════════════════════════╝",
                file=sys.stderr,
            )
            sys.exit(1)

        # _license.py is present — act on the result.
        from _license import LicenseStatus

        if _lic_result.status == LicenseStatus.MISSING:
            print(f"\n✗  LICENSE KEY NOT FOUND\n\n{_lic_result.message}\n", file=sys.stderr)
            sys.exit(1)

        if _lic_result.status == LicenseStatus.INVALID:
            print(f"\n✗  INVALID LICENSE KEY\n\n{_lic_result.message}\n", file=sys.stderr)
            sys.exit(1)

        if _lic_result.status == LicenseStatus.EXPIRED:
            print(f"\n{_lic_result.message}\n", file=sys.stderr)
            sys.exit(1)

        if _lic_result.status == LicenseStatus.GRACE:
            print(_lic_result.message, file=sys.stderr)
            print()

        if _lic_result.status == LicenseStatus.OK:
            from _license import print_license_status
            print_license_status(_lic_result)
            print()

    # ── Step 1: Load ─────────────────────────────────────────────────────────
    cfg = load_config(config_path)
    # Counts only for the banner: a null/non-list section (e.g. `dtcs:` with
    # only comments) is reported by validate_config() below, not by a
    # TypeError here (EDS#532).
    did_count = _list_len(cfg.get("dids"))
    dtc_count = _list_len(cfg.get("dtcs"))
    print(f"[1/5] Config loaded  — {did_count} DID(s), {dtc_count} DTC(s).")

    # ── Step 2: Validate (Phase 2A) ──────────────────────────────────────────
    validate_config(cfg)
    print("[2/5] Base validation passed.")
    dtc_data = _dtc_data_layout(cfg)
    if dtc_data is not None:
        # [EDS#388] The pools are Kconfig-sized; the generated uds_init.c stops
        # the build (#error) if the configured values are smaller than these.
        print(f"[2/5] DTC records: {len(dtc_data['snapshots'])} snapshot, "
              f"{len(dtc_data['extdata'])} extended-data. The build needs "
              f"CONFIG_EDS_DTC_SNAPSHOT_POOL_BYTES>={dtc_data['snapshot_pool_bytes']}, "
              f"CONFIG_EDS_DTC_EXTDATA_POOL_BYTES>={dtc_data['extdata_pool_bytes']}, "
              f"CONFIG_EDS_DTC_CAPTURE_MAX_BYTES>={dtc_data['capture_bytes']}.")
        if dtc_data["stored_data"]:
            # [EDS#734] The third pool, sized the same way.
            print(f"[2/5] DTC stored data: {len(dtc_data['stored_data'])} record(s). "
                  "The build needs CONFIG_EDS_DTC_STORED_DATA_POOL_BYTES>="
                  f"{dtc_data['stored_data_pool_bytes']}.")
    dtc_aging = _dtc_aging(cfg)
    if dtc_aging is not None:
        # [EDS#827] Core owns status bits 1, 4, 5, 6 only in that build.
        print(f"[2/5] DTC operation cycles: {len(dtc_aging['thresholds'])} DTC(s) "
              "with an aging threshold. The build needs "
              "CONFIG_EDS_DTC_OPERATION_CYCLE=y.")
    roe = _roe(cfg)
    if roe is not None:
        # [EDS#828] The service and its settings are build options (core/uds_roe.h).
        print("[2/5] ResponseOnEvent (SID 0x86): on. The build needs "
              + ", ".join(_roe_kconfig_lines(roe)) + ".")
    fault_record = _fault_record(cfg)
    if fault_record is not None:
        # [EDS-toolchain#335] The switch depends on a devicetree node.
        halt = ", CONFIG_EDS_FAULT_RECORD_ON_FATAL_HALT=y" if fault_record["on_fatal"] == "halt" else ""
        print(f"[2/5] Fault record: DTC 0x{fault_record['dtc_code']:06X}. The build needs "
              f"CONFIG_EDS_FAULT_RECORD=y{halt} and the devicetree node eds_fault_record "
              "(boards/<board>/<board>_fault_record.overlay).")

    # ── Step 2B: Safety validation (Phase 3) ─────────────────────────────────
    if safety_wrappers:
        validate_safety_config(cfg, asil_level=asil_level)
        print(f"[2B]  EDS safety rules: passed (ASIL-{asil_level}-oriented checks).")

    if args.dry_run:
        print("\n[3/5] DRY RUN — skipping standard file generation.")
        print("[4/5] DRY RUN — skipping safety wrapper generation.")
        print("[4B]  DRY RUN — skipping test generation.")
        print("[4D]  DRY RUN — skipping SOVD CDA generation.")
        if args.description:
            build_description(cfg)      # builds in memory: a dry run still refuses what it would refuse
            print(f"[4E]  DRY RUN — description builds; not writing {DESCRIPTION_FILENAME}.")
        else:
            print("[4E]  DRY RUN — skipping description generation.")
        if odx_module is not None:
            odx_module.build_database(build_description(cfg))
            print("[4G]  DRY RUN — ODX database builds; not writing the .pdx.")
        print("[5/5] DRY RUN — skipping manifest.")
        print("\nDry run complete. Config is valid.")
        return

    # ── Step 2C: Never overwrite hand-written code ───────────────────────────
    # EDS#613: two examples kept 13 [APP HOOK] bodies in generated/, and a
    # regeneration replaced them with TODO stubs without a word.
    hooked = find_app_hook_targets(output_dir, test_gen=test_gen, sovd=args.sovd,
                                    description=args.description)
    if hooked and not args.force:
        names = "\n".join(f"         {p}" for p in hooked)
        _fatal(
            f"refusing to overwrite hand-written code: these files in {output_dir} "
            f"contain {APP_HOOK_MARKER} and this run would replace them:\n{names}\n"
            "       Move that code into your application and mark the DID or routine "
            "'source: app' (docs/INTEGRATION_GUIDE.md), or pass --force to "
            "overwrite it.",
            code=1,
        )
    if hooked:
        _warn(f"--force: overwriting {len(hooked)} file(s) containing {APP_HOOK_MARKER}.")

    # ── Step 3: Render standard files ────────────────────────────────────────
    print("[3/5] Rendering standard templates...")
    written = render_and_write(cfg, template_dir, output_dir)
    print(f"\n      {len(written)} standard file(s) written to {output_dir}")

    # ── Step 4: Render safety files (always) ─────────────────────────────────
    # safety_config.h / did_safety_wrappers.{h,c} are emitted on every run,
    # because uds_init.h includes safety_config.h and CMakeLists.txt compiles
    # did_safety_wrappers.c unconditionally. --safety-wrappers gates ASIL
    # validation *enforcement* (Step 2B above), not emission: omitting it used
    # to produce C that does not build, and on a regeneration left the
    # previous config's ASIL-B-oriented wrappers behind, wrapping DIDs that no longer
    # existed. 2026-09-19 campaign.
    safety_written = render_safety_wrappers(
        cfg, template_dir, output_dir, asil_level=asil_level
    )
    written.extend(safety_written)
    if safety_wrappers:
        print(f"[4/5] Rendering ASIL-{asil_level}-oriented safety wrapper files...")
        print(f"\n      {len(safety_written)} safety file(s) written to {output_dir}")
    else:
        print(f"[4/5] {len(safety_written)} safety file(s) written "
              f"(ASIL-{asil_level} macros); validation not enforced "
              f"— pass --safety-wrappers to enforce it.")

    # ── Step 4C: Routine handler generation (always) ────────────────────────
    routine_written = render_routine_handlers(cfg, template_dir, output_dir)
    written.extend(routine_written)
    routine_count = len(cfg.get('routines', []) or [])
    print(f"[4C] {len(routine_written)} routine handler file(s) written "
          f"({routine_count} routine(s)).")

    # ── Step 4D: SOVD CDA generation (--sovd) ───────────────────────────────
    if args.sovd:
        print("[4D] Generating SOVD CDA (--sovd)...")
        sovd_path = render_sovd_cda(cfg, output_dir)
        written.append(sovd_path)
        print(f"\n      SOVD CDA written: {output_dir / 'sovd_cda.json'}")
    else:
        print("[4D] SOVD CDA skipped (pass --sovd to enable).")

    # ── Step 4E: machine-readable description (--description) ───────────────
    if args.description:
        print("[4E] Generating the machine-readable description (--description)...")
        description_path = render_description(cfg, output_dir)
        written.append(description_path)
    else:
        print("[4E] Description skipped (pass --description to enable).")

    # ── Step 4G: ODX-D export generated with odxtools (--odx) ───────────────
    if odx_module is not None:
        print("[4G] Generating the ODX-D export with odxtools (--odx)...")
        written.append(render_odx(cfg, output_dir, odx_module))
    else:
        print("[4G] ODX export skipped (pass --odx to enable).")

    # ── Step 4B: Test generation (Phase 4, optional) ────────────────────────
    if test_gen:
        print("[4B] Generating integration tests (Phase 4)...")
        try:
            # Import testgen lazily — not required for C-only generation
            _tg_dir = Path(__file__).parent
            import importlib.util as _ilu
            _spec = _ilu.spec_from_file_location("testgen", _tg_dir / "testgen.py")
            _testgen = _ilu.module_from_spec(_spec)  # type: ignore[arg-type]
            _spec.loader.exec_module(_testgen)        # type: ignore[union-attr]
            test_written = _testgen.generate_tests(cfg, template_dir, output_dir)
            written.extend(test_written)
            print(f"\n      {len(test_written)} test file(s) written to {output_dir / 'tests'}")
            print(f"\n      Run: cd {output_dir / 'tests'} && pytest . -v")
        except Exception as exc:
            # [MED-2 FIX] --test-gen was explicitly requested; silently swallowing
            # this exception with _warn() allowed codegen to exit 0 even when zero
            # test files were produced.  CI then passed the 'Run code generation'
            # step while the subsequent 'Verify test files generated' step was the
            # only guard — a single-point-of-failure that a truncated traceback or
            # a missing testgen.py could defeat.
            #
            # Now _fatal() with code=3 (consistent with Jinja2 render failures):
            #   - Fails the codegen step itself, not a later verification step.
            #   - Prints the full exception so the root cause is immediately visible
            #     in the CI log without needing to inspect generated/ for missing files.
            #   - Prevents any C source files written in earlier steps from being
            #     committed or used without the accompanying test suite.
            #
            # RECOVERY: fix the exception reported below, then re-run codegen.
            # Common causes:
            #   - tools/testgen.py missing or has a syntax error
            #   - A Jinja2 test template (tools/templates/test_*.j2) is missing
            #   - An undefined variable in a test template (StrictUndefined)
            #   - generate_tests() raised due to an unexpected YAML field
            import traceback as _tb
            _tb.print_exc(file=__import__('sys').stderr)
            _fatal(
                f"[MED-2] Test generation failed with --test-gen explicitly requested. "
                f"Exception: {type(exc).__name__}: {exc}  "
                "No test files were written. "
                "Fix the error above and re-run codegen. "
                "See RECOVERY comment in tools/codegen.py Step 4B for common causes.",
                code=3,
            )
    else:
        print("[4B] Test generation skipped (pass --test-gen to enable).")

    # ── Step 4F: GUI TypeScript catalog (--gui-types) ─────────────────────────
    if gui_types and not args.dry_run:
        print("[4F] Generating GUI TypeScript catalog (--gui-types)...")
        _gui_out_default = output_dir.parent / "gui" / "src" / "generated"
        _gui_out_dir = Path(args.gui_out).resolve() if args.gui_out else _gui_out_default
        gui_written = generate_gui_types(cfg, _gui_out_dir)
        written.extend(gui_written)
        print(f"\n      {len(gui_written)} GUI catalog file(s) written to {_gui_out_dir}")
        print(f"\n      Import: import {{ DID_CATALOG, ROUTINE_CATALOG }} from '../generated/catalog';")
    elif gui_types and args.dry_run:
        print("[4F] GUI TypeScript catalog skipped (dry-run).")
    else:
        print("[4F] GUI TypeScript catalog skipped (pass --gui-types to enable).")

    # ── Step 4E: Reconcile the output directory ──────────────────────────────
    # Remove what a previous run generated here and this run did not, so the
    # directory is a description of this configuration and nothing else.
    pruned = reconcile_output_dir(written, output_dir)
    if pruned:
        print(f"[4E] {len(pruned)} stale generated file(s) removed "
              f"(not produced by this configuration):")
        for p in sorted(pruned):
            print(f"  [DEL]    {p}")
    else:
        print("[4E] No stale generated files to remove.")

    # ── Step 5: Manifest ──────────────────────────────────────────────────────
    if not args.no_manifest:
        print("[5/5] Writing manifest...")
        write_manifest(
            written,
            config_path,
            output_dir,
            safety_enabled=safety_wrappers,
            asil_level=asil_level,
        )
    else:
        # Any existing manifest is deliberately left in place. --no-manifest is
        # what EDS-toolchain's example-* CI jobs regenerate with, against an EDS
        # checkout where three examples carry a *committed* manifest; deleting
        # one there would dirty the working tree and fail a freshness check.
        # Reconciliation above already used it, and re-reading it on a later run
        # is idempotent — it can only name files this configuration no longer
        # produces.
        print("[5/5] Manifest skipped (--no-manifest); "
              "existing manifest left untouched.")

    print()
    print("=" * 72)
    print("  Generation complete.")
    print("=" * 72)
    if test_gen:
        print()
        print(f"  Run tests: cd {output_dir / 'tests'} && pytest . -v")


if __name__ == "__main__":
    main()
