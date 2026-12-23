#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#793] End to end: a functional request (0x7DF) is handled as functional.

Drives examples/basic_ecu on native_sim (the same build as e2e_request_checks.py)
with raw single frames over SocketCAN; no tester library is needed, only python-can.

What ISO 14229-1 asks of an ECU for a functionally addressed request: it answers
what it supports, and stays silent for what it does not (no NRC 0x11 for an
unsupported service, no NRC 0x12 for an unsupported sub-function, no NRC 0x31
for an unsupported routine / request out of range). A physical request for the
same thing gets the NRC. Before #793 the example passed no addressing type, so
0x7DF was handled as physical and drew the NRC.

Run (no sudo: a user + network namespace with its own vcan):

    unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
                       python3 scripts/e2e_functional_addressing.py build/zephyr/zephyr.exe zcan0'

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

PHYS_ID = 0x7E0          # basic_ecu physical request ID (GEN_CAN_RX_ID)
FUNC_ID = 0x7DF          # its functional request ID (GEN_CAN_FUNCTIONAL_RX_ID)
TX_ID = 0x7E8

failures: List[str] = []


def check(cond: bool, what: str) -> None:
    print(("PASS  " if cond else "FAIL  ") + what)
    if not cond:
        failures.append(what)


def request(bus: can.BusABC, req_id: int, payload: bytes, wait_s: float = 0.5) -> Optional[bytes]:
    """One single-frame request on req_id; the first single-frame answer on TX_ID, or None."""
    frame = (bytes([len(payload)]) + payload).ljust(8, b"\xCC")
    bus.send(can.Message(arbitration_id=req_id, data=frame, is_extended_id=False))
    deadline = time.monotonic() + wait_s
    while time.monotonic() < deadline:
        msg = bus.recv(0.05)
        if msg is None or msg.arbitration_id != TX_ID or (msg.data[0] >> 4) != 0:
            continue
        return bytes(msg.data[1:1 + (msg.data[0] & 0x0F)])
    return None


def hx(b: Optional[bytes]) -> str:
    return "nothing" if b is None else b.hex(" ")


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    exe, channel = os.path.abspath(sys.argv[1]), sys.argv[2]
    with tempfile.TemporaryDirectory() as cwd:
        server = subprocess.Popen([exe], cwd=cwd, stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL)
        bus = can.Bus(interface="socketcan", channel=channel)
        try:
            time.sleep(2.0)
            # Controls: the same requests, physical, draw the NRC; a supported
            # functional request is answered.
            r = request(bus, PHYS_ID, bytes.fromhex("99"))
            check(r == bytes.fromhex("7F9911"), f"physical unsupported service 99 -> 7F 99 11 (got {hx(r)})")
            r = request(bus, PHYS_ID, bytes.fromhex("3E01"))
            check(r == bytes.fromhex("7F3E12"), f"physical 3E 01 -> 7F 3E 12 (got {hx(r)})")
            r = request(bus, FUNC_ID, bytes.fromhex("3E00"))
            check(r == bytes.fromhex("7E00"), f"functional 3E 00 -> 7E 00 (got {hx(r)})")
            r = request(bus, FUNC_ID, bytes.fromhex("1001"))
            check(r is not None and r[:2] == bytes.fromhex("5001"),
                  f"functional 10 01 -> 50 01 ... (got {hx(r)})")

            # Functional: silence where a physical request draws an NRC (EDS#793).
            r = request(bus, FUNC_ID, bytes.fromhex("99"))
            check(r is None, f"functional unsupported service 99 -> nothing (got {hx(r)})")
            r = request(bus, FUNC_ID, bytes.fromhex("3E01"))
            check(r is None, f"functional 3E 01 (unsupported sub-function) -> nothing (got {hx(r)})")
            # Suppress-positive-response bit: silent whatever the addressing.
            r = request(bus, FUNC_ID, bytes.fromhex("3E80"))
            check(r is None, f"functional 3E 80 -> nothing (got {hx(r)})")
            # A functional request must not have disturbed the server.
            r = request(bus, PHYS_ID, bytes.fromhex("3E00"))
            check(r == bytes.fromhex("7E00"), f"physical 3E 00 afterwards -> 7E 00 (got {hx(r)})")
        finally:
            bus.shutdown()
            server.terminate()
            server.wait(timeout=10)
    if failures:
        print(f"{len(failures)} check(s) failed")
        return 1
    print("all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
