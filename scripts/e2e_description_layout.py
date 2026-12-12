#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""End to end: the DTC record layout in eds_description.json is what the ECU answers.

Builds nothing itself. It takes examples/bms_ecu on native_sim (the build of
scripts/e2e_dtc_records.py: SocketCAN, NVS on the flash simulator), runs
`codegen --description` for the example's YAML, makes DTC 0xD10100 fail
(routine 0xBBF0, as e2e_dtc_records.py does), and reads the records over CAN:

  19 03            lists exactly the (DTC, record) pairs the description gives
                   the failed DTC under `snapshots`
  19 04 <DTC> FF   per snapshot: record number, the DID count, then each DID's
                   identifier and as many data bytes as the description says,
                   in the description's order; nothing left over
  19 06 <DTC> FF   per extended-data record: record number and `length` bytes

The bytes are then decoded with the description alone (a small reference
decoder here, not part of the product): DID 0xDD00 holds the boot value of the
simulated pack, 25 degC.

Run (no sudo, a user + network namespace with its own vcan):

    unshare -rn sh -c 'ip link add zcan0 type vcan && ip link set zcan0 up &&
                       python3 scripts/e2e_description_layout.py build-nvs/zephyr/zephyr.exe zcan0'

Exit 0 when every check passes.
"""

from __future__ import annotations

import json
import os
import socket
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any, Dict, List

sys.path.insert(0, str(Path(__file__).resolve().parent))
import e2e_dtc_records as base  # noqa: E402  (its helpers: uds(), start(), inject(), ...)

REPO = Path(__file__).resolve().parent.parent
CONFIG = REPO / "examples" / "bms_ecu" / "diagnostics_config.yaml"
DTC = "0xD10100"

failures: List[str] = []


def check(cond: bool, what: str) -> None:
    print(("PASS  " if cond else "FAIL  ") + what)
    if not cond:
        failures.append(what)


def describe() -> Dict[str, Any]:
    """The description of the example, through the same module codegen --description uses."""
    sys.path.insert(0, str(REPO / "tools"))
    import codegen
    cfg = codegen.load_config(CONFIG)
    codegen.validate_config(cfg)
    with tempfile.TemporaryDirectory(prefix="eds-desc-") as out:
        path = codegen.render_description(cfg, Path(out))
        return json.loads(Path(path).read_text(encoding="utf-8"))


def decode_value(enc: Dict[str, Any], raw: bytes) -> Any:
    """physical = raw * scale + offset, for the numeric types (all this check needs)."""
    value = int.from_bytes(raw, enc["byte_order"], signed=enc["type"].startswith("int"))
    return value * enc["scale"] + enc["offset"]


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    exe, channel = os.path.abspath(sys.argv[1]), sys.argv[2]
    desc = describe()
    dids = {d["id"]: d for d in desc["dids"]}
    dtc = next(d for d in desc["dtcs"] if d["code"] == DTC)
    code = bytes.fromhex(DTC[2:])
    check(len(dtc["snapshots"]) == 2 and len(dtc["extended_data"]) == 2,
          f"the description gives {DTC} two snapshot and two extended-data records")

    sock = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
    sock.bind((channel,))
    with tempfile.TemporaryDirectory(prefix="eds-desc-run-") as cwd:
        ecu = base.start(exe, cwd)
        try:
            r = base.uds(sock, bytes([0x10, 0x03]))
            check(r is not None and r[:2] == b"\x50\x03", "10 03 -> 50 03")
            check(base.inject(sock, True), "31 01 BB F0 -> 71 01 BB F0 (DTC 0xD10100 fails)")
            r03, r04, r06 = base.read_records(sock, "described")

            # 19 03: the (DTC, record) pairs. Only D10100 has failed.
            want = {(code + bytes([int(s["record_number"], 16)])) for s in dtc["snapshots"]}
            got = set()
            if r03 is not None and r03[:2] == b"\x59\x03":
                body = r03[2:]
                got = {bytes(body[i:i + 4]) for i in range(0, len(body), 4)}
            check(r03 is not None and (len(r03) - 2) % 4 == 0 and got == want,
                  f"19 03 lists exactly the description's snapshot records of {DTC}: "
                  f"{sorted(x.hex() for x in want)}")

            # 19 04: record number, DID count, (DID, data) x count, per snapshot.
            check(r04 is not None and r04[:5] == b"\x59\x04" + code, "19 04 D10100 FF -> 59 04 D1 01 00")
            pos = 6                                    # after 59 04 <DTC 3> <status>
            ok = r04 is not None
            decoded: Dict[str, Any] = {}
            for snap in dtc["snapshots"]:
                if not ok:
                    break
                rec, count = r04[pos], r04[pos + 1]
                ok = rec == int(snap["record_number"], 16) and count == len(snap["dids"])
                pos += 2
                for did_id in snap["dids"]:
                    if r04[pos:pos + 2] != bytes.fromhex(did_id[2:]):
                        ok = False
                        break
                    length = dids[did_id]["length"]
                    data = r04[pos + 2:pos + 2 + length]
                    if dids[did_id].get("encoding", {}).get("type") in ("uint8", "uint16", "uint32",
                                                                       "int8", "int16", "int32"):
                        decoded[did_id] = decode_value(dids[did_id]["encoding"], data)
                    pos += 2 + length
            check(ok and pos == len(r04),
                  "19 04: every snapshot is record, DID count, then each DID and its described "
                  "length, in the described order, with no byte left over")
            check(decoded.get("0xDD00") == 25,
                  f"DID 0xDD00 decodes through the description to 25 degC (got {decoded.get('0xDD00')!r})")

            # 19 06: record number and `length` bytes per extended-data record.
            ok = r06 is not None and r06[:5] == b"\x59\x06" + code
            pos = 6
            for ext in dtc["extended_data"]:
                if not ok:
                    break
                ok = r06[pos] == int(ext["record_number"], 16)
                pos += 1 + ext["length"]
            check(ok and pos == len(r06),
                  "19 06: every extended-data record is its number and its described length, "
                  "with no byte left over")
        finally:
            ecu.kill()
            sock.close()
    print(f"\n{'FAILED: ' + str(len(failures)) if failures else 'ALL PASSED'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
