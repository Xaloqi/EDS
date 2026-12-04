#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#52] SID 0x29 Authentication end to end on native_sim, over CAN and DoIP.

The cases are those of TestLab's core/examples/authentication/campaign.yaml,
job for job, with the same test-only certificates (examples/common/auth/pki/):
DoIP in TestLab is part of the commercial Pro package, which this public
repository's CI does not have, so the requests are sent from here, through the
transports of smoke_dual_transport_ecu.py (Linux can-isotp over a vcan, DoIP
over the zeth TAP). Signing needs pycryptodome.

Each transport run starts a fresh ECU process:

  auth_unlocks_write      0xF187 refused 0x34, writable after a valid proof
                          (0x01 and 0x03 answering 0x78 first, EDS#708),
                          still writable after a return to the default session,
                          refused again after deAuthenticate
  auth_role_not_granted   a role of another level: 0x33
  auth_refusals           wrong root 0x52, wrong key 0x58, replayed proof 0x24,
                          proof for a stale challenge 0x58, no role 0x55
  auth_lockout            0x58, 0x58, 0x36, then 0x37, then OK after the delay

and, where the ECU has both transports (--transport both):

  per_source              a role proven over CAN does not unlock DoIP; a DoIP
                          disconnect ends the DoIP role and leaves CAN's
  idle_timeout            the role ends after CONFIG_EDS_AUTH_TIMEOUT_MS (5 s)
                          without a request from that source

Usage (inside a namespace with zcan0 and/or zeth, as for
smoke_dual_transport_ecu.py):

    python3 scripts/e2e_authentication.py <zephyr.exe> --transport both|can|doip

Exit 0 when every check passes.
"""

from __future__ import annotations

import base64
import os
import re
import subprocess
import sys
import tempfile
import time

from Crypto.Hash import SHA256
from Crypto.PublicKey import ECC
from Crypto.Signature import DSS

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import smoke_dual_transport_ecu as h  # noqa: E402  (the CAN and DoIP transports)

PKI = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..",
                   "examples", "common", "auth", "pki")
WRITE = bytes.fromhex("2EF187") + b"XALOQI-A029"
AUTH_TIMEOUT_S = 5.0        # CONFIG_EDS_AUTH_TIMEOUT_MS, the Kconfig default
LOCKOUT_DELAY_S = 10.5      # the examples' security delay is 10 s


def cert(name: str) -> bytes:
    with open(os.path.join(PKI, name + ".pem"), encoding="ascii") as f:
        body = re.search(r"-----BEGIN CERTIFICATE-----(.*?)-----END", f.read(), re.S).group(1)
    return base64.b64decode("".join(body.split()))


def sign(key_name: str, challenge: bytes) -> bytes:
    with open(os.path.join(PKI, key_name + ".pem"), encoding="ascii") as f:
        key = ECC.import_key(f.read())
    return DSS.new(key, "deterministic-rfc6979", encoding="binary").sign(SHA256.new(challenge))


class Link:
    """One transport: request bytes in, the ECU's answer out."""

    def __init__(self, name: str) -> None:
        self.name = name
        self.sock = None
        self.pended = 0     # 7F 29 78 frames seen
        self.open()

    def open(self) -> None:
        if self.name == "can":
            self.sock = h.can_socket()
            self.sock.settimeout(5.0)
        else:
            self.sock = h.doip_connect_retry()

    def close(self) -> None:
        self.sock.close()

    def req(self, pdu: bytes) -> bytes:
        r = (h.can_req if self.name == "can" else h.doip_req)(self.sock, pdu)
        while len(r) == 3 and r[0] == 0x7F and r[2] == 0x78:    # responsePending
            self.pended += 1
            r = self.recv()
        return r

    def recv(self) -> bytes:
        if self.name == "can":
            return self.sock.recv(4096)
        while True:
            ptype, body = h.doip_read(self.sock)
            if ptype == 0x8001:
                return body[4:]

    def expect(self, pdu: bytes, prefix: str, what: str) -> bytes:
        r = self.req(pdu)
        h.check(r.hex().startswith(prefix.lower()),
                f"{self.name} {what}: expected {prefix.lower()}.., got {r[:8].hex()}")
        return r

    # -- 0x29 ----------------------------------------------------------------

    def challenge(self, certificate: str) -> tuple[bytes, bytes]:
        der = cert(certificate)
        r = self.req(bytes([0x29, 0x01, 0x00]) + len(der).to_bytes(2, "big") + der + bytes(2))
        if r[:3] != bytes([0x69, 0x01, 0x11]):
            return b"", r
        n = int.from_bytes(r[3:5], "big")
        return r[5:5 + n], r

    def proof(self, key: str, challenge: bytes) -> bytes:
        p = sign(key, challenge)
        return self.req(bytes([0x29, 0x03]) + len(p).to_bytes(2, "big") + p + bytes(2))

    def authenticate(self, certificate: str = "tester_calibration", key: str = "tester_key",
                     nrc: int | None = None, mode: str = "normal") -> None:
        """One APCE exchange; nrc is the refusal expected from it, None: accepted."""
        what = f"authenticate({certificate}, {key}" + ("" if mode == "normal" else f", {mode}") + ")"
        ch, r = self.challenge(certificate)
        if ch:
            if mode == "stale_challenge":
                self.challenge(certificate)
            r = self.proof(key, ch)
            if mode == "replay":
                h.check(r[:3] == bytes([0x69, 0x03, 0x12]),
                        f"{self.name} {what}: first use accepted, got {r[:4].hex()}")
                r = self.proof(key, ch)
        if nrc is None:
            h.check(r[:3] == bytes([0x69, 0x03, 0x12]), f"{self.name} {what}: accepted, got {r[:4].hex()}")
        else:
            h.check(len(r) == 3 and r[0] == 0x7F and r[2] == nrc,
                    f"{self.name} {what}: refused 0x{nrc:02X}, got {r[:4].hex()}")

    def deauthenticate(self) -> None:
        self.expect(bytes([0x29, 0x00]), "690010", "deAuthenticate")

    def extended(self) -> None:
        self.expect(bytes([0x10, 0x03]), "5003", "10 03")

    def default(self) -> None:
        self.expect(bytes([0x10, 0x01]), "5001", "10 01")

    def write(self, answer: str, what: str) -> None:
        self.expect(WRITE, answer, f"2E F187 {what}")


# -- the jobs ----------------------------------------------------------------

def auth_unlocks_write(c: Link) -> None:
    c.expect(bytes([0x29, 0x08]), "6908", "29 08 authenticationConfiguration")
    c.extended()
    c.write("7f2e34", "before authentication")
    before = c.pended
    c.authenticate()
    # EDS#708: on Zephyr the signature checks run outside the request, so 0x01
    # and 0x03 each answer 0x78 first.
    h.check(c.pended - before >= 2,
            f"{c.name} 0x01 and 0x03 answered 0x78 before their result: {c.pended - before}")
    c.write("6ef187", "after a valid proof")
    c.default()
    c.extended()
    c.write("6ef187", "after default and back: the role is not a session state")
    c.deauthenticate()
    c.write("7f2e34", "after deAuthenticate")
    c.default()


def auth_role_not_granted(c: Link) -> None:
    c.authenticate("tester_viewer")
    c.extended()
    c.write("7f2e33", "with a role that does not grant it")
    c.deauthenticate()
    c.default()


def auth_refusals(c: Link) -> None:
    c.authenticate("tester_other_root", nrc=0x52)
    c.authenticate(key="wrong_key", nrc=0x58)
    c.authenticate()                                    # clears the attempt counter
    c.authenticate(mode="replay", nrc=0x24)
    c.authenticate(mode="stale_challenge", nrc=0x58)
    c.authenticate("tester_no_role", nrc=0x55)
    c.authenticate()
    c.deauthenticate()


def auth_lockout(c: Link) -> None:
    c.authenticate(key="wrong_key", nrc=0x58)
    c.authenticate(key="wrong_key", nrc=0x58)
    c.authenticate(key="wrong_key", nrc=0x36)
    c.authenticate(nrc=0x37)
    time.sleep(LOCKOUT_DELAY_S)
    c.authenticate()
    c.deauthenticate()


def per_source(can: Link, doip: Link) -> None:
    can.authenticate()
    doip.extended()
    doip.write("7f2e34", "while only CAN is authenticated")
    doip.authenticate()
    doip.write("6ef187", "after DoIP's own proof")
    doip.close()
    doip.open()
    doip.extended()
    doip.write("7f2e34", "after a DoIP disconnect and reconnect")
    doip.default()
    can.extended()
    can.write("6ef187", "over CAN: its role survived DoIP's disconnect")
    can.deauthenticate()
    can.default()


def idle_timeout(c: Link) -> None:
    c.authenticate()
    time.sleep(AUTH_TIMEOUT_S + 1.0)
    c.extended()
    c.write("7f2e34", "after the inactivity timeout")
    c.default()


# -- running it --------------------------------------------------------------

def with_ecu(exe: str, title: str, transports: list[str], jobs) -> None:
    print(f"== {title}", flush=True)
    with tempfile.TemporaryDirectory() as cwd, open(os.path.join(cwd, "ecu.log"), "w+b") as log:
        ecu = subprocess.Popen([exe], cwd=cwd, stdout=log, stderr=subprocess.STDOUT)
        before = len(h.FAILS)
        links = []
        try:
            if "doip" in transports:
                h.wait_doip(10.0)
            time.sleep(0.5)
            links = [Link(t) for t in transports]
            for job in jobs:
                print(f"-- {job.__name__}", flush=True)
                job(*links)
        except OSError as e:
            h.check(False, f"{title}: {type(e).__name__}: {e}")
        finally:
            for link in links:
                link.close()
            ecu.kill()
            ecu.wait()
            if len(h.FAILS) > before:
                log.seek(0)
                print("---- ECU log (tail)")
                print(log.read().decode(errors="replace")[-3000:])


def main() -> int:
    args = sys.argv[1:]
    which = h._arg("--transport", "both")
    if not args or which not in ("both", "can", "doip"):
        print(__doc__)
        return 2
    exe = os.path.abspath(args[0])
    jobs = (auth_unlocks_write, auth_role_not_granted, auth_refusals, auth_lockout)
    for transport in (("can", "doip") if which == "both" else (which,)):
        for job in jobs:
            with_ecu(exe, f"{transport}: {job.__name__}", [transport], [job])
    if which == "both":
        with_ecu(exe, "CAN and DoIP: per source", ["can", "doip"], [per_source])
        for transport in ("can", "doip"):
            with_ecu(exe, f"{transport}: idle timeout", [transport], [idle_timeout])
    print(f"e2e_authentication ({which}): "
          f"{'FAILED: ' + str(len(h.FAILS)) + ' check(s)' if h.FAILS else 'all checks passed'}")
    return 1 if h.FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
