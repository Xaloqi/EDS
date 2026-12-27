#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""
Runtime smoke for examples/robot_joint_controller_ecu on native_sim.

Starts the SocketCAN build of the example (native_sim_socketcan.conf/.overlay,
host interface zcan0), then over raw CAN single frames (standard library only,
no ISO-TP kernel module):

  1. reads DID 0xA000 (position): must be non-zero
  2. reads DID 0xA003 (motor temperature) at boot: must be below the 85 degC
     threshold, and 0x19 0x02 0x01 must not list DTC 0xA00101
  3. waits for the temperature ramp (DID 0xA003 above 85 degC)
  4. 0x19 0x02 0x01 must now list DTC 0xA00101 with testFailed set, and
     DID 0xA004 must have the OVERTEMP bit (bit 4) set

Then a second ECU run with -joint_fault_file (EDS#755, native_sim only) checks a
fault and its heal without waiting for the ramp and without 0x14:

  5. "on": 0x19 0x02 0x01 lists 0xA00101 with status 0x2B within a second
  6. 0x19 0x04 / 0x19 0x06 (EDS#756): the snapshot record holds 0xA003 and
     0xA000 in the order and widths eds_description.json gives (the
     description is built here with tools/codegen.py), 0xA003 = 100 degC, and
     the occurrence counter is 1; 0x19 0x05 (EDS#734): stored-data record 0x01
     holds the same DIDs, laid out as the description's stored_data says, with
     the snapshot's bytes (one capture)
  7. "off": the DTC heals: testFailed clears, 0x19 0x02 0x08 still lists it
     confirmed (status 0x2A), 0xA004 drops OVERTEMP
  8. "on" again: status 0x2B, occurrence counter 2, snapshot updated (latest);
     the stored-data record (first) keeps the first failure's bytes

The interface must exist and be up before this runs:
    ip link add dev zcan0 type vcan && ip link set zcan0 up
(`unshare -rn` gives a rootless network namespace for it, see the example's
README.) The ECU is started and stopped by this script.

Usage: smoke_robot_joint_ecu.py <path/to/zephyr.exe> [interface] [ramp_timeout_s]
       smoke_robot_joint_ecu.py --fault-only <path/to/zephyr.exe> [interface]
"""

import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
CONFIG = REPO / "examples" / "robot_joint_controller_ecu" / "diagnostics_config.yaml"
DTC = 0xA00101

REQ_ID = 0x7E0   # physical request (0x7DF is the functional ID)
RSP_ID = 0x7E8
TEMP_FAULT_C = 85
CAN_FMT = "=IB3x8s"


def uds(sock, req, timeout=2.0):
    """Send one single-frame request, return the response payload: a single
    frame, or a first frame answered with Flow Control (continue, no block
    limit, no STmin) and its consecutive frames (0x19 0x04)."""
    assert len(req) <= 7
    frame = bytes([len(req)]) + bytes(req)
    sock.send(struct.pack(CAN_FMT, REQ_ID, len(frame), frame.ljust(8, b"\0")))
    buf, total = bytearray(), 0
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        sock.settimeout(max(deadline - time.monotonic(), 0.01))
        try:
            raw = sock.recv(16)
        except socket.timeout:
            break
        can_id, dlc, data = struct.unpack(CAN_FMT, raw)
        if (can_id & 0x1FFFFFFF) != RSP_ID:
            continue
        pci = data[0]
        kind = pci >> 4
        if kind == 0:
            return data[1:1 + (pci & 0x0F)]
        if kind == 1:
            total = ((pci & 0x0F) << 8) | data[1]
            buf = bytearray(data[2:8])
            fc = bytes([0x30, 0x00, 0x00])
            sock.send(struct.pack(CAN_FMT, REQ_ID, len(fc), fc.ljust(8, b"\0")))
            continue
        if kind == 2 and total:
            buf += data[1:8]
            if len(buf) >= total:
                return bytes(buf[:total])
            continue
        raise RuntimeError("unexpected frame: %s" % data.hex())
    raise TimeoutError("no response to %s" % bytes(req).hex())


def drain(sock, quiet=0.3):
    """[#633] Discard queued frames until the bus is quiet for `quiet` s, so a
    late answer to an earlier, timed-out request is not read as the next one."""
    while True:
        sock.settimeout(quiet)
        try:
            sock.recv(16)
        except socket.timeout:
            return


def temp_c(sock):
    r = uds(sock, [0x22, 0xA0, 0x03])
    assert r[:3] == b"\x62\xA0\x03" and len(r) == 4, r.hex()
    return r[3] - 40


def dtc_list(sock):
    """0x19 0x02 with status mask 0x01 (testFailed): {dtc: status}."""
    r = uds(sock, [0x19, 0x02, 0x01])
    assert r[:2] == b"\x59\x02", r.hex()
    body = r[3:]
    assert len(body) % 4 == 0, r.hex()
    return {int.from_bytes(body[i:i + 3], "big"): body[i + 3]
            for i in range(0, len(body), 4)}


def dtc_status(sock, mask):
    """0x19 0x02 <mask>: {dtc: status}."""
    r = uds(sock, [0x19, 0x02, mask])
    assert r[:2] == b"\x59\x02", r.hex()
    body = r[3:]
    return {int.from_bytes(body[i:i + 3], "big"): body[i + 3]
            for i in range(0, len(body), 4)}


def description():
    """eds_description.json of the example, as codegen --description builds it."""
    sys.path.insert(0, str(REPO / "tools"))
    import codegen
    cfg = codegen.load_config(CONFIG)
    codegen.validate_config(cfg)
    with tempfile.TemporaryDirectory(prefix="eds-desc-") as out:
        return json.loads(Path(codegen.render_description(cfg, Path(out))).read_text("utf-8"))


def wait_for(cond, what, timeout=2.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        v = cond()
        if v:
            return v
        time.sleep(0.1)
    raise SystemExit("FAIL: %s not within %.1f s" % (what, timeout))


def snapshot(sock, desc):
    """0x19 0x04 for DTC 0xA00101, record 0x01, parsed with the description's layout."""
    dtc_d = next(d for d in desc["dtcs"] if int(str(d["code"]), 0) == DTC)
    dids = {int(str(d["id"]), 0): d for d in desc["dids"]}
    # Extended data: 0x01 occurrence counter, 0x02 aging counter (EDS#827).
    assert len(dtc_d["snapshots"]) == 1, dtc_d
    assert [(e["record_number"], e["content"]) for e in dtc_d["extended_data"]] == \
        [("0x01", "occurrence_counter"), ("0x02", "aging_counter")], dtc_d
    rec = dtc_d["snapshots"][0]
    rn = int(str(rec["record_number"]), 0)
    r = uds(sock, [0x19, 0x04, 0xA0, 0x01, 0x01, rn])
    assert r[:5] == b"\x59\x04\xA0\x01\x01", r.hex()
    i = 6
    assert r[i] == rn and r[i + 1] == len(rec["dids"]), r.hex()
    i += 2
    values = {}
    for did_text in rec["dids"]:
        did = int(str(did_text), 0)
        assert int.from_bytes(r[i:i + 2], "big") == did, (r.hex(), did_text)
        n = dids[did]["length"]
        values[did] = r[i + 2:i + 2 + n]
        i += 2 + n
    assert i == len(r), "bytes left over: %s" % r.hex()
    return values


def stored_data(sock, desc):
    """[EDS#734] 0x19 0x05 for the DTC's one stored-data record, parsed with the
    description's layout: {DID: bytes}."""
    dtc_d = next(d for d in desc["dtcs"] if int(str(d["code"]), 0) == DTC)
    dids = {int(str(d["id"]), 0): d for d in desc["dids"]}
    assert len(dtc_d["stored_data"]) == 1, dtc_d
    rec = dtc_d["stored_data"][0]
    rn = int(str(rec["record_number"]), 0)
    r = uds(sock, [0x19, 0x05, rn])
    assert r[:6] == bytes([0x59, 0x05, rn, 0xA0, 0x01, 0x01]), r.hex()
    assert r[7] == len(rec["dids"]), r.hex()
    i, values = 8, {}
    for did_text in rec["dids"]:
        did = int(str(did_text), 0)
        assert int.from_bytes(r[i:i + 2], "big") == did, (r.hex(), did_text)
        n = dids[did]["length"]
        values[did] = r[i + 2:i + 2 + n]
        i += 2 + n
    assert i == len(r), "bytes left over: %s" % r.hex()
    return values


def occurrences(sock):
    r = uds(sock, [0x19, 0x06, 0xA0, 0x01, 0x01, 0x01])
    assert r[:5] == b"\x59\x06\xA0\x01\x01" and r[6] == 0x01 and len(r) == 8, r.hex()
    return r[7]


def fault_cycle(exe, iface):
    """EDS#755 + EDS#756: inject, read the records, heal, inject again."""
    exe = os.path.abspath(exe)      # the ECU runs in a temporary directory
    desc = description()
    sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
    sock.bind((iface,))
    with tempfile.TemporaryDirectory(prefix="joint-fault-") as tmp:
        ctl = os.path.join(tmp, "fault")
        Path(ctl).write_text("on\n")
        ecu = subprocess.Popen([exe, "-joint_fault_file=" + ctl], cwd=tmp,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            wait_for(lambda: _answers(sock), "ECU boot", 5.0)
            drain(sock)
            st = wait_for(lambda: dtc_status(sock, 0x01).get(DTC), "0xA00101 on 'on'", 2.0)
            assert st == 0x2B, "status 0x%02X" % st
            print("PASS on: 0xA00101 status 0x2B at once, no ramp")

            snap = snapshot(sock, desc)
            assert snap[0xA003] == bytes([100 + 40]), snap
            assert occurrences(sock) == 1
            print("PASS 19 04: 0xA003 = 100 degC, 0xA000 = %d mdeg, laid out as the "
                  "description says; 19 06: occurrence counter 1"
                  % int.from_bytes(snap[0xA000], "big", signed=True))
            first = stored_data(sock, desc)
            assert first == snap, (first, snap)
            print("PASS 19 05 01: the stored-data record holds the snapshot's bytes, "
                  "laid out as the description says")

            Path(ctl).write_text("off\n")
            wait_for(lambda: DTC not in dtc_status(sock, 0x01), "testFailed clear on 'off'", 2.0)
            st = dtc_status(sock, 0x08).get(DTC)
            assert st == 0x2A, "after the heal: %r" % st
            a004 = uds(sock, [0x22, 0xA0, 0x04])
            assert not a004[3] & 0x10, a004.hex()
            print("PASS off: healed without 0x14: testFailed clear, confirmed kept "
                  "(0x19 02 08 status 0x2A), 0xA004 = 0x%02X" % a004[3])

            Path(ctl).write_text("on\n")
            st = wait_for(lambda: dtc_status(sock, 0x01).get(DTC), "0xA00101 again", 2.0)
            assert st == 0x2B and occurrences(sock) == 2, (st,)
            again = stored_data(sock, desc)
            assert again == first, (again, first)
            print("PASS on again: status 0x2B, occurrence counter 2; 19 05 01 keeps the "
                  "first failure")
        finally:
            ecu.terminate()
            ecu.wait(timeout=5)


def _answers(sock):
    try:
        uds(sock, [0x22, 0xA0, 0x03], timeout=0.2)
        return True
    except TimeoutError:
        return False


def main():
    if sys.argv[1] == "--fault-only":
        fault_cycle(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else "zcan0")
        print("SMOKE OK")
        return
    exe = sys.argv[1]
    iface = sys.argv[2] if len(sys.argv) > 2 else "zcan0"
    ramp_timeout = float(sys.argv[3]) if len(sys.argv) > 3 else 90.0

    sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
    sock.bind((iface,))
    ecu = subprocess.Popen([exe], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL)
    try:
        for _ in range(50):  # ECU boot
            try:
                uds(sock, [0x22, 0xA0, 0x03], timeout=0.2)
                break
            except TimeoutError:
                time.sleep(0.1)
        else:
            raise SystemExit("FAIL: ECU did not answer on %s" % iface)
        drain(sock)  # [#633] a boot probe that timed out may still be answered

        pos = uds(sock, [0x22, 0xA0, 0x00])
        assert pos[:3] == b"\x62\xA0\x00" and len(pos) == 7, pos.hex()
        assert pos[3:] != b"\0\0\0\0", "0xA000 is zero (stub?): %s" % pos.hex()
        print("PASS 0xA000 = %s (%d mdeg)"
              % (pos[3:].hex(), int.from_bytes(pos[3:], "big", signed=True)))

        t0 = temp_c(sock)
        assert t0 <= TEMP_FAULT_C, "already hot at boot: %d degC" % t0
        assert 0xA00101 not in dtc_list(sock), "DTC set before the ramp"
        print("PASS boot: %d degC, no 0xA00101" % t0)

        start = time.monotonic()
        while temp_c(sock) <= TEMP_FAULT_C:
            if time.monotonic() - start > ramp_timeout:
                raise SystemExit("FAIL: 85 degC not exceeded in %.0f s"
                                 % ramp_timeout)
            time.sleep(0.5)
        time.sleep(0.5)  # DTC is set by the next 100 ms re-assert at the latest
        dtcs = dtc_list(sock)
        assert 0xA00101 in dtcs, "0xA00101 missing: %r" % dtcs
        assert dtcs[0xA00101] & 0x01, "testFailed not set: 0x%02X" % dtcs[0xA00101]
        st = uds(sock, [0x22, 0xA0, 0x04])
        assert st[3] & 0x10, "OVERTEMP bit not set in 0xA004: %s" % st.hex()
        print("PASS %.0f s after first read: 0x19 lists 0xA00101 status 0x%02X, "
              "0xA004 = 0x%02X" % (time.monotonic() - start, dtcs[0xA00101], st[3]))
    finally:
        ecu.terminate()
        ecu.wait(timeout=5)
    sock.close()
    fault_cycle(exe, iface)
    print("SMOKE OK")


if __name__ == "__main__":
    main()
