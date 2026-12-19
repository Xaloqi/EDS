#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""DoIP protocol version (EDS#777), Python standard library only.

ISO 13400-2 Table 16, DoIP-195, Figure 16: a server supports exactly one
protocol version and answers with it. Starts a native_sim DoIP ECU built with
native_sim_doip_realzeth.conf and CONFIG_EDS_DOIP_PROTOCOL_VERSION=<v>, and
from the host side of its zeth TAP checks:

  1. TCP, the configured version: routing activation is answered 0x10 and
     the response header carries <v>.
  2. TCP, each other version of 2, 3, 4: the ECU answers a generic header
     NACK (0x0000) code 0x00 carrying <v>, then closes the socket.
  3. UDP, a vehicle identification request with 0xFF: answered with an
     announcement carrying <v> (0xFF is for these requests only).
  4. UDP, a vehicle identification request with another listed version: a
     generic header NACK code 0x00 carrying <v>.

Network: the TAP "zeth" must exist and be up as 192.0.2.2/24 before the ECU
starts (as for scripts/doip_alive_check_probe.py).

Usage: doip_version_probe.py <path/to/zephyr.exe> <version: 2|3|4>
Exit status 0 if every check passed.
"""
import socket
import struct
import subprocess
import sys
import time

ECU_IP = "192.0.2.1"
PORT = 13400
results = []


def check(name, ok, detail=""):
    results.append(bool(ok))
    print(f"{'PASS' if ok else 'FAIL'}: {name} {detail}".rstrip(), flush=True)


def frame(version, ptype, payload=b""):
    return struct.pack(">BBHI", version, version ^ 0xFF, ptype, len(payload)) + payload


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
    ver, inv, ptype, plen = struct.unpack(">BBHI", hdr)
    payload = read_exact(sock, plen) if plen else b""
    return ver, inv, ptype, payload


def closed_by_peer(sock, timeout=2.0):
    sock.settimeout(timeout)
    try:
        while True:
            if not sock.recv(64):
                return True
    except (ConnectionResetError, BrokenPipeError):
        return True
    except socket.timeout:
        return False


def tcp_scenarios(v):
    s = socket.create_connection((ECU_IP, PORT), timeout=5.0)
    s.settimeout(3.0)
    s.sendall(frame(v, 0x0005, struct.pack(">HBI", 0x0E00, 0x00, 0)))
    f = read_frame(s)
    check(f"TCP version 0x{v:02X}: routing activation answered",
          f is not None and f[2] == 0x0006 and f[3][4] == 0x10)
    check(f"TCP version 0x{v:02X}: response carries 0x{v:02X}/0x{v ^ 0xFF:02X}",
          f is not None and (f[0], f[1]) == (v, v ^ 0xFF))
    s.close()
    time.sleep(0.5)
    # EDS#772: activation type 0x01 (regulation) is processed like the default
    # (Table 54); a reserved type is refused 0x06 and the socket closed.
    for typ, want in ((0x01, 0x10), (0x02, 0x06)):
        s = socket.create_connection((ECU_IP, PORT), timeout=5.0)
        s.settimeout(3.0)
        s.sendall(frame(v, 0x0005, struct.pack(">HBI", 0x0E00, typ, 0)))
        f = read_frame(s)
        check(f"TCP activation type 0x{typ:02X}: response code 0x{want:02X}",
              f is not None and f[2] == 0x0006 and f[3][4] == want)
        if want != 0x10:
            check(f"TCP activation type 0x{typ:02X}: socket closed", closed_by_peer(s))
        s.close()
        time.sleep(0.5)
    for other in (x for x in (2, 3, 4) if x != v):
        s = socket.create_connection((ECU_IP, PORT), timeout=5.0)
        s.settimeout(3.0)
        s.sendall(frame(other, 0x0005, struct.pack(">HBI", 0x0E00, 0x00, 0)))
        f = read_frame(s)
        check(f"TCP version 0x{other:02X} refused with NACK 0x00 carrying 0x{v:02X}",
              f is not None and f[2] == 0x0000 and f[3][:1] == b"\x00" and f[0] == v)
        check(f"TCP version 0x{other:02X}: socket closed", closed_by_peer(s))
        s.close()
        time.sleep(0.5)


def udp_exchange(version):
    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    u.settimeout(2.0)
    u.bind(("192.0.2.2", 0))
    u.sendto(frame(version, 0x0001), (ECU_IP, PORT))
    try:
        data, _ = u.recvfrom(512)
    except socket.timeout:
        data = None
    u.close()
    return data


def udp_scenarios(v):
    d = udp_exchange(0xFF)
    check("UDP vehicle identification request 0xFF answered",
          d is not None and struct.unpack(">H", d[2:4])[0] == 0x0004)
    check(f"UDP announcement carries 0x{v:02X}", d is not None and d[0] == v and d[1] == v ^ 0xFF)
    for other in (x for x in (2, 3, 4) if x != v):
        d = udp_exchange(other)
        check(f"UDP version 0x{other:02X}: NACK 0x00 carrying 0x{v:02X}",
              d is not None and struct.unpack(">H", d[2:4])[0] == 0x0000 and d[8:9] == b"\x00"
              and d[0] == v)


def main():
    if len(sys.argv) != 3 or sys.argv[2] not in ("2", "3", "4"):
        print(__doc__)
        return 2
    v = int(sys.argv[2])
    ecu = subprocess.Popen([sys.argv[1]], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True)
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
            time.sleep(2.5)
            tcp_scenarios(v)
            udp_scenarios(v)
    finally:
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
