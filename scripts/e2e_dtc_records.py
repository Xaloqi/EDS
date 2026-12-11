#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#388] End to end: DTC snapshot and extended-data records on native_sim.

Drives examples/bms_ecu built for native_sim with native_sim_nvs.conf (NVS on
the flash simulator, so ./flash.bin keeps NVM across a restart), over raw CAN
(single frames, and first + consecutive frames for the longer answers).

The example's YAML gives every DTC snapshot 0x01 "pack" (latest: DB00 DB01 DD00
DE00) and extended-data 0x01 (occurrence counter); the two cell-voltage DTCs
also get snapshot 0x02 "cells" (first: DC01-DC04) and extended-data 0x10 (the
cell group that tripped, from dtc_extdata_app_read()). Routine 0xBBF0 lifts
cell group 1 to 4.30 V per cell; the example's 100 ms monitor then sets DTC
0xD10100 and the records are captured in the monitor's thread.

  1. before any failure: 19 04 / 19 06 for D10100 answer the DTC and status
     alone (a supported record with nothing stored is a positive answer)
  2. 10 03, 31 01 BB F0: D10100 fails; 19 03 lists (D10100, 01) and (D10100, 02);
     19 04 D10100 FF and 19 06 D10100 FF carry the captured bytes
  3. 31 02 BB F0, then 31 01 BB F0 again: a second testFailed rise; the
     occurrence counter is 2
  4. power cut: the ECU is killed (SIGKILL, no 11 01, no controlled flush)
     after the mirror's flush interval and started again in the same
     directory: 19 03 / 19 04 / 19 06 answer the same records; the status
     keeps confirmedDTC, and the monitor's first result (the restarted pack
     is healthy) clears testFailed without touching the records
  5. 14 FF FF FF: the records are gone with the status

Run (no sudo, a user + network namespace with its own vcan):

    unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
                       python3 scripts/e2e_dtc_records.py build/zephyr/zephyr.exe zcan0'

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
from typing import List, Optional

REQ_ID = 0x7E0
RSP_ID = 0x7E8
CAN_FMT = "=IB3x8s"
DTC = bytes([0xD1, 0x01, 0x00])
MONITOR_S = 0.5          # > the example's 100 ms monitor period
FLUSH_S = 2.0            # > DTC_MIRROR_FLUSH_INTERVAL_MS (1000 ms), config/dtc_mirror.h

# Snapshot 0x01 "pack": DB00 pack voltage 357120 mV, DB01 0 A, DD00 25 degC
# (+40), DE00 50 % (0.4 %/LSB): the boot values of src/bms_sim.c.
PACK = bytes.fromhex("01 04  DB00 00057300  DB01 0000  DD00 41  DE00 7D")
# Snapshot 0x02 "cells": group 1 at 12 x 4300 mV (routine 0xBBF0), groups 2-4
# at 12 x 3720 mV.
CELLS = bytes.fromhex("02 04  DC01 C990  DC02 AE60  DC03 AE60  DC04 AE60")

failures: List[str] = []


def check(cond: bool, what: str) -> None:
    print(("PASS  " if cond else "FAIL  ") + what)
    if not cond:
        failures.append(what)


def _send(sock: socket.socket, payload: bytes) -> None:
    sock.send(struct.pack(CAN_FMT, REQ_ID, len(payload), payload.ljust(8, b"\x00")))


