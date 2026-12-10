#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#654] End to end: the stack hands I/O control back when a session ends.

Drives examples/robot_joint_controller_ecu on native_sim (the SocketCAN build
the example-robot-runtime job builds) over raw single frames. DID 0xA020
Axis0BrakeOutput is the example's I/O DID: engaged (0x00) on its own, held
released (0x01) by `2F A0 20 03 01`. Three ways the control ends without a
request, each followed by a read of the output in a fresh extended session:

  1. S3 timeout (no TesterPresent)     -> the output is engaged again
  2. 10 01                             -> engaged again
  3. 11 01 is not driven here: native_sim exits on an ECU reset; the unit
     tests (test_service_0x2F tc021) cover it.

Security level 1 is unlocked with the compile-time placeholder key of
core/uds_security_algo.c (the example's native_sim build uses it).

Run (no sudo, a user + network namespace with its own vcan):

    unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
                       python3 scripts/e2e_io_control.py build/zephyr/zephyr.exe zcan0'

Exit 0 when every check passes.
"""

from __future__ import annotations

import importlib.util
import pathlib
import socket
import struct
import os
import subprocess
import sys
import tempfile
import time
from typing import List, Optional

REQ_ID = 0x7E0
RSP_ID = 0x7E8
CAN_FMT = "=IB3x8s"
S3_S = 5.0                      # the example's S3server timeout

failures: List[str] = []


def check(cond: bool, what: str) -> None:
    print(("PASS  " if cond else "FAIL  ") + what)
    if not cond:
        failures.append(what)


def _aes_cmac():
    spec = importlib.util.spec_from_file_location(
        "e2e_dfu_download", pathlib.Path(__file__).with_name("e2e_dfu_download.py"))
    mod = importlib.util.module_from_spec(spec)
    sys.modules["e2e_dfu_download"] = mod
    spec.loader.exec_module(mod)
    return mod.aes_cmac, mod.DEFAULT_KEY


def _send(sock: socket.socket, payload: bytes) -> None:
    sock.send(struct.pack(CAN_FMT, REQ_ID, len(payload), payload.ljust(8, b"\x00")))


def uds(sock: socket.socket, req: bytes, timeout: float = 2.0) -> Optional[bytes]:
    """One request, one answer: single frames, or a first frame answered with
    Flow Control (continue, no block limit, no STmin) and its consecutive frames."""
    _send(sock, bytes([len(req)]) + req)
    deadline = time.monotonic() + timeout
    buf = bytearray()
    total = 0
    while time.monotonic() < deadline:
        sock.settimeout(max(deadline - time.monotonic(), 0.01))
        try:
            raw = sock.recv(16)
        except socket.timeout:
            break
        can_id, _dlc, data = struct.unpack(CAN_FMT, raw)
        if (can_id & 0x1FFFFFFF) != RSP_ID:
            continue
        kind = data[0] >> 4
        if kind == 0:
            return bytes(data[1:1 + (data[0] & 0x0F)])
        if kind == 1:                                   # first frame
            total = ((data[0] & 0x0F) << 8) | data[1]
            buf = bytearray(data[2:8])
            _send(sock, bytes([0x30, 0x00, 0x00]))
        elif kind == 2 and total:                       # consecutive frame
            buf += data[1:8]
            if len(buf) >= total:
                return bytes(buf[:total])
    return None


def unlock(sock: socket.socket, cmac, key: bytes) -> bool:
    r = uds(sock, bytes([0x27, 0x01]))
    if r is None or r[:2] != b"\x67\x01":
        return False
    seed = r[2:]
    r = uds(sock, bytes([0x27, 0x02]) + cmac(key, seed)[:4])
    return r is not None and r[:2] == b"\x67\x02"


def enter_extended_unlocked(sock, cmac, key) -> None:
    r = uds(sock, bytes([0x10, 0x03]))
    check(r is not None and r[:2] == b"\x50\x03", "10 03 -> 50 03")
    check(unlock(sock, cmac, key), "27 01 / 27 02: level 1 unlocked")


def brake(sock) -> Optional[int]:
    r = uds(sock, bytes([0x22, 0xA0, 0x20]))
    return r[3] if r is not None and r[:3] == b"\x62\xA0\x20" and len(r) == 4 else None


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    exe, channel = os.path.abspath(sys.argv[1]), sys.argv[2]   # the server runs in its own cwd
    cmac, key = _aes_cmac()
    with tempfile.TemporaryDirectory() as cwd:
        server = subprocess.Popen([exe], cwd=cwd, stdout=subprocess.DEVNULL,
                                  stderr=subprocess.DEVNULL)
        sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
        try:
            time.sleep(2.0)
            sock.bind((channel,))

            # The output is engaged on its own.
            enter_extended_unlocked(sock, cmac, key)
            check(brake(sock) == 0x00, "22 A0 20 -> 00 (engaged on its own)")

            for how in ("S3 timeout", "10 01"):
                r = uds(sock, bytes([0x2F, 0xA0, 0x20, 0x03, 0x01]))
                check(r == bytes([0x6F, 0xA0, 0x20, 0x03, 0x01]),
                      f"[{how}] 2F A0 20 03 01 -> 6F A0 20 03 01 (got {r and r.hex(' ')})")
                check(brake(sock) == 0x01, f"[{how}] 22 A0 20 -> 01 (held released)")
                if how == "S3 timeout":
                    time.sleep(S3_S + 1.0)          # no TesterPresent: S3 ends the session
                else:
                    r = uds(sock, bytes([0x10, 0x01]))
                    check(r is not None and r[:2] == b"\x50\x01", "10 01 -> 50 01")
                enter_extended_unlocked(sock, cmac, key)
                check(brake(sock) == 0x00,
                      f"[{how}] 22 A0 20 -> 00 (the stack handed control back)")

            # A tester that returns control itself: positive, and the output engaged.
            r = uds(sock, bytes([0x2F, 0xA0, 0x20, 0x03, 0x01]))
            check(r is not None and r[:4] == bytes([0x6F, 0xA0, 0x20, 0x03]), "controlled again")
            r = uds(sock, bytes([0x2F, 0xA0, 0x20, 0x00]))
            check(r == bytes([0x6F, 0xA0, 0x20, 0x00, 0x00]),
                  f"2F A0 20 00 -> 6F A0 20 00 00 (got {r and r.hex(' ')})")
            check(brake(sock) == 0x00, "engaged after returnControlToECU")
            # returnControlToECU on a DID nobody controls is positive too (clause 12.2.1).
            r = uds(sock, bytes([0x2F, 0xA0, 0x20, 0x00]))
            check(r is not None and r[:4] == bytes([0x6F, 0xA0, 0x20, 0x00]),
                  f"2F A0 20 00 on an uncontrolled DID is positive (got {r and r.hex(' ')})")
            check(server.poll() is None, "the server process is still running")
        finally:
            sock.close()
            server.terminate()
            server.wait(timeout=5)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
