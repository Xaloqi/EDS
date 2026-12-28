#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#828] End to end: SID 0x86 ResponseOnEvent (onDTCStatusChange) on native_sim.

Raw CAN sockets, as scripts/e2e_dtc_records.py, never a UDS client library:
an event is an unsolicited frame on the response ID, and a client that takes
any frame on that ID as the answer to its request would mistake one for the
other (TestLab#175). Every frame on 0x7E8 is read here; a frame that is not
the answer to the request in flight is counted as an event.

CAN rows (examples/robot_joint_controller_ecu, built for native_sim with
native_sim_socketcan.conf; the fault is set and healed with -joint_fault_file,
EDS#755):

  1. 86 01 02 01 19 0D (setup: testFailed, STRT 19 0D) and 86 05 02 (start):
     the positive responses byte for byte; 86 04 02 reports the event
  2. fault on: exactly one single frame on 0x7E8, 59 0D <avail> A0 01 01 <st>
     with testFailed set; fault off: exactly one, testFailed clear
  3. 10 s with no change: no frame
  4. an event while a multi-frame response (22 F1 90, 17 B) waits for its
     Flow Control: the response's CFs first, then the event, one frame
  5. 86 00 02 (stop): a change sends nothing; 86 05 02 again: it sends one
  6. mask 0x08 with 19 0E: fault on sends one (confirmedDTC set); fault off
     sends none (a heal keeps confirmedDTC)
  7. sessions (ISO 14229-1:2026 §9.9.1 rule e): 10 03 stops the event (no
     frame on a change), S3 expiry back to default restarts it (one frame);
     10 03 then 10 01 restarts it as well
  8. 86 06 02 (clear): 86 04 02 reports no event, a change sends nothing

DoIP rows (examples/dual_transport_ecu): see run_dual().

Run (no sudo, a user + network namespace with its own vcan, and for dual a TAP):

    unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
                       python3 scripts/e2e_roe.py can build/zephyr/zephyr.exe zcan0'
    unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
                       ip tuntap add zeth mode tap && ip link set zeth up &&
                       ip addr add 192.0.2.2/24 dev zeth &&
                       python3 scripts/e2e_roe.py dual build/zephyr/zephyr.exe zcan0'

Exit 0 when every check passes.
"""

from __future__ import annotations

import os
import re
import socket
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import List, Optional, Tuple

REQ_ID = 0x7E0
RSP_ID = 0x7E8
CAN_FMT = "=IB3x8s"
DTC = bytes([0xA0, 0x01, 0x01])
TEST_FAILED = 0x01
CONFIRMED = 0x08
MONITOR_S = 0.3          # > the 100 ms fault-file poll + the 100 ms monitor
SETTLE_S = 0.5           # > the event scheduler tick (10 ms), with margin
S3_S = 5.0               # timing.s3_server_timeout_ms of the example

failures: List[str] = []


def check(cond: bool, what: str) -> None:
    print(("PASS  " if cond else "FAIL  ") + what)
    if not cond:
        failures.append(what)


def hx(b: Optional[bytes]) -> str:
    return "none" if b is None else b.hex(" ")


class Can:
    """Raw CAN on one interface: requests on 0x7E0, every frame on 0x7E8 read.

    Frames on 0x7E8 that are not the answer to the request in flight go to
    `events` (single frames, or the reassembled payload of a multi-frame
    event) with their arrival order.
    """

    def __init__(self, iface: str) -> None:
        self.sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
        self.sock.setsockopt(socket.SOL_CAN_RAW, socket.CAN_RAW_FILTER,
                             struct.pack("=II", RSP_ID, 0x7FF))
        self.sock.bind((iface,))
        self.events: List[bytes] = []

    def send(self, payload: bytes) -> None:
        self.sock.send(struct.pack(CAN_FMT, REQ_ID, len(payload), payload.ljust(8, b"\x00")))

    def recv(self, timeout: float) -> Optional[bytes]:
        self.sock.settimeout(max(timeout, 0.001))
        try:
            raw = self.sock.recv(16)
        except socket.timeout:
            return None
        _can_id, _dlc, data = struct.unpack(CAN_FMT, raw)
        return bytes(data)

    def _reassemble(self, first: bytes, deadline: float) -> Optional[bytes]:
        total = ((first[0] & 0x0F) << 8) | first[1]
        buf = bytearray(first[2:8])
        self.send(bytes([0x30, 0x00, 0x00]))
        while len(buf) < total and time.monotonic() < deadline:
            f = self.recv(deadline - time.monotonic())
            if f is None:
                return None
            if f[0] >> 4 == 2:
                buf += f[1:8]
        return bytes(buf[:total]) if len(buf) >= total else None

    def _answers(self, req: bytes, r: bytes) -> bool:
        return (r[0] == req[0] + 0x40) or (len(r) >= 2 and r[0] == 0x7F and r[1] == req[0])

    def uds(self, req: bytes, timeout: float = 2.0) -> Optional[bytes]:
        """A single-frame request and its answer; frames that are not the
        answer are events."""
        self.send(bytes([len(req)]) + req)
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            f = self.recv(deadline - time.monotonic())
            if f is None:
                break
            kind = f[0] >> 4
            if kind == 0:
                r = f[1:1 + (f[0] & 0x0F)]
            elif kind == 1:
                r = self._reassemble(f, deadline)
                if r is None:
                    break
            else:
                continue
            if len(r) == 3 and r[0] == 0x7F and r[2] == 0x78:
                continue
            if self._answers(req, r):
                return r
            self.events.append(r)
        return None

    def collect(self, secs: float) -> List[bytes]:
        """Every message on 0x7E8 for secs (and the events seen before)."""
        out = self.events
        self.events = []
        deadline = time.monotonic() + secs
        while time.monotonic() < deadline:
            f = self.recv(deadline - time.monotonic())
            if f is None:
                break
            if f[0] >> 4 == 0:
                out.append(f[1:1 + (f[0] & 0x0F)])
            elif f[0] >> 4 == 1:
                r = self._reassemble(f, deadline)
                if r is not None:
                    out.append(r)
        return out

    def drain(self) -> None:
        self.collect(0.05)


def start(exe: str, cwd: str, args: Tuple[str, ...] = ()) -> subprocess.Popen:
    # The ECU runs in a temporary directory (its fault file, its NVS): a path
    # relative to the caller's directory, as CI passes it, must be resolved first.
    exe = str(Path(exe).resolve())
    p = subprocess.Popen([exe, *args], cwd=cwd,
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(2.0)
    return p


def fault(cwd: str, mode: str) -> None:
    (Path(cwd) / "fault").write_text(mode + "\n")
    time.sleep(MONITOR_S)


def is_event(r: bytes, subfn: int) -> bool:
    return len(r) == 7 and r[0] == 0x59 and r[1] == subfn and r[3:6] == DTC


def arm(can: Can, mask: int, strt: bytes, tag: str) -> None:
    r = can.uds(bytes([0x86, 0x01, 0x02, mask]) + strt)
    check(r == bytes([0xC6, 0x01, 0x00, 0x02, mask]) + strt,
          f"{tag}: setup 86 01 02 {mask:02X} {strt.hex(' ')} -> {hx(r)}")
    r = can.uds(bytes([0x86, 0x05, 0x02]))
    check(r == bytes([0xC6, 0x05, 0x00, 0x02]), f"{tag}: start 86 05 02 -> {hx(r)}")


def toggle(can: Can, cwd: str, mode: str) -> List[bytes]:
    can.drain()
    fault(cwd, mode)
    return can.collect(SETTLE_S)


def run_can(exe: str, iface: str) -> None:
    with tempfile.TemporaryDirectory() as cwd:
        (Path(cwd) / "fault").write_text("off\n")
        p = start(exe, cwd, ("-joint_fault_file=" + str(Path(cwd) / "fault"),))
        can = Can(iface)
        try:
            # 1. setup, start, report
            arm(can, TEST_FAILED, bytes([0x19, 0x0D]), "1")
            r = can.uds(bytes([0x86, 0x04, 0x02]))
            check(r == bytes.fromhex("C6 04 01 01 02 01 19 0D"),
                  f"1: report 86 04 02 -> {hx(r)}")

            # 2. one event per change
            ev = toggle(can, cwd, "on")
            check(len(ev) == 1 and is_event(ev[0], 0x0D) and (ev[0][6] & TEST_FAILED) != 0,
                  f"2: fault on -> exactly one event with testFailed: {[hx(e) for e in ev]}")
            check(all(len(e) <= 7 for e in ev), "2: the event is one classic CAN single frame")
            ev = toggle(can, cwd, "off")
            check(len(ev) == 1 and is_event(ev[0], 0x0D) and (ev[0][6] & TEST_FAILED) == 0,
                  f"2: fault off -> exactly one event, testFailed clear: {[hx(e) for e in ev]}")

            # 3. quiet
            ev = can.collect(10.0)
            check(ev == [], f"3: 10 s with no change -> no frame: {[hx(e) for e in ev]}")

            # 4. an event while a multi-frame response waits for its FC
            can.drain()
            can.send(bytes([0x03, 0x22, 0xF1, 0x90]))
            first = can.recv(1.0)
            check(first is not None and first[0] >> 4 == 1,
                  f"4: 22 F1 90 answers with a first frame: {hx(first)}")
            (Path(cwd) / "fault").write_text("on\n")   # the change, while TX waits for FC
            time.sleep(MONITOR_S)
            early = []
            while True:
                f = can.recv(0.05)
                if f is None:
                    break
                early.append(f)
            check(early == [], f"4: nothing while the response waits for FC: {[hx(f) for f in early]}")
            order: List[str] = []
            if first is not None:
                total = ((first[0] & 0x0F) << 8) | first[1]
                got = 6
                can.send(bytes([0x30, 0x00, 0x00]))
                deadline = time.monotonic() + 2.0
                while time.monotonic() < deadline:
                    f = can.recv(deadline - time.monotonic())
                    if f is None:
                        break
                    if f[0] >> 4 == 2 and got < total:
                        got += 7
                        order.append("CF")
                    elif f[0] >> 4 == 0:
                        r = f[1:1 + (f[0] & 0x0F)]
                        order.append("EV" if is_event(r, 0x0D) else "SF?" + r.hex())
                        if got >= total:
                            break
            check(order[-1:] == ["EV"] and order.count("EV") == 1 and "SF?" not in "".join(order)
                  and order[:-1] == ["CF"] * (len(order) - 1) and len(order) >= 3,
                  f"4: the response's CFs, then one event: {order}")
            toggle(can, cwd, "off")                     # its own event, not checked here

            # 5. stop, start
            r = can.uds(bytes([0x86, 0x00, 0x02]))
            check(r == bytes([0xC6, 0x00, 0x00, 0x02]), f"5: stop 86 00 02 -> {hx(r)}")
            ev = toggle(can, cwd, "on")
            check(ev == [], f"5: stopped, fault on -> no frame: {[hx(e) for e in ev]}")
            r = can.uds(bytes([0x86, 0x05, 0x02]))
            check(r == bytes([0xC6, 0x05, 0x00, 0x02]), f"5: start again -> {hx(r)}")
            ev = toggle(can, cwd, "off")
            check(len(ev) == 1 and is_event(ev[0], 0x0D),
                  f"5: started again, fault off -> one event: {[hx(e) for e in ev]}")

            # 6. confirmedDTC with 19 0E
            arm(can, CONFIRMED, bytes([0x19, 0x0E]), "6")
            r = can.uds(bytes([0x14, 0xFF, 0xFF, 0xFF]))
            check(r == bytes([0x54]), f"6: 14 FF FF FF -> {hx(r)}")
            ev = can.collect(SETTLE_S)
            check(ev == [], f"6: 0x14 sends no event: {[hx(e) for e in ev]}")
            ev = toggle(can, cwd, "on")
            check(len(ev) == 1 and is_event(ev[0], 0x0E) and (ev[0][6] & CONFIRMED) != 0,
                  f"6: fault on -> one 59 0E event, confirmedDTC set: {[hx(e) for e in ev]}")
            ev = toggle(can, cwd, "off")
            check(ev == [], f"6: healed, confirmedDTC kept -> no frame: {[hx(e) for e in ev]}")

            # 7. sessions (rule e)
            arm(can, TEST_FAILED, bytes([0x19, 0x0D]), "7")
            r = can.uds(bytes([0x10, 0x03]))
            check(r is not None and r[:2] == bytes([0x50, 0x03]), f"7: 10 03 -> {hx(r)}")
            ev = toggle(can, cwd, "on")
            check(ev == [], f"7: extended session, fault on -> no frame: {[hx(e) for e in ev]}")
            time.sleep(S3_S + 0.5)                      # S3 expires: back to default
            r = can.uds(bytes([0x22, 0xF1, 0x86]))
            check(r == bytes([0x62, 0xF1, 0x86, 0x01]), f"7: after S3 the session is default: {hx(r)}")
            ev = toggle(can, cwd, "off")
            check(len(ev) == 1 and is_event(ev[0], 0x0D),
                  f"7: restarted after S3, fault off -> one event: {[hx(e) for e in ev]}")
            r = can.uds(bytes([0x10, 0x03]))
            ev = toggle(can, cwd, "on")
            check(ev == [], f"7: 10 03 again, fault on -> no frame: {[hx(e) for e in ev]}")
            r = can.uds(bytes([0x10, 0x01]))
            check(r is not None and r[:2] == bytes([0x50, 0x01]), f"7: 10 01 -> {hx(r)}")
            ev = toggle(can, cwd, "off")
            check(len(ev) == 1 and is_event(ev[0], 0x0D),
                  f"7: restarted by 10 01, fault off -> one event: {[hx(e) for e in ev]}")

            # 8. clear
            r = can.uds(bytes([0x86, 0x06, 0x02]))
            check(r == bytes([0xC6, 0x06, 0x00, 0x02]), f"8: clear 86 06 02 -> {hx(r)}")
            r = can.uds(bytes([0x86, 0x04, 0x02]))
            check(r == bytes([0xC6, 0x04, 0x00]), f"8: report after clear -> {hx(r)}")
            ev = toggle(can, cwd, "on")
            check(ev == [], f"8: cleared, fault on -> no frame: {[hx(e) for e in ev]}")
        finally:
            p.kill()
            p.wait()


def main() -> int:
    if len(sys.argv) != 4 or sys.argv[1] not in ("can", "dual"):
        print(__doc__)
        print("usage: e2e_roe.py can|dual <zephyr.exe> <can-iface>")
        return 2
    mode, exe, iface = sys.argv[1:]
    if mode == "can":
        run_can(exe, iface)
    else:
        run_dual(exe, iface)
    print()
    if failures:
        print(f"{len(failures)} check(s) FAILED")
        return 1
    print("All checks passed.")
    return 0


ECU_IP, DOIP_PORT = "192.0.2.1", 13400
ECU_ADDR, TESTER_ADDR = 0xE400, 0x0E00
DUAL_DTC = bytes([0xC0, 0x01, 0x00])


class Doip:
    """One DoIP tester: routing activation, then 0x8001 requests. Every 0x8001
    from the ECU that is not the answer to the request in flight is an event
    (with its source and target addresses)."""

    def __init__(self) -> None:
        deadline = time.monotonic() + 5.0
        while True:
            try:
                self.s = socket.create_connection((ECU_IP, DOIP_PORT), timeout=2.0)
                break
            except OSError:
                if time.monotonic() > deadline:
                    raise
                time.sleep(0.05)
        self.events: List[Tuple[int, int, bytes]] = []
        self.s.sendall(self._frame(0x0005, TESTER_ADDR.to_bytes(2, "big") + bytes(5)))
        ptype, body = self._read(2.0)
        if ptype != 0x0006 or body[4] != 0x10:
            raise RuntimeError(f"routing activation refused: {ptype:#06x} {body.hex()}")

    @staticmethod
    def _frame(ptype: int, payload: bytes) -> bytes:
        return bytes([0x02, 0xFD]) + ptype.to_bytes(2, "big") + len(payload).to_bytes(4, "big") + payload

    def _read(self, timeout: float) -> Tuple[int, bytes]:
        self.s.settimeout(timeout)
        hdr = b""
        while len(hdr) < 8:
            chunk = self.s.recv(8 - len(hdr))
            if not chunk:
                raise ConnectionError("closed")
            hdr += chunk
        n = int.from_bytes(hdr[4:8], "big")
        body = b""
        while len(body) < n:
            body += self.s.recv(n - len(body))
        return int.from_bytes(hdr[2:4], "big"), body

    def uds(self, req: bytes) -> Optional[bytes]:
        self.s.sendall(self._frame(0x8001, TESTER_ADDR.to_bytes(2, "big")
                                   + ECU_ADDR.to_bytes(2, "big") + req))
        deadline = time.monotonic() + 2.0
        while time.monotonic() < deadline:
            try:
                ptype, body = self._read(deadline - time.monotonic())
            except socket.timeout:
                return None
            if ptype != 0x8001:
                continue
            sa, ta, r = int.from_bytes(body[0:2], "big"), int.from_bytes(body[2:4], "big"), body[4:]
            if r[:1] == bytes([req[0] + 0x40]) or (r[:1] == b"\x7F" and r[1:2] == req[:1]):
                if not (len(r) == 3 and r[2] == 0x78):
                    return r
            else:
                self.events.append((sa, ta, r))
        return None

    def collect(self, secs: float) -> List[Tuple[int, int, bytes]]:
        out = self.events
        self.events = []
        deadline = time.monotonic() + secs
        while time.monotonic() < deadline:
            try:
                ptype, body = self._read(max(deadline - time.monotonic(), 0.001))
            except socket.timeout:
                break
            if ptype == 0x8001:
                out.append((int.from_bytes(body[0:2], "big"), int.from_bytes(body[2:4], "big"), body[4:]))
        return out

    def collect_first(self, secs: float) -> Optional[Tuple[int, int, bytes]]:
        deadline = time.monotonic() + secs
        while time.monotonic() < deadline:
            try:
                ptype, body = self._read(max(deadline - time.monotonic(), 0.001))
            except socket.timeout:
                break
            if ptype == 0x8001:
                return (int.from_bytes(body[0:2], "big"), int.from_bytes(body[2:4], "big"), body[4:])
        return None

    def close(self) -> None:
        self.s.close()


class EcuLog:
    """The ECU's stdout, read in the background: the "ROE events" counters."""

    def __init__(self, p: subprocess.Popen) -> None:
        import threading
        self.lines: List[str] = []
        self._t = threading.Thread(target=self._run, args=(p,), daemon=True)
        self._t.start()

    def _run(self, p: subprocess.Popen) -> None:
        for raw in p.stdout:
            self.lines.append(raw.decode(errors="replace"))

    def counters(self) -> Tuple[int, int]:
        sent = dropped = 0
        for line in self.lines:
            line = re.sub(r"\x1b\[[0-9;]*m", "", line)
            if "ROE events: sent" in line:
                parts = line.split("ROE events: sent", 1)[1].split()
                sent, dropped = int(parts[0]), int(parts[2])
        return sent, dropped


def is_dual_event(r: bytes) -> bool:
    return len(r) == 7 and r[0] == 0x59 and r[1] == 0x0D and r[3:6] == DUAL_DTC


def run_dual(exe: str, iface: str) -> None:
    """DoIP rows (examples/dual_transport_ecu, native_sim.conf; CAN on the vcan,
    DoIP on the TAP zeth, as scripts/smoke_dual_transport_ecu.py; the DTC is
    set and healed with -dtc_fault_file):

      D1. armed from CAN: a change sends one event on CAN, none to the DoIP
          tester (connected, routing active, not armed)
      D2. armed from DoIP (CAN's logic cleared): one 0x8001 event from the
          ECU's logical address to the tester's, within the event slices;
          none on CAN
      D3. DoIP tester gone, its logic still started: a change sends nothing on
          CAN, the executor drops the event and counts it (the ECU log); CAN
          requests are still answered
    """
    with tempfile.TemporaryDirectory() as cwd:
        fault_path = Path(cwd) / "fault"
        fault_path.write_text("off\n")
        p = subprocess.Popen([str(Path(exe).resolve()), "-dtc_fault_file=" + str(fault_path)], cwd=cwd,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        log = EcuLog(p)
        time.sleep(2.0)
        can = Can(iface)
        doip = None
        try:
            doip = Doip()

            def change(mode: str) -> Tuple[List[bytes], List[Tuple[int, int, bytes]]]:
                can.drain()
                doip.collect(0.05)
                fault_path.write_text(mode + "\n")
                ev_d = doip.collect(SETTLE_S)
                ev_c = can.collect(0.05)
                return ev_c, ev_d

            # D1
            r = can.uds(bytes([0x86, 0x01, 0x02, 0x01, 0x19, 0x0D]))
            check(r == bytes.fromhex("C6 01 00 02 01 19 0D"), f"D1: CAN setup -> {hx(r)}")
            r = can.uds(bytes([0x86, 0x05, 0x02]))
            check(r == bytes.fromhex("C6 05 00 02"), f"D1: CAN start -> {hx(r)}")
            r = doip.uds(bytes([0x86, 0x04, 0x02]))
            check(r == bytes.fromhex("C6 04 00"), f"D1: DoIP's report: no event of its own -> {hx(r)}")
            ev_c, ev_d = change("on")
            check(len(ev_c) == 1 and is_dual_event(ev_c[0]),
                  f"D1: armed from CAN, change -> one event on CAN: {[hx(e) for e in ev_c]}")
            check(ev_d == [], f"D1: and none to DoIP: {[hx(e[2]) for e in ev_d]}")
            r = can.uds(bytes([0x86, 0x06, 0x02]))
            check(r == bytes.fromhex("C6 06 00 02"), f"D1: CAN clear -> {hx(r)}")

            # D2
            r = doip.uds(bytes([0x86, 0x01, 0x02, 0x01, 0x19, 0x0D]))
            check(r == bytes.fromhex("C6 01 00 02 01 19 0D"), f"D2: DoIP setup -> {hx(r)}")
            r = doip.uds(bytes([0x86, 0x05, 0x02]))
            check(r == bytes.fromhex("C6 05 00 02"), f"D2: DoIP start -> {hx(r)}")
            ev_c, ev_d = change("off")
            check(len(ev_d) == 1 and is_dual_event(ev_d[0][2])
                  and ev_d[0][0] == ECU_ADDR and ev_d[0][1] == TESTER_ADDR,
                  f"D2: armed from DoIP, change -> one 0x8001 event E400 -> 0E00: "
                  f"{[(hex(a), hex(b), hx(e)) for a, b, e in ev_d]}")
            check(ev_c == [], f"D2: and none on CAN: {[hx(e) for e in ev_c]}")
            # latency: from the file write to the event (the 100 ms file poll
            # and the scheduler tick included; DoIP's wait is 10 ms slices)
            doip.collect(0.05)
            t0 = time.monotonic()
            fault_path.write_text("on\n")
            first = doip.collect_first(1.0)
            lat = time.monotonic() - t0
            check(first is not None and is_dual_event(first[2]),
                  f"D2: one event again, {lat * 1000:.0f} ms after the file write")
            check(lat < 0.35, f"D2: within the file poll + a few slices, not a 1 s idle poll "
                              f"({lat * 1000:.0f} ms)")

            # D3
            doip.close()
            doip = None
            time.sleep(0.5)                       # the server handles the disconnect
            can.drain()
            fault_path.write_text("off\n")
            ev_c = can.collect(SETTLE_S + 0.3)
            check(ev_c == [], f"D3: DoIP gone, change -> nothing on CAN: {[hx(e) for e in ev_c]}")
            r = can.uds(bytes([0x22, 0xF1, 0x90]))
            check(r is not None and r[:3] == bytes([0x62, 0xF1, 0x90]),
                  f"D3: CAN still answered: 22 F1 90 -> {hx(r)[:20]}")
            time.sleep(0.3)                       # the ECU logs its counters every 100 ms
        finally:
            if doip is not None:
                doip.close()
            # SIGTERM: native_sim exits cleanly and flushes its stdout (a pipe
            # is block-buffered, so the counters are read at the end).
            p.terminate()
            try:
                p.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
            log._t.join(timeout=2.0)
        sent, dropped = log.counters()
        check(sent == 3 and dropped == 1,
              f"D3: the executor counted 3 events sent (D1 1 on CAN, D2 2 on DoIP) and "
              f"1 dropped (D3): sent {sent}, dropped {dropped}")
        if os.environ.get("E2E_ROE_LOG"):
            print("".join(log.lines[-40:]))


if __name__ == "__main__":
    sys.exit(main())
