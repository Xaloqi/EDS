#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#827] End to end: operation cycles and DTC aging on native_sim.

Drives examples/robot_joint_controller_ecu built for native_sim with
-DDIAG_BENCH_PERMANENT_DTC=ON and native_sim_bench_nvs.conf (NVS on the flash
simulator, so ./flash.bin keeps NVM across a restart), run with
EDS_BENCH_NO_PERMANENT=1 so 0xA00101 is not marked permanent. Raw CAN, as
scripts/e2e_dtc_records.py. The fault is set and healed with
-joint_fault_file (EDS#755).

The example: operation cycles on (CONFIG_EDS_DTC_OPERATION_CYCLE), 0xA00101
ages after 3 cycles, extended data 0x02 is its aging counter, main.c starts a
cycle at boot and routine 0xFF10 starts the next one. The 100 ms monitor
reports in every cycle (failed or passed), so every cycle is tested: the
script waits more than 100 ms after each cycle start.

Counting cycles: the fault is set and healed in the boot cycle, so the first
31 01 FF 10 settles a failed cycle (counter 0). Threshold 3 needs four calls
after the fault: counters 0, 1, 2, 3.

  1. aging: fault on, then off; 10 03; four 31 01 FF 10. 19 06 A00101 02 reads
     0, 1, 2, 3; then 19 02 08 does not list A00101 (aged), 19 02 20 does
     (healed: testFailedSinceLastClear kept), 19 0C / 19 0E still name it
     (first / most recent confirmed, ISO 14229-1:2026 §11.3.1.13)
  2. power cut, tested cycle in NVM: as 1, but SIGKILL after the third call
     (counter 2) and more than DTC_MIRROR_FLUSH_INTERVAL_MS (1 s) of waiting,
     then a restart in the same directory. What NVM holds decides the result:
     a cycle start that changes a counter is written at the next tick if the
     mirror has not written for 1 s, else 1 s after its last write; the
     monitor's report in the new cycle (bit 6 cleared) causes no write. The
     first call comes 1.5 s after the last write, so it is written at once;
     calls two and three follow 0.2 s apart, and their changes are written
     together 1 s after the first, after the monitor's report in the third
     cycle: NVM holds a tested, passed cycle. The boot's own cycle start
     settles it: the counter steps 2 -> 3 and the DTC ages at boot.
  3. power cut, untested cycle in NVM: as 2, but the third call comes 2.5 s
     after the second, so the mirror writes it at once, before the monitor's
     report. NVM holds an untested cycle: after the restart the counter stays
     2 and the DTC stays confirmed. A cycle lost to a power cut only delays
     aging (the safe direction, scoping note §4.4).

No 0x14 anywhere: aging alone clears confirmedDTC.

Run (no sudo, a user + network namespace with its own vcan):

    unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
                       python3 scripts/e2e_dtc_aging.py build/zephyr/zephyr.exe zcan0'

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
from typing import Dict, List, Optional

REQ_ID = 0x7E0
RSP_ID = 0x7E8
CAN_FMT = "=IB3x8s"
DTC = bytes([0xA0, 0x01, 0x01])
DTC_INT = 0xA00101
REC_AGING = 0x02
CONFIRMED = 0x08
TFSLC = 0x20
MONITOR_S = 0.2          # > the example's 100 ms monitor period
FLUSH_S = 1.5            # > DTC_MIRROR_FLUSH_INTERVAL_MS (1000 ms), config/dtc_mirror.h
START_OP_CYCLE = bytes([0x31, 0x01, 0xFF, 0x10])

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
    env = dict(os.environ, EDS_BENCH_NO_PERMANENT="1")
    p = subprocess.Popen([exe, "-joint_fault_file=" + str(Path(cwd) / "fault")], cwd=cwd,
                         env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(2.0)
    return p


def fault(cwd: str, mode: str) -> None:
    (Path(cwd) / "fault").write_text(mode + "\n")
    time.sleep(MONITOR_S)            # the file is read every 100 ms, then the monitor reports


def by_mask(sock: socket.socket, mask: int) -> Dict[int, int]:
    """19 02 <mask>: {dtc: status}."""
    r = uds(sock, bytes([0x19, 0x02, mask]))
    if r is None or r[:2] != b"\x59\x02":
        return {-1: -1}
    body = r[3:]
    return {int.from_bytes(body[i:i + 3], "big"): body[i + 3] for i in range(0, len(body), 4)}


def aging_counter(sock: socket.socket) -> int:
    """19 06 A00101 02 -> 59 06 A0 01 01 <status> 02 <counter>; -1 otherwise."""
    r = uds(sock, bytes([0x19, 0x06]) + DTC + bytes([REC_AGING]))
    if r is None or len(r) != 8 or r[:5] != b"\x59\x06" + DTC or r[6] != REC_AGING:
        print(f"      19 06 A00101 02 -> {hx(r)}")
        return -1
    return r[7]


def status(sock: socket.socket) -> int:
    return by_mask(sock, 0xFF).get(DTC_INT, -1)


def start_cycle(sock: socket.socket) -> bool:
    """3E 00 keeps the extended session; 31 01 FF 10 starts the next cycle,
    then the monitor reports in it."""
    uds(sock, bytes([0x3E, 0x00]))
    r = uds(sock, START_OP_CYCLE)
    time.sleep(MONITOR_S)
    return r == bytes([0x71, 0x01, 0xFF, 0x10])


def fault_in_the_boot_cycle(sock: socket.socket, cwd: str) -> None:
    fault(cwd, "on")
    st = status(sock)
    check(st == 0x2B, f"fault on: 0xA00101 status 0x2B (failed, confirmed), got 0x{st & 0xFF:02X}")
    fault(cwd, "off")
    st = status(sock)
    check(st == 0x2A, "fault off: testFailed clear, testFailedThisOperationCycle kept until "
                      f"the cycle ends: 0x2A, got 0x{st & 0xFF:02X}")
    r = uds(sock, bytes([0x10, 0x03]))
    check(r is not None and r[:2] == b"\x50\x03", "10 03 -> 50 03")


def aging(exe: str, sock: socket.socket) -> None:
    print("\n1. aging: four cycle starts after a fault in the boot cycle")
    with tempfile.TemporaryDirectory(prefix="eds827-") as cwd:   # ./flash.bin lives here
        (Path(cwd) / "fault").write_text("off\n")
        ecu = start(exe, cwd)
        try:
            check(aging_counter(sock) == 0, "19 06 A00101 02 before any fault -> counter 0")
            fault_in_the_boot_cycle(sock, cwd)
            for n, want in enumerate((0, 1, 2, 3), start=1):
                ok = start_cycle(sock)
                got = aging_counter(sock)
                st = status(sock)
                check(ok and got == want,
                      f"31 01 FF 10 #{n} -> 71 01 FF 10; aging counter {want} (got {got}), "
                      f"status 0x{st & 0xFF:02X}")
                if want < 3:
                    check(st & CONFIRMED, f"  still confirmed after {want} counted cycle(s)")
            aged = by_mask(sock, 0x08)
            check(DTC_INT not in aged, f"19 02 08: A00101 aged, not listed (got {aged})")
            healed = by_mask(sock, 0x20)
            check(DTC_INT in healed and not healed[DTC_INT] & CONFIRMED,
                  f"19 02 20: A00101 listed, healed (testFailedSinceLastClear kept) {healed}")
            for sub, name in ((0x0C, "first"), (0x0E, "most recent")):
                r = uds(sock, bytes([0x19, sub]))
                check(r is not None and len(r) == 7 and r[:2] == bytes([0x59, sub])
                      and r[3:6] == DTC,
                      f"19 {sub:02X}: A00101 is still the {name} confirmed DTC ({hx(r)})")
            check(aging_counter(sock) == 3, "19 06 A00101 02 -> 3")
            start_cycle(sock)
            check(aging_counter(sock) == 3, "another tested cycle: the counter holds at 3")
        finally:
            ecu.kill()


def power_cut(exe: str, sock: socket.socket, gap_s: float, want: int, label: str) -> None:
    print(f"\n{label}")
    with tempfile.TemporaryDirectory(prefix="eds827-") as cwd:
        (Path(cwd) / "fault").write_text("off\n")
        ecu = start(exe, cwd)
        try:
            fault_in_the_boot_cycle(sock, cwd)
            time.sleep(FLUSH_S)              # the next write (call #1) happens at once
            uds(sock, bytes([0x3E, 0x00]))
            check(start_cycle(sock) and aging_counter(sock) == 0, "31 01 FF 10 #1 -> counter 0")
            check(start_cycle(sock) and aging_counter(sock) == 1, "31 01 FF 10 #2 -> counter 1")
            if gap_s > MONITOR_S:
                time.sleep(gap_s - MONITOR_S)
                uds(sock, bytes([0x3E, 0x00]))
            check(start_cycle(sock) and aging_counter(sock) == 2,
                  f"31 01 FF 10 #3 ({gap_s:.1f} s after #2) -> counter 2, confirmed")
            time.sleep(FLUSH_S)
            ecu.kill()
            ecu.wait(timeout=5)
            print(f"      SIGKILL {FLUSH_S:.1f} s after #3, restart in the same directory")
            ecu = start(exe, cwd)
            got = aging_counter(sock)
            st = status(sock)
            check(got == want, f"after the restart the aging counter is {want} (got {got})")
            if want == 3:
                check(not st & CONFIRMED and st & TFSLC,
                      f"aged at boot: confirmed clear, testFailedSinceLastClear kept "
                      f"(0x{st & 0xFF:02X})")
            else:
                check(st & CONFIRMED, f"not aged: still confirmed (0x{st & 0xFF:02X})")
        finally:
            ecu.kill()


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    exe, channel = os.path.abspath(sys.argv[1]), sys.argv[2]
    sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
    sock.bind((channel,))
    try:
        aging(exe, sock)
        power_cut(exe, sock, MONITOR_S, 3,
                  "2. power cut after 2 counted cycles, the running cycle tested in NVM")
        power_cut(exe, sock, 2.5, 2,
                  "3. power cut after 2 counted cycles, the running cycle untested in NVM")
    finally:
        sock.close()
    print(f"\n{'FAILED: ' + str(len(failures)) if failures else 'ALL PASSED'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
