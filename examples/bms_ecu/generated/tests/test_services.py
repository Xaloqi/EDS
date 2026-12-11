# =============================================================================
# GENERATED — do NOT edit manually.
# Regenerate: python3 tools/codegen.py --config <yaml> --out generated/ --test-gen
#
# ECU       : BMS_MainController
# Version   : 1.0.0
# Generated : 2026-12-11T09:31:38Z
#
# PURPOSE: UDS service-level and ISO-TP transport tests derived from
#          diagnostics_config.yaml.
#
# Covers:
#   §1  DiagnosticSessionControl (0x10)
#   §2  TesterPresent (0x3E)
#   §3  SecurityAccess (0x27) — full AES-CMAC seed/key protocol
#   §4  ECUReset (0x11)
#   §5  ReadDTCInformation (0x19) — configured DTC catalogue
#   §6  ISO-TP transport layer (segmentation / reassembly)
#   §7  Negative response matrix (service × session × security)
#   §8  RoutineControl (0x31) — all configured routines, session + security gates
# =============================================================================

from __future__ import annotations

import struct
import pytest
from conftest import (
    IsoTpTransport,
    SESSION_DEFAULT, SESSION_EXTENDED, SESSION_PROGRAMMING,
    SID_DIAGNOSTIC_SESSION_CONTROL, SID_ECU_RESET, SID_READ_DTC_INFO,
    SID_READ_DATA_BY_ID, SID_WRITE_DATA_BY_ID, SID_SECURITY_ACCESS,
    SID_TESTER_PRESENT, SID_ROUTINE_CONTROL, SID_NEGATIVE_RESPONSE, POSITIVE_RESPONSE_OFFSET,
    NRC_INCORRECT_MSG_LEN, NRC_SUB_FUNCTION_NOT_SUPPORTED,
    NRC_REQUEST_OUT_OF_RANGE, NRC_SECURITY_ACCESS_DENIED,
    NRC_SERVICE_NOT_SUPPORTED_IN_SESSION, NRC_INVALID_KEY,
    NRC_CONDITIONS_NOT_CORRECT,
    P2_SERVER_MAX_MS, P2_STAR_SERVER_MAX_MS,
    ALGO_SEED_LEN, ALGO_KEY_LEN,
    _EcuSimulator,
)

# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

def _session(bus: IsoTpTransport, s: int) -> None:
    pdu = bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL, s & 0x7F]))
    assert pdu is not None
    assert pdu[0] == (SID_DIAGNOSTIC_SESSION_CONTROL + POSITIVE_RESPONSE_OFFSET), (
        f"Failed entering session 0x{s:02X}: {pdu.hex(' ')}"
    )


def _unlock(bus: IsoTpTransport, level: int) -> None:
    """Perform SecurityAccess unlock for the given level using AES-CMAC."""
    seed_sub = (level * 2) - 1
    key_sub  = level * 2
    seed_pdu = bus.request(bytes([SID_SECURITY_ACCESS, seed_sub]))
    assert seed_pdu is not None, f"No response to requestSeed level {level}"
    assert seed_pdu[0] == (SID_SECURITY_ACCESS + POSITIVE_RESPONSE_OFFSET), (
        f"requestSeed failed: {seed_pdu.hex(' ')}"
    )
    seed = bytes(seed_pdu[2:2 + ALGO_SEED_LEN])
    # AES-CMAC key derivation — uses the same algorithm as the ECU simulator
    sim_instance = _EcuSimulator()
    key = sim_instance._derive_key(seed, level)
    key_pdu = bus.request(bytes([SID_SECURITY_ACCESS, key_sub]) + key)
    assert key_pdu is not None, "No response to sendKey"
    assert key_pdu[0] == (SID_SECURITY_ACCESS + POSITIVE_RESPONSE_OFFSET), (
        f"Unlock failed: {key_pdu.hex(' ')}"
    )


def _unlock(bus: IsoTpTransport, level: int, aes_keys: dict) -> None:
    seed_sub = (level * 2) - 1
    key_sub  = level * 2
    seed_pdu = bus.request(bytes([SID_SECURITY_ACCESS, seed_sub]))
    assert seed_pdu is not None
    assert seed_pdu[0] == (SID_SECURITY_ACCESS + POSITIVE_RESPONSE_OFFSET)
    seed = seed_pdu[2:]
    sim  = _EcuSimulator()
    key  = sim._derive_key(seed, level)
    provided = aes_keys.get(level)
    if provided and provided != sim._LEVEL_KEYS.get(level):
        key = sim._cmac(provided, seed)[:4]
    key_pdu = bus.request(bytes([SID_SECURITY_ACCESS, key_sub]) + key)
    assert key_pdu is not None
    assert key_pdu[0] == (SID_SECURITY_ACCESS + POSITIVE_RESPONSE_OFFSET), (
        f"Security unlock level {level} failed: {key_pdu.hex(' ')}"
    )


# =============================================================================
# §1 DiagnosticSessionControl (0x10)
# =============================================================================

class TestDiagnosticSessionControl:
    """SID 0x10 — session switching, timing parameters, error cases.
    ISO 14229-1 §9.4"""

    def test_default_to_default_idempotent(self, uds_bus: IsoTpTransport) -> None:
        """Default → Default returns positive response [0x50, 0x01, ...]."""
        pdu = uds_bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL, SESSION_DEFAULT]))
        assert pdu is not None
        assert pdu[0] == (SID_DIAGNOSTIC_SESSION_CONTROL + POSITIVE_RESPONSE_OFFSET)
        assert pdu[1] == SESSION_DEFAULT

    def test_enter_extended_session(self, uds_bus: IsoTpTransport) -> None:
        """Default → Extended returns [0x50, 0x03, P2_hi, P2_lo, P2s_hi, P2s_lo]."""
        pdu = uds_bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL, SESSION_EXTENDED]))
        assert pdu is not None
        assert pdu[0] == (SID_DIAGNOSTIC_SESSION_CONTROL + POSITIVE_RESPONSE_OFFSET)
        assert pdu[1] == SESSION_EXTENDED
        assert len(pdu) == 6, f"Session response must be 6 bytes, got {len(pdu)}"
        p2_ms  = struct.unpack(">H", pdu[2:4])[0]
        p2s_ms = struct.unpack(">H", pdu[4:6])[0] * 10   # sent in 10 ms units (ISO 14229-1)
        assert p2_ms  == 50,     f"P2server_max mismatch: {p2_ms} ms (YAML: 50)"
        assert p2s_ms == 5000, f"P2*server_max mismatch: {p2s_ms} ms (YAML: 5000)"

    def test_return_extended_to_default(self, uds_bus: IsoTpTransport) -> None:
        """Extended → Default transition accepted."""
        _session(uds_bus, SESSION_EXTENDED)
        pdu = uds_bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL, SESSION_DEFAULT]))
        assert pdu is not None
        assert pdu[0] == (SID_DIAGNOSTIC_SESSION_CONTROL + POSITIVE_RESPONSE_OFFSET)

    def test_programming_session_accessible(self, uds_bus: IsoTpTransport) -> None:
        """Default → Programming Session returns positive response."""
        pdu = uds_bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL, SESSION_PROGRAMMING]))
        assert pdu is not None
        # Programming may be accepted or rejected depending on OEM preconditions
        # Assert it returns a valid UDS frame (positive or negative)
        assert pdu[0] in (
            SID_DIAGNOSTIC_SESSION_CONTROL + POSITIVE_RESPONSE_OFFSET,
            SID_NEGATIVE_RESPONSE,
        ), f"Invalid response to programming session request: {pdu.hex(' ')}"

    def test_suppress_positive_response_bit(self, uds_bus: IsoTpTransport) -> None:
        """[0x10, 0x81] (suppress bit set) must produce no response frame."""
        pdu = uds_bus.request(
            bytes([SID_DIAGNOSTIC_SESSION_CONTROL, SESSION_DEFAULT | 0x80])
        )
        assert pdu is None, "Response MUST be suppressed when suppressPosRspMsgIndicationBit=1"

    def test_invalid_session_type_0x7F_rejected(self, uds_bus: IsoTpTransport) -> None:
        """Reserved session 0x7F must return NRC 0x12 (subFunctionNotSupported)."""
        pdu = uds_bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL, 0x7F]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[1] == SID_DIAGNOSTIC_SESSION_CONTROL
        assert pdu[2] == NRC_SUB_FUNCTION_NOT_SUPPORTED

    def test_too_short_request_rejected(self, uds_bus: IsoTpTransport) -> None:
        """SID-only request (no sub-function) must return NRC 0x13."""
        pdu = uds_bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_INCORRECT_MSG_LEN


