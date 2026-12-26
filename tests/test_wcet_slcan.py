# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#796] scripts/wcet_slcan.py: the userspace ISO-TP that drove the CAN
rows of docs/PERFORMANCE.md from a CANable in slcan mode. On a fake bus (no
python-can needed): unpadded frames as the kernel socket sends them, the
ECU's Flow Control obeyed, a multi-frame answer reassembled, and the errors
wcet_bench.py counts as an unanswered request.
"""

from __future__ import annotations

import socket
import sys
from pathlib import Path
from types import SimpleNamespace

import pytest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))

import wcet_slcan as ws  # noqa: E402

RX, TX = 0x7E8, 0x7E0


class FakeBus:
    """Answers each frame the tester sends with the frames `script` gives for it."""

    def __init__(self, script) -> None:
        self.script = script
        self.sent: list[bytes] = []
        self.inbox: list[SimpleNamespace] = []

    def send(self, msg) -> None:
        assert msg.arbitration_id == TX
        self.sent.append(bytes(msg.data))
        for data in self.script(bytes(msg.data)):
            self.inbox.append(SimpleNamespace(arbitration_id=RX, data=data, is_extended_id=False))

    def recv(self, _timeout):
        return self.inbox.pop(0) if self.inbox else None


@pytest.fixture
def endpoint(monkeypatch):
    def make(script):
        bus = FakeBus(script)
        monkeypatch.setattr(ws, "_BUS", bus)
        monkeypatch.setattr(ws, "_message", lambda aid, data: SimpleNamespace(arbitration_id=aid, data=data))
        monkeypatch.setattr(ws, "N_BS", 0.05)
        s = ws.IsotpSlcan()
        s.bind(("can0", RX, TX))
        s.settimeout(0.05)
        return s, bus
    return make


def test_single_frame_unpadded(endpoint) -> None:
    s, bus = endpoint(lambda f: [bytes([0x03, 0x62, 0xF1, 0x90])] if f[1] == 0x22 else [])
    assert s.send(bytes([0x22, 0xF1, 0x90])) == 3
    assert bus.sent == [bytes([0x03, 0x22, 0xF1, 0x90])]
    assert s.recv(4096) == bytes([0x62, 0xF1, 0x90])


def test_multi_frame_obeys_block_size(endpoint) -> None:
    # The ECU's FC: CTS, BS 2, STmin 0, after the FF and after every second CF.
    def ecu(f: bytes):
        return [bytes([0x30, 0x02, 0x00])] if (f[0] >> 4) == 1 or f[0] in (0x22, 0x24) else []
    s, bus = endpoint(ecu)
    pdu = bytes(range(40))
    assert s.send(pdu) == 40
    assert bus.sent[0] == bytes([0x10, 40]) + pdu[:6]
    assert [f[0] for f in bus.sent[1:]] == [0x21, 0x22, 0x23, 0x24, 0x25]
    assert b"".join(f[1:] for f in bus.sent[1:]) == pdu[6:]
    assert len(bus.sent[-1]) == 1 + (40 - 6) % 7        # last CF short: no padding


def test_multi_frame_answer_reassembled(endpoint) -> None:
    answer = bytes([0x59, 0x0A]) + bytes(range(18))
    frames = [bytes([0x10, len(answer)]) + answer[:6], bytes([0x21]) + answer[6:13], bytes([0x22]) + answer[13:]]
    s, bus = endpoint(lambda f: frames[1:] if f == bytes([0x30, 0x00, 0x00]) else [frames[0]])
    s.send(bytes([0x19, 0x0A]))
    assert s.recv(4096) == answer
    assert bus.sent[-1] == bytes([0x30, 0x00, 0x00])        # FC CTS BS 0 STmin 0


def test_failures_are_what_wcet_bench_counts_as_unanswered(endpoint) -> None:
    s, _ = endpoint(lambda f: [])
    with pytest.raises(socket.timeout):
        s.recv(4096)
    with pytest.raises(OSError, match="no Flow Control"):
        s.send(bytes(20))
    with pytest.raises(OSError, match="12-bit"):
        s.send(bytes(4096))
    s2, _ = endpoint(lambda f: [bytes([0x32, 0x00, 0x00])])  # FC overflow
    with pytest.raises(OSError, match="status 2"):
        s2.send(bytes(20))


def test_install_replaces_only_the_socket_class(monkeypatch) -> None:
    monkeypatch.setattr(ws.wb, "socket", ws.wb.socket)    # restored after the test
    ws.install()
    assert ws.wb.socket.socket is ws.IsotpSlcan
    assert ws.wb.socket.timeout is socket.timeout
