#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#651] End to end: DID 0xF186 ActiveDiagnosticSession is served by the
stack, over SocketCAN.

Drives examples/basic_ecu on native_sim (the same build as e2e_response_pending.py),
which declares no 0xF186 in its YAML,
with raw single frames; no tester library is needed, only python-can.

Run (no sudo: a user + network namespace with its own vcan):

    unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
                       python3 scripts/e2e_core_dids.py build/zephyr/zephyr.exe zcan0'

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
            for label, req, want in (
                ("default session", "22F186", "62F18601"),
                ("extended session", "1003", None),
                ("", "22F186", "62F18603"),
                ("programming session", "1002", None),
                ("", "22F186", "62F18602"),
                ("default again", "1001", None),
                ("", "22F186", "62F18601"),
            ):
                r = request(bus, bytes.fromhex(req))
                if want is None and req.startswith("10"):
                    check(r is not None and r[0] == 0x50, f"{req} -> 50 .. (got {r and r.hex(' ')})")
                else:
                    check(r == bytes.fromhex(want),
                          f"{label or 'then'}: 22 F1 86 -> {' '.join(want[i:i+2] for i in range(0, len(want), 2))} "
                          f"(got {r and r.hex(' ')})")
            # A write is refused: F186 is not a writable DID (0x2E needs a non-default
            # session and level 1; the default-session answer is the service gate's).
            r = request(bus, bytes.fromhex("2EF18601"))
            check(r is not None and r[0] == 0x7F and r[1] == 0x2E,
                  f"2E F1 86 01 is refused (got {r and r.hex(' ')})")
        finally:
            bus.shutdown()
            server.terminate()
            server.wait(timeout=5)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
