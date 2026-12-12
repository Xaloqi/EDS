#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Runtime smoke for examples/robot_arm_three_joints on native_sim: three
robot_joint_controller_ecu builds, one per joint YAML, on one CAN interface.

Each joint is the SocketCAN build of examples/robot_joint_controller_ecu with
-DROBOT_JOINT_CONFIG_DIR=examples/robot_arm_three_joints/joint<N> (see the
example's README). Over raw CAN (standard library only):

  1. each joint answers on its own IDs (0x7E1/0x7E9, 0x7E2/0x7EA, 0x7E3/0x7EB)
     with its own controller serial (0xF18C = JC-ARM0<N>), and no other joint
     answers that request
  2. a functional 3E 00 on 0x7DF gets exactly three 7E 00, one per response ID
  3. -joint_fault_file (EDS#755): the fault set on joint 2 only shows in joint
     2's 0x19 0x02, not in joints 1 and 3; healed, joint 2's testFailed clears

The interface must exist and be up (see the example's README for `unshare -rn`).

Usage: smoke_robot_arm_three_joints.py <joint1.exe> <joint2.exe> <joint3.exe> [interface]
"""

import os
import socket
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

CAN_FMT = "=IB3x8s"
FUNCTIONAL_ID = 0x7DF
JOINTS = {1: (0x7E1, 0x7E9), 2: (0x7E2, 0x7EA), 3: (0x7E3, 0x7EB)}
RSP_IDS = {rsp for _, rsp in JOINTS.values()}
DTC = 0xA00101
failures = []


def check(cond, what):
    print(("PASS  " if cond else "FAIL  ") + what)
    if not cond:
        failures.append(what)


def send(sock, can_id, payload):
    sock.send(struct.pack(CAN_FMT, can_id, len(payload), bytes(payload).ljust(8, b"\0")))


def collect(sock, window):
    """Every (id, data) on the bus for `window` seconds."""
    out = []
    deadline = time.monotonic() + window
    while time.monotonic() < deadline:
        sock.settimeout(max(deadline - time.monotonic(), 0.01))
        try:
            raw = sock.recv(16)
        except socket.timeout:
            break
        can_id, dlc, data = struct.unpack(CAN_FMT, raw)
        out.append((can_id & 0x1FFFFFFF, data[:dlc]))
    return out


def uds(sock, joint, req, timeout=2.0):
    """Physical request to one joint; the response (SF, or FF + FC + CFs) and
    the response IDs of every other frame seen meanwhile."""
    req_id, rsp_id = JOINTS[joint]
    send(sock, req_id, bytes([len(req)]) + bytes(req))
    others, buf, total = set(), bytearray(), 0
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        sock.settimeout(max(deadline - time.monotonic(), 0.01))
        try:
            raw = sock.recv(16)
        except socket.timeout:
            break
        can_id, _dlc, data = struct.unpack(CAN_FMT, raw)
        can_id &= 0x1FFFFFFF
        if can_id != rsp_id:
            if can_id in RSP_IDS:
                others.add(can_id)
            continue
        kind = data[0] >> 4
        if kind == 0:
            return bytes(data[1:1 + (data[0] & 0x0F)]), others
        if kind == 1:
            total = ((data[0] & 0x0F) << 8) | data[1]
            buf = bytearray(data[2:8])
            send(sock, req_id, bytes([0x30, 0x00, 0x00]))
        elif kind == 2 and total:
            buf += data[1:8]
            if len(buf) >= total:
                return bytes(buf[:total]), others
    return None, others


def failed_dtcs(sock, joint):
    r, _ = uds(sock, joint, [0x19, 0x02, 0x01])
    assert r is not None and r[:2] == b"\x59\x02", r
    body = r[3:]
    return {int.from_bytes(body[i:i + 3], "big"): body[i + 3] for i in range(0, len(body), 4)}


def wait_for(cond, timeout=2.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if cond():
            return True
        time.sleep(0.1)
    return False


def main():
    exes = [os.path.abspath(p) for p in sys.argv[1:4]]
    iface = sys.argv[4] if len(sys.argv) > 4 else "zcan0"
    sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
    sock.bind((iface,))
    procs = []
    with tempfile.TemporaryDirectory(prefix="three-joints-") as tmp:
        ctl = {}
        for n, exe in enumerate(exes, start=1):
            d = Path(tmp) / f"joint{n}"
            d.mkdir()
            ctl[n] = d / "fault"
            ctl[n].write_text("off\n")
            procs.append(subprocess.Popen([exe, f"-joint_fault_file={ctl[n]}"], cwd=d,
                                          stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        try:
            for n in JOINTS:
                if not wait_for(lambda n=n: uds(sock, n, [0x3E, 0x00], 0.2)[0] is not None, 5.0):
                    raise SystemExit(f"FAIL: joint {n} did not answer on {iface}")
            collect(sock, 0.3)

            for n in JOINTS:
                r, others = uds(sock, n, [0x22, 0xF1, 0x8C])
                want = b"\x62\xF1\x8C" + f"JC-ARM0{n}".encode()
                check(r == want, f"joint {n}: 22 F1 8C on 0x{JOINTS[n][0]:03X} -> {r.decode('latin-1')[3:] if r else None}")
                check(not others, f"joint {n}: no other joint answered (saw {sorted(hex(i) for i in others)})")

            send(sock, FUNCTIONAL_ID, bytes([0x02, 0x3E, 0x00]))
            seen = [(i, d) for i, d in collect(sock, 0.5) if i in RSP_IDS]
            check(sorted(i for i, _ in seen) == sorted(RSP_IDS) and
                  all(d[:3] == b"\x02\x7E\x00" for _, d in seen),
                  f"functional 3E 00 on 0x7DF: {len(seen)} answers from "
                  f"{sorted(hex(i) for i, _ in seen)}")

            ctl[2].write_text("on\n")
            check(wait_for(lambda: DTC in failed_dtcs(sock, 2)), "joint 2: fault on -> 0xA00101 failed")
            check(DTC not in failed_dtcs(sock, 1) and DTC not in failed_dtcs(sock, 3),
                  "joints 1 and 3: no 0xA00101 (fault memory is per joint)")
            ctl[2].write_text("off\n")
            check(wait_for(lambda: DTC not in failed_dtcs(sock, 2)), "joint 2: fault off -> testFailed clear")
        finally:
            for p in procs:
                p.terminate()
            for p in procs:
                p.wait(timeout=5)
    if failures:
        print(f"{len(failures)} check(s) failed")
        return 1
    print("THREE JOINTS OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
