#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#869, IDEA-086] End to end: after an ECUReset on native_sim the ECU answers again.

On Zephyr's own sys_arch_reboot() a native_sim reboot ends the process, so a
tester never sees the ECU again. With CONFIG_EDS_NATIVE_SIM_REBOOT_REEXEC
(platform/zephyr/native_sim/) the runner execv()s the same executable. This
script checks that from the tester's side, over raw CAN (single frames, and
first + consecutive frames for longer answers), twice in a row:

  1. 3E 00 answers 7E 00; 10 03 answers 50 03; 22 F1 86 answers the extended
     session (03)
  2. with --bms (examples/bms_ecu with native_sim_nvs.conf): 31 01 BB F0 makes
     DTC D10100 fail; after the mirror's flush interval 19 02 08 lists it
  3. 11 01 answers 51 01
  4. 3E 00 is sent every POLL_S until it answers 7E 00; the time from the
     51 01 to that answer is printed (it includes the boot)
  5. the process is the same one (same PID, still running): the reboot did
     not end it
  6. the session is the default one again: 22 F1 86 answers 01; 10 03 works
  7. with --bms: 19 02 08 still lists D10100 (NVS on ./flash.bin kept it)
  8. the ECU's output has one "re-executing" line per reset and one more
     boot banner than resets

With --expect-exit the script checks Zephyr's old behaviour instead (the
option set to n): after 51 01 the process exits and nothing answers.

Run (no sudo, a user + network namespace with its own vcan):

    unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
                       python3 scripts/e2e_native_sim_reboot.py [--bms] build/zephyr/zephyr.exe zcan0'

Exit 0 when every check passes.
"""

from __future__ import annotations

import argparse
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
MONITOR_S = 0.5          # > bms_ecu's 100 ms monitor period
FLUSH_S = 2.0            # > DTC_MIRROR_FLUSH_INTERVAL_MS (1000 ms), config/dtc_mirror.h
POLL_S = 0.05            # TesterPresent period while waiting for the ECU
RECOVERY_TIMEOUT_S = 10.0
RESETS = 2
BANNER = b"*** Booting Zephyr OS"
REEXEC = b"EDS: sys_arch_reboot called with type"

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
        sock.settimeout(max(deadline - time.monotonic(), 0.005))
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


def confirmed(sock: socket.socket) -> Optional[bytes]:
    """19 02 08: the DTC records (3 bytes + status each), or None."""
    r = uds(sock, bytes([0x19, 0x02, 0x08]))
    if r is None or r[:2] != b"\x59\x02":
        return None
    return r[3:]


def await_ecu(sock: socket.socket, timeout_s: float) -> Optional[float]:
    """3E 00 every POLL_S until 7E 00; seconds waited, or None."""
    t0 = time.monotonic()
    while time.monotonic() - t0 < timeout_s:
        r = uds(sock, b"\x3E\x00", timeout=POLL_S)
        if r == b"\x7E\x00":
            return time.monotonic() - t0
    return None


def session(sock: socket.socket) -> Optional[int]:
    r = uds(sock, b"\x22\xF1\x86")
    return r[3] if (r is not None and len(r) == 4 and r[:3] == b"\x62\xF1\x86") else None


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--bms", action="store_true", help="bms_ecu with native_sim_nvs.conf: check a DTC over the reset")
    ap.add_argument("--expect-exit", action="store_true", help="the old behaviour: the process ends at the reset")
    ap.add_argument("exe")
    ap.add_argument("iface")
    a = ap.parse_args()
    exe = os.path.abspath(a.exe)

    sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
    sock.bind((a.iface,))
    with tempfile.TemporaryDirectory(prefix="eds869-") as cwd:   # ./flash.bin lives here
        log_path = os.path.join(cwd, "ecu.log")
        with open(log_path, "wb") as log:
            ecu = subprocess.Popen([exe], cwd=cwd, stdout=log, stderr=subprocess.STDOUT)
        pid = ecu.pid
        try:
            check(await_ecu(sock, RECOVERY_TIMEOUT_S) is not None, "3E 00 -> 7E 00 after the first boot")
            r = uds(sock, b"\x10\x03")
            check(r is not None and r[:2] == b"\x50\x03", f"10 03 -> 50 03 ({hx(r)})")
            check(session(sock) == 0x03, "22 F1 86 -> 62 F1 86 03")
            if a.bms:
                r = uds(sock, b"\x31\x01\xBB\xF0")
                check(r is not None and r[:4] == b"\x71\x01\xBB\xF0", f"31 01 BB F0 -> 71 01 BB F0 ({hx(r)})")
                time.sleep(MONITOR_S + FLUSH_S)
                c = confirmed(sock)
                check(c is not None and DTC in c, f"19 02 08 lists D10100 before the reset ({hx(c)})")

            resets = 0
            for n in range(1, RESETS + 1):
                if n > 1:
                    r = uds(sock, b"\x10\x03")
                    check(r is not None and r[:2] == b"\x50\x03", f"[{n}] 10 03 -> 50 03")
                r = uds(sock, b"\x11\x01")
                check(r == b"\x51\x01", f"[{n}] 11 01 -> 51 01 ({hx(r)})")
                resets += 1
                if a.expect_exit:
                    try:
                        rc = ecu.wait(timeout=5.0)
                    except subprocess.TimeoutExpired:
                        rc = None
                    check(rc is not None, f"[{n}] the process ended at the reset (exit {rc})")
                    check(await_ecu(sock, 2.0) is None, f"[{n}] nothing answers 3E 00 after the reset")
                    break
                waited = await_ecu(sock, RECOVERY_TIMEOUT_S)
                check(waited is not None,
                      f"[{n}] 3E 00 -> 7E 00 after the reset"
                      + (f" ({waited * 1000:.0f} ms after 51 01)" if waited is not None else ""))
                check(ecu.poll() is None and ecu.pid == pid, f"[{n}] same process (PID {pid}), still running")
                check(session(sock) == 0x01, f"[{n}] 22 F1 86 -> 62 F1 86 01 (default session after the reset)")
                if a.bms:
                    c = confirmed(sock)
                    check(c is not None and DTC in c, f"[{n}] 19 02 08 still lists D10100 ({hx(c)})")
        finally:
            if ecu.poll() is None:
                ecu.terminate()
                try:
                    ecu.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    ecu.kill()
                    ecu.wait()
        out = open(log_path, "rb").read()

    banners = out.count(BANNER)
    reexecs = out.count(REEXEC)
    if a.expect_exit:
        check(reexecs == 0 and banners == 1, f"one boot, no re-exec ({banners} banner(s), {reexecs} re-exec line(s))")
    else:
        check(reexecs == resets, f"one re-exec line per reset ({reexecs} for {resets})")
        check(banners == resets + 1, f"one boot banner more than resets ({banners} for {resets})")
    if failures:
        print(out.decode(errors="replace")[-3000:])
        print(f"FAIL: {len(failures)} check(s)")
        return 1
    print("PASS: the process ended at the ECUReset (the old behaviour)" if a.expect_exit
          else "PASS: the ECU answers again after each ECUReset")
    return 0


if __name__ == "__main__":
    sys.exit(main())
