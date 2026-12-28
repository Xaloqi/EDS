#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#828] Bus load: polling for DTC changes vs SID 0x86 ResponseOnEvent.

examples/robot_joint_controller_ecu on native_sim (native_sim_socketcan.conf)
over a vcan, 60 s per run, one fault set at 20 s and cleared at 40 s
(-joint_fault_file, EDS#755). A sniffer socket counts every frame on the
bus, both directions, flow control included.

  polling   what the ROS 2 bridge does today: 19 02 AF and 22 F1 86 once a
            second (dtc_poll_period 1.0 s, F186 as its session check)
  roe       86 01 02 09 19 0D (mask testFailed | confirmedDTC) and 86 05 02
            once, then 86 04 02 every 10 s as the heartbeat (the host cannot
            see an ECU reset on CAN); the ECU sends an event per change

Per run: frames, payload bytes, bits on a classic CAN bus with 11-bit IDs
(47 + 8 x DLC per frame, stuff bits not counted), the load that is on a
500 kbit/s bus, and how long after the fault file was written the tester
first saw testFailed set and clear.

    unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
                       python3 scripts/measure_roe_busload.py build/zephyr/zephyr.exe zcan0'

--seconds N shortens the runs (the fault moves to N/3 and 2N/3). --json
prints the numbers as one JSON object as well. Exit 0 when both runs saw
the fault set and cleared; the numbers are a measurement, not a gate.
"""

from __future__ import annotations

import argparse
import json
import socket
import struct
import sys
import tempfile
import threading
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple

sys.path.insert(0, str(Path(__file__).resolve().parent))
from e2e_roe import Can, DTC, TEST_FAILED, start  # noqa: E402

CAN_FMT = "=IB3x8s"
BITRATE = 500_000
HEARTBEAT_S = 10.0


class Sniffer:
    """Every classic CAN frame on the interface, with its time."""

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
            can_id, dlc, _data = struct.unpack(CAN_FMT, raw)
            self.frames.append((time.monotonic(), can_id & 0x7FF, dlc))

    def stop(self) -> List[Tuple[float, int, int]]:
        self._stop.set()
        self._t.join()
        self.sock.close()
        return self.frames


def _tf_in_list(r: Optional[bytes]) -> Optional[bool]:
    """19 02 AF answer: whether DTC is listed with testFailed set."""
    if r is None or len(r) < 3 or r[0] != 0x59:
        return None
    recs = r[3:]
    for i in range(0, len(recs) - 3, 4):
        if recs[i:i + 3] == DTC:
            return bool(recs[i + 3] & TEST_FAILED)
    return False


def _tf_in_event(r: bytes) -> Optional[bool]:
    """59 0D <avail> <DTC> <status>: whether it reports testFailed."""
    if len(r) == 7 and r[0] == 0x59 and r[1] == 0x0D and r[3:6] == DTC:
        return bool(r[6] & TEST_FAILED)
    return None


def run(exe: str, iface: str, mode: str, seconds: float) -> Dict[str, object]:
    t_on, t_off = seconds / 3.0, 2.0 * seconds / 3.0
    with tempfile.TemporaryDirectory() as cwd:
        fault_file = Path(cwd) / "fault"
        fault_file.write_text("off\n")
        p = start(exe, cwd, ("-joint_fault_file=" + str(fault_file),))
        can = Can(iface)
        sniff = Sniffer(iface)
        seen_on: Optional[float] = None
        seen_off: Optional[float] = None
        wrote_on: Optional[float] = None
        wrote_off: Optional[float] = None
        events = 0
        try:
            t0 = time.monotonic()
            if mode == "roe":
                r1 = can.uds(bytes.fromhex("86 01 02 09 19 0D"))
                r2 = can.uds(bytes.fromhex("86 05 02"))
                if r1 is None or r1[0] != 0xC6 or r2 != bytes.fromhex("C6 05 00 02"):
                    raise SystemExit(f"roe: setup/start failed: {r1!r} {r2!r}")
                next_tick = t0 + HEARTBEAT_S
            else:
                next_tick = t0
            while True:
                now = time.monotonic()
                el = now - t0
                if el >= seconds:
                    break
                if wrote_on is None and el >= t_on:
                    fault_file.write_text("on\n")
                    wrote_on = time.monotonic()
                if wrote_off is None and el >= t_off:
                    fault_file.write_text("off\n")
                    wrote_off = time.monotonic()
                if now >= next_tick:
                    if mode == "roe":
                        r = can.uds(bytes.fromhex("86 04 02"))
                        if r is None or r[:2] != b"\xC6\x04":
                            raise SystemExit(f"roe: heartbeat failed: {r!r}")
                        next_tick += HEARTBEAT_S
                    else:
                        tf = _tf_in_list(can.uds(bytes.fromhex("19 02 AF")))
                        can.uds(bytes.fromhex("22 F1 86"))
                        seen = time.monotonic()
                        if tf and wrote_on is not None and seen_on is None:
                            seen_on = seen
                        if tf is False and wrote_off is not None and seen_off is None:
                            seen_off = seen
                        next_tick += 1.0
                # the gap until the next request: events (roe) or nothing
                for r in can.collect(max(0.0, min(next_tick, t0 + seconds) - time.monotonic())
                                     if mode == "polling" else 0.05):
                    tf = _tf_in_event(r)
                    if tf is None:
                        continue
                    events += 1
                    seen = time.monotonic()
                    if tf and wrote_on is not None and seen_on is None:
                        seen_on = seen
                    if not tf and wrote_off is not None and seen_off is None:
                        seen_off = seen
        finally:
            frames = sniff.stop()
            p.terminate()
            p.wait(timeout=10)

    tx = [f for f in frames if f[1] == 0x7E0]
    rx = [f for f in frames if f[1] == 0x7E8]
    payload = sum(f[2] for f in frames)
    bits = sum(47 + 8 * f[2] for f in frames)
    elapsed = (frames[-1][0] - frames[0][0]) if len(frames) > 1 else seconds

    def ms(seen: Optional[float], wrote: Optional[float]) -> Optional[int]:
        return None if seen is None or wrote is None else round((seen - wrote) * 1000)

    return {
        "mode": mode, "seconds": seconds,
        "frames": len(frames), "frames_tester": len(tx), "frames_ecu": len(rx),
        "payload_bytes": payload, "bits": bits,
        "load_percent_500k": round(100.0 * bits / (BITRATE * seconds), 4),
        "frames_per_s": round(len(frames) / seconds, 2),
        "events": events,
        "fault_seen_ms": ms(seen_on, wrote_on), "heal_seen_ms": ms(seen_off, wrote_off),
        "span_s": round(elapsed, 1),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("exe")
    ap.add_argument("iface")
    ap.add_argument("--seconds", type=float, default=60.0)
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args()

    results = [run(a.exe, a.iface, m, a.seconds) for m in ("polling", "roe")]
    print(f"{'':10} {'frames':>7} {'tester':>7} {'ECU':>5} {'bytes':>6} {'bits':>7} "
          f"{'load@500k':>10} {'events':>6} {'fault seen':>10} {'heal seen':>10}")
    for r in results:
        print(f"{r['mode']:10} {r['frames']:>7} {r['frames_tester']:>7} {r['frames_ecu']:>5} "
              f"{r['payload_bytes']:>6} {r['bits']:>7} {r['load_percent_500k']:>9.3f}% "
              f"{r['events']:>6} {str(r['fault_seen_ms']) + ' ms':>10} "
              f"{str(r['heal_seen_ms']) + ' ms':>10}")
    poll, roe = results
    if roe["frames"]:
        print(f"ROE: {poll['frames'] / roe['frames']:.1f}x fewer frames than polling "
              f"({poll['frames']} -> {roe['frames']}) in {a.seconds:.0f} s")
    if a.json:
        print(json.dumps({"polling": poll, "roe": roe}, sort_keys=True))
    ok = all(r["fault_seen_ms"] is not None and r["heal_seen_ms"] is not None for r in results)
    if not ok:
        print("FAIL  a run did not see the fault set and cleared")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