def uds(sock: socket.socket, req: bytes, timeout: float = 2.0) -> Optional[bytes]:
    """One single-frame request; the answer as single frame, or first frame
    answered with Flow Control (continue, no block limit, no STmin) + CFs."""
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
    p = subprocess.Popen([exe], cwd=cwd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(2.0)
    return p


def read_records(sock: socket.socket, tag: str):
    """19 03, 19 04 D10100 FF, 19 06 D10100 FF."""
    r03 = uds(sock, bytes([0x19, 0x03]))
    r04 = uds(sock, bytes([0x19, 0x04]) + DTC + b"\xFF")
    r06 = uds(sock, bytes([0x19, 0x06]) + DTC + b"\xFF")
    print(f"      [{tag}] 19 03 -> {hx(r03)}")
    print(f"      [{tag}] 19 04 -> {hx(r04)}")
    print(f"      [{tag}] 19 06 -> {hx(r06)}")
    return r03, r04, r06


def inject(sock: socket.socket, on: bool) -> bool:
    sub = 0x01 if on else 0x02
    r = uds(sock, bytes([0x31, sub, 0xBB, 0xF0]))
    time.sleep(MONITOR_S)
    return r is not None and r[:4] == bytes([0x71, sub, 0xBB, 0xF0])


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    exe, channel = os.path.abspath(sys.argv[1]), sys.argv[2]
    sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
    sock.bind((channel,))
    with tempfile.TemporaryDirectory(prefix="eds388-") as cwd:   # ./flash.bin lives here
        ecu = start(exe, cwd)
        try:
            # 1. Nothing stored yet: the DTC and its status alone.
            _r03, r04, r06 = read_records(sock, "boot")
            check(r04 is not None and len(r04) == 6 and r04[:5] == b"\x59\x04" + DTC,
                  "19 04 D10100 FF before a failure -> 59 04 D1 01 00 <status>, no record")
            check(r06 is not None and len(r06) == 6 and r06[:5] == b"\x59\x06" + DTC,
                  "19 06 D10100 FF before a failure -> 59 06 D1 01 00 <status>, no record")

            # 2. First failure.
            r = uds(sock, bytes([0x10, 0x03]))
            check(r is not None and r[:2] == b"\x50\x03", "10 03 -> 50 03")
            check(inject(sock, True), "31 01 BB F0 -> 71 01 BB F0 (cell group 1 over OV)")
            r03, r04, r06 = read_records(sock, "failed")
            check(r03 is not None and DTC + b"\x01" in r03 and DTC + b"\x02" in r03,
                  "19 03 lists (D10100, 01) and (D10100, 02)")
            check(r04 is not None and r04[:5] == b"\x59\x04" + DTC and (r04[5] & 0x01)
                  and r04[6:] == PACK + CELLS,
                  "19 04 D10100 FF -> testFailed, snapshot 01 pack + 02 cells (group 1 at 4.30 V)")
            check(r06 == b"\x59\x06" + DTC + bytes([r06[5] if r06 else 0]) + bytes.fromhex("01 01 10 01"),
                  "19 06 D10100 FF -> 01: occurrence 1, 10: group 1")

            # 3. Second occurrence.
            check(inject(sock, False), "31 02 BB F0 -> 71 02 BB F0 (group 1 back)")
            r = uds(sock, bytes([0x19, 0x04]) + DTC + b"\x01")
            check(r is not None and len(r) > 5 and not (r[5] & 0x01),
                  "testFailed cleared by the monitor")
            check(inject(sock, True), "31 01 BB F0 again")
            _r03, _r04, r06 = read_records(sock, "again")
            check(r06 is not None and r06[6:] == bytes.fromhex("01 02 10 01"),
                  "19 06 D10100 FF -> occurrence counter 2")
            before = read_records(sock, "before power cut")

            # 4. Power cut after the flush interval, restart in the same cwd.
            time.sleep(FLUSH_S)
            ecu.kill()
            ecu.wait(timeout=5)
            ecu = start(exe, cwd)
            after = read_records(sock, "after restart")
            same = (after[0] == before[0] and None not in after
                    and after[1][:5] + after[1][6:] == before[1][:5] + before[1][6:]
                    and after[2][:5] + after[2][6:] == before[2][:5] + before[2][6:])
            check(same, "19 03 / 19 04 / 19 06: the same records after a power cut")
            check(after[1] is not None and (after[1][5] & 0x08) and not (after[1][5] & 0x01),
                  "after the restart: still confirmed; testFailed 0 (the monitor's first "
                  "result: group 1 is back at 3.72 V), records untouched")

            # 5. Clear.
            r = uds(sock, bytes([0x14, 0xFF, 0xFF, 0xFF]))
            check(r == b"\x54", f"14 FF FF FF -> 54 (got {hx(r)})")
            r03, r04, r06 = read_records(sock, "cleared")
            check(r03 == b"\x59\x03", "19 03 -> 59 03, no record")
            check(r04 is not None and len(r04) == 6, "19 04 D10100 FF -> no record after 0x14")
            check(r06 is not None and len(r06) == 6, "19 06 D10100 FF -> no record after 0x14")
        finally:
            ecu.kill()
            sock.close()
    print(f"\n{'FAILED: ' + str(len(failures)) if failures else 'ALL PASSED'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
