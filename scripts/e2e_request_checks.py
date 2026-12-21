#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#722, EDS#724] End to end: exact request length for 0x10/0x11/0x3E, and
0x14 in the default session, over SocketCAN.

Drives examples/basic_ecu on native_sim (the same build as e2e_response_pending.py)
with raw single frames; no tester library is needed, only python-can.

Run (no sudo: a user + network namespace with its own vcan):

    unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
                       python3 scripts/e2e_request_checks.py build/zephyr/zephyr.exe zcan0'

Exit 0 when every check passes. The server is started here, fresh, in its own
working directory (native_sim writes its flash file to the current directory).
"""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
import time
from typing import List, Optional

import can

RX_ID = 0x7E0            # basic_ecu physical request ID (GEN_CAN_RX_ID; 0x7DF is its functional ID)
TX_ID = 0x7E8

failures: List[str] = []


def check(cond: bool, what: str) -> None:
    print(("PASS  " if cond else "FAIL  ") + what)
    if not cond:
        failures.append(what)


def request(bus: can.BusABC, payload: bytes, wait_s: float = 0.4) -> Optional[bytes]:
    """One single-frame request; the first single-frame answer on TX_ID, or None."""
    frame = (bytes([len(payload)]) + payload).ljust(8, b"\xCC")
    bus.send(can.Message(arbitration_id=RX_ID, data=frame, is_extended_id=False))
    deadline = time.monotonic() + wait_s
    while time.monotonic() < deadline:
        msg = bus.recv(0.05)
        if msg is None or msg.arbitration_id != TX_ID or (msg.data[0] >> 4) != 0:
            continue
        return bytes(msg.data[1:1 + (msg.data[0] & 0x0F)])
    return None


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    exe, channel = os.path.abspath(sys.argv[1]), sys.argv[2]   # the server runs in its own cwd
    with tempfile.TemporaryDirectory() as cwd:
        server = subprocess.Popen([exe], cwd=cwd, stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL)
        bus = can.Bus(interface="socketcan", channel=channel)
        try:
            time.sleep(2.0)
            # Default session, right after boot: 0x14 is allowed there (EDS#724).
            r = request(bus, bytes.fromhex("14FFFFFF"))
            check(r == b"\x54", f"14 FF FF FF in the default session -> 54 (got {r and r.hex(' ')})")
            # Trailing bytes: NRC 0x13, nothing happens (EDS#722).
            for req, want in (("100300", "7F1013"), ("3E0000", "7F3E13"),
                              ("3E8000", "7F3E13"), ("110100", "7F1113"),
                              # The sub-function check comes first: 0x12, not 0x13.
                              ("103F00", "7F1012"), ("113F00", "7F1112"),
                              ("3E0100", "7F3E12")):
                r = request(bus, bytes.fromhex(req))
                check(r == bytes.fromhex(want),
                      f"{req[:2]} {req[2:4]} {req[4:]} -> {want[:2]} {want[2:4]} {want[4:]} "
                      f"(got {r and r.hex(' ')})")
            # Still the default session (10 03 00 changed nothing) and still running
            # (11 01 00 reset nothing): a plain 3E 00 answers, and 10 03 works.
            r = request(bus, bytes.fromhex("3E00"))
            check(r == b"\x7E\x00", f"3E 00 -> 7E 00 (got {r and r.hex(' ')})")
            r = request(bus, bytes.fromhex("1003"))
            check(r is not None and r[:2] == b"\x50\x03",
                  f"10 03 -> 50 03 .. (got {r and r.hex(' ')})")
            check(server.poll() is None, "the server process is still running")
        finally:
            bus.shutdown()
            server.terminate()
            server.wait(timeout=5)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