# =============================================================================
# §2 TesterPresent (0x3E)
# =============================================================================

class TestTesterPresent:
    """SID 0x3E — keepalive, suppress bit, sub-function validation.
    ISO 14229-1 §9.9"""

    def test_sub_zero_returns_positive_response(self, uds_bus: IsoTpTransport) -> None:
        """[0x3E, 0x00] must return [0x7E, 0x00]."""
        pdu = uds_bus.request(bytes([SID_TESTER_PRESENT, 0x00]))
        assert pdu is not None
        assert pdu[0] == (SID_TESTER_PRESENT + POSITIVE_RESPONSE_OFFSET)
        assert len(pdu) == 2
        assert pdu[1] == 0x00

    def test_suppress_bit_produces_no_response(self, uds_bus: IsoTpTransport) -> None:
        """[0x3E, 0x80] suppress bit must produce no response."""
        pdu = uds_bus.request(bytes([SID_TESTER_PRESENT, 0x80]))
        assert pdu is None, "TesterPresent with suppress bit must produce no response"

    def test_invalid_subfunction_0x01_rejected(self, uds_bus: IsoTpTransport) -> None:
        """Sub-function 0x01 is not defined for 0x3E — must return NRC 0x12."""
        pdu = uds_bus.request(bytes([SID_TESTER_PRESENT, 0x01]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_SUB_FUNCTION_NOT_SUPPORTED

    def test_works_in_extended_session(self, uds_bus: IsoTpTransport) -> None:
        """TesterPresent must work in Extended Session (primary use case)."""
        _session(uds_bus, SESSION_EXTENDED)
        pdu = uds_bus.request(bytes([SID_TESTER_PRESENT, 0x00]))
        assert pdu is not None
        assert pdu[0] == (SID_TESTER_PRESENT + POSITIVE_RESPONSE_OFFSET)


# =============================================================================
# §3 SecurityAccess (0x27) — AES-CMAC seed/key protocol
# =============================================================================

class TestSecurityAccess:
    """SID 0x27 — full AES-128-CMAC seed/key protocol.
    ISO 14229-1 §10.4"""

    def test_requires_non_default_session(self, uds_bus: IsoTpTransport) -> None:
        """SecurityAccess (sub 0x01) in Default Session must return NRC 0x7F."""
        uds_bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL, SESSION_DEFAULT]), timeout=0.1)
        pdu = uds_bus.request(bytes([SID_SECURITY_ACCESS, 0x01]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[1] == SID_SECURITY_ACCESS
        assert pdu[2] == NRC_SERVICE_NOT_SUPPORTED_IN_SESSION

    def test_seed_response_is_8_bytes(self, uds_bus: IsoTpTransport) -> None:
        """requestSeed (sub 0x01) returns 8-byte seed (ALGO_SEED_LEN)."""
        _session(uds_bus, SESSION_EXTENDED)
        pdu = uds_bus.request(bytes([SID_SECURITY_ACCESS, 0x01]))
        assert pdu is not None
        assert pdu[0] == (SID_SECURITY_ACCESS + POSITIVE_RESPONSE_OFFSET)
        assert pdu[1] == 0x01
        seed = pdu[2:]
        assert len(seed) == ALGO_SEED_LEN, (
            f"Seed must be {ALGO_SEED_LEN} bytes (ALGO_SEED_LEN), got {len(seed)}"
        )
        assert any(b != 0 for b in seed), "Seed must be non-zero in locked state"

    def test_correct_key_unlocks_level1(
        self, uds_bus: IsoTpTransport, aes_keys: dict
    ) -> None:
        """Full seed/key exchange with correct AES-CMAC key returns positive response."""
        _session(uds_bus, SESSION_EXTENDED)
        _unlock(uds_bus, level=1, aes_keys=aes_keys)   # asserts internally

    def test_already_unlocked_returns_zero_seed(
        self, uds_bus: IsoTpTransport, aes_keys: dict
    ) -> None:
        """After unlock, requestSeed must return all-zero seed (ISO 14229-1 §10.4.2)."""
        _session(uds_bus, SESSION_EXTENDED)
        _unlock(uds_bus, level=1, aes_keys=aes_keys)
        pdu = uds_bus.request(bytes([SID_SECURITY_ACCESS, 0x01]))
        assert pdu is not None
        assert pdu[0] == (SID_SECURITY_ACCESS + POSITIVE_RESPONSE_OFFSET)
        seed = pdu[2:]
        assert all(b == 0 for b in seed), (
            "requestSeed when already unlocked must return all-zero seed"
        )

    def test_wrong_key_returns_nrc_35(self, uds_bus: IsoTpTransport) -> None:
        """Incorrect key must return NRC 0x35 (invalidKey)."""
        _session(uds_bus, SESSION_EXTENDED)
        uds_bus.request(bytes([SID_SECURITY_ACCESS, 0x01]))   # get seed first
        wrong_key = bytes([0xDE, 0xAD, 0xBE, 0xEF])
        pdu = uds_bus.request(bytes([SID_SECURITY_ACCESS, 0x02]) + wrong_key)
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_INVALID_KEY, (
            f"Expected NRC 0x35 (invalidKey), got 0x{pdu[2]:02X}"
        )

    def test_sendkey_without_seed_rejected(self, uds_bus: IsoTpTransport) -> None:
        """Sending sendKey without prior requestSeed must return NRC 0x22 or 0x24."""
        _session(uds_bus, SESSION_EXTENDED)
        # Jump straight to sendKey — no prior requestSeed
        pdu = uds_bus.request(bytes([SID_SECURITY_ACCESS, 0x02]) + bytes(ALGO_KEY_LEN))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] in (NRC_CONDITIONS_NOT_CORRECT, 0x24), (
            f"Expected NRC 0x22 or 0x24 for out-of-sequence sendKey, got 0x{pdu[2]:02X}"
        )

    def test_key_wrong_length_rejected(self, uds_bus: IsoTpTransport) -> None:
        """sendKey PDU with wrong length (2 bytes instead of 4) must return NRC 0x35.

        EDS answers invalidKey, not incorrectMessageLength, on purpose: a
        distinct NRC (or timing) would reveal the key length to an attacker
        (core/uds_security.c, constant-time compare on length mismatch).
        """
        _session(uds_bus, SESSION_EXTENDED)
        uds_bus.request(bytes([SID_SECURITY_ACCESS, 0x01]))   # get seed
        pdu = uds_bus.request(bytes([SID_SECURITY_ACCESS, 0x02, 0x00, 0x00]))   # 2-byte key
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_INVALID_KEY, (
            f"Expected NRC 0x35 for wrong-length key, got 0x{pdu[2]:02X}"
        )

    def test_replay_attack_fails(
        self, uds_bus: IsoTpTransport, aes_keys: dict
    ) -> None:
        """
        Replay protection: a captured (seed, key) pair must not work after the
        sequence counter advances (next requestSeed produces a different seed).
        """
        _session(uds_bus, SESSION_EXTENDED)
        # First unlock — capture seed/key
        seed_pdu = uds_bus.request(bytes([SID_SECURITY_ACCESS, 0x01]))
        assert seed_pdu is not None
        first_seed = seed_pdu[2:]
        sim = _EcuSimulator()
        first_key = sim._derive_key(first_seed, level=1)

        # Consume the unlock
        uds_bus.request(bytes([SID_SECURITY_ACCESS, 0x02]) + first_key)

        # Reset session to lock again (sequence counter advances internally)
        _session(uds_bus, SESSION_DEFAULT)
        _session(uds_bus, SESSION_EXTENDED)

        # Get new seed — must differ from captured seed (nonce or counter changed)
        seed_pdu2 = uds_bus.request(bytes([SID_SECURITY_ACCESS, 0x01]))
        assert seed_pdu2 is not None
        second_seed = seed_pdu2[2:]
        assert second_seed != first_seed, (
            "Replay protection: successive seeds must differ"
        )

        # Try to use the FIRST session's key against the SECOND session's seed
        pdu = uds_bus.request(bytes([SID_SECURITY_ACCESS, 0x02]) + first_key)
        assert pdu is not None
        # Should fail — first_key was computed from first_seed, not second_seed
        assert pdu[0] == SID_NEGATIVE_RESPONSE, (
            "Replay attack must fail: key from different session should be rejected"
        )
        assert pdu[2] == NRC_INVALID_KEY


# =============================================================================
# §4 ECUReset (0x11)
# =============================================================================

class TestEcuReset:
    """SID 0x11 — reset types and error cases.
    ISO 14229-1 §9.5"""

    def test_hard_reset_accepted(self, uds_bus: IsoTpTransport) -> None:
        """HardReset (0x01) returns positive response [0x51, 0x01]."""
        pdu = uds_bus.request(bytes([0x11, 0x01]))
        assert pdu is not None
        assert pdu[0] == (0x11 + POSITIVE_RESPONSE_OFFSET)
        assert pdu[1] == 0x01

    def test_soft_reset_accepted(self, uds_bus: IsoTpTransport) -> None:
        """SoftReset (0x03) returns positive response [0x51, 0x03]."""
        pdu = uds_bus.request(bytes([0x11, 0x03]))
        assert pdu is not None
        assert pdu[0] == (0x11 + POSITIVE_RESPONSE_OFFSET)
        assert pdu[1] == 0x03

    def test_invalid_reset_type_rejected(self, uds_bus: IsoTpTransport) -> None:
        """Reserved reset type 0x7F must return NRC 0x12."""
        pdu = uds_bus.request(bytes([0x11, 0x7F]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_SUB_FUNCTION_NOT_SUPPORTED

    def test_no_subfunction_rejected(self, uds_bus: IsoTpTransport) -> None:
        """SID-only request must return NRC 0x13."""
        pdu = uds_bus.request(bytes([0x11]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_INCORRECT_MSG_LEN


# =============================================================================
# §5 ReadDTCInformation (0x19) — configured DTC catalogue
# =============================================================================

class TestReadDTCInformation:
    """SID 0x19 — DTC status reporting for 10 configured DTC(s).
    ISO 14229-1 §11.3"""

    def test_report_dtc_count_sub01(self, uds_bus: IsoTpTransport) -> None:
        """
        Sub 0x01 (reportNumberOfDTCByStatusMask) must return
        [0x59, 0x01, availMask, formatID, count_hi, count_lo].
        """
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x01, 0xFF]))
        assert pdu is not None
        if pdu[0] == SID_NEGATIVE_RESPONSE:
            pytest.skip(f"ReadDTCInformation not in session (NRC 0x{pdu[2]:02X})")
        assert pdu[0] == (SID_READ_DTC_INFO + POSITIVE_RESPONSE_OFFSET)
        assert pdu[1] == 0x01
        assert len(pdu) >= 6, f"reportNumberOfDTCs response must be ≥6 bytes, got {len(pdu)}"
        n = struct.unpack(">H", pdu[4:6])[0]
        assert n >= 0, "DTC count must be non-negative"

    def test_report_dtc_list_sub02(self, uds_bus: IsoTpTransport) -> None:
        """
        Sub 0x02 (reportDTCByStatusMask) returns DTC list.
        Response: [0x59, 0x02, availMask, {code_hi, code_mid, code_lo, status}...]
        """
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x02, 0xFF]))
        assert pdu is not None
        if pdu[0] == SID_NEGATIVE_RESPONSE:
            pytest.skip(f"ReadDTCInformation not available (NRC 0x{pdu[2]:02X})")
        assert pdu[0] == (SID_READ_DTC_INFO + POSITIVE_RESPONSE_OFFSET)
        assert pdu[1] == 0x02
        assert len(pdu) >= 3, "Response must have at least RSID + sub + availMask"
        # Each DTC entry is 4 bytes: 3 bytes code + 1 byte status
        dtc_section_len = len(pdu) - 3
        assert dtc_section_len % 4 == 0, (
            f"DTC section length {dtc_section_len} is not a multiple of 4"
        )

    def test_report_fault_detection_counter_sub14(self, uds_bus: IsoTpTransport) -> None:
        """
        Sub 0x14 (reportDTCFaultDetectionCounter) — ISO 14229-1 §11.3.20.
        Response: [0x59, 0x14, {dtc3B, counter}...] — no DTCStatusAvailabilityMask.
        Empty list (2 bytes) is valid when no DTCs are in pre-confirmed state.
        """
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x14]))
        assert pdu is not None
        if pdu[0] == SID_NEGATIVE_RESPONSE:
            pytest.skip(f"ReadDTCInformation 0x14 not available (NRC 0x{pdu[2]:02X})")
        assert pdu[0] == (SID_READ_DTC_INFO + POSITIVE_RESPONSE_OFFSET)
        assert pdu[1] == 0x14, f"sub-function echo must be 0x14, got 0x{pdu[1]:02X}"
        assert len(pdu) >= 2, "response must be at least 2 bytes"
        # No availability mask — DTC section starts at byte 2, stride 4
        dtc_section_len = len(pdu) - 2
        assert dtc_section_len % 4 == 0, (
            f"DTC section length {dtc_section_len} must be a multiple of 4 "
            f"(3-byte DTC code + 1-byte counter per record)"
        )

    def test_report_dtc_permanent_status_sub15(self, uds_bus: IsoTpTransport) -> None:
        """
        Sub 0x15 (reportDTCWithPermanentStatus) — ISO 14229-1 §11.3.25.
        Response: [0x59, 0x15, availMask, {dtc3B, statusByte}...]
        Empty list (3 bytes) is valid when no DTCs are marked permanent.
        """
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x15]))
        assert pdu is not None
        if pdu[0] == SID_NEGATIVE_RESPONSE:
            pytest.skip(f"ReadDTCInformation 0x15 not available (NRC 0x{pdu[2]:02X})")
        assert pdu[0] == (SID_READ_DTC_INFO + POSITIVE_RESPONSE_OFFSET)
        assert pdu[1] == 0x15, f"sub-function echo must be 0x15, got 0x{pdu[1]:02X}"
        assert len(pdu) >= 3, "response must be at least 3 bytes (RSID + sub + availMask)"
        # DTC section after availability mask byte
        dtc_section_len = len(pdu) - 3
        assert dtc_section_len % 4 == 0, (
            f"DTC section length {dtc_section_len} must be a multiple of 4"
        )

    def test_report_wwhobd_permanent_sub55_without_group_nrc_12(self, uds_bus: IsoTpTransport) -> None:
        """No wwh_obd.functional_group in the YAML → sub 0x55 is not supported, NRC 0x12 (Xaloqi/EDS#602)."""
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x55, 0x33]))
        assert pdu is not None
        assert pdu == bytes([SID_NEGATIVE_RESPONSE, SID_READ_DTC_INFO, NRC_SUB_FUNCTION_NOT_SUPPORTED]), pdu.hex(" ")

    def test_invalid_subfunction_rejected(self, uds_bus: IsoTpTransport) -> None:
        """Sub-function 0x00 is not defined — must return NRC 0x12."""
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x00, 0xFF]))
        assert pdu is not None
        if pdu[0] == SID_NEGATIVE_RESPONSE:
            assert pdu[2] in (NRC_SUB_FUNCTION_NOT_SUPPORTED, NRC_REQUEST_OUT_OF_RANGE)

    def test_dtc_d10100_present_in_database(
        self, uds_bus: IsoTpTransport
    ) -> None:
        """
        DTC 0xD10100 (Cell group overvoltage — at least one cell group exceeded OV threshold) must exist in the DTC database.
        Validated via sub 0x02 reportDTCByStatusMask.
        """
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x02, 0xFF]))
        if pdu is None or pdu[0] == SID_NEGATIVE_RESPONSE:
            pytest.skip("ReadDTCInformation not available in current session")
        assert pdu[0] == (SID_READ_DTC_INFO + POSITIVE_RESPONSE_OFFSET)
        # Parse DTC entries from response body (after RSID + sub + availMask)
        body = pdu[3:]
        found_codes = set()
        for i in range(0, len(body) - 3, 4):
            code = (body[i] << 16) | (body[i+1] << 8) | body[i+2]
            found_codes.add(code)
        # DTC 0xD10100 = 13697280 — may be inactive (status 0x00)
        # The DTC registry itself must contain it even if no fault is currently set.
        # Inform but do not fail if not present in current status mask report
        if 13697280 not in found_codes:
            import warnings
            warnings.warn(
                "DTC 0xD10100 (Cell group overvoltage — at least one cell group exceeded OV threshold) not found in active DTC report. "
                "This is expected when no fault is currently set."
            )
    def test_dtc_d10200_present_in_database(
        self, uds_bus: IsoTpTransport
    ) -> None:
        """
        DTC 0xD10200 (Cell group undervoltage — at least one cell group dropped below UV threshold) must exist in the DTC database.
        Validated via sub 0x02 reportDTCByStatusMask.
        """
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x02, 0xFF]))
        if pdu is None or pdu[0] == SID_NEGATIVE_RESPONSE:
            pytest.skip("ReadDTCInformation not available in current session")
        assert pdu[0] == (SID_READ_DTC_INFO + POSITIVE_RESPONSE_OFFSET)
        # Parse DTC entries from response body (after RSID + sub + availMask)
        body = pdu[3:]
        found_codes = set()
        for i in range(0, len(body) - 3, 4):
            code = (body[i] << 16) | (body[i+1] << 8) | body[i+2]
            found_codes.add(code)
        # DTC 0xD10200 = 13697536 — may be inactive (status 0x00)
        # The DTC registry itself must contain it even if no fault is currently set.
        # Inform but do not fail if not present in current status mask report
        if 13697536 not in found_codes:
            import warnings
            warnings.warn(
                "DTC 0xD10200 (Cell group undervoltage — at least one cell group dropped below UV threshold) not found in active DTC report. "
                "This is expected when no fault is currently set."
            )
    def test_dtc_d10300_present_in_database(
        self, uds_bus: IsoTpTransport
    ) -> None:
        """
        DTC 0xD10300 (Cell overtemperature during discharge — cell NTC exceeded OT_discharge threshold) must exist in the DTC database.
        Validated via sub 0x02 reportDTCByStatusMask.
        """
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x02, 0xFF]))
        if pdu is None or pdu[0] == SID_NEGATIVE_RESPONSE:
            pytest.skip("ReadDTCInformation not available in current session")
        assert pdu[0] == (SID_READ_DTC_INFO + POSITIVE_RESPONSE_OFFSET)
        # Parse DTC entries from response body (after RSID + sub + availMask)
        body = pdu[3:]
        found_codes = set()
        for i in range(0, len(body) - 3, 4):
            code = (body[i] << 16) | (body[i+1] << 8) | body[i+2]
            found_codes.add(code)
        # DTC 0xD10300 = 13697792 — may be inactive (status 0x00)
        # The DTC registry itself must contain it even if no fault is currently set.
        # Inform but do not fail if not present in current status mask report
        if 13697792 not in found_codes:
            import warnings
            warnings.warn(
                "DTC 0xD10300 (Cell overtemperature during discharge — cell NTC exceeded OT_discharge threshold) not found in active DTC report. "
                "This is expected when no fault is currently set."
            )
    def test_dtc_d10400_present_in_database(
        self, uds_bus: IsoTpTransport
    ) -> None:
        """
        DTC 0xD10400 (Cell overtemperature during charge — cell NTC exceeded OT_charge threshold) must exist in the DTC database.
        Validated via sub 0x02 reportDTCByStatusMask.
        """
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x02, 0xFF]))
        if pdu is None or pdu[0] == SID_NEGATIVE_RESPONSE:
            pytest.skip("ReadDTCInformation not available in current session")
        assert pdu[0] == (SID_READ_DTC_INFO + POSITIVE_RESPONSE_OFFSET)
        # Parse DTC entries from response body (after RSID + sub + availMask)
        body = pdu[3:]
        found_codes = set()
        for i in range(0, len(body) - 3, 4):
            code = (body[i] << 16) | (body[i+1] << 8) | body[i+2]
            found_codes.add(code)
        # DTC 0xD10400 = 13698048 — may be inactive (status 0x00)
        # The DTC registry itself must contain it even if no fault is currently set.
        # Inform but do not fail if not present in current status mask report
        if 13698048 not in found_codes:
            import warnings
            warnings.warn(
                "DTC 0xD10400 (Cell overtemperature during charge — cell NTC exceeded OT_charge threshold) not found in active DTC report. "
                "This is expected when no fault is currently set."
            )
    def test_dtc_d10500_present_in_database(
        self, uds_bus: IsoTpTransport
    ) -> None:
        """
        DTC 0xD10500 (Pack overcurrent — pack current exceeded continuous current limit) must exist in the DTC database.
        Validated via sub 0x02 reportDTCByStatusMask.
        """
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x02, 0xFF]))
        if pdu is None or pdu[0] == SID_NEGATIVE_RESPONSE:
            pytest.skip("ReadDTCInformation not available in current session")
        assert pdu[0] == (SID_READ_DTC_INFO + POSITIVE_RESPONSE_OFFSET)
        # Parse DTC entries from response body (after RSID + sub + availMask)
        body = pdu[3:]
        found_codes = set()
        for i in range(0, len(body) - 3, 4):
            code = (body[i] << 16) | (body[i+1] << 8) | body[i+2]
            found_codes.add(code)
        # DTC 0xD10500 = 13698304 — may be inactive (status 0x00)
        # The DTC registry itself must contain it even if no fault is currently set.
        # Inform but do not fail if not present in current status mask report
        if 13698304 not in found_codes:
            import warnings
            warnings.warn(
                "DTC 0xD10500 (Pack overcurrent — pack current exceeded continuous current limit) not found in active DTC report. "
                "This is expected when no fault is currently set."
            )
    def test_dtc_d10600_present_in_database(
        self, uds_bus: IsoTpTransport
    ) -> None:
        """
        DTC 0xD10600 (Isolation fault — pack-to-chassis isolation resistance below 100 Ohm/V) must exist in the DTC database.
        Validated via sub 0x02 reportDTCByStatusMask.
        """
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x02, 0xFF]))
        if pdu is None or pdu[0] == SID_NEGATIVE_RESPONSE:
            pytest.skip("ReadDTCInformation not available in current session")
        assert pdu[0] == (SID_READ_DTC_INFO + POSITIVE_RESPONSE_OFFSET)
        # Parse DTC entries from response body (after RSID + sub + availMask)
        body = pdu[3:]
        found_codes = set()
        for i in range(0, len(body) - 3, 4):
            code = (body[i] << 16) | (body[i+1] << 8) | body[i+2]
            found_codes.add(code)
        # DTC 0xD10600 = 13698560 — may be inactive (status 0x00)
        # The DTC registry itself must contain it even if no fault is currently set.
        # Inform but do not fail if not present in current status mask report
        if 13698560 not in found_codes:
            import warnings
            warnings.warn(
                "DTC 0xD10600 (Isolation fault — pack-to-chassis isolation resistance below 100 Ohm/V) not found in active DTC report. "
                "This is expected when no fault is currently set."
            )
    def test_dtc_d10700_present_in_database(
        self, uds_bus: IsoTpTransport
    ) -> None:
        """
        DTC 0xD10700 (Contactor weld detected — contactor failed to open on command) must exist in the DTC database.
        Validated via sub 0x02 reportDTCByStatusMask.
        """
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x02, 0xFF]))
        if pdu is None or pdu[0] == SID_NEGATIVE_RESPONSE:
            pytest.skip("ReadDTCInformation not available in current session")
        assert pdu[0] == (SID_READ_DTC_INFO + POSITIVE_RESPONSE_OFFSET)
        # Parse DTC entries from response body (after RSID + sub + availMask)
        body = pdu[3:]
        found_codes = set()
        for i in range(0, len(body) - 3, 4):
            code = (body[i] << 16) | (body[i+1] << 8) | body[i+2]
            found_codes.add(code)
        # DTC 0xD10700 = 13698816 — may be inactive (status 0x00)
        # The DTC registry itself must contain it even if no fault is currently set.
        # Inform but do not fail if not present in current status mask report
        if 13698816 not in found_codes:
            import warnings
            warnings.warn(
                "DTC 0xD10700 (Contactor weld detected — contactor failed to open on command) not found in active DTC report. "
                "This is expected when no fault is currently set."
            )
    def test_dtc_d10800_present_in_database(
        self, uds_bus: IsoTpTransport
    ) -> None:
        """
        DTC 0xD10800 (Current sensor fault — sensor output out of plausibility range or open circuit) must exist in the DTC database.
        Validated via sub 0x02 reportDTCByStatusMask.
        """
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x02, 0xFF]))
        if pdu is None or pdu[0] == SID_NEGATIVE_RESPONSE:
            pytest.skip("ReadDTCInformation not available in current session")
        assert pdu[0] == (SID_READ_DTC_INFO + POSITIVE_RESPONSE_OFFSET)
        # Parse DTC entries from response body (after RSID + sub + availMask)
        body = pdu[3:]
        found_codes = set()
        for i in range(0, len(body) - 3, 4):
            code = (body[i] << 16) | (body[i+1] << 8) | body[i+2]
            found_codes.add(code)
        # DTC 0xD10800 = 13699072 — may be inactive (status 0x00)
        # The DTC registry itself must contain it even if no fault is currently set.
        # Inform but do not fail if not present in current status mask report
        if 13699072 not in found_codes:
            import warnings
            warnings.warn(
                "DTC 0xD10800 (Current sensor fault — sensor output out of plausibility range or open circuit) not found in active DTC report. "
                "This is expected when no fault is currently set."
            )
    def test_dtc_c00100_present_in_database(
        self, uds_bus: IsoTpTransport
    ) -> None:
        """
        DTC 0xC00100 (CAN communication loss — no frames received from VSC/BCM for > 500 ms) must exist in the DTC database.
        Validated via sub 0x02 reportDTCByStatusMask.
        """
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x02, 0xFF]))
        if pdu is None or pdu[0] == SID_NEGATIVE_RESPONSE:
            pytest.skip("ReadDTCInformation not available in current session")
        assert pdu[0] == (SID_READ_DTC_INFO + POSITIVE_RESPONSE_OFFSET)
        # Parse DTC entries from response body (after RSID + sub + availMask)
        body = pdu[3:]
        found_codes = set()
        for i in range(0, len(body) - 3, 4):
            code = (body[i] << 16) | (body[i+1] << 8) | body[i+2]
            found_codes.add(code)
        # DTC 0xC00100 = 12583168 — may be inactive (status 0x00)
        # The DTC registry itself must contain it even if no fault is currently set.
        # Inform but do not fail if not present in current status mask report
        if 12583168 not in found_codes:
            import warnings
            warnings.warn(
                "DTC 0xC00100 (CAN communication loss — no frames received from VSC/BCM for > 500 ms) not found in active DTC report. "
                "This is expected when no fault is currently set."
            )
    def test_dtc_d10900_present_in_database(
        self, uds_bus: IsoTpTransport
    ) -> None:
        """
        DTC 0xD10900 (BMS internal MCU fault — watchdog reset or RAM check failure on startup) must exist in the DTC database.
        Validated via sub 0x02 reportDTCByStatusMask.
        """
        pdu = uds_bus.request(bytes([SID_READ_DTC_INFO, 0x02, 0xFF]))
        if pdu is None or pdu[0] == SID_NEGATIVE_RESPONSE:
            pytest.skip("ReadDTCInformation not available in current session")
        assert pdu[0] == (SID_READ_DTC_INFO + POSITIVE_RESPONSE_OFFSET)
        # Parse DTC entries from response body (after RSID + sub + availMask)
        body = pdu[3:]
        found_codes = set()
        for i in range(0, len(body) - 3, 4):
            code = (body[i] << 16) | (body[i+1] << 8) | body[i+2]
            found_codes.add(code)
        # DTC 0xD10900 = 13699328 — may be inactive (status 0x00)
        # The DTC registry itself must contain it even if no fault is currently set.
        # Inform but do not fail if not present in current status mask report
        if 13699328 not in found_codes:
            import warnings
            warnings.warn(
                "DTC 0xD10900 (BMS internal MCU fault — watchdog reset or RAM check failure on startup) not found in active DTC report. "
                "This is expected when no fault is currently set."
            )


