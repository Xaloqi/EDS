#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""DoIP alive check on contention (EDS#409), Python standard library only.

Starts a native_sim DoIP ECU built with native_sim_doip_realzeth.conf and,
from the host side of its zeth TAP, connects two testers to its one slot:

  1. live: tester A is activated and answers alive check requests (0x0007)
     with 0x0008. Tester B connects and requests routing activation: B gets
     response code 0x01 and is closed; A got one 0x0007 and is still served
     (22 F190 answered).
  2. dead: tester A runs in a child process, is activated, and is frozen with
     SIGSTOP (a pulled cable: the socket stays open, nothing answers). B
     connects: B gets 0x10 within a poll plus A_DoIP_Alive_Check, and is
     served; A's connection is closed by the ECU (seen when A resumes).

Network: the TAP "zeth" must exist and be up as 192.0.2.2/24 before the ECU
starts (as for scripts/doip_discovery_probe.py).

Usage: doip_alive_check_probe.py <path/to/zephyr.exe>
       doip_alive_check_probe.py --ecu <ip>   (a board already running: no
                                               ECU is started; bench use)
       doip_alive_check_probe.py --hold       (internal: the child tester)
Exit status 0 if every check passed.
"""
import os
import queue
import signal
import socket
import struct
import subprocess
import sys
import threading
import time

ECU_IP = "192.0.2.1"
PORT = 13400
LA = 0xE400
TESTER_A = 0x0E00
TESTER_B = 0x0E01
# One idle poll (DOIP_IDLE_POLL_MS) until the ECU notices B, plus
# A_DoIP_Alive_Check (DOIP_ALIVE_CHECK_TIMEOUT_MS), plus slack for native_sim.
MAX_WAIT_S = 1.0 + 0.5 + 1.0

results = []


def check(name, ok, detail=""):
    results.append(bool(ok))
    print(f"{'PASS' if ok else 'FAIL'}: {name} {detail}".rstrip(), flush=True)


def frame(ptype, payload=b""):
    return struct.pack(">BBHI", 0x02, 0xFD, ptype, len(payload)) + payload


def read_exact(sock, n):
    buf = b""
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            return None
        buf += chunk
    return buf


def read_frame(sock):
    hdr = read_exact(sock, 8)
    if hdr is None:
        return None
    _, _, ptype, plen = struct.unpack(">BBHI", hdr)
    payload = read_exact(sock, plen) if plen else b""
    if payload is None:
        return None
    return ptype, payload


def connect(timeout=5.0):
    s = socket.create_connection((ECU_IP, PORT), timeout=timeout)
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    return s


def routing_activation(sock, sa, timeout):
    """Send a routing activation request; return (code, seconds) or (None, s)."""
    t0 = time.monotonic()
    sock.sendall(frame(0x0005, struct.pack(">HBI", sa, 0x00, 0)))
    sock.settimeout(timeout)
    while True:
        try:
            f = read_frame(sock)
        except socket.timeout:
            return None, time.monotonic() - t0
        if f is None:
            return None, time.monotonic() - t0
        if f[0] == 0x0006:
            return f[1][4], time.monotonic() - t0


def closed_by_peer(sock, timeout=2.0):
    sock.settimeout(timeout)
    try:
        while True:
            data = sock.recv(64)
            if not data:
                return True
    except (ConnectionResetError, BrokenPipeError):
        return True
    except socket.timeout:
        return False


class AliveResponder(threading.Thread):
    """Reads A's socket: answers 0x0007 with 0x0008, queues everything else."""

    def __init__(self, sock, sa):
        super().__init__(daemon=True)
        self.sock, self.sa = sock, sa
        self.alive_requests = 0
        self.frames = queue.Queue()
        self.stop = False

    def run(self):
        self.sock.settimeout(0.2)
        while not self.stop:
            try:
                f = read_frame(self.sock)
            except socket.timeout:
                continue
            except OSError:
                break
            if f is None:
                self.frames.put(None)
                break
            if f[0] == 0x0007:
                self.alive_requests += 1
                self.sock.sendall(frame(0x0008, struct.pack(">H", self.sa)))
            else:
                self.frames.put(f)


def diag_request(sock, sa, uds, frames=None, timeout=3.0):
    """Send one UDS request; return the UDS response bytes or None."""
    sock.sendall(frame(0x8001, struct.pack(">HH", sa, LA) + uds))
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if frames is not None:
            try:
                f = frames.get(timeout=max(0.01, end - time.monotonic()))
            except queue.Empty:
                return None
        else:
            sock.settimeout(max(0.01, end - time.monotonic()))
            try:
                f = read_frame(sock)
            except socket.timeout:
                return None
        if f is None:
            return None
        if f[0] == 0x8001:
            return f[1][4:]
    return None


