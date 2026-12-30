# =============================================================================
# GENERATED — do NOT edit manually.
# Regenerate: python3 tools/codegen.py --config <yaml> --out generated/ --test-gen
#
# ECU       : RobotJointController
# Version   : 1.0.0
# Generated : 2026-12-30T17:57:46Z
#
# PURPOSE: Operation cycles and DTC aging (Xaloqi/EDS#827), for each DTC with
#          an aging_threshold. The test plays the fault monitor and starts the
#          cycles (the dtc_monitor fixture: the simulator's model, or the
#          compiled harness through its control frames), then reads the result
#          over UDS:
#   - confirmedDTC clears after `threshold` tested, passed cycles; bit 5 stays
#   - the aging counter (an aging_counter extended-data record) counts them
#     and holds at the threshold
#   - a failure resets the counter, also once the DTC is no longer confirmed
#   - a cycle the monitor did not test does not count
#   - no cycle starts and no report lands while ControlDTCSetting is off
#   - ClearDiagnosticInformation zeroes the counter
#
# Aging is this ECU's choice, set in its YAML; the status bits follow
# ISO 14229-1:2026 Annex D. On a real ECU (--can-interface socketcan etc.)
# these tests skip: its own monitor reports, not the test.
#
# Run:  pytest generated/tests/test_dtc_aging.py -v
# =============================================================================

from __future__ import annotations

from typing import Optional

import pytest

#: (DTC code, aging threshold, aging-counter record number or None)
AGING_DTCS = [
    (0xA00101, 3, 0x02),
    (0xD00100, 3, 0x02),
]

_TEST_FAILED      = 0x01
_TEST_FAILED_TOC  = 0x02
_PENDING          = 0x04
_CONFIRMED        = 0x08
_FAILED_SINCE_CLR = 0x20
_NOT_TESTED_TOC   = 0x40
_OK                 = 0x00
_CONDITIONS_NOT_MET = 0x55


def _status(bus, code: int) -> int:
    rsp = bus.request(bytes([0x19, 0x0A]))
    assert rsp is not None and rsp[:2] == bytes([0x59, 0x0A]), rsp
    for i in range(3, len(rsp) - 3, 4):
        if int.from_bytes(rsp[i:i + 3], 'big') == code:
            return rsp[i + 3]
    raise AssertionError(f"DTC {code:06X} not in 19 0A: {rsp.hex()}")


def _counter(bus, code: int, rec: Optional[int]) -> Optional[int]:
    """The aging counter from 19 06 <DTC> <record>, or None without such a record."""
    if rec is None:
        return None
    rsp = bus.request(bytes([0x19, 0x06]) + code.to_bytes(3, 'big') + bytes([rec]))
    assert rsp is not None and rsp[:5] == bytes([0x59, 0x06]) + code.to_bytes(3, 'big'), rsp
    assert len(rsp) == 8 and rsp[6] == rec, f"19 06 record {rec:02X}: {rsp.hex()}"
    return rsp[7]


def _listed(bus, mask: int, code: int) -> bool:
    rsp = bus.request(bytes([0x19, 0x02, mask]))
    assert rsp is not None and rsp[:2] == bytes([0x59, 0x02]), rsp
    return any(int.from_bytes(rsp[i:i + 3], 'big') == code for i in range(3, len(rsp) - 3, 4))


def _report(bus, mon, code: int, failed: bool, confirm: bool = True) -> None:
    """One monitor report, as dtc_database_update_status() makes it: a failure
    sets testFailed + pendingDTC (+ confirmedDTC), a pass clears testFailed."""
    s = _status(bus, code)
    s = (s | _TEST_FAILED | _PENDING | (_CONFIRMED if confirm else 0)) if failed else (s & ~_TEST_FAILED)
    assert mon.set_dtc_status(code, s & 0xFF) == _OK


def _cycle(mon) -> None:
    assert mon.operation_cycle() == _OK


def _clear(bus) -> None:
    assert bus.request(bytes([0x14, 0xFF, 0xFF, 0xFF])) == bytes([0x54])


def _fail_and_confirm(bus, mon, code: int) -> None:
    """From a clear: one failing cycle, then the next cycle opens."""
    _clear(bus)
    _cycle(mon)
    _report(bus, mon, code, failed=True)
    assert _status(bus, code) & (_TEST_FAILED_TOC | _FAILED_SINCE_CLR | _NOT_TESTED_TOC) == \
        _TEST_FAILED_TOC | _FAILED_SINCE_CLR, "core derives bits 1 and 5, clears bit 6"
    _cycle(mon)


