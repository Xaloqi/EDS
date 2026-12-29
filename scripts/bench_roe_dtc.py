#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""Bench rows for 0x86 ResponseOnEvent, DTC aging and stored data on a board.

The native_sim scripts (e2e_roe.py, e2e_dtc_aging.py, e2e_dtc_stored_data.py,
measure_roe_busload.py) start zephyr.exe themselves and set the fault with a
host file. On a board the ECU is already running, the fault comes from the
bench trigger (an image built with -DDIAG_BENCH_CAN_FAULT=ON:
examples/common/bench/bench_can_fault.h, one raw CAN frame 6F0#FA01 / #FA00),
the counters come from the console log, and a power cut is a power cycle.
This script runs those checks against such an ECU, reusing the scripts'
raw-socket helpers. It runs the same way against native_sim (a vcan + TAP in
`unshare -rn`, the ECU's stdout as the log, --power-cycle-cmd to restart it),
which is how each row is checked before it goes on a bench list.

Rows (examples, as built for the bench):
  n1     dual_transport_ecu, ROE on CAN: 86 01 02 08 19 0E (mask confirmedDTC)
         after a 0x14: fault on -> one 59 0E single frame on 0x7E8, fault off
         -> none (a heal keeps confirmedDTC); 86 01 02 01 19 0D (mask
         testFailed): on -> one, off -> one; 10 s quiet -> none; 86 04 02
         reports it; 86 00 02 stops it (no frame, 86 04 02 -> C6 04 00). The
         ECU's event counter agrees with the frames seen.
  n2     dual_transport_ecu, ROE on DoIP: armed from DoIP, a change sends one
         0x8001 E400 -> 0E00 and nothing on CAN; the DoIP socket closed: a
         change sends nothing, the ECU counts it dropped, CAN keeps answering.
  n3     dual_transport_ecu, rule e: 10 03 stops the event, S3 expiry back to
         the default session restarts it (one frame).
  n4     dual_transport_ecu, bus load: polling (19 02 AF + 22 F1 86 at 1 Hz) vs
         ROE (86 01 02 09 19 0D, 86 05 02, 86 04 02 every 10 s), the fault on
         at 1/3 and off at 2/3 of each run; the bench frames (0x6F0) are not
         counted.
  n5     robot_joint_controller_ecu, aging: fault on, off, 10 03, four cycle
         starts (31 01 FF 10): counter 0, 1, 2, 3, aged at 3; then a power
         cycle: the counters (19 06 A00101 FF) and statuses (19 02 FF) read
         the same after it.
  n6     robot_joint_controller_ecu, stored data: 19 05 01 after the first
         failure (= the snapshot); a second failure leaves it unchanged; a
         power cycle keeps it; 14 FF FF FF clears it.
  soak   dual_transport_ecu: ROE armed on one transport (--arm can|doip), the
         fault toggled every --toggle-s seconds, requests on that transport
         (and on CAN with --can-load), for --minutes: every request answered,
         each change exactly one event on the armed transport and none on the
         other, the ECU's sent/dropped counters agree. --gap-ms pauses after
         each answer on the armed transport (DoIP needs >= 10 ms, see below). With --txpool, the
         TXPOOL lines of the 12-04 sandbox module: the free count back to its
         start value at the end.

Common options: --can-if (default can0), --ecu-ip (default 10.10.10.1),
--ecu-log (the console log: picocom --logfile, or the native_sim stdout),
--power-cycle-cmd (native_sim: a command that kills and restarts the ECU;
default: ask the operator to unplug and replug, and wait for Enter).

Exit 0 when every check of the row passes.
"""

import argparse
import re
import socket
import statistics
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple

sys.path.insert(0, str(Path(__file__).resolve().parent))

import e2e_roe                                    # noqa: E402
import e2e_dtc_aging as aging_mod                 # noqa: E402
import e2e_dtc_stored_data as stored_mod          # noqa: E402

CAN_FMT = "=IB3x8s"
BENCH_ID = 0x6F0
BENCH_MARKER = 0xFA
DUAL_DTC = bytes([0xC0, 0x01, 0x00])
TEST_FAILED, CONFIRMED = 0x01, 0x08
SETTLE_S = 0.5            # a change -> its event (the 1 ms trigger poll, the 10 ms scheduler tick)
MONITOR_S = 0.3           # robot: the 100 ms monitor reports after a change
FLUSH_S = 1.5             # > DTC_MIRROR_FLUSH_INTERVAL_MS (1000 ms)
S3_S = 5.0                # timing.s3_server_timeout_ms of both examples
BITRATE = 500_000
ANSI = re.compile(r"\x1b\[[0-9;]*m")

failures: List[str] = []


def check(cond: bool, what: str) -> bool:
    print(("PASS  " if cond else "FAIL  ") + what, flush=True)
    if not cond:
        failures.append(what)
    return cond


hx = e2e_roe.hx


# ---- the bench trigger and the ECU log ---------------------------------------

def frame_for(mode: str) -> bytes:
    """The bench trigger frame (bench_can_fault.h) for "on" / "off"."""
    if mode not in ("on", "off"):
        raise ValueError(mode)
    data = bytes([BENCH_MARKER, 0x01 if mode == "on" else 0x00])
    return struct.pack(CAN_FMT, BENCH_ID, len(data), data.ljust(8, b"\x00"))


class Trigger:
    """Sends the bench fault frame on its own raw socket (send only)."""

    def __init__(self, iface: str) -> None:
        self.sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
        self.sock.setsockopt(socket.SOL_CAN_RAW, socket.CAN_RAW_FILTER, b"")
        self.sock.bind((iface,))

    def set(self, mode: str) -> float:
        self.sock.send(frame_for(mode))
        return time.monotonic()


def roe_counters(text: str) -> Optional[Tuple[int, int]]:
    """The last "ROE events: sent N dropped M" line of a console log."""
    last = None
    for line in text.splitlines():
        line = ANSI.sub("", line)
        m = re.search(r"ROE events: sent (\d+) dropped (\d+)", line)
        if m:
            last = (int(m.group(1)), int(m.group(2)))
    return last


def txpool_free(text: str) -> List[int]:
    """Every "TXPOOL ... tx_bufs free=N/M" reading (the 12-04 sandbox module)."""
    return [int(m.group(1)) for m in re.finditer(r"TXPOOL .*?tx_bufs free=(\d+)/\d+", text)]


def boot_banners(text: str) -> int:
    return text.count("Booting Zephyr")


_TS = re.compile(r"\[(\d+):(\d\d):(\d\d)\.(\d{3}),(\d{3})\]")


def log_ms(line: str) -> Optional[float]:
    m = _TS.search(line)
    if m is None:
        return None
    h, mi, s, ms, us = (int(x) for x in m.groups())
    return ((h * 60 + mi) * 60 + s) * 1000.0 + ms + us / 1000.0


def nvm_mounts(text: str) -> List[Tuple[str, Optional[float]]]:
    """Each "NVM store (append): mounted bank ..." line, with the time since the
    log line before it (from the ECU's own timestamps): at a first mount
    after a full erase that gap is the wipe, both banks erased."""
    out = []
    prev: Optional[float] = None
    for raw in text.splitlines():
        line = ANSI.sub("", raw)
        t = log_ms(line)
        if "NVM store (append): mounted bank" in line:
            gap = None if (t is None or prev is None) else t - prev
            out.append((line.strip(), gap))
        if t is not None:
            prev = t
    return out


class EcuLog:
    def __init__(self, path: Optional[str]) -> None:
        self.path = Path(path) if path else None

    def text(self) -> str:
        if self.path is None or not self.path.exists():
            return ""
        return self.path.read_bytes().decode(errors="replace")

    def counters(self) -> Optional[Tuple[int, int]]:
        return roe_counters(self.text()) if self.path else None


def power_cycle(args: argparse.Namespace, what: str) -> None:
    if args.power_cycle_cmd:
        print(f"      power cycle: {args.power_cycle_cmd}", flush=True)
        subprocess.run(args.power_cycle_cmd, shell=True, check=True)
    else:
        input(f"\n>>> {what}\n>>> POWER CYCLE NOW: unplug the ST-LINK USB, wait 3 s, plug it back,\n"
              ">>> restart picocom (same --logfile), then press Enter here. ")


def wait_can_ecu(sock: socket.socket, secs: float = 90.0) -> float:
    """Poll 22 F1 86 until the ECU answers; the seconds it took."""
    t0 = time.monotonic()
    while time.monotonic() - t0 < secs:
        r = aging_mod.uds(sock, bytes([0x22, 0xF1, 0x86]), timeout=0.5)
        if r is not None and r[:3] == b"\x62\xF1\x86":
            return time.monotonic() - t0
    return -1.0


# ---- n1..n3: ROE on dual_transport_ecu ---------------------------------------

def is_dual_event(r: bytes, subfn: int) -> bool:
    return len(r) == 7 and r[0] == 0x59 and r[1] == subfn and r[3:6] == DUAL_DTC


def arm_can(can: "e2e_roe.Can", mask: int, strt: bytes, tag: str) -> None:
    r = can.uds(bytes([0x86, 0x01, 0x02, mask]) + strt)
    check(r == bytes([0xC6, 0x01, 0x00, 0x02, mask]) + strt,
          f"{tag}: setup 86 01 02 {mask:02X} {strt.hex(' ')} -> {hx(r)}")
    r = can.uds(bytes([0x86, 0x05, 0x02]))
    check(r == bytes([0xC6, 0x05, 0x00, 0x02]), f"{tag}: start 86 05 02 -> {hx(r)}")


def toggle_can(can: "e2e_roe.Can", trig: Trigger, mode: str) -> List[bytes]:
    can.drain()
    trig.set(mode)
    return can.collect(SETTLE_S)


def counters_delta(log: EcuLog, base: Optional[Tuple[int, int]]) -> Optional[Tuple[int, int]]:
    time.sleep(0.3)                    # the ECU logs its counters every 100 ms when they change
    now = log.counters()
    if now is None:
        return None
    b = base or (0, 0)
    return now[0] - b[0], now[1] - b[1]


def row_n1(args: argparse.Namespace) -> None:
    can, trig, log = e2e_roe.Can(args.can_if), Trigger(args.can_if), EcuLog(args.ecu_log)
    base = log.counters()
    seen = 0
    trig.set("off")
    time.sleep(SETTLE_S)
    r = can.uds(bytes([0x86, 0x06, 0x02]))           # a clean start: no logic left from a run before
    check(r == bytes([0xC6, 0x06, 0x00, 0x02]), f"N1: clear 86 06 02 -> {hx(r)}")
    r = can.uds(bytes([0x14, 0xFF, 0xFF, 0xFF]))
    check(r == b"\x54", f"N1: 14 FF FF FF -> {hx(r)}")

    print("N1a: mask 0x08 (confirmedDTC), 19 0E")
    arm_can(can, CONFIRMED, bytes([0x19, 0x0E]), "N1a")
    r = can.uds(bytes([0x86, 0x04, 0x02]))
    check(r == bytes.fromhex("C6 04 01 01 02 08 19 0E"), f"N1a: report 86 04 02 -> {hx(r)}")
    ev = toggle_can(can, trig, "on")
    check(len(ev) == 1 and is_dual_event(ev[0], 0x0E) and (ev[0][6] & CONFIRMED) != 0,
          f"N1a: fault on -> exactly one 59 0E event, confirmedDTC set: {[hx(e) for e in ev]}")
    seen += len(ev)
    ev = toggle_can(can, trig, "off")
    check(ev == [], f"N1a: fault off -> none (a heal keeps confirmedDTC): {[hx(e) for e in ev]}")
    seen += len(ev)

    print("N1b: mask 0x01 (testFailed), 19 0D")
    arm_can(can, TEST_FAILED, bytes([0x19, 0x0D]), "N1b")
    ev = toggle_can(can, trig, "on")
    check(len(ev) == 1 and is_dual_event(ev[0], 0x0D) and (ev[0][6] & TEST_FAILED) != 0,
          f"N1b: fault on -> exactly one 59 0D event, testFailed set: {[hx(e) for e in ev]}")
    seen += len(ev)
    ev = toggle_can(can, trig, "off")
    check(len(ev) == 1 and is_dual_event(ev[0], 0x0D) and (ev[0][6] & TEST_FAILED) == 0,
          f"N1b: fault off -> exactly one, testFailed clear: {[hx(e) for e in ev]}")
    seen += len(ev)
    check(all(len(e) <= 7 for e in ev), "N1b: each event is one classic CAN single frame")
    ev = can.collect(10.0)
    check(ev == [], f"N1: 10 s with no change -> no frame: {[hx(e) for e in ev]}")
    r = can.uds(bytes([0x86, 0x04, 0x02]))
    check(r == bytes.fromhex("C6 04 01 01 02 01 19 0D"), f"N1: report 86 04 02 -> {hx(r)}")
    r = can.uds(bytes([0x86, 0x00, 0x02]))
    check(r == bytes([0xC6, 0x00, 0x00, 0x02]), f"N1: stop 86 00 02 -> {hx(r)}")
    ev = toggle_can(can, trig, "on") + toggle_can(can, trig, "off")
    check(ev == [], f"N1: stopped, fault on and off -> no frame: {[hx(e) for e in ev]}")
    r = can.uds(bytes([0x86, 0x04, 0x02]))
    check(r == bytes.fromhex("C6 04 00"), f"N1: report after the stop: no active event -> {hx(r)}")
    can.uds(bytes([0x86, 0x06, 0x02]))
    d = counters_delta(log, base)
    if d is None:
        print("      (no --ecu-log, or no counter line: the ECU's counters are not checked)")
    else:
        check(d == (seen, 0), f"N1: the ECU counted {d[0]} sent, {d[1]} dropped; frames seen {seen}")


def row_n2(args: argparse.Namespace) -> None:
    e2e_roe.ECU_IP = args.ecu_ip
    can, trig, log = e2e_roe.Can(args.can_if), Trigger(args.can_if), EcuLog(args.ecu_log)
    base = log.counters()
    trig.set("off")
    time.sleep(SETTLE_S)
    can.uds(bytes([0x86, 0x06, 0x02]))
    doip = e2e_roe.Doip()
    doip.uds(bytes([0x86, 0x06, 0x02]))
    print("N2: connected, routing active")

    def change(mode: str) -> Tuple[List[bytes], List[Tuple[int, int, bytes]]]:
        can.drain()
        doip.collect(0.05)
        trig.set(mode)
        ev_d = doip.collect(SETTLE_S)
        return can.collect(0.05), ev_d

    r = doip.uds(bytes([0x86, 0x01, 0x02, 0x01, 0x19, 0x0D]))
    check(r == bytes.fromhex("C6 01 00 02 01 19 0D"), f"N2: DoIP setup -> {hx(r)}")
    r = doip.uds(bytes([0x86, 0x05, 0x02]))
    check(r == bytes.fromhex("C6 05 00 02"), f"N2: DoIP start -> {hx(r)}")
    r = can.uds(bytes([0x86, 0x04, 0x02]))
    check(r == bytes.fromhex("C6 04 00"), f"N2: CAN's report: no event of its own -> {hx(r)}")
    sent = 0
    for mode in ("on", "off"):
        ev_c, ev_d = change(mode)
        check(len(ev_d) == 1 and is_dual_event(ev_d[0][2], 0x0D)
              and ev_d[0][0] == e2e_roe.ECU_ADDR and ev_d[0][1] == e2e_roe.TESTER_ADDR,
              f"N2: fault {mode} -> one 0x8001 event E400 -> 0E00: "
              f"{[(hex(a), hex(b), hx(e)) for a, b, e in ev_d]}")
        check(ev_c == [], f"N2: and none on CAN: {[hx(e) for e in ev_c]}")
        sent += len(ev_d)
    lat = []
    for mode in ("on", "off", "on", "off"):
        doip.collect(0.05)
        t0 = trig.set(mode)
        first = doip.collect_first(1.0)
        if first is not None and is_dual_event(first[2], 0x0D):
            lat.append((time.monotonic() - t0) * 1000.0)
            sent += 1
    check(len(lat) == 4, f"N2: four more changes, four events; trigger frame -> event "
                         f"{', '.join(f'{x:.0f}' for x in lat)} ms")

    doip.close()
    time.sleep(0.5)                       # the server handles the disconnect
    print("N2: DoIP socket closed, its logic still started")
    dropped_changes = 0
    for mode in ("on", "off"):
        can.drain()
        trig.set(mode)
        dropped_changes += 1
        ev_c = can.collect(SETTLE_S + 0.3)
        check(ev_c == [], f"N2: DoIP gone, fault {mode} -> nothing on CAN: {[hx(e) for e in ev_c]}")
    ok = 0
    for _ in range(50):
        r = can.uds(bytes([0x22, 0xF1, 0x90]))
        ok += int(r is not None and r[:3] == b"\x62\xF1\x90")
    check(ok == 50, f"N2: CAN round trips keep going: 22 F1 90 answered {ok}/50")
    d = counters_delta(log, base)
    if d is None:
        print("      (no --ecu-log: the drop count is not checked)")
    else:
        check(d == (sent, dropped_changes),
              f"N2: the ECU counted {d[0]} sent (events seen {sent}) and {d[1]} dropped "
              f"(changes with DoIP gone {dropped_changes})")
    doip = e2e_roe.Doip()                 # the logic belongs to the source: clear it
    doip.uds(bytes([0x86, 0x06, 0x02]))
    doip.close()


def row_n3(args: argparse.Namespace) -> None:
    can, trig = e2e_roe.Can(args.can_if), Trigger(args.can_if)
    trig.set("off")
    time.sleep(SETTLE_S)
    can.uds(bytes([0x86, 0x06, 0x02]))
    arm_can(can, TEST_FAILED, bytes([0x19, 0x0D]), "N3")
    r = can.uds(bytes([0x10, 0x03]))
    check(r is not None and r[:2] == b"\x50\x03", f"N3: 10 03 -> {hx(r)}")
    ev = toggle_can(can, trig, "on")
    check(ev == [], f"N3: extended session, fault on -> no frame (rule e): {[hx(e) for e in ev]}")
    print(f"N3: {S3_S + 0.5:.1f} s without a request: S3 expires")
    time.sleep(S3_S + 0.5)
    r = can.uds(bytes([0x22, 0xF1, 0x86]))
    check(r == bytes([0x62, 0xF1, 0x86, 0x01]), f"N3: after S3 the session is default: {hx(r)}")
    ev = toggle_can(can, trig, "off")
    check(len(ev) == 1 and is_dual_event(ev[0], 0x0D),
          f"N3: restarted by the S3 return to default, fault off -> one frame: {[hx(e) for e in ev]}")
    can.uds(bytes([0x86, 0x06, 0x02]))


# ---- n4: bus load -------------------------------------------------------------

class Sniffer:
    """Every classic CAN frame on the interface but the bench trigger's."""

    def __init__(self, iface: str) -> None:
        self.sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
        self.sock.bind((iface,))
        self.sock.settimeout(0.1)
        self.frames: List[Tuple[float, int, int]] = []
        self._stop = threading.Event()
        self._t = threading.Thread(target=self._run, daemon=True)
        self._t.start()

    def _run(self) -> None:
        while not self._stop.is_set():
            try:
                raw = self.sock.recv(16)
            except socket.timeout:
                continue
            can_id, dlc, _ = struct.unpack(CAN_FMT, raw)
            if (can_id & 0x1FFFFFFF) != BENCH_ID:
                self.frames.append((time.monotonic(), can_id & 0x1FFFFFFF, dlc))

    def stop(self) -> List[Tuple[float, int, int]]:
        self._stop.set()
        self._t.join(timeout=1.0)
        self.sock.close()
        return self.frames


def _tf_listed(r: Optional[bytes]) -> Optional[bool]:
    if r is None or len(r) < 3 or r[0] != 0x59:
        return None
    recs = r[3:]
    for i in range(0, len(recs) - 3, 4):
        if recs[i:i + 3] == DUAL_DTC:
            return bool(recs[i + 3] & TEST_FAILED)
    return False


def busload_run(args: argparse.Namespace, mode: str) -> Dict[str, object]:
    seconds = args.seconds
    can, trig = e2e_roe.Can(args.can_if), Trigger(args.can_if)
    trig.set("off")
    time.sleep(SETTLE_S)
    can.uds(bytes([0x86, 0x06, 0x02]))
    can.drain()
    sniff = Sniffer(args.can_if)
    t_on, t_off = seconds / 3.0, 2.0 * seconds / 3.0
    wrote_on = wrote_off = seen_on = seen_off = None
    events = 0
    t0 = time.monotonic()
    if mode == "roe":
        r1 = can.uds(bytes.fromhex("86 01 02 09 19 0D"))
        r2 = can.uds(bytes.fromhex("86 05 02"))
        if r1 is None or r1[0] != 0xC6 or r2 != bytes.fromhex("C6 05 00 02"):
            check(False, f"N4 roe: setup/start {hx(r1)} {hx(r2)}")
        next_tick = t0 + 10.0
    else:
        next_tick = t0
    while True:
        now = time.monotonic()
        el = now - t0
        if el >= seconds:
            break
        if wrote_on is None and el >= t_on:
            wrote_on = trig.set("on")
        if wrote_off is None and el >= t_off:
            wrote_off = trig.set("off")
        if now >= next_tick:
            if mode == "roe":
                r = can.uds(bytes.fromhex("86 04 02"))
                if r is None or r[:2] != b"\xC6\x04":
                    check(False, f"N4 roe: heartbeat {hx(r)}")
                next_tick += 10.0
            else:
                tf = _tf_listed(can.uds(bytes.fromhex("19 02 AF")))
                can.uds(bytes.fromhex("22 F1 86"))
                seen = time.monotonic()
                if tf and wrote_on is not None and seen_on is None:
                    seen_on = seen
                if tf is False and wrote_off is not None and seen_off is None:
                    seen_off = seen
                next_tick += 1.0
        gap = max(0.0, min(next_tick, t0 + seconds) - time.monotonic()) if mode == "polling" else 0.05
        for r in can.collect(gap):
            if not is_dual_event(r, 0x0D):
                continue
            events += 1
            tf = bool(r[6] & TEST_FAILED)
            seen = time.monotonic()
            if tf and wrote_on is not None and seen_on is None:
                seen_on = seen
            if not tf and wrote_off is not None and seen_off is None:
                seen_off = seen
    frames = sniff.stop()
    if mode == "roe":
        can.uds(bytes([0x86, 0x06, 0x02]))
    bits = sum(47 + 8 * f[2] for f in frames)

    def ms(seen: Optional[float], wrote: Optional[float]) -> Optional[int]:
        return None if seen is None or wrote is None else round((seen - wrote) * 1000)

    return {"mode": mode, "frames": len(frames),
            "tester": sum(1 for f in frames if f[1] == 0x7E0), "ecu": sum(1 for f in frames if f[1] == 0x7E8),
            "payload": sum(f[2] for f in frames), "bits": bits,
            "load": round(100.0 * bits / (BITRATE * seconds), 4), "events": events,
            "fault_ms": ms(seen_on, wrote_on), "heal_ms": ms(seen_off, wrote_off)}


def row_n4(args: argparse.Namespace) -> None:
    res = [busload_run(args, m) for m in ("polling", "roe")]
    print(f"{'':8} {'frames':>7} {'tester':>7} {'ECU':>5} {'bytes':>6} {'bits':>7} {'load@500k':>10} "
          f"{'events':>6} {'fault seen':>10} {'heal seen':>10}")
    for r in res:
        print(f"{r['mode']:8} {r['frames']:>7} {r['tester']:>7} {r['ecu']:>5} {r['payload']:>6} "
              f"{r['bits']:>7} {r['load']:>9.4f}% {r['events']:>6} {str(r['fault_ms']) + ' ms':>10} "
              f"{str(r['heal_ms']) + ' ms':>10}")
    poll, roe = res
    if roe["frames"]:
        print(f"ROE: {poll['frames'] / roe['frames']:.1f}x fewer frames than polling in {args.seconds:.0f} s")
    print("native_sim (CHANGELOG [Unreleased], robot, 60 s): polling 240 frames, 0.069 %, "
          "fault/heal seen 1,004 / 1,003 ms; ROE 26 frames, 0.0075 %, 104 / 104 ms")
    for r in res:
        check(r["fault_ms"] is not None and r["heal_ms"] is not None,
              f"N4 {r['mode']}: the fault was seen set and cleared")
    check(roe["events"] == 2, f"N4 roe: two events (on, off), got {roe['events']}")


# ---- n5, n6: aging and stored data on the robot ------------------------------

def raw_sock(iface: str) -> socket.socket:
    s = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
    s.setsockopt(socket.SOL_CAN_RAW, socket.CAN_RAW_FILTER, struct.pack("=II", 0x7E8, 0x7FF))
    s.bind((iface,))
    return s


class Timed:
    """aging_mod.uds with every answered request's round trip kept (the
    longest shows a request that waited for a flash write)."""

    def __init__(self, sock: socket.socket) -> None:
        self.sock = sock
        self.rtt: List[float] = []

    def uds(self, req: bytes, timeout: float = 2.0) -> Optional[bytes]:
        t0 = time.monotonic()
        r = aging_mod.uds(self.sock, req, timeout)
        if r is not None:
            self.rtt.append((time.monotonic() - t0) * 1000.0)
        return r

    def report(self, tag: str) -> None:
        if self.rtt:
            print(f"      {tag}: {len(self.rtt)} requests, round trip median "
                  f"{statistics.median(self.rtt):.1f} ms, max {max(self.rtt):.1f} ms")


def robot_fault(trig: Trigger, mode: str) -> None:
    trig.set(mode)
    time.sleep(MONITOR_S)


def ext_all(t: Timed) -> Optional[bytes]:
    return t.uds(bytes([0x19, 0x06]) + aging_mod.DTC + b"\xFF")


def status_map(t: Timed) -> Dict[int, int]:
    r = t.uds(bytes([0x19, 0x02, 0xFF]))
    if r is None or r[:2] != b"\x59\x02":
        return {-1: -1}
    body = r[3:]
    return {int.from_bytes(body[i:i + 3], "big"): body[i + 3] for i in range(0, len(body), 4)}


def print_mounts(log: EcuLog, tag: str) -> None:
    m = nvm_mounts(log.text())
    if not m:
        print(f"      {tag}: no 'NVM store (append): mounted' line in the log")
        return
    line, gap = m[-1]
    print(f"      {tag}: {line[line.find('NVM store'):]}  "
          f"({'%.0f ms' % gap if gap is not None else '?'} after the log line before it; "
          f"{len(m)} mount(s) in the log)")


def row_n5(args: argparse.Namespace) -> None:
    sock, trig, log = raw_sock(args.can_if), Trigger(args.can_if), EcuLog(args.ecu_log)
    t = Timed(sock)
    up = wait_can_ecu(sock)
    check(up >= 0, f"N5: the ECU answers ({up:.1f} s)")
    print_mounts(log, "N5 boot")
    robot_fault(trig, "off")
    c0 = aging_mod.aging_counter(sock)
    check(c0 == 0, f"N5: 19 06 A00101 02 before the fault -> counter 0 (got {c0}; not 0: "
                   "NVM holds an earlier run: erase the flash and reflash)")
    robot_fault(trig, "on")
    st = status_map(t).get(aging_mod.DTC_INT, -1)
    check(st == 0x2B, f"N5: fault on: 0xA00101 status 0x2B, got 0x{st & 0xFF:02X}")
    robot_fault(trig, "off")
    st = status_map(t).get(aging_mod.DTC_INT, -1)
    check(st == 0x2A, f"N5: fault off: 0x2A (testFailedThisOperationCycle kept), got 0x{st & 0xFF:02X}")
    r = t.uds(bytes([0x10, 0x03]))
    check(r is not None and r[:2] == b"\x50\x03", f"N5: 10 03 -> {hx(r)}")
    for n, want in enumerate((0, 1, 2, 3), start=1):
        t.uds(bytes([0x3E, 0x00]))
        r = t.uds(aging_mod.START_OP_CYCLE)
        time.sleep(MONITOR_S)
        got = aging_mod.aging_counter(sock)
        st = status_map(t).get(aging_mod.DTC_INT, -1)
        check(r == bytes([0x71, 0x01, 0xFF, 0x10]) and got == want,
              f"N5: 31 01 FF 10 #{n} -> {hx(r)}; aging counter {want} (got {got}), status 0x{st & 0xFF:02X}")
        if want < 3:
            check(bool(st & CONFIRMED), f"N5:   still confirmed after {want} counted cycle(s)")
    aged = aging_mod.by_mask(sock, 0x08)
    check(aging_mod.DTC_INT not in aged, f"N5: 19 02 08: A00101 aged, not listed ({aged})")
    healed = aging_mod.by_mask(sock, 0x20)
    check(aging_mod.DTC_INT in healed and not healed[aging_mod.DTC_INT] & CONFIRMED,
          f"N5: 19 02 20: A00101 listed, not confirmed ({healed})")
    before_ext, before_st = ext_all(t), status_map(t)
    print(f"      before: 19 06 A00101 FF -> {hx(before_ext)}; 19 02 FF -> {before_st}")
    t.report("N5 requests")
    time.sleep(FLUSH_S)
    power_cycle(args, "N5: the aged DTC and its counters are in NVM.")
    up = wait_can_ecu(sock)
    check(up >= 0, f"N5: the ECU answers after the power cycle ({up:.1f} s)")
    robot_fault(trig, "off")
    time.sleep(0.5)                       # the boot's cycle start, then a monitor report in it
    after_ext, after_st = ext_all(t), status_map(t)
    print(f"      after:  19 06 A00101 FF -> {hx(after_ext)}; 19 02 FF -> {after_st}")
    print_mounts(log, "N5 after the power cycle")
    check(before_ext is not None and after_ext == before_ext,
          "N5: the counters (19 06 A00101 FF) read the same after the power cycle")
    check(after_st == before_st, "N5: the statuses (19 02 FF) read the same after the power cycle")
    check(aging_mod.aging_counter(sock) == 3, "N5: aging counter still 3")


def row_n6(args: argparse.Namespace) -> None:
    sock, trig, log = raw_sock(args.can_if), Trigger(args.can_if), EcuLog(args.ecu_log)
    t = Timed(sock)
    up = wait_can_ecu(sock)
    check(up >= 0, f"N6: the ECU answers ({up:.1f} s)")
    robot_fault(trig, "off")
    r = t.uds(bytes([0x14, 0xFF, 0xFF, 0xFF]))
    check(r == b"\x54", f"N6: 14 FF FF FF (a clean start) -> {hx(r)}")
    r = t.uds(bytes.fromhex("190501"))
    check(r == bytes.fromhex("590501"), f"N6: 19 05 01 before a failure -> 59 05 01 (got {hx(r)})")
    robot_fault(trig, "on")
    first, snap = stored_mod.stored(sock), stored_mod.snapshot(sock)
    check(stored_mod.did_ok(first), f"N6: first failure: 19 05 01 A003 = 8C, A000 a position ({hx(first)})")
    check(first is not None and first == snap, f"N6: stored record = the snapshot ({hx(snap)})")
    robot_fault(trig, "off")
    time.sleep(0.3)
    robot_fault(trig, "on")
    snap2, again = stored_mod.snapshot(sock), stored_mod.stored(sock)
    check(stored_mod.did_ok(snap2) and snap2 != snap, f"N6: second failure: the snapshot moved ({hx(snap2)})")
    check(first is not None and again == first, f"N6: 19 05 01 unchanged, the first failure ({hx(again)})")
    robot_fault(trig, "off")
    t.report("N6 requests")
    time.sleep(FLUSH_S)
    power_cycle(args, "N6: the stored record is in NVM.")
    up = wait_can_ecu(sock)
    check(up >= 0, f"N6: the ECU answers after the power cycle ({up:.1f} s)")
    robot_fault(trig, "off")
    after = stored_mod.stored(sock)
    check(first is not None and after == first, f"N6: 19 05 01 after the power cycle: the same bytes ({hx(after)})")
    r = t.uds(bytes([0x14, 0xFF, 0xFF, 0xFF]))
    check(r == b"\x54", f"N6: 14 FF FF FF -> {hx(r)}")
    for req, want in (("190501", "590501"), ("1905ff", "5905ff")):
        r = t.uds(bytes.fromhex(req))
        check(r == bytes.fromhex(want), f"N6: {req} -> {want} after 0x14 (got {hx(r)})")
    t.report("N6 requests, all")
    print_mounts(log, "N6 after the power cycle")


# ---- soak ---------------------------------------------------------------------

def row_soak(args: argparse.Namespace) -> None:
    e2e_roe.ECU_IP = args.ecu_ip
    log = EcuLog(args.ecu_log)
    trig = Trigger(args.can_if)
    can = e2e_roe.Can(args.can_if)
    trig.set("off")
    time.sleep(SETTLE_S)
    can.uds(bytes([0x86, 0x06, 0x02]))
    doip = e2e_roe.Doip()
    doip.uds(bytes([0x86, 0x06, 0x02]))
    if args.txpool:
        print("soak: 15 s idle for the first TXPOOL readings", flush=True)
        time.sleep(15.0)
    text0 = log.text()
    pool0 = txpool_free(text0)
    start_free = pool0[-1] if pool0 else None
    banners0 = boot_banners(text0)
    base = log.counters()
    armed = can if args.arm == "can" else doip
    r1 = armed.uds(bytes.fromhex("86 01 02 01 19 0D"))
    r2 = armed.uds(bytes.fromhex("86 05 02"))
    check(r1 == bytes.fromhex("C6 01 00 02 01 19 0D") and r2 == bytes.fromhex("C6 05 00 02"),
          f"soak: armed on {args.arm.upper()}: {hx(r1)} / {hx(r2)}")
    stop = threading.Event()
    stats = {"can_ok": 0, "can_err": 0, "doip_ok": 0, "doip_err": 0}
    lock = threading.Lock()
    toggles: List[str] = []

    def can_loop() -> None:
        while not stop.is_set():
            r = can.uds(bytes([0x22, 0xF1, 0x90]))
            if args.arm == "can" and args.gap_ms > 0:
                time.sleep(args.gap_ms / 1000.0)
            with lock:
                if r is not None and r[:3] == b"\x62\xF1\x90":
                    stats["can_ok"] += 1
                else:
                    stats["can_err"] += 1
                    print(f"soak: CAN 22 F1 90 -> {hx(r)}", flush=True)

    def doip_loop() -> None:
        while not stop.is_set():
            try:
                r = doip.uds(bytes([0x22, 0xF1, 0x90]))
                if args.arm == "doip" and args.gap_ms > 0:
                    time.sleep(args.gap_ms / 1000.0)
            except OSError as e:
                r = None
                print(f"soak: DoIP error {e}", flush=True)
                stop.set()
            with lock:
                if r is not None and r[:3] == b"\x62\xF1\x90":
                    stats["doip_ok"] += 1
                else:
                    stats["doip_err"] += 1
                    print(f"soak: DoIP 22 F1 90 -> {hx(r)}", flush=True)

    threads = [threading.Thread(target=doip_loop, daemon=True)]
    if args.arm == "can" or args.can_load:
        threads.append(threading.Thread(target=can_loop, daemon=True))
    for th in threads:
        th.start()
    t0 = time.monotonic()
    end = t0 + args.minutes * 60.0
    mode = "off"
    next_toggle = t0 + args.toggle_s
    last_print = t0
    while time.monotonic() < end - 2.0 and not stop.is_set():
        now = time.monotonic()
        if now >= next_toggle:
            mode = "on" if mode == "off" else "off"
            trig.set(mode)
            toggles.append(mode)
            next_toggle += args.toggle_s
        if now - last_print >= 60.0:
            last_print = now
            with lock:
                print(f"soak: {now - t0:.0f} s, {len(toggles)} changes, {stats}", flush=True)
        time.sleep(0.05)
    if mode == "on":                       # end healed: one more change
        trig.set("off")
        toggles.append("off")
    time.sleep(2.0)
    stop.set()
    for th in threads:
        th.join(timeout=5.0)
    ev_c = [e for e in can.collect(0.2) if is_dual_event(e, 0x0D)]       # collect() returns the
    ev_d = [e[2] for e in doip.collect(0.2) if is_dual_event(e[2], 0x0D)]  # events kept so far too
    armed.uds(bytes([0x86, 0x06, 0x02]))
    doip.close()
    got = ev_c if args.arm == "can" else ev_d
    other = ev_d if args.arm == "can" else ev_c
    want = [t == "on" for t in toggles]
    seen = [bool(e[6] & TEST_FAILED) for e in got]
    print(f"soak: {time.monotonic() - t0:.0f} s, {len(toggles)} changes, {stats}")
    check(stats["can_err"] == 0 and stats["doip_err"] == 0,
          f"soak: every request answered (CAN {stats['can_ok']}, DoIP {stats['doip_ok']})")
    check(seen == want, f"soak: each change exactly one event on {args.arm.upper()}, in order "
                        f"({len(got)} events for {len(toggles)} changes)")
    check(other == [], f"soak: no event on the other transport ({len(other)})")
    d = counters_delta(log, base)
    if d is None:
        print("      (no --ecu-log: the ECU's counters are not checked)")
    else:
        check(d == (len(toggles), 0), f"soak: the ECU counted {d[0]} sent, {d[1]} dropped")
    if args.txpool:
        print("soak: 25 s idle for the final TXPOOL reading", flush=True)
        time.sleep(25.0)
    text = log.text()
    if args.ecu_log:
        b = boot_banners(text) - banners0
        check(b == 0, f"soak: no boot banner during the soak ({b})")
    if args.txpool:
        pool = txpool_free(text[len(text0):])
        print(f"tx_bufs free: start={start_free} min={min(pool) if pool else None} "
              f"final={pool[-1] if pool else None} readings={len(pool)}")
        check(bool(pool) and start_free is not None and pool[-1] == start_free,
              f"soak: TX pool back to its start value ({start_free})")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    ap.add_argument("row", choices=["n1", "n2", "n3", "n4", "n5", "n6", "soak"])
    ap.add_argument("--can-if", default="can0")
    ap.add_argument("--ecu-ip", default="10.10.10.1")
    ap.add_argument("--ecu-log")
    ap.add_argument("--power-cycle-cmd")
    ap.add_argument("--seconds", type=float, default=60.0, help="n4: seconds per run")
    ap.add_argument("--arm", choices=["can", "doip"], default="can", help="soak")
    ap.add_argument("--minutes", type=float, default=10.0, help="soak")
    ap.add_argument("--toggle-s", type=float, default=5.0, help="soak")
    ap.add_argument("--can-load", action="store_true", help="soak: CAN requests too with --arm doip")
    ap.add_argument("--txpool", action="store_true", help="soak: check the TXPOOL readings")
    ap.add_argument("--gap-ms", type=float, default=0.0,
                    help="soak: pause after each answer on the armed transport. A DoIP event is sent "
                         "only after a 10 ms receive slice with nothing received, so a DoIP tester "
                         "that never pauses that long gets none (dropped after the 50 ms TTL)")
    a = ap.parse_args()
    {"n1": row_n1, "n2": row_n2, "n3": row_n3, "n4": row_n4, "n5": row_n5, "n6": row_n6,
     "soak": row_soak}[a.row](a)
    print()
    if failures:
        print(f"{a.row}: {len(failures)} check(s) FAILED")
        return 1
    print(f"{a.row}: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
