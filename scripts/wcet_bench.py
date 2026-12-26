#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#796] WCET bench campaign (docs/PERFORMANCE.md): one command per path.

The board runs a measurement build (-DDIAG_WCET_MEASURE=1, cmake/eds_wcet.cmake),
which prints `[WCET] <probe>: n= cur= min= max= avg= cyc` lines on its console.
For each run this script opens the console, resets the board, checks the
`[WCET] ready` line (64-bit DWT count, canaries on), drives the stimulus, and
reads the lines back. After the runs it prints the worst case of each probe
and writes <log-dir>/<tag>-summary.json.

    can   safeboot_ecu over CAN (kernel ISO-TP on a SocketCAN interface):
          probes uds_server, isotp_rx, and the diag_task stack line.
          Phase A: 0x10 01, 0x3E 00, 0x22 for each configured DID and one
          absent DID (a full scan), 0x19 0A (the whole DTC table). Phase B:
          4094-byte requests of SID 0xFF (585 consecutive frames each).
    doip  basic_ecu_doip over DoIP (TCP 13400): probes doip_forward (the
          whole frame), exec_wait and exec_path (posted to the executor up
          to the answer seen, and up to the response handed to the stack)
          and exec_pass (the executor's pass that dispatched it), and
          doip_pre / doip_post, the rest of doip_forward (frame received
          up to posted, which includes the DoIP ACK send; response handed
          to the stack up to the return, EDS#830). n=1 of
          doip_forward is the routing activation, n=2 the first request;
          the firmware logs n=2 only if it raised the maximum, so otherwise
          the first request is reported as at most the n=1 figure.
    summary  only read console logs already written (no board).

The DIDs and CAN IDs come from the build's diagnostics_config.yaml (--config).

    python3 scripts/wcet_bench.py can  --config <yaml> --console /dev/serial/by-id/<ST-LINK> \\
        --channel can0 --openocd-support <zephyr>/boards/st/nucleo_h753zi/support --log-dir <dir> --tag can-own
    python3 scripts/wcet_bench.py doip --config <yaml> --console /dev/serial/by-id/<ST-LINK> \\
        --ecu 10.10.10.1 --openocd-support <...> --log-dir <dir> --tag doip-own

The console must be a /dev/serial/by-id/ entry of the ST-LINK (its VCP), never
a guessed /dev/ttyACM*. Without --openocd-support the script asks for the
board's RESET button. Exit 0 when every run passed its checks.
"""

from __future__ import annotations

import argparse
import glob
import json
import os
import re
import socket
import struct
import subprocess
import sys
import threading
import time
from typing import Dict, List, Optional, Tuple

LINE_RE = re.compile(
    r"\[WCET\] (?P<name>[a-z_]+): n=(?P<n>\d+) cur=(?P<cur>\d+) min=(?P<min>\d+) "
    r"max=(?P<max>\d+) avg=(?P<avg>\d+) cyc")
STACK_RE = re.compile(r"\[WCET\] diag_task stack: used=(?P<used>\d+)/(?P<size>\d+) bytes")
READY_RE = re.compile(r"\[WCET\] ready: dwt64 freq=(?P<freq>\d+) Hz canaries=(?P<can>on|off)")
DROP_RE = re.compile(r"\[WCET\] queue full")
# Written into the log just before the reset: output the ST-LINK VCP replays
# from before it (seen on the N3 bench, 12-04) is not counted.
MARKER = "=== wcet_bench: reset ==="

ABSENT_DID = 0x3FFF          # in no example's table: forces a full scan
CAN_PHASE_A = 420
CAN_PHASE_B = 95
CAN_BIG_LEN = 4094           # UDS_MAX_PAYLOAD_LEN is 4095
DOIP_TRIALS = 300
DOIP_GAP_S = 0.030
DOIP_PORT = 13400
TESTER_ADDR = 0x0E00
READY_TIMEOUT_S = 30.0       # first boot after an erase mounts the NVM store (~14 s, EDS#709)
SETTLE_S = 3.0               # the stack line is logged every 2000 poll ticks


# ---- console logs -------------------------------------------------------------

def parse_console(text: str) -> Dict[str, object]:
    """Probe results from one run's console log (after its last MARKER)."""
    if MARKER in text:
        text = text[text.rindex(MARKER):]
    probes: Dict[str, Dict[str, int]] = {}
    first: Dict[str, Dict[int, Dict[str, int]]] = {}
    stack_used = 0
    stack_size = 0
    ready: Optional[Dict[str, object]] = None
    for ln in text.splitlines():
        m = LINE_RE.search(ln)
        if m:
            name = m["name"]
            n = int(m["n"])
            row = {k: int(m[k]) for k in ("n", "cur", "min", "max", "avg")}
            if name not in probes or n >= probes[name]["n"]:
                probes[name] = row
            if n <= 2:
                first.setdefault(name, {})[n] = row
            continue
        m = STACK_RE.search(ln)
        if m:
            stack_used = max(stack_used, int(m["used"]))
            stack_size = int(m["size"])
            continue
        m = READY_RE.search(ln)
        if m:
            ready = {"freq": int(m["freq"]), "canaries": m["can"]}
    return {
        "probes": probes,
        "first": first,
        "stack_used": stack_used,
        "stack_size": stack_size,
        "ready": ready,
        "ready_lines": len(READY_RE.findall(text)),
        "dropped": len(DROP_RE.findall(text)),
    }


def run_checks(res: Dict[str, object], expect: List[str], allow_no_canaries: bool) -> List[str]:
    fails = []
    ready = res["ready"]
    if ready is None:
        fails.append("no `[WCET] ready` line: not a measurement build, or the boot was missed")
    elif ready["canaries"] != "on" and not allow_no_canaries:
        fails.append("canaries are off: the figures must be taken with canaries on")
    if res["ready_lines"] > 1:
        fails.append(f"the application started {res['ready_lines']} times in one run")
    if res["dropped"]:
        fails.append("`[WCET] queue full`: a line was dropped")
    for name in expect:
        if name not in res["probes"]:
            fails.append(f"no `[WCET] {name}` line")
    return fails


def second_sample(res: Dict[str, object], name: str) -> Dict[str, Optional[int]]:
    """A probe's second sample in one run (doip_forward: the first request
    after the routing activation), as {"cycles": exact, "at_most": bound}.

    The firmware logs a sample only when it raises the maximum, or every
    `every` samples (zephyr_wcet.c), so there is no n=2 line when the second
    sample was not above the first. Its figure is then a bound: at most the
    maximum the n=1 line printed. Both are None when the run has no n=1 line
    or no second sample."""
    rows = res["first"].get(name, {})
    if 2 in rows:
        return {"cycles": rows[2]["cur"], "at_most": None}
    last = res["probes"].get(name)
    if 1 in rows and last is not None and last["n"] >= 2:
        return {"cycles": None, "at_most": rows[1]["max"]}
    return {"cycles": None, "at_most": None}


def summarize(runs: List[Dict[str, object]]) -> Dict[str, object]:
    """Worst case of each probe over the runs, and how far the runs' maxima agree."""
    out: Dict[str, object] = {}
    names = sorted({n for r in runs for n in r["probes"]})
    for name in names:
        rows = [r["probes"][name] for r in runs if name in r["probes"]]
        maxima = [x["max"] for x in rows]
        out[name] = {
            "n": [x["n"] for x in rows],
            "min": min(x["min"] for x in rows),
            "max": max(maxima),
            "avg": [x["avg"] for x in rows],
            "spread_pct": (round(100.0 * (max(maxima) - min(maxima)) / max(maxima), 2)
                           if max(maxima) else 0.0),
        }
    firsts = [r["first"].get("doip_forward", {}) for r in runs]
    if any(firsts):
        seconds = [second_sample(r, "doip_forward") for r in runs]
        out["doip_forward_first"] = {
            "routing_activation": [f[1]["cur"] if 1 in f else None for f in firsts],
            # exact when the run printed it; else None, with the bound below
            "first_request": [x["cycles"] for x in seconds],
            "first_request_at_most": [x["at_most"] for x in seconds],
        }
    stacks = [r["stack_used"] for r in runs if r["stack_used"]]
    if stacks:
        out["diag_task_stack"] = {"used_max": max(stacks), "size": runs[0]["stack_size"]}
    freqs = [r["ready"]["freq"] for r in runs if r["ready"]]
    out["freq_hz"] = freqs[0] if freqs else None
    return out


def print_table(tag: str, summ: Dict[str, object]) -> None:
    freq = summ.get("freq_hz") or 0

    def us(c: int) -> str:
        return f"{c * 1e6 / freq:,.1f}" if freq else "-"

    print(f"\n## {tag}  (freq {freq} Hz)\n")
    print("| probe | samples | min cyc | max cyc | max µs | runs agree |")
    print("|---|---:|---:|---:|---:|---:|")
    for name, p in summ.items():
        if not isinstance(p, dict) or "max" not in p:
            continue
        print(f"| {name} | {'+'.join(map(str, p['n']))} | {p['min']:,} | {p['max']:,} | "
              f"{us(p['max'])} | {p['spread_pct']} % |")
    parts = ["doip_forward", "doip_pre", "exec_path", "doip_post"]
    if all(isinstance(summ.get(n), dict) for n in parts):
        # [EDS#830] doip_forward = doip_pre + exec_path + doip_post, per request;
        # the averages show which part a difference between two builds is in.
        def avgs(n: str) -> str:
            return " / ".join(f"{v:,}" for v in summ[n]["avg"])
        print(f"\ndoip_forward avg per run: {avgs('doip_forward')} = doip_pre {avgs('doip_pre')}"
              f" + exec_path {avgs('exec_path')} + doip_post {avgs('doip_post')} cyc")
    f = summ.get("doip_forward_first")
    if f:
        def cyc(v: Optional[int]) -> str:
            return f"{v:,}" if v is not None else "none"

        def req(exact: Optional[int], bound: Optional[int]) -> str:
            if exact is not None:
                return f"{exact:,}"
            if bound is not None:
                return f"<= {bound:,} (not printed: not above the routing activation)"
            return "none"

        bounds = f.get("first_request_at_most") or [None] * len(f["first_request"])
        print("\nfirst message (routing activation), per run: "
              + "; ".join(cyc(v) for v in f["routing_activation"]) + " cyc")
        print("first request, per run: "
              + "; ".join(req(e, b) for e, b in zip(f["first_request"], bounds)) + " cyc")
    s = summ.get("diag_task_stack")
    if s:
        print(f"\ndiag_task stack: used {s['used_max']} of {s['size']} bytes")


# ---- the board ----------------------------------------------------------------

def check_console_path(path: str, any_path: bool) -> None:
    if any_path:
        return
    entries = sorted(glob.glob("/dev/serial/by-id/*"))
    ok = path.startswith("/dev/serial/by-id/") and "stlink" in path.lower().replace("-", "")
    if not ok:
        sys.exit("--console must be the ST-LINK VCP's /dev/serial/by-id/ entry, not a guessed "
                 "/dev/ttyACM*. Present:\n  " + "\n  ".join(entries or ["(none)"]))
    if not os.path.exists(path):
        sys.exit(f"{path}: not present. Present:\n  " + "\n  ".join(entries or ["(none)"]))


class Console:
    """The board's console in the background, every line into a log file."""

    def __init__(self, path: str, log_path: str) -> None:
        import serial  # pyserial: only the bench needs it
        self._f = serial.Serial(path, 115200, timeout=0.2)
        self._log = open(log_path, "wb")
        self._buf: List[str] = []
        self._stop = False
        self._t = threading.Thread(target=self._run, daemon=True)
        self._t.start()

    def _run(self) -> None:
        while not self._stop:
            ln = self._f.readline()
            if ln:
                self._log.write(ln)
                self._log.flush()
                self._buf.append(ln.decode("utf-8", "replace"))

    def mark(self) -> None:
        """Drop what was read so far (replayed output) and mark the log."""
        time.sleep(0.5)
        self._f.reset_input_buffer()
        self._buf.clear()
        self._log.write((MARKER + "\n").encode())
        self._log.flush()

    def wait_for(self, pat: re.Pattern, timeout: float) -> Optional[re.Match]:
        deadline = time.monotonic() + timeout
        seen = 0
        while time.monotonic() < deadline:
            lines = self._buf[seen:]
            seen += len(lines)
            for ln in lines:
                m = pat.search(ln)
                if m:
                    return m
            time.sleep(0.05)
        return None

    def close(self) -> None:
        self._stop = True
        self._t.join(timeout=1.0)
        self._f.close()
        self._log.close()


def reset_board(support: Optional[str]) -> None:
    if support is None:
        print(">>> Press the NUCLEO's black RESET button now.", flush=True)
        return
    cmd = ["openocd", "-c", "set DUAL_BANK 1", "-s", support, "-f", "openocd.cfg",
           "-c", "init", "-c", "reset halt", "-c", "reset run", "-c", "shutdown"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"openocd reset failed (exit {r.returncode}):\n{r.stderr[-2000:]}")


# ---- stimulus -----------------------------------------------------------------

def load_config(path: str) -> Dict[str, object]:
    import yaml
    with open(path, encoding="utf-8") as f:
        cfg = yaml.safe_load(f)
    dids = [int(str(d["id"]), 16) for d in cfg.get("dids", []) if "read" in d.get("access", [])]
    can = cfg.get("can", {})
    doip = cfg.get("ecu", {}).get("doip", {})
    return {
        "dids": dids,
        "dtcs": len(cfg.get("dtcs", [])),
        "rx_id": int(str(can.get("rx_can_id", "0x7E0")), 16),
        "tx_id": int(str(can.get("tx_can_id", "0x7E8")), 16),
        "doip_la": int(str(doip.get("logical_address", "0xE400")), 16),
    }


def small_requests(cfg: Dict[str, object]) -> List[bytes]:
    reqs = [bytes([0x10, 0x01]), bytes([0x3E, 0x00])]
    reqs += [bytes([0x22, d >> 8, d & 0xFF]) for d in cfg["dids"]]
    reqs += [bytes([0x22, ABSENT_DID >> 8, ABSENT_DID & 0xFF]), bytes([0x19, 0x0A])]
    return reqs


def stimulus_can(cfg: Dict[str, object], channel: str) -> Tuple[int, int]:
    """Kernel ISO-TP: (requests sent, requests unanswered)."""
    s = socket.socket(socket.AF_CAN, socket.SOCK_DGRAM, socket.CAN_ISOTP)
    s.bind((channel, cfg["tx_id"], cfg["rx_id"]))   # (interface, rx id, tx id)
    s.settimeout(3.0)
    sent = lost = 0

    def req(data: bytes) -> None:
        nonlocal sent, lost
        sent += 1
        try:
            s.send(data)
            s.recv(4096)
        except (socket.timeout, OSError):
            lost += 1

    # Not before the ECU answers: the first boot after an erase mounts the
    # NVM store first (EDS#709). These probe requests are samples too.
    deadline = time.monotonic() + READY_TIMEOUT_S
    while True:
        try:
            s.send(bytes([0x3E, 0x00]))
            s.recv(4096)
            break
        except (socket.timeout, OSError):
            if time.monotonic() > deadline:
                raise RuntimeError(f"no answer to 3E 00 within {READY_TIMEOUT_S:.0f} s")
    s.settimeout(0.5)   # late answers to probes queued during the mount
    try:
        while True:
            s.recv(4096)
    except (socket.timeout, OSError):
        pass
    s.settimeout(3.0)

    small = small_requests(cfg)
    for i in range(CAN_PHASE_A):
        req(small[i % len(small)])
    big = bytes([0xFF]) + bytes((i & 0xFF for i in range(CAN_BIG_LEN - 1)))
    for _ in range(CAN_PHASE_B):
        req(big)
    s.close()
    return sent, lost


def _doip_frame(ptype: int, payload: bytes) -> bytes:
    return struct.pack(">BBHI", 0x02, 0xFD, ptype, len(payload)) + payload


def _doip_read(s: socket.socket) -> Tuple[int, bytes]:
    def exact(n: int) -> bytes:
        b = b""
        while len(b) < n:
            c = s.recv(n - len(b))
            if not c:
                raise ConnectionError("closed by the ECU")
            b += c
        return b
    hdr = exact(8)
    return struct.unpack(">H", hdr[2:4])[0], exact(struct.unpack(">I", hdr[4:8])[0])


def stimulus_doip(cfg: Dict[str, object], ecu: str) -> Tuple[int, int]:
    """One connection from a fresh boot: (requests sent, requests unanswered)."""
    deadline = time.monotonic() + READY_TIMEOUT_S
    while True:
        try:
            s = socket.create_connection((ecu, DOIP_PORT), timeout=3.0)
            break
        except OSError:
            if time.monotonic() > deadline:
                raise
            time.sleep(0.5)
    s.sendall(_doip_frame(0x0005, struct.pack(">H", TESTER_ADDR) + bytes(5)))
    ptype, body = _doip_read(s)
    if ptype != 0x0006 or len(body) < 5 or body[4] != 0x10:
        raise RuntimeError(f"routing activation refused: {ptype:#06x} {body.hex()}")
    sent = lost = 0
    small = small_requests(cfg)
    trials = max(DOIP_TRIALS, 3 * len(small))
    addr = struct.pack(">HH", TESTER_ADDR, cfg["doip_la"])
    for i in range(trials):
        sent += 1
        try:
            s.sendall(_doip_frame(0x8001, addr + small[i % len(small)]))
            while True:
                ptype, body = _doip_read(s)
                if ptype == 0x8001:
                    break
                if ptype == 0x8003:
                    lost += 1
                    break
        except (socket.timeout, OSError):
            lost += 1
        time.sleep(DOIP_GAP_S)
    s.close()
    return sent, lost


# ---- main ---------------------------------------------------------------------

EXPECT = {
    "can": ["uds_server", "isotp_rx"],
    "doip": ["doip_forward", "doip_pre", "exec_wait", "exec_path", "exec_pass", "doip_post"],
}


def bench(a: argparse.Namespace) -> int:
    check_console_path(a.console, a.console_any)
    cfg = load_config(a.config)
    os.makedirs(a.log_dir, exist_ok=True)
    print(f"{a.tag}: {len(cfg['dids'])} readable DIDs, {cfg['dtcs']} DTCs, {a.runs} runs", flush=True)
    runs: List[Dict[str, object]] = []
    all_fails: List[str] = []
    for k in range(1, a.runs + 1):
        log = os.path.join(a.log_dir, f"{a.tag}-run{k}-console.log")
        con = Console(a.console, log)
        try:
            con.mark()
            reset_board(a.openocd_support)
            if con.wait_for(READY_RE, READY_TIMEOUT_S) is None:
                all_fails.append(f"run {k}: no `[WCET] ready` line within {READY_TIMEOUT_S:.0f} s")
                continue
            t0 = time.monotonic()
            if a.cmd == "can":
                sent, lost = stimulus_can(cfg, a.channel)
            else:
                sent, lost = stimulus_doip(cfg, a.ecu)
            time.sleep(SETTLE_S)
        finally:
            con.close()
        with open(log, encoding="utf-8", errors="replace") as f:
            res = parse_console(f.read())
        fails = run_checks(res, EXPECT[a.cmd], a.allow_no_canaries)
        if lost:
            fails.append(f"{lost} of {sent} requests unanswered")
        print(f"run {k}: {sent} requests in {time.monotonic() - t0:.0f} s, "
              f"{'PASS' if not fails else 'FAIL'}", flush=True)
        for x in fails:
            print(f"  FAIL  {x}", flush=True)
        all_fails += [f"run {k}: {x}" for x in fails]
        runs.append(res)
    if not runs:
        print("FAIL  no run completed")
        return 1
    summ = summarize(runs)
    summ["tag"] = a.tag
    summ["config"] = a.config
    summ["fails"] = all_fails
    with open(os.path.join(a.log_dir, f"{a.tag}-summary.json"), "w", encoding="utf-8") as f:
        json.dump(summ, f, indent=2)
    print_table(a.tag, summ)
    print(f"\n{'PASS' if not all_fails else 'FAIL'}  {a.tag}")
    return 0 if not all_fails else 1


def summary_only(a: argparse.Namespace) -> int:
    runs = []
    for p in a.logs:
        with open(p, encoding="utf-8", errors="replace") as f:
            runs.append(parse_console(f.read()))
    print_table(a.tag, summarize(runs))
    return 0


def main(argv: List[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("can", "doip"):
        p = sub.add_parser(name)
        p.add_argument("--config", required=True, help="the build's diagnostics_config.yaml")
        p.add_argument("--console", required=True, help="/dev/serial/by-id/<ST-LINK VCP>")
        p.add_argument("--console-any", action="store_true", help="skip the by-id check")
        p.add_argument("--openocd-support", help="board support dir (openocd.cfg); else press RESET")
        p.add_argument("--log-dir", required=True)
        p.add_argument("--tag", required=True)
        p.add_argument("--runs", type=int, default=2)
        p.add_argument("--allow-no-canaries", action="store_true")
        if name == "can":
            p.add_argument("--channel", default="can0")
        else:
            p.add_argument("--ecu", default="10.10.10.1")
    p = sub.add_parser("summary")
    p.add_argument("--tag", default="summary")
    p.add_argument("logs", nargs="+")
    a = ap.parse_args(argv)
    return summary_only(a) if a.cmd == "summary" else bench(a)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
