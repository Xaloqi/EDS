#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""Generate the SID 0x29 certificate test fixtures (EDS#52 A2).

TEST-ONLY KEYS. Every private key written here is published in this repository
and must never be trusted by a real ECU.

Writes into tests/auth_cert/:
  pki/root_key.pem, pki/root_pub.pem, pki/other_root_key.pem,
  pki/tester_key.pem                    test-only keys (openssl, P-256)
  valid/*.der                           certificates the parser must accept
  malformed/*.der + malformed/EXPECTED  certificates it must reject, and why
  test_cert_fixtures.h                  the same bytes as C arrays

The certificates are built here with a small DER encoder (so each malformed
one differs from a valid one in exactly the way its name says) and signed
with `openssl dgst -sha256 -sign`. Needs only python3 and openssl.

    python3 tests/auth_cert/gen_cert_fixtures.py
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent

# Example role OID: a UUID OID (ITU-T X.667, arc 2.25), no registration needed.
# An integrator sets their own (A4: diagnostics_config.yaml).
ROLE_OID = "2.25.312377264427627816602938339680700398068"


# ---------------------------------------------------------------- DER encoder
def length(n):
    if n < 0x80:
        return bytes([n])
    if n < 0x100:
        return bytes([0x81, n])
    return bytes([0x82, n >> 8, n & 0xFF])


def tlv(tag, content):
    return bytes([tag]) + length(len(content)) + content


def seq(*items):
    return tlv(0x30, b"".join(items))


def oid(dotted):
    parts = [int(x) for x in dotted.split(".")]
    first = parts[0] * 40 + parts[1]
    body = b""
    for v in [first] + parts[2:]:
        chunk = [v & 0x7F]
        v >>= 7
        while v:
            chunk.append(0x80 | (v & 0x7F))
            v >>= 7
        body += bytes(reversed(chunk))
    return tlv(0x06, body)


def integer(value_bytes):
    if value_bytes[0] & 0x80:
        value_bytes = b"\x00" + value_bytes
    return tlv(0x02, value_bytes)


def utf8(s):
    return tlv(0x0C, s.encode())


def printable(s):
    return tlv(0x13, s.encode())


def name(cn):
    return seq(tlv(0x31, seq(oid("2.5.4.3"), utf8(cn))))


def utctime(s):
    return tlv(0x17, s.encode())


def gentime(s):
    return tlv(0x18, s.encode())


ECDSA_SHA256 = seq(oid("1.2.840.10045.4.3.2"))
ECDSA_SHA384 = seq(oid("1.2.840.10045.4.3.3"))


def ext(oid_dotted, value, critical=False, crit_raw=None):
    items = [oid(oid_dotted)]
    if crit_raw is not None:
        items.append(crit_raw)
    elif critical:
        items.append(tlv(0x01, b"\xff"))
    items.append(tlv(0x04, value))
    return seq(*items)


def role_ext(role="calibration", **kw):
    return ext(ROLE_OID, utf8(role), **kw)


KU_DIGSIG = ext("2.5.29.15", tlv(0x03, b"\x07\x80"), critical=True)
BC_NOT_CA = ext("2.5.29.19", seq(), critical=True)


# ---------------------------------------------------------------- openssl
def run(*args, inp=None):
    return subprocess.run(args, input=inp, check=True, capture_output=True).stdout


def genkey(path, curve="prime256v1"):
    if not path.exists():
        run("openssl", "genpkey", "-algorithm", "EC", "-pkeyopt", f"ec_paramgen_curve:{curve}",
            "-out", str(path))


def spki_der(keypath):
    return run("openssl", "pkey", "-in", str(keypath), "-pubout", "-outform", "DER")


def sign(keypath, data):
    with tempfile.NamedTemporaryFile(delete=False) as f:
        f.write(data)
    try:
        return run("openssl", "dgst", "-sha256", "-sign", str(keypath), f.name)
    finally:
        os.unlink(f.name)


# ---------------------------------------------------------------- certificates
def tbs(spki, *, version=b"\xa0\x03\x02\x01\x02", serial=integer(b"\x10\x20\x30\x40"),
        alg=ECDSA_SHA256, issuer=name("EDS test root (TEST ONLY)"),
        validity=None, subject=name("EDS test tester (TEST ONLY)"), extra=b"",
        extensions=None):
    if validity is None:
        validity = seq(utctime("261201000000Z"), utctime("361201000000Z"))
    if extensions is None:
        extensions = [role_ext(), KU_DIGSIG, BC_NOT_CA]
    body = version + serial + alg + issuer + validity + subject + spki + extra
    if extensions:
        body += tlv(0xA3, seq(*extensions))
    return seq(body)


def cert(tbs_der, key, alg=ECDSA_SHA256, sig=None):
    if sig is None:
        sig = sign(key, tbs_der)
    return seq(tbs_der, alg, tlv(0x03, b"\x00" + sig))


def main():
    pki = HERE / "pki"
    pki.mkdir(exist_ok=True)
    root = pki / "root_key.pem"
    other = pki / "other_root_key.pem"
    tester = pki / "tester_key.pem"
    p384 = pki / "p384_key.pem"
    for k in (root, other, tester):
        genkey(k)
    genkey(p384, "secp384r1")
    (pki / "root_pub.pem").write_bytes(run("openssl", "pkey", "-in", str(root), "-pubout"))
    spki = spki_der(tester)

    valid = {
        "tester_ok": cert(tbs(spki), root),
        "tester_no_role": cert(tbs(spki, extensions=[KU_DIGSIG]), root),
        "tester_no_extensions": cert(tbs(spki, extensions=[]), root),
        "tester_gentime": cert(tbs(spki, validity=seq(utctime("261201000000Z"),
                                                      gentime("20601201000000Z"))), root),
        "tester_noncritical_other_ext": cert(tbs(spki, extensions=[
            role_ext(), ext("2.5.29.14", tlv(0x04, b"\x01\x02\x03\x04"))]), root),
        "tester_role_max_len": cert(tbs(spki, extensions=[role_ext("r" * 32)]), root),
        "tester_expired": cert(tbs(spki, validity=seq(utctime("000101000000Z"),
                                                      utctime("010101000000Z"))), root),
        # Parses; must FAIL the chain check (signed by another root).
        "tester_other_root": cert(tbs(spki), other),
    }

    ok_tbs = tbs(spki)
    good = valid["tester_ok"]

    def resign(t):
        return cert(t, root)

    def raw_sig_der(r, s):
        return seq(tlv(0x02, r), tlv(0x02, s))

    m = {}
    # --- encoding
    m["truncated_by_1"] = (good[:-1], "DER")
    m["truncated_half"] = (good[: len(good) // 2], "DER")
    m["empty"] = (b"", "DER")
    m["trailing_byte"] = (good + b"\x00", "TRAILING")
    m["outer_tag_set"] = (b"\x31" + good[1:], "DER")
    m["indefinite_length"] = (b"\x30\x80" + good[4:] + b"\x00\x00", "DER")
    inner = good[4:] if good[1] == 0x82 else good[3:]
    m["nonminimal_length"] = (b"\x30\x82\x00" + bytes([len(inner)]) + inner if len(inner) < 0x100
                              else b"\x30\x83\x00" + good[2:4] + inner, "DER")
    m["length_overflow"] = (good[:2] + bytes([good[2], (good[3] + 1) & 0xFF]) + good[4:], "DER")
    m["high_tag_number"] = (b"\x3f\x10" + good[1:], "DER")
    m["too_large"] = (seq(tlv(0x04, b"\x00" * 1100)), "TOO_LARGE")
    # --- TBS fields
    m["version_v1"] = (resign(tbs(spki, version=b"\xa0\x03\x02\x01\x00")), "VERSION")
    m["version_absent"] = (resign(tbs(spki, version=b"")), "VERSION")
    m["serial_negative"] = (resign(tbs(spki, serial=tlv(0x02, b"\x80\x01"))), "SERIAL")
    m["serial_nonminimal"] = (resign(tbs(spki, serial=tlv(0x02, b"\x00\x01"))), "SERIAL")
    m["serial_zero"] = (resign(tbs(spki, serial=tlv(0x02, b"\x00"))), "SERIAL")
    m["serial_21_bytes"] = (resign(tbs(spki, serial=tlv(0x02, b"\x01" * 21))), "SERIAL")
    m["sig_alg_sha384"] = (cert(tbs(spki, alg=ECDSA_SHA384), root, alg=ECDSA_SHA384), "SIG_ALG")
    m["sig_alg_with_null_params"] = (resign(tbs(spki, alg=seq(oid("1.2.840.10045.4.3.2"),
                                                               b"\x05\x00"))), "SIG_ALG")
    # Outer algorithm differs from the TBS one: refused as SIG_ALG, because
    # each must already be exactly ecdsa-with-SHA256.
    m["alg_mismatch"] = (seq(ok_tbs, ECDSA_SHA384, tlv(0x03, b"\x00" + sign(root, ok_tbs))),
                         "SIG_ALG")
    m["issuer_not_sequence"] = (resign(tbs(spki, issuer=tlv(0x31, b""))), "NAME")
    m["time_no_z"] = (resign(tbs(spki, validity=seq(tlv(0x17, b"261201000000+"),
                                                    utctime("361201000000Z")))), "TIME")
    m["time_month_13"] = (resign(tbs(spki, validity=seq(utctime("261301000000Z"),
                                                        utctime("361201000000Z")))), "TIME")
    m["time_letter"] = (resign(tbs(spki, validity=seq(utctime("2612O1000000Z"),
                                                      utctime("361201000000Z")))), "TIME")
    m["time_short"] = (resign(tbs(spki, validity=seq(tlv(0x17, b"2612010000Z"),
                                                     utctime("361201000000Z")))), "TIME")
    m["time_one_date"] = (resign(tbs(spki, validity=seq(utctime("261201000000Z")))), "TIME")
    m["key_p384"] = (resign(tbs(spki_der(p384))), "CURVE")
    m["key_rsa_oid"] = (resign(tbs(spki.replace(bytes.fromhex("2a8648ce3d0201"),
                                                bytes.fromhex("2a864886f70d01")))), "KEY_ALG")
    compressed = spki[:-65] + b"\x02" + spki[-64:]
    m["key_compressed_prefix"] = (resign(tbs(compressed)), "KEY_FORMAT")
    m["key_bitstring_unused_bits"] = (resign(tbs(spki[:-66] + b"\x01" + spki[-65:])), "KEY_FORMAT")
    m["unique_id_present"] = (resign(tbs(spki, extra=tlv(0x81, b"\x00\x01"))), "UNIQUE_ID")
    # --- extensions
    m["ext_unknown_critical"] = (resign(tbs(spki, extensions=[
        role_ext(), ext("1.2.3.4.5", b"\x05\x00", critical=True)])), "EXT_CRITICAL")
    m["ext_duplicate_role"] = (resign(tbs(spki, extensions=[role_ext(), role_ext("other")])),
                               "EXT_DUPLICATE")
    m["ext_critical_false_explicit"] = (resign(tbs(spki, extensions=[
        role_ext(crit_raw=tlv(0x01, b"\x00"))])), "EXTENSION")
    m["ext_empty_list"] = (resign(tbs(spki, extensions=[], extra=tlv(0xA3, seq()))), "EXTENSION")
    m["ext_too_many"] = (resign(tbs(spki, extensions=[
        ext(f"1.2.3.{i}", b"\x05\x00") for i in range(17)])), "EXTENSION")
    m["role_too_long"] = (resign(tbs(spki, extensions=[role_ext("r" * 33)])), "ROLE")
    m["role_empty"] = (resign(tbs(spki, extensions=[role_ext("")])), "ROLE")
    m["role_not_utf8"] = (resign(tbs(spki, extensions=[ext(ROLE_OID, printable("calibration"))])),
                          "ROLE")
    m["key_usage_no_digsig"] = (resign(tbs(spki, extensions=[
        role_ext(), ext("2.5.29.15", tlv(0x03, b"\x05\x20"), critical=True)])), "KEY_USAGE")
    m["basic_constraints_ca"] = (resign(tbs(spki, extensions=[
        role_ext(), ext("2.5.29.19", seq(tlv(0x01, b"\xff")), critical=True)])), "CA")
    # --- signature value
    sig = sign(root, ok_tbs)
    m["sig_bitstring_unused_bits"] = (seq(ok_tbs, ECDSA_SHA256, tlv(0x03, b"\x01" + sig)),
                                      "SIG_FORMAT")
    m["sig_r_zero"] = (seq(ok_tbs, ECDSA_SHA256, tlv(0x03, b"\x00" + raw_sig_der(
        b"\x00", b"\x01" * 32))), "SIG_FORMAT")
    m["sig_r_33_bytes"] = (seq(ok_tbs, ECDSA_SHA256, tlv(0x03, b"\x00" + raw_sig_der(
        b"\x01" * 33, b"\x01" * 32))), "SIG_FORMAT")
    m["sig_r_nonminimal"] = (seq(ok_tbs, ECDSA_SHA256, tlv(0x03, b"\x00" + raw_sig_der(
        b"\x00\x01" + b"\x01" * 30, b"\x01" * 32))), "SIG_FORMAT")
    m["sig_trailing_in_seq"] = (seq(ok_tbs, ECDSA_SHA256, tlv(0x03, b"\x00" + seq(
        tlv(0x02, b"\x01" * 32), tlv(0x02, b"\x01" * 32), tlv(0x02, b"\x01")))), "SIG_FORMAT")
    m["sig_missing"] = (seq(ok_tbs, ECDSA_SHA256), "DER")

    for d in ("valid", "malformed"):
        (HERE / d).mkdir(exist_ok=True)
        for f in (HERE / d).glob("*.der"):
            f.unlink()
    for k, v in valid.items():
        (HERE / "valid" / f"{k}.der").write_bytes(v)
    lines = []
    for k, (v, why) in sorted(m.items()):
        (HERE / "malformed" / f"{k}.der").write_bytes(v)
        lines.append(f"{k} {why}")
    (HERE / "malformed" / "EXPECTED").write_text("\n".join(lines) + "\n")

    root_point = spki_der(root)[-65:]
    role_oid = oid(ROLE_OID)[2:]

    def carr(name_, b):
        rows = [", ".join(f"0x{x:02X}U" for x in b[i:i + 12]) for i in range(0, len(b), 12)]
        return (f"static const uint8_t {name_}[{len(b)}] = {{\n    " + ",\n    ".join(rows)
                + "\n};\n")

    out = ["// SPDX-License-Identifier: GPL-2.0-only", "// Copyright (c) 2026 Xaloqi",
           "/* GENERATED by tests/auth_cert/gen_cert_fixtures.py — do not edit.",
           " * TEST-ONLY PKI: the private keys are in tests/auth_cert/pki/. */",
           "#ifndef TEST_CERT_FIXTURES_H", "#define TEST_CERT_FIXTURES_H",
           "#include <stdint.h>", "#include <stddef.h>",
           f"/* role OID {ROLE_OID} */", carr("k_test_role_oid", role_oid),
           carr("k_test_root_pub", root_point)]
    for k, v in valid.items():
        out.append(carr(f"k_valid_{k}", v))
    out.append("typedef struct { const char *name; const uint8_t *der; size_t len; "
               "const char *expect; } test_cert_case_t;")
    for k, (v, _) in sorted(m.items()):
        out.append(carr(f"k_bad_{k}", v) if v else f"static const uint8_t k_bad_{k}[1] = {{0}};\n")
    out.append("static const test_cert_case_t k_malformed[] = {")
    for k, (v, why) in sorted(m.items()):
        out.append(f'    {{ "{k}", k_bad_{k}, {len(v)}U, "{why}" }},')
    out.append("};")
    out.append("#define TEST_MALFORMED_COUNT (sizeof(k_malformed) / sizeof(k_malformed[0]))")
    out.append("#endif")
    (HERE / "test_cert_fixtures.h").write_text("\n".join(out) + "\n")
    print(f"{len(valid)} valid, {len(m)} malformed")


if __name__ == "__main__":
    sys.exit(main())