def hold():
    """Child tester: activate, report, then answer alive checks until closed.
    The ECU address comes from the parent in EDS_PROBE_ECU_IP."""
    global ECU_IP
    ECU_IP = os.environ.get("EDS_PROBE_ECU_IP", ECU_IP)
    s = connect()
    code, _ = routing_activation(s, TESTER_A, 3.0)
    print(f"READY {code}", flush=True)
    s.settimeout(None)
    while True:
        try:
            f = read_frame(s)
        except OSError:
            f = None
        if f is None:
            print("CLOSED_BY_ECU", flush=True)
            return 0
        if f[0] == 0x0007:
            s.sendall(frame(0x0008, struct.pack(">H", TESTER_A)))


def scenario_live():
    a = connect()
    code, _ = routing_activation(a, TESTER_A, 3.0)
    check("live: tester A activated", code == 0x10, f"code={code}")
    resp = AliveResponder(a, TESTER_A)
    resp.start()
    time.sleep(1.5)   # A idle, as between TesterPresent messages

    b = connect()
    code, secs = routing_activation(b, TESTER_B, MAX_WAIT_S + 2.0)
    check("live: tester B refused with routing activation response 0x01",
          code == 0x01, f"code={code} after {secs:.2f} s")
    check("live: B answered within a poll plus A_DoIP_Alive_Check",
          code is not None and secs <= MAX_WAIT_S, f"{secs:.2f} s")
    check("live: B's connection closed by the ECU", closed_by_peer(b))
    check("live: A got one alive check request", resp.alive_requests == 1,
          f"count={resp.alive_requests}")
    # [EDS#694] A newcomer that uses A's own source address: 0x03, not 0x01.
    b2 = connect()
    code, secs = routing_activation(b2, TESTER_A, MAX_WAIT_S + 2.0)
    check("live: a newcomer with A's source address refused with 0x03 (EDS#694)",
          code == 0x03, f"code={code} after {secs:.2f} s")
    check("live: that connection closed by the ECU too", closed_by_peer(b2))
    b2.close()
    uds = diag_request(a, TESTER_A, bytes([0x22, 0xF1, 0x90]), frames=resp.frames)
    check("live: A still served (22 F190)", uds is not None and uds[:3] == b"\x62\xf1\x90",
          uds.hex() if uds else "no response")
    resp.stop = True
    b.close()
    a.close()
    resp.join(timeout=2.0)


def scenario_dead():
    child = subprocess.Popen([sys.executable, os.path.abspath(__file__), "--hold"],
                             stdout=subprocess.PIPE, text=True,
                             env=dict(os.environ, EDS_PROBE_ECU_IP=ECU_IP))
    try:
        line = child.stdout.readline().strip()
        check("dead: tester A activated (child process)", line == "READY 16", line)
        os.kill(child.pid, signal.SIGSTOP)   # pulled cable: no FIN, no RST
        time.sleep(1.5)

        b = connect()
        code, secs = routing_activation(b, TESTER_B, MAX_WAIT_S + 2.0)
        check("dead: tester B activated (0x10) in place of the frozen tester",
              code == 0x10, f"code={code} after {secs:.2f} s")
        check("dead: B answered within a poll plus A_DoIP_Alive_Check",
              code is not None and secs <= MAX_WAIT_S, f"{secs:.2f} s")
        uds = diag_request(b, TESTER_B, bytes([0x22, 0xF1, 0x90]))
        check("dead: B served (22 F190)", uds is not None and uds[:3] == b"\x62\xf1\x90",
              uds.hex() if uds else "no response")

        os.kill(child.pid, signal.SIGCONT)
        try:
            out, _ = child.communicate(timeout=5.0)
        except subprocess.TimeoutExpired:
            out = ""
        check("dead: the frozen tester's connection was closed by the ECU",
              "CLOSED_BY_ECU" in out, out.strip())
        b.close()
    finally:
        if child.poll() is None:
            os.kill(child.pid, signal.SIGCONT)
            child.kill()
            child.wait()


def main():
    global ECU_IP
    if len(sys.argv) == 2 and sys.argv[1] == "--hold":
        return hold()
    if len(sys.argv) == 3 and sys.argv[1] == "--ecu":
        ECU_IP = sys.argv[2]
        ecu = None
    elif len(sys.argv) == 2:
        ecu = subprocess.Popen([sys.argv[1]], stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True)
    else:
        print(__doc__)
        return 2
    try:
        deadline = time.monotonic() + 30.0
        up = False
        while time.monotonic() < deadline and not up:
            try:
                socket.create_connection((ECU_IP, PORT), timeout=0.5).close()
                up = True
            except OSError:
                time.sleep(0.5)
        check(f"ECU listening on {ECU_IP}:{PORT}", up)
        if up:
            time.sleep(2.5)   # let the probe connection's initial inactivity run out
            scenario_live()
            time.sleep(0.5)
            scenario_dead()
    finally:
        if ecu is not None:
            ecu.terminate()
            try:
                ecu.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                ecu.kill()
    ok = all(results) and bool(results)
    print(f"{'PASS' if ok else 'FAIL'}: {sum(results)}/{len(results)} checks", flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