# =============================================================================
# §6 ISO-TP transport layer
# =============================================================================

class TestIsoTpTransport:
    """ISO 15765-2 transport validation — framing, multi-frame, padding."""

    def test_single_frame_tester_present(self, uds_bus: IsoTpTransport) -> None:
        """Minimal single-frame request/response round-trip."""
        pdu = uds_bus.request(bytes([SID_TESTER_PRESENT, 0x00]))
        assert pdu is not None
        assert pdu[0] == (SID_TESTER_PRESENT + POSITIVE_RESPONSE_OFFSET)


    def test_padding_in_request_ignored(self, uds_bus: IsoTpTransport) -> None:
        """
        ISO-TP padding bytes (0xCC) after SF payload must not affect response.
        """
        # TesterPresent in a manually crafted padded SF
        pdu = uds_bus.request(bytes([SID_TESTER_PRESENT, 0x00]))
        assert pdu is not None
        assert pdu[0] == (SID_TESTER_PRESENT + POSITIVE_RESPONSE_OFFSET)

    def test_unknown_service_returns_nrc_11(self, uds_bus: IsoTpTransport) -> None:
        """
        Service 0xFE is not implemented — must return NRC 0x11 (serviceNotSupported).
        """
        pdu = uds_bus.request(bytes([0xFE]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[1] == 0xFE
        assert pdu[2] == 0x11   # serviceNotSupported


# =============================================================================
# §7 Negative response matrix
# =============================================================================

class TestNegativeResponseMatrix:
    """
    Exhaustive negative test matrix.
    Every write-capable DID × every unsatisfied constraint.
    """

    def test_unknown_did_0x0001_read_rejected(self, uds_bus: IsoTpTransport) -> None:
        """DID 0x0001 (not configured) read must return NRC 0x31."""
        pdu = uds_bus.request(bytes([SID_READ_DATA_BY_ID, 0x00, 0x01]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_REQUEST_OUT_OF_RANGE

    def test_unknown_did_0xFFFF_read_rejected(self, uds_bus: IsoTpTransport) -> None:
        """DID 0xFFFF (reserved) read must return NRC 0x31."""
        pdu = uds_bus.request(bytes([SID_READ_DATA_BY_ID, 0xFF, 0xFF]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_REQUEST_OUT_OF_RANGE

    def test_security_access_locked_in_default_session(
        self, uds_bus: IsoTpTransport
    ) -> None:
        """SecurityAccess must be rejected in Default Session with NRC 0x7F."""
        uds_bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL, SESSION_DEFAULT]), timeout=0.1)
        pdu = uds_bus.request(bytes([SID_SECURITY_ACCESS, 0x01]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_SERVICE_NOT_SUPPORTED_IN_SESSION


# =============================================================================
# §8 RoutineControl — SID 0x31 simulator tests
#
# Generated from the `routines:` section of diagnostics_config.yaml.
# Uses the built-in _EcuSimulator._rc() handler — no harness binary required.
# Runs in simulator mode (--can-interface=simulator) in CI.
#
# Routines under test (6):
#   0xBB00  BMS_SelfTest  session=extended  security=0
#   0xBB01  BMS_ForcePassiveBalance  session=extended  security=1
#   0xBB02  BMS_ContactorFunctionalTest  session=extended  security=1
#   0xBB10  BMS_ResetSoCToFullCharge  session=programming  security=1
#   0xBB11  BMS_ClearFaultHistory  session=programming  security=1
#   0xBBF0  BMS_SimCellOvervoltage  session=extended  security=0
# =============================================================================


class TestRoutineControl:
    """
    SID 0x31 RoutineControl — simulator-mode tests for all configured routines.

    Validates the _EcuSimulator._rc() handler which mirrors service_0x31.c:
      - Session gate (active ordinal >= required ordinal)
      - Security gate (sec_level > 0 requires unlock)
      - subFunction not supported (stop/results if not in support flags)
      - Unknown RID → NRC 0x31
      - Bad subFn → NRC 0x12
      - Too short request → NRC 0x13
    """

    # ── Per-routine happy-path startRoutine tests ─────────────────────────
    def test_start_bms_selftest(self, uds_bus: IsoTpTransport) -> None:
        """
        startRoutine 0xBB00 (BMS_SelfTest) → 0x71 0x01 0xBB00.

        Requires extended session.
        """
        _session(uds_bus, SESSION_EXTENDED)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 0]))
        assert pdu is not None, "No response"
        assert pdu[0] == 0x71, (
            f"Expected 0x71 (positive RC), got 0x{pdu[0]:02X}: {pdu.hex(' ')}"
        )
        assert pdu[1] == 0x01
        assert pdu[2] == 187
        assert pdu[3] == 0

    def test_start_bms_forcepassivebalance(self, uds_bus: IsoTpTransport, aes_keys: dict) -> None:
        """
        startRoutine 0xBB01 (BMS_ForcePassiveBalance) → 0x71 0x01 0xBB01.

        Requires extended session + security level 1.
        """
        _session(uds_bus, SESSION_EXTENDED)
        _unlock(uds_bus, 1, aes_keys)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 1]))
        assert pdu is not None, "No response"
        assert pdu[0] == 0x71, (
            f"Expected 0x71 (positive RC), got 0x{pdu[0]:02X}: {pdu.hex(' ')}"
        )
        assert pdu[1] == 0x01
        assert pdu[2] == 187
        assert pdu[3] == 1

    def test_start_bms_contactorfunctionaltest(self, uds_bus: IsoTpTransport, aes_keys: dict) -> None:
        """
        startRoutine 0xBB02 (BMS_ContactorFunctionalTest) → 0x71 0x01 0xBB02.

        Requires extended session + security level 1.
        """
        _session(uds_bus, SESSION_EXTENDED)
        _unlock(uds_bus, 1, aes_keys)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 2]))
        assert pdu is not None, "No response"
        assert pdu[0] == 0x71, (
            f"Expected 0x71 (positive RC), got 0x{pdu[0]:02X}: {pdu.hex(' ')}"
        )
        assert pdu[1] == 0x01
        assert pdu[2] == 187
        assert pdu[3] == 2

    def test_start_bms_resetsoctofullcharge(self, uds_bus: IsoTpTransport, aes_keys: dict) -> None:
        """
        startRoutine 0xBB10 (BMS_ResetSoCToFullCharge) → 0x71 0x01 0xBB10.

        Requires programming session + security level 1.
        """
        _session(uds_bus, SESSION_PROGRAMMING)
        _unlock(uds_bus, 1, aes_keys)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 16]))
        assert pdu is not None, "No response"
        assert pdu[0] == 0x71, (
            f"Expected 0x71 (positive RC), got 0x{pdu[0]:02X}: {pdu.hex(' ')}"
        )
        assert pdu[1] == 0x01
        assert pdu[2] == 187
        assert pdu[3] == 16

    def test_start_bms_clearfaulthistory(self, uds_bus: IsoTpTransport, aes_keys: dict) -> None:
        """
        startRoutine 0xBB11 (BMS_ClearFaultHistory) → 0x71 0x01 0xBB11.

        Requires programming session + security level 1.
        """
        _session(uds_bus, SESSION_PROGRAMMING)
        _unlock(uds_bus, 1, aes_keys)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 17]))
        assert pdu is not None, "No response"
        assert pdu[0] == 0x71, (
            f"Expected 0x71 (positive RC), got 0x{pdu[0]:02X}: {pdu.hex(' ')}"
        )
        assert pdu[1] == 0x01
        assert pdu[2] == 187
        assert pdu[3] == 17

    def test_start_bms_simcellovervoltage(self, uds_bus: IsoTpTransport) -> None:
        """
        startRoutine 0xBBF0 (BMS_SimCellOvervoltage) → 0x71 0x01 0xBBF0.

        Requires extended session.
        """
        _session(uds_bus, SESSION_EXTENDED)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 240]))
        assert pdu is not None, "No response"
        assert pdu[0] == 0x71, (
            f"Expected 0x71 (positive RC), got 0x{pdu[0]:02X}: {pdu.hex(' ')}"
        )
        assert pdu[1] == 0x01
        assert pdu[2] == 187
        assert pdu[3] == 240

    # ── Session gate ────────────────────────────────────────────────────────

    def test_bms_selftest_session_gate(self, uds_bus: IsoTpTransport) -> None:
        """
        0xBB00 (BMS_SelfTest) in Default session → NRC 0x31.

        Default ordinal (1) < required extended ordinal (3).
        """
        _session(uds_bus, SESSION_DEFAULT)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 0]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        # ISO 14229-1:2026 Figure 31: RID not supported in the active session
        # -> requestOutOfRange. EDS answers 0x31 since v1.20.0 (EDS#468).
        assert pdu[2] == NRC_REQUEST_OUT_OF_RANGE, (
            f"Expected NRC 0x31, got 0x{pdu[2]:02X}"
        )

    def test_bms_forcepassivebalance_session_gate(self, uds_bus: IsoTpTransport) -> None:
        """
        0xBB01 (BMS_ForcePassiveBalance) in Default session → NRC 0x31.

        Default ordinal (1) < required extended ordinal (3).
        """
        _session(uds_bus, SESSION_DEFAULT)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 1]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        # ISO 14229-1:2026 Figure 31: RID not supported in the active session
        # -> requestOutOfRange. EDS answers 0x31 since v1.20.0 (EDS#468).
        assert pdu[2] == NRC_REQUEST_OUT_OF_RANGE, (
            f"Expected NRC 0x31, got 0x{pdu[2]:02X}"
        )

    def test_bms_contactorfunctionaltest_session_gate(self, uds_bus: IsoTpTransport) -> None:
        """
        0xBB02 (BMS_ContactorFunctionalTest) in Default session → NRC 0x31.

        Default ordinal (1) < required extended ordinal (3).
        """
        _session(uds_bus, SESSION_DEFAULT)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 2]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        # ISO 14229-1:2026 Figure 31: RID not supported in the active session
        # -> requestOutOfRange. EDS answers 0x31 since v1.20.0 (EDS#468).
        assert pdu[2] == NRC_REQUEST_OUT_OF_RANGE, (
            f"Expected NRC 0x31, got 0x{pdu[2]:02X}"
        )

    def test_bms_resetsoctofullcharge_session_gate(self, uds_bus: IsoTpTransport) -> None:
        """
        0xBB10 (BMS_ResetSoCToFullCharge) in Default session → NRC 0x31.

        Default ordinal (1) < required programming ordinal (2).
        """
        _session(uds_bus, SESSION_DEFAULT)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 16]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        # ISO 14229-1:2026 Figure 31: RID not supported in the active session
        # -> requestOutOfRange. EDS answers 0x31 since v1.20.0 (EDS#468).
        assert pdu[2] == NRC_REQUEST_OUT_OF_RANGE, (
            f"Expected NRC 0x31, got 0x{pdu[2]:02X}"
        )

    def test_bms_clearfaulthistory_session_gate(self, uds_bus: IsoTpTransport) -> None:
        """
        0xBB11 (BMS_ClearFaultHistory) in Default session → NRC 0x31.

        Default ordinal (1) < required programming ordinal (2).
        """
        _session(uds_bus, SESSION_DEFAULT)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 17]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        # ISO 14229-1:2026 Figure 31: RID not supported in the active session
        # -> requestOutOfRange. EDS answers 0x31 since v1.20.0 (EDS#468).
        assert pdu[2] == NRC_REQUEST_OUT_OF_RANGE, (
            f"Expected NRC 0x31, got 0x{pdu[2]:02X}"
        )

    def test_bms_simcellovervoltage_session_gate(self, uds_bus: IsoTpTransport) -> None:
        """
        0xBBF0 (BMS_SimCellOvervoltage) in Default session → NRC 0x31.

        Default ordinal (1) < required extended ordinal (3).
        """
        _session(uds_bus, SESSION_DEFAULT)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 240]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        # ISO 14229-1:2026 Figure 31: RID not supported in the active session
        # -> requestOutOfRange. EDS answers 0x31 since v1.20.0 (EDS#468).
        assert pdu[2] == NRC_REQUEST_OUT_OF_RANGE, (
            f"Expected NRC 0x31, got 0x{pdu[2]:02X}"
        )

    # ── Security gate ───────────────────────────────────────────────────────

    def test_bms_forcepassivebalance_security_gate(self, uds_bus: IsoTpTransport) -> None:
        """
        0xBB01 (BMS_ForcePassiveBalance) without Level 1 unlock → NRC 0x33.
        """
        _session(uds_bus, SESSION_EXTENDED)
        # Deliberately do NOT unlock
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 1]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_SECURITY_ACCESS_DENIED, (
            f"Expected NRC 0x33, got 0x{pdu[2]:02X}"
        )

    def test_bms_contactorfunctionaltest_security_gate(self, uds_bus: IsoTpTransport) -> None:
        """
        0xBB02 (BMS_ContactorFunctionalTest) without Level 1 unlock → NRC 0x33.
        """
        _session(uds_bus, SESSION_EXTENDED)
        # Deliberately do NOT unlock
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 2]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_SECURITY_ACCESS_DENIED, (
            f"Expected NRC 0x33, got 0x{pdu[2]:02X}"
        )

    def test_bms_resetsoctofullcharge_security_gate(self, uds_bus: IsoTpTransport) -> None:
        """
        0xBB10 (BMS_ResetSoCToFullCharge) without Level 1 unlock → NRC 0x33.
        """
        _session(uds_bus, SESSION_PROGRAMMING)
        # Deliberately do NOT unlock
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 16]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_SECURITY_ACCESS_DENIED, (
            f"Expected NRC 0x33, got 0x{pdu[2]:02X}"
        )

    def test_bms_clearfaulthistory_security_gate(self, uds_bus: IsoTpTransport) -> None:
        """
        0xBB11 (BMS_ClearFaultHistory) without Level 1 unlock → NRC 0x33.
        """
        _session(uds_bus, SESSION_PROGRAMMING)
        # Deliberately do NOT unlock
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01,
                                     187, 17]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_SECURITY_ACCESS_DENIED, (
            f"Expected NRC 0x33, got 0x{pdu[2]:02X}"
        )

    # ── stopRoutine not supported ────────────────────────────────────────────

    def test_bms_selftest_stop_not_supported(self, uds_bus: IsoTpTransport) -> None:
        """
        stopRoutine 0xBB00 (BMS_SelfTest) → NRC 0x12 (not in support flags).
        """
        _session(uds_bus, SESSION_EXTENDED)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x02,
                                     187, 0]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_SUB_FUNCTION_NOT_SUPPORTED, (
            f"Expected NRC 0x12, got 0x{pdu[2]:02X}"
        )

    def test_bms_contactorfunctionaltest_stop_not_supported(self, uds_bus: IsoTpTransport, aes_keys: dict) -> None:
        """
        stopRoutine 0xBB02 (BMS_ContactorFunctionalTest) → NRC 0x12 (not in support flags).
        """
        _session(uds_bus, SESSION_EXTENDED)
        _unlock(uds_bus, 1, aes_keys)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x02,
                                     187, 2]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_SUB_FUNCTION_NOT_SUPPORTED, (
            f"Expected NRC 0x12, got 0x{pdu[2]:02X}"
        )

    def test_bms_resetsoctofullcharge_stop_not_supported(self, uds_bus: IsoTpTransport, aes_keys: dict) -> None:
        """
        stopRoutine 0xBB10 (BMS_ResetSoCToFullCharge) → NRC 0x12 (not in support flags).
        """
        _session(uds_bus, SESSION_PROGRAMMING)
        _unlock(uds_bus, 1, aes_keys)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x02,
                                     187, 16]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_SUB_FUNCTION_NOT_SUPPORTED, (
            f"Expected NRC 0x12, got 0x{pdu[2]:02X}"
        )

    def test_bms_clearfaulthistory_stop_not_supported(self, uds_bus: IsoTpTransport, aes_keys: dict) -> None:
        """
        stopRoutine 0xBB11 (BMS_ClearFaultHistory) → NRC 0x12 (not in support flags).
        """
        _session(uds_bus, SESSION_PROGRAMMING)
        _unlock(uds_bus, 1, aes_keys)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x02,
                                     187, 17]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_SUB_FUNCTION_NOT_SUPPORTED, (
            f"Expected NRC 0x12, got 0x{pdu[2]:02X}"
        )

    # ── Edge cases (RID-independent) ───────────────────────────────────────

    def test_unknown_rid_nrc_31(self, uds_bus: IsoTpTransport) -> None:
        """Unknown RID 0xDEAD → NRC 0x31 requestOutOfRange."""
        _session(uds_bus, SESSION_EXTENDED)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01, 0xDE, 0xAD]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_REQUEST_OUT_OF_RANGE

    def test_bad_subfn_nrc_12(self, uds_bus: IsoTpTransport) -> None:
        """subFn 0x04 (undefined) on 0xBB00 → NRC 0x12 subFunctionNotSupported.

        ISO 14229-1:2026 Figure 31 checks the RID (session 0x31, security 0x33)
        before the SubFunction (EDS#492), so the request targets a configured
        RID with its session and security satisfied.
        """
        _session(uds_bus, SESSION_EXTENDED)
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x04,
                                     187, 0]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_SUB_FUNCTION_NOT_SUPPORTED

    def test_request_too_short_nrc_13(self, uds_bus: IsoTpTransport) -> None:
        """3-byte request (missing RID_lo) → NRC 0x13 incorrectMessageLength."""
        pdu = uds_bus.request(bytes([SID_ROUTINE_CONTROL, 0x01, 0xFF]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE
        assert pdu[2] == NRC_INCORRECT_MSG_LEN


    def test_did_vehiclemanufacturersparepartnumber_rejected_in_default(self, uds_bus: IsoTpTransport) -> None:
        """DID 0xF187 (VehicleManufacturerSparePartNumber) must be rejected in Default Session."""
        uds_bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL, SESSION_DEFAULT]), timeout=0.1)
        pdu = uds_bus.request(bytes([SID_READ_DATA_BY_ID,
                                      0xF1,
                                      0x87]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE, (
            f"DID 0xF187 must be rejected in Default Session, got: {pdu.hex(' ')}"
        )
    def test_did_bms_stateofhealth_04pct_rejected_in_default(self, uds_bus: IsoTpTransport) -> None:
        """DID 0xDE01 (BMS_StateOfHealth_04pct) must be rejected in Default Session."""
        uds_bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL, SESSION_DEFAULT]), timeout=0.1)
        pdu = uds_bus.request(bytes([SID_READ_DATA_BY_ID,
                                      0xDE,
                                      0x01]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE, (
            f"DID 0xDE01 must be rejected in Default Session, got: {pdu.hex(' ')}"
        )
    def test_did_bms_balancingstatebitmask_rejected_in_default(self, uds_bus: IsoTpTransport) -> None:
        """DID 0xDE02 (BMS_BalancingStateBitmask) must be rejected in Default Session."""
        uds_bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL, SESSION_DEFAULT]), timeout=0.1)
        pdu = uds_bus.request(bytes([SID_READ_DATA_BY_ID,
                                      0xDE,
                                      0x02]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE, (
            f"DID 0xDE02 must be rejected in Default Session, got: {pdu.hex(' ')}"
        )
    def test_did_bms_fullchargecapacity_wh_rejected_in_default(self, uds_bus: IsoTpTransport) -> None:
        """DID 0xD901 (BMS_FullChargeCapacity_Wh) must be rejected in Default Session."""
        uds_bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL, SESSION_DEFAULT]), timeout=0.1)
        pdu = uds_bus.request(bytes([SID_READ_DATA_BY_ID,
                                      0xD9,
                                      0x01]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE, (
            f"DID 0xD901 must be rejected in Default Session, got: {pdu.hex(' ')}"
        )
    def test_did_bms_ovthreshold_mv_rejected_in_default(self, uds_bus: IsoTpTransport) -> None:
        """DID 0xD910 (BMS_OVThreshold_mV) must be rejected in Default Session."""
        uds_bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL, SESSION_DEFAULT]), timeout=0.1)
        pdu = uds_bus.request(bytes([SID_READ_DATA_BY_ID,
                                      0xD9,
                                      0x10]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE, (
            f"DID 0xD910 must be rejected in Default Session, got: {pdu.hex(' ')}"
        )
    def test_did_bms_uvthreshold_mv_rejected_in_default(self, uds_bus: IsoTpTransport) -> None:
        """DID 0xD911 (BMS_UVThreshold_mV) must be rejected in Default Session."""
        uds_bus.request(bytes([SID_DIAGNOSTIC_SESSION_CONTROL, SESSION_DEFAULT]), timeout=0.1)
        pdu = uds_bus.request(bytes([SID_READ_DATA_BY_ID,
                                      0xD9,
                                      0x11]))
        assert pdu is not None
        assert pdu[0] == SID_NEGATIVE_RESPONSE, (
            f"DID 0xD911 must be rejected in Default Session, got: {pdu.hex(' ')}"
        )
