#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#796] Run scripts/wcet_bench.py's CAN path with a CANable in slcan mode instead of a kernel can0.

wcet_bench.py's CAN stimulus opens socket.socket(AF_CAN, SOCK_DGRAM, CAN_ISOTP). Here the
module's `socket` name is replaced by a shim whose `socket()` returns a userspace ISO 15765-2
endpoint over python-can's slcan interface that behaves like the kernel's default ISO-TP
socket on the wire: no padding (SF CAN_DL = SF_DL + 1, last CF short), the ECU's Flow
Control obeyed (BS, STmin, WAIT), FC CTS BS 0 / STmin 0 sent for multi-frame answers,
socket.timeout on a missing answer, OSError on a missing Flow Control. Everything else
(the openocd resets, the console reader, the checks, the table) is wcet_bench.py's own.

This is the tester side only. The figures are the ECU's own DWT counts, so they do not
depend on which tester sends the requests. It needs python-can (4.x) and no sudo: the
CANable is opened as a serial device at 500 kbit/s; --channel is not used.

    python3 scripts/wcet_slcan.py /dev/serial/by-id/<CANable> can --config <yaml> \\
        --console /dev/serial/by-id/<ST-LINK> --openocd-support <...> --log-dir <dir> --tag can-own

Used for the CAN rows of docs/PERFORMANCE.md (2026-12-26, NUCLEO-H753ZI).
"""
import os
import socket as _socket
import sys
import time
import types

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wcet_bench as wb  # noqa: E402

N_BS = 1.0                   # s: Flow Control, and each CF of an answer
BITRATE = 500000
ISOTP_MAX_LEN = 4095         # 12-bit FF_DL; wcet_bench.py sends at most 4094

_SERIAL = None
_BUS = None


def _bus():
    global _BUS
    if _BUS is None:
        import can
        _BUS = can.Bus(interface="slcan", channel=_SERIAL, bitrate=BITRATE)
    return _BUS


def _message(arbitration_id, data):
    import can
    return can.Message(arbitration_id=arbitration_id, data=bytes(data), is_extended_id=False)


class IsotpSlcan:
    def __init__(self, *_):
        self.bus = _bus()
        self.timeout = None
        self.rx = self.tx = None

    def bind(self, addr):
        _, self.rx, self.tx = addr        # kernel order: (interface, rx id, tx id)

    def settimeout(self, t):
        self.timeout = t

    def close(self):
        pass

    def _tx(self, data):
        self.bus.send(_message(self.tx, data))

    def _rx(self, deadline):
        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                return None
            m = self.bus.recv(left)
            if m is not None and m.arbitration_id == self.rx and not m.is_extended_id:
                return bytes(m.data)

    def _wait_fc(self):
        deadline = time.monotonic() + N_BS
        while True:
            f = self._rx(deadline)
            if f is None:
                raise OSError("no Flow Control")
            if len(f) < 3 or (f[0] & 0xF0) != 0x30:
                continue
            fs = f[0] & 0x0F
            if fs == 1:                   # WAIT: a new N_Bs
                deadline = time.monotonic() + N_BS
                continue
            if fs != 0:
                raise OSError("Flow Control status %d" % fs)
            st = f[2]
            stmin = st / 1000.0 if st <= 0x7F else ((st - 0xF0) / 10000.0 if 0xF1 <= st <= 0xF9 else 0.127)
            return f[1], stmin

    def send(self, pdu):
        n = len(pdu)
        if n > ISOTP_MAX_LEN:
            raise OSError("PDU of %d bytes: longer than a 12-bit First Frame length" % n)
        if n <= 7:
            self._tx(bytes([n]) + pdu)
            return n
        self._tx(bytes([0x10 | (n >> 8), n & 0xFF]) + pdu[:6])
        off, sn, sent = 6, 1, 0
        bs, stmin = self._wait_fc()
        while off < n:
            self._tx(bytes([0x20 | sn]) + pdu[off:off + 7])
            off += 7
            sn = (sn + 1) & 0x0F
            sent += 1
            if off >= n:
                break
            if bs and sent == bs:
                bs, stmin = self._wait_fc()
                sent = 0
            elif stmin:
                time.sleep(stmin)
        return n

    def recv(self, _bufsize):
        deadline = time.monotonic() + (self.timeout if self.timeout is not None else 1e9)
        while True:
            f = self._rx(deadline)
            if f is None:
                raise _socket.timeout("timed out")
            if not f:
                continue
            pci = f[0] >> 4
            if pci == 0:
                return f[1:1 + (f[0] & 0x0F)]
            if pci == 1:
                n = ((f[0] & 0x0F) << 8) | f[1]
                if n == 0:
                    raise OSError("First Frame with an escape length (> 4095 bytes): not handled")
                buf = bytearray(f[2:])
                self._tx(bytes([0x30, 0x00, 0x00]))
                want = 1
                while len(buf) < n:
                    c = self._rx(time.monotonic() + N_BS)
                    if c is None:
                        raise _socket.timeout("CF timeout")
                    if (c[0] >> 4) != 2:
                        continue
                    if (c[0] & 0x0F) != want:
                        raise OSError("CF sequence error")
                    want = (want + 1) & 0x0F
                    buf += c[1:]
                return bytes(buf[:n])


def install():
    """Replace wcet_bench's `socket` with the shim."""
    shim = types.ModuleType("socket_slcan_shim")
    shim.__dict__.update({k: getattr(_socket, k) for k in dir(_socket) if not k.startswith("__")})
    shim.AF_CAN = getattr(_socket, "AF_CAN", 29)
    shim.SOCK_DGRAM = _socket.SOCK_DGRAM
    shim.CAN_ISOTP = getattr(_socket, "CAN_ISOTP", 6)
    shim.socket = IsotpSlcan
    wb.socket = shim


def main(argv):
    global _SERIAL
    if len(argv) < 2 or argv[1] != "can":
        sys.exit("usage: wcet_slcan.py CANABLE_SERIAL can --config ... --console ... [...]")
    _SERIAL = argv[0]
    install()
    try:
        return wb.main(argv[1:])
    finally:
        if _BUS is not None:
            _BUS.shutdown()


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
