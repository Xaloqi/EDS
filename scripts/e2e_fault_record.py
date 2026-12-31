#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#870, EDS-toolchain#335] End to end: a fatal error in the ECU is a DTC after the reboot.

examples/robot_joint_controller_ecu on native_sim, built with
-DDIAG_BENCH_FAULT_INJECT=ON (routine 0xFDF0 raises a real k_oops() or
k_panic(), or breaks the stack sentinel, examples/common/bench/bench_fault_inject.h)
and with the DTC mirror in NVS. From the tester's side, over raw CAN:

  1. a first boot: 22 FD 00 answers FF (no fatal error), 19 02 FF does not
     report D00100 as failed or confirmed
  2. 31 01 FD F0 with an unknown class, or with the Cortex-M one (35, a call
     through NULL), answers 7F 31 31, and the ECU stays up
  3. for k_panic() (class 4), k_oops() (class 3), then a stack check failure
     (class 2), in the extended session:
     31 01 FD F0 <class> gets no answer; 3E 00 answers again (the time is
     printed), from the same process, in the default session
  4. 19 02 08 lists D00100 with status 2F; 19 04 D0 01 00 20 holds the DIDs that
     eds_description.json lists for the record, in its order and widths: the
     class is the one injected, the thread is diag_task, the count is 1; 22
     answers the same bytes; the occurrence counter counts the faults
  5. 11 01: after a boot without a fault testFailed is clear, confirmedDTC
     stays, and 19 04 and 22 still answer the last fault
  6. 14 FF FF FF: D00100 is no longer confirmed, its snapshot is gone, and
     after one more 11 01 22 FD 00 answers FF

The PC is printed, not checked: it is 0 on native_sim, where no fatal error
passes an exception frame.

Run (no sudo, a user + network namespace with its own vcan):

    unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
                       python3 scripts/e2e_fault_record.py build/zephyr/zephyr.exe zcan0'

Exit 0 when every check passes.
"""

from __future__ import annotations

import argparse
import json
import os
import socket
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any, Dict, Optional

REPO = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(REPO / "scripts"), str(REPO / "tools")]
import codegen  # noqa: E402
from e2e_native_sim_reboot import (  # noqa: E402
    RECOVERY_TIMEOUT_S, await_ecu, check, failures, hx, session, uds,
)

CONFIG = REPO / "examples" / "robot_joint_controller_ecu" / "diagnostics_config.yaml"
RID = b"\xFD\xF0"
CLASSES = ((4, "KERNEL_PANIC"), (3, "KERNEL_OOPS"),   # Zephyr: K_ERR_KERNEL_PANIC, _OOPS,
           (2, "STACK_CHECK_FAIL"))                   # K_ERR_STACK_CHK_FAIL
REFUSED = (0x7F, 35)        # no such class; K_ERR_ARM_USAGE_ILLEGAL_EPSR, Cortex-M only
SILENCE_S = 0.5


def load() -> Dict[str, Any]:
    """The description of the example, plus its fault_record block."""
    cfg = codegen.load_config(CONFIG)
    codegen.validate_config(cfg)
    with tempfile.TemporaryDirectory(prefix="eds-desc-") as out:
        desc = json.loads(Path(codegen.render_description(cfg, Path(out))).read_text("utf-8"))
    desc["fault_record"] = cfg["fault_record"]
    return desc


class Fault:
    """What the tester knows from the description."""

    def __init__(self, desc: Dict[str, Any]) -> None:
        fr = desc["fault_record"]
        self.dtc = bytes.fromhex(fr["dtc"][2:])
        self.record = int(str(fr["snapshot_record"]), 0)
        self.did = {k: int(v, 16) for k, v in fr["dids"].items()}
        self.lengths = {int(d["id"], 16): d["length"] for d in desc["dids"]}
        entry = next(d for d in desc["dtcs"] if int(d["code"], 16) == int(fr["dtc"], 16))
        snap = next(s for s in entry["snapshots"] if int(str(s["record_number"]), 0) == self.record)
        self.layout = [int(d, 16) for d in snap["dids"]]
        enc = next(d for d in desc["dids"] if int(d["id"], 16) == self.did["class"])["encoding"]
        self.classes = {v["value"]: v["name"] for v in enc["values"]}

    def status(self, sock: socket.socket, mask: int) -> Optional[int]:
        """The DTC's status in 19 02 <mask>, or None if it is not listed."""
        r = uds(sock, bytes([0x19, 0x02, mask]))
        if r is None or r[:2] != b"\x59\x02":
            raise SystemExit(f"FAIL: 19 02 {mask:02X}: {hx(r)}")
        body = r[3:]
        return next((body[i + 3] for i in range(0, len(body), 4) if body[i:i + 3] == self.dtc), None)

    def snapshot(self, sock: socket.socket) -> Optional[Dict[int, bytes]]:
        """19 04, parsed with the description's layout. {} without stored data."""
        r = uds(sock, b"\x19\x04" + self.dtc + bytes([self.record]))
        if r is None or r[:5] != b"\x59\x04" + self.dtc:
            return None
        if len(r) == 6:
            return {}
        if r[6] != self.record or r[7] != len(self.layout):
            return None
        pos, out = 8, {}
        for did in self.layout:
            n = self.lengths[did]
            if r[pos:pos + 2] != did.to_bytes(2, "big"):
                return None
            out[did] = r[pos + 2:pos + 2 + n]
            pos += 2 + n
        return out if pos == len(r) else None

    def read(self, sock: socket.socket, key: str) -> Optional[bytes]:
        did = self.did[key].to_bytes(2, "big")
        r = uds(sock, b"\x22" + did)
        return r[3:] if r is not None and r[:3] == b"\x62" + did else None

    def occurrences(self, sock: socket.socket) -> Optional[int]:
        r = uds(sock, b"\x19\x06" + self.dtc + b"\x01")
        return r[7] if r is not None and len(r) == 8 and r[6] == 0x01 else None


