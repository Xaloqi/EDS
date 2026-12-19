# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#766] A CAN ID above 0x7FF is refused by codegen.

Until 29-bit support lands (docs/INTEGRATION_GUIDE.md §1.2: out of scope), a
29-bit ID built, produced a "configure the controller" warning, and the ECU
answered nothing: ISO-TP never sets the extended-ID flag on a frame it sends
and the Zephyr filters are standard-ID filters. The refusal names the guide.
"""

import importlib.util
import sys
from pathlib import Path

import pytest

_TOOLS = Path(__file__).resolve().parent.parent / "tools"
sys.path.insert(0, str(_TOOLS))
_spec = importlib.util.spec_from_file_location("codegen_29bit_under_test", _TOOLS / "codegen.py")
codegen = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(codegen)

_VALID = {
    "schema_version": 1,
    "metadata": {"ecu_name": "Wide29", "version": "1.0.0"},
    "timing": {"p2_server_max_ms": 25, "p2_star_server_max_ms": 5000,
               "s3_server_timeout_ms": 5000},
    "dids": [{"id": "0xF190", "name": "VIN", "data_length": 17, "access": ["read"],
              "min_session": "default", "read_security_level": 0,
              "write_security_level": 0}],
    "dtcs": [],
}
_BASE = {"rx_can_id": "0x7E0", "tx_can_id": "0x7E8"}


def test_11bit_ids_still_pass():
    codegen.validate_config({**_VALID, "can": {**_BASE, "functional_rx_can_id": "0x7DF"}})
    codegen.validate_config({**_VALID, "can": {"rx_can_id": "0x7FF", "tx_can_id": "0x7FE"}})


@pytest.mark.parametrize("field,value", [
    ("rx_can_id", "0x18DA01F1"),
    ("tx_can_id", "0x18DAF101"),
    ("functional_rx_can_id", "0x18DB33F1"),
    ("periodic_tx_can_id", "0x18DAFEF1"),
    ("rx_can_id", "0x800"),          # the first 29-bit value
])
def test_29bit_id_is_refused(field, value, capsys):
    can = {**_BASE, field: value}
    with pytest.raises(SystemExit):
        codegen.validate_config({**_VALID, "can": can})
    err = capsys.readouterr().err
    assert "29-bit CAN IDs are not supported" in err
    assert f"can.{field}" in err
    assert "INTEGRATION_GUIDE" in err


def test_malformed_and_out_of_range_still_report_their_own_error(capsys):
    with pytest.raises(SystemExit):
        codegen.validate_config({**_VALID, "can": {**_BASE, "rx_can_id": "0x20000000"}})
    assert "exceeds maximum 29-bit CAN ID" in capsys.readouterr().err