@pytest.mark.parametrize("code,threshold,rec", AGING_DTCS, ids=[f"{c:06X}" for c, _, _ in AGING_DTCS])
def test_ages_after_threshold_passing_cycles(uds_bus, dtc_monitor, code, threshold, rec):
    _fail_and_confirm(uds_bus, dtc_monitor, code)
    assert _counter(uds_bus, code, rec) in (0, None)
    for n in range(1, threshold + 1):
        assert _status(uds_bus, code) & _CONFIRMED, f"confirmed before passing cycle {n}"
        _report(uds_bus, dtc_monitor, code, failed=False)
        _cycle(dtc_monitor)
        assert _counter(uds_bus, code, rec) in (n, None)
        if n == 1:
            assert not _status(uds_bus, code) & _PENDING, "pendingDTC clears after a tested, passed cycle"
    st = _status(uds_bus, code)
    assert not st & _CONFIRMED, f"aged after {threshold} cycles: {st:02X}"
    assert st & _FAILED_SINCE_CLR, "testFailedSinceLastClear stays"
    assert not _listed(uds_bus, _CONFIRMED, code)
    assert _listed(uds_bus, _FAILED_SINCE_CLR, code)
    # One more passing cycle: the counter holds at the threshold.
    _report(uds_bus, dtc_monitor, code, failed=False)
    _cycle(dtc_monitor)
    assert _counter(uds_bus, code, rec) in (threshold, None)


@pytest.mark.parametrize("code,threshold,rec", AGING_DTCS, ids=[f"{c:06X}" for c, _, _ in AGING_DTCS])
def test_failure_resets_the_counter(uds_bus, dtc_monitor, code, threshold, rec):
    if rec is None:
        pytest.skip("no aging_counter extended-data record to read the counter from")
    _fail_and_confirm(uds_bus, dtc_monitor, code)
    _report(uds_bus, dtc_monitor, code, failed=False)
    _cycle(dtc_monitor)
    assert _counter(uds_bus, code, rec) == 1
    _report(uds_bus, dtc_monitor, code, failed=True)
    _cycle(dtc_monitor)
    assert _counter(uds_bus, code, rec) == 0


@pytest.mark.parametrize("code,threshold,rec", AGING_DTCS, ids=[f"{c:06X}" for c, _, _ in AGING_DTCS])
def test_failure_resets_the_counter_of_an_aged_dtc(uds_bus, dtc_monitor, code, threshold, rec):
    if rec is None:
        pytest.skip("no aging_counter extended-data record to read the counter from")
    _fail_and_confirm(uds_bus, dtc_monitor, code)
    for _ in range(threshold):
        _report(uds_bus, dtc_monitor, code, failed=False)
        _cycle(dtc_monitor)
    assert not _status(uds_bus, code) & _CONFIRMED
    assert _counter(uds_bus, code, rec) == threshold
    _report(uds_bus, dtc_monitor, code, failed=True, confirm=False)
    _cycle(dtc_monitor)
    assert _counter(uds_bus, code, rec) == 0


@pytest.mark.parametrize("code,threshold,rec", AGING_DTCS, ids=[f"{c:06X}" for c, _, _ in AGING_DTCS])
def test_untested_cycle_does_not_count(uds_bus, dtc_monitor, code, threshold, rec):
    _fail_and_confirm(uds_bus, dtc_monitor, code)
    for _ in range(threshold + 1):
        _cycle(dtc_monitor)                    # no report: bit 6 stays set
    assert _status(uds_bus, code) & _CONFIRMED, "untested cycles do not age a DTC"
    assert _counter(uds_bus, code, rec) in (0, None)


@pytest.mark.parametrize("code,threshold,rec", AGING_DTCS[:1], ids=[f"{c:06X}" for c, _, _ in AGING_DTCS[:1]])
def test_nothing_moves_while_dtc_setting_is_off(uds_bus, dtc_monitor, code, threshold, rec):
    _fail_and_confirm(uds_bus, dtc_monitor, code)
    before = _status(uds_bus, code)
    assert uds_bus.request(bytes([0x10, 0x03]))[:2] == bytes([0x50, 0x03])
    try:
        assert uds_bus.request(bytes([0x85, 0x02])) == bytes([0xC5, 0x02])
        assert dtc_monitor.operation_cycle() == _CONDITIONS_NOT_MET
        assert dtc_monitor.set_dtc_status(code, before & ~_TEST_FAILED & 0xFF) == _CONDITIONS_NOT_MET
        assert _status(uds_bus, code) == before
    finally:
        uds_bus.request(bytes([0x85, 0x01]))
        uds_bus.request(bytes([0x10, 0x01]))
    _cycle(dtc_monitor)


@pytest.mark.parametrize("code,threshold,rec", AGING_DTCS, ids=[f"{c:06X}" for c, _, _ in AGING_DTCS])
def test_clear_zeroes_the_counter(uds_bus, dtc_monitor, code, threshold, rec):
    if rec is None:
        pytest.skip("no aging_counter extended-data record to read the counter from")
    _fail_and_confirm(uds_bus, dtc_monitor, code)
    _report(uds_bus, dtc_monitor, code, failed=False)
    _cycle(dtc_monitor)
    assert _counter(uds_bus, code, rec) == 1
    _clear(uds_bus)
    assert _counter(uds_bus, code, rec) == 0
    assert _status(uds_bus, code) == 0x50