def extended(sock: socket.socket) -> None:
    r = uds(sock, b"\x10\x03")
    check(r is not None and r[:2] == b"\x50\x03", f"10 03 -> 50 03 ({hx(r)})")


def reset(sock: socket.socket, what: str) -> None:
    r = uds(sock, b"\x11\x01")
    check(r == b"\x51\x01" and await_ecu(sock, RECOVERY_TIMEOUT_S) is not None, what)


def run(sock: socket.socket, ecu: subprocess.Popen, f: Fault) -> None:
    check(await_ecu(sock, RECOVERY_TIMEOUT_S) is not None, "3E 00 -> 7E 00 after the first boot")
    check(f.read(sock, "class") == b"\xFF", "first boot: the class DID answers FF, no fatal error")
    st = f.status(sock, 0xFF)
    check(st is None or st & 0x0D == 0, f"first boot: the DTC is not failed or confirmed ({st})")

    extended(sock)
    for cls in REFUSED:
        r = uds(sock, b"\x31\x01" + RID + bytes([cls]))
        check(r == b"\x7F\x31\x31", f"31 01 FD F0 {cls:02X} (not on native_sim) -> 7F 31 31 ({hx(r)})")
    check(session(sock) == 0x03, "the ECU is still up, in the extended session")

    last: Dict[int, bytes] = {}
    for n, (reason, name) in enumerate(CLASSES, 1):
        extended(sock)
        r = uds(sock, b"\x31\x01" + RID + bytes([reason]), timeout=SILENCE_S)
        check(r is None, f"[{name}] 31 01 FD F0 {reason:02X}: no answer ({hx(r)})")
        waited = await_ecu(sock, RECOVERY_TIMEOUT_S)
        check(waited is not None, f"[{name}] 3E 00 -> 7E 00 again"
              + (f" ({(waited + SILENCE_S) * 1000:.0f} ms after the request, or less)"
                 if waited is not None else ""))
        if waited is None:
            return
        check(ecu.poll() is None, f"[{name}] the same process, still running")
        check(session(sock) == 0x01, f"[{name}] the default session: the ECU did reboot")

        st = f.status(sock, 0x08)
        check(st == 0x2F, f"[{name}] 19 02 08 lists the fault DTC with status 2F "
              f"({'not listed' if st is None else f'{st:02X}'})")
        snap = f.snapshot(sock)
        check(bool(snap), f"[{name}] 19 04: the snapshot is laid out as the description says")
        if not snap:
            return
        cls = snap[f.did["class"]][0]
        check(cls == reason, f"[{name}] the snapshot's class is {cls} ({f.classes.get(cls)}), "
              f"injected {reason}")
        check(f.classes.get(cls) == name, f"[{name}] the description names it {name}")
        thread = snap[f.did["thread"]].rstrip(b"\0")
        check(thread == b"diag_task", f"[{name}] thread {thread!r}")
        count = int.from_bytes(snap[f.did["count"]], "big")
        check(count == 1, f"[{name}] count {count}")
        pc = int.from_bytes(snap[f.did["pc"]][:4], "big")
        print(f"      [{name}] PC 0x{pc:08X}")
        check(all(f.read(sock, k) == snap[d] for k, d in f.did.items()),
              f"[{name}] 22 answers the snapshot's bytes for each DID")
        occ = f.occurrences(sock)
        check(occ == n, f"[{name}] 19 06: occurrence counter {occ}")
        last = snap

    reset(sock, "11 01, a boot without a fault")
    st = f.status(sock, 0x08)
    check(st is not None and st & 0x01 == 0, "testFailed is clear, confirmedDTC stays "
          f"({'not listed' if st is None else f'{st:02X}'})")
    check(f.snapshot(sock) == last, "19 04 still holds the last fault")
    check(f.read(sock, "class") == last[f.did["class"]], "22 still answers its class")

    extended(sock)
    r = uds(sock, b"\x14\xFF\xFF\xFF")
    check(r == b"\x54", f"14 FF FF FF -> 54 ({hx(r)})")
    check(f.status(sock, 0x08) is None and f.snapshot(sock) == {}, "the DTC and its snapshot are cleared")
    reset(sock, "11 01 after the clear")
    check(f.read(sock, "class") == b"\xFF", "the class DID answers FF again")
    check(f.status(sock, 0x08) is None, "the DTC stays cleared")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("exe")
    ap.add_argument("iface")
    a = ap.parse_args()
    fault = Fault(load())

    sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
    sock.bind((a.iface,))
    env = dict(os.environ, EDS_BENCH_NO_PERMANENT="1")   # DIAG_BENCH_PERMANENT_DTC gives the NVS
    with tempfile.TemporaryDirectory(prefix="eds870-") as cwd:   # flash.bin, fault_record.bin
        log_path = os.path.join(cwd, "ecu.log")
        with open(log_path, "wb") as log:
            ecu = subprocess.Popen([os.path.abspath(a.exe)], cwd=cwd, env=env,
                                   stdout=log, stderr=subprocess.STDOUT)
        try:
            run(sock, ecu, fault)
        finally:
            if ecu.poll() is None:
                ecu.terminate()
                try:
                    ecu.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    ecu.kill()
                    ecu.wait()
        out = Path(log_path).read_bytes()
    if failures:
        print(out.decode(errors="replace")[-4000:])
        print(f"FAIL: {len(failures)} check(s)")
        return 1
    print("PASS: each fatal error was a DTC with its snapshot after the reboot")
    return 0


if __name__ == "__main__":
    sys.exit(main())
