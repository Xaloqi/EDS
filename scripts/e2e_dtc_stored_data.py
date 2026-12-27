#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#734] End to end: DTC stored-data records (SID 0x19 0x05) on native_sim.

Drives examples/robot_joint_controller_ecu built for native_sim with
-DDIAG_BENCH_PERMANENT_DTC=ON and native_sim_bench_nvs.conf (NVS on the flash
simulator, so ./flash.bin keeps NVM across a restart), run with
EDS_BENCH_NO_PERMANENT=1, the same build as scripts/e2e_dtc_aging.py. Raw CAN.
The fault is set and healed with -joint_fault_file (EDS#755).

The example: DTC 0xA00101 has snapshot 0x01 "joint" (latest) and stored-data
record 0x01 (first), both {0xA003 motor temperature, 0xA000 position}. The
stored record's DIDs are copied from the snapshot's capture (one read per DID),
so at the first failure both hold the same bytes. With the fault on, the
temperature reads 100 degC (raw 0x8C); the position is a 20 s triangle wave,
so two failures 0.6 s apart capture different positions.

  1. before any failure: 19 05 01 -> 59 05 01 and 19 05 FF -> 59 05 FF (a
     supported record with nothing stored); 19 05 02 / 19 05 00 -> NRC 0x31
     (unsupported; 0x00 is the legislated record EDS has none of); a wrong
     length -> NRC 0x13; 19 85 01 (suppress bit) -> no answer
  2. fault on: 19 05 01 answers record 0x01, DTC A00101, its status, 2 DIDs:
     A003 = 8C and A000 = the snapshot's position (19 04 A00101 01, the same
     capture); 19 05 FF gives the same bytes
  3. fault off, then on again 0.6 s later (a second testFailed 0->1): the
     snapshot (latest) moves to the new position, the stored record (first)
     keeps the first one
  4. power cut: SIGKILL after the mirror's flush interval, restart in the same
     directory: 19 05 01 carries the same DID bytes
  5. 14 FF FF FF: 19 05 01 -> 59 05 01, 19 05 FF -> 59 05 FF (echoed number alone)
  6. fault on again: the first failure since the clear is captured anew

Run (no sudo, a user + network namespace with its own vcan):

    unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
                       python3 scripts/e2e_dtc_stored_data.py build/zephyr/zephyr.exe zcan0'

Exit 0 when every check passes.
"""

from __future__ import annotations

import os
import socket
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import List, Optional

REQ_ID = 0x7E0
RSP_ID = 0x7E8
CAN_FMT = "=IB3x8s"
DTC = bytes([0xA0, 0x01, 0x01])
REC = 0x01
TEMP_FAULT_RAW = 0x8C    # 100 degC + 40: the joint's temperature with the fault on
MONITOR_S = 0.3          # > the example's 100 ms monitor period (the file is read every 100 ms)
FLUSH_S = 1.5            # > DTC_MIRROR_FLUSH_INTERVAL_MS (1000 ms), config/dtc_mirror.h

failures: List[str] = []


def check(cond: bool, what: str) -> None:
    print(("PASS  " if cond else "FAIL  ") + what)
    if not cond:
        failures.append(what)


def _send(sock: socket.socket, payload: bytes) -> None:
    sock.send(struct.pack(CAN_FMT, REQ_ID, len(payload), payload.ljust(8, b"\x00")))


def uds(sock: socket.socket, req: bytes, timeout: float = 2.0) -> Optional[bytes]:
    """One single-frame request; the answer as single frame, or first frame
    answered with Flow Control (continue, no block limit, no STmin) + CFs.
    None when nothing comes within the timeout."""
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
            r = bytes(data[1:1 + (data[0] & 0x0F)])
            if len(r) == 3 and r[0] == 0x7F and r[2] == 0x78:
                continue                                # response pending
            return r
        if kind == 1:
            total = ((data[0] & 0x0F) << 8) | data[1]
            buf = bytearray(data[2:8])
            _send(sock, bytes([0x30, 0x00, 0x00]))
        elif kind == 2 and total:
            buf += data[1:8]
            if len(buf) >= total:
                return bytes(buf[:total])
    return None


def hx(b: Optional[bytes]) -> str:
    return "none" if b is None else b.hex(" ")


def start(exe: str, cwd: str) -> subprocess.Popen:
    env = dict(os.environ, EDS_BENCH_NO_PERMANENT="1")
    p = subprocess.Popen([exe, "-joint_fault_file=" + str(Path(cwd) / "fault")], cwd=cwd,
                         env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(2.0)
    return p


def fault(cwd: str, mode: str) -> None:
    (Path(cwd) / "fault").write_text(mode + "\n")
    time.sleep(MONITOR_S)


def stored(sock: socket.socket, rec: int = REC) -> Optional[bytes]:
    """The DID part of 59 05 01 A00101 <status> 02 {A003 t} {A000 pos}: the
    7-byte {DID, data} list after the DID count, or None if the answer is not
    one record of A00101 with two DIDs."""
    r = uds(sock, bytes([0x19, 0x05, rec]))
    if r is None or len(r) != 17 or r[:6] != bytes([0x59, 0x05, REC]) + DTC or r[7] != 2:
        print(f"      19 05 {rec:02X} -> {hx(r)}")
        return None
    return r[8:]


def snapshot(sock: socket.socket) -> Optional[bytes]:
    """The DID part of 59 04 A00101 <status> 01 02 {A003 t} {A000 pos}."""
    r = uds(sock, bytes([0x19, 0x04]) + DTC + bytes([0x01]))
    if r is None or len(r) != 17 or r[:5] != b"\x59\x04" + DTC or r[6:8] != b"\x01\x02":
        print(f"      19 04 A00101 01 -> {hx(r)}")
        return None
    return r[8:]


def did_ok(dids: Optional[bytes]) -> bool:
    """A003 = 8C (fault temperature), A000 = a position within +/-90 deg."""
    if dids is None or dids[:3] != bytes([0xA0, 0x03, TEMP_FAULT_RAW]) or dids[3:5] != b"\xA0\x00":
        return False
    return abs(int.from_bytes(dids[5:9], "big", signed=True)) <= 90000


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    exe, channel = os.path.abspath(sys.argv[1]), sys.argv[2]
    sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
    sock.bind((channel,))
    with tempfile.TemporaryDirectory(prefix="eds734-") as cwd:   # ./flash.bin lives here
        (Path(cwd) / "fault").write_text("off\n")
        ecu = start(exe, cwd)
        try:
            print("\n1. before any failure")
            for req, want, what in (
                ("190501", "590501", "supported, nothing stored: the echoed number alone"),
                ("1905ff", "5905ff", "all records, nothing stored"),
                ("190502", "7f1931", "unsupported record number -> NRC 0x31"),
                ("190500", "7f1931", "0x00 (legislated, none in EDS) -> NRC 0x31"),
                ("1905", "7f1913", "no record number -> NRC 0x13"),
                ("19050100", "7f1913", "one byte too many -> NRC 0x13"),
            ):
                r = uds(sock, bytes.fromhex(req))
                check(r == bytes.fromhex(want), f"{req} -> {want}: {what} (got {hx(r)})")
            r = uds(sock, bytes.fromhex("198501"), timeout=0.5)
            check(r is None, f"19 85 01 (suppress bit) -> no answer (got {hx(r)})")

            print("\n2. the first failure")
            fault(cwd, "on")
            first = stored(sock)
            snap = snapshot(sock)
            check(did_ok(first), f"19 05 01: A003 = 8C, A000 a position ({hx(first)})")
            check(first is not None and first == snap,
                  f"stored record = snapshot, one capture ({hx(first)} / {hx(snap)})")
            r_all = uds(sock, bytes([0x19, 0x05, 0xFF]))
            r_one = uds(sock, bytes([0x19, 0x05, REC]))
            check(r_all is not None and r_all == r_one, f"19 05 FF = 19 05 01 ({hx(r_all)})")

            print("\n3. a second failure: snapshot latest, stored data first")
            fault(cwd, "off")
            time.sleep(0.3)
            fault(cwd, "on")
            snap2 = snapshot(sock)
            again = stored(sock)
            check(did_ok(snap2) and snap2 != snap,
                  f"19 04 A00101 01 moved to the new position ({hx(snap2)})")
            check(first is not None and again == first, f"19 05 01 keeps the first failure ({hx(again)})")

            print("\n4. power cut")
            time.sleep(FLUSH_S)
            ecu.kill()
            ecu.wait(timeout=5)
            print(f"      SIGKILL {FLUSH_S:.1f} s after the last failure, restart in the same directory")
            ecu = start(exe, cwd)
            after = stored(sock)
            check(first is not None and after == first, f"19 05 01 after the restart: the same DID bytes ({hx(after)})")

            print("\n5. clear")
            r = uds(sock, bytes([0x14, 0xFF, 0xFF, 0xFF]))
            check(r == b"\x54", f"14 FF FF FF -> 54 (got {hx(r)})")
            fault(cwd, "off")
            for req, want in (("190501", "590501"), ("1905ff", "5905ff")):
                r = uds(sock, bytes.fromhex(req))
                check(r == bytes.fromhex(want), f"{req} -> {want} after 0x14 (got {hx(r)})")

            print("\n6. the first failure since the clear")
            fault(cwd, "on")
            new = stored(sock)
            snap3 = snapshot(sock)
            check(did_ok(new) and new == snap3 and new != first,
                  f"19 05 01 captured anew, = the snapshot ({hx(new)})")
        finally:
            ecu.kill()
            sock.close()
    print(f"\n{'FAILED: ' + str(len(failures)) if failures else 'ALL PASSED'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
