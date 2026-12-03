"""EDS#52 A2: scripts/gen_auth_root_key.py turns the 0x29 root PEM into the
65-byte key the image carries. Checked against the test PKI's root: the
PUBLIC KEY and a CERTIFICATE of it give the same bytes as the fixture header
(which tests/auth_cert/gen_cert_fixtures.py took from openssl), and a P-384 key
is refused.
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
GEN = ROOT / "scripts" / "gen_auth_root_key.py"
PKI = ROOT / "tests" / "auth_cert" / "pki"
FIXTURES = ROOT / "tests" / "auth_cert" / "test_cert_fixtures.h"


def _array(text, name):
    body = re.search(name + r"\[\d+\] = \{(.*?)\};", text, re.S).group(1)
    return bytes(int(x, 16) for x in re.findall(r"0x([0-9A-F]{2})U", body))


def _gen(pem, tmp_path):
    out = tmp_path / "eds_auth_root_key.h"
    r = subprocess.run([sys.executable, str(GEN), "--pem", str(pem), "--out", str(out)],
                       capture_output=True, text=True)
    return r, out


def test_public_key_pem_gives_fixture_root(tmp_path):
    r, out = _gen(PKI / "root_pub.pem", tmp_path)
    assert r.returncode == 0, r.stderr
    want = _array(FIXTURES.read_text(), "k_test_root_pub")
    assert len(want) == 65
    assert _array(out.read_text(), "k_eds_auth_root_pubkey") == want


def test_certificate_pem_gives_same_key(tmp_path):
    pem = tmp_path / "root_cert.pem"
    subprocess.run(["openssl", "req", "-new", "-x509", "-key", str(PKI / "root_key.pem"),
                    "-subj", "/CN=EDS test root (TEST ONLY)", "-days", "1", "-out", str(pem)],
                   check=True, capture_output=True)
    r, out = _gen(pem, tmp_path)
    assert r.returncode == 0, r.stderr
    assert _array(out.read_text(), "k_eds_auth_root_pubkey") == \
        _array(FIXTURES.read_text(), "k_test_root_pub")


def test_p384_key_refused(tmp_path):
    pem = tmp_path / "p384_pub.pem"
    subprocess.run(["openssl", "pkey", "-in", str(PKI / "p384_key.pem"), "-pubout",
                    "-out", str(pem)], check=True, capture_output=True)
    r, out = _gen(pem, tmp_path)
    assert r.returncode == 1
    assert "P-256" in r.stderr
    assert not out.exists()


def test_certificate_gives_subject_public_key_does_not(tmp_path):
    """[EDS#52 A3] A CERTIFICATE PEM also gives the root's subject Name, which
    0x29 compares with a tester certificate's issuer (NRC 0x52); a bare
    PUBLIC KEY has none."""
    pem = tmp_path / "root_cert.pem"
    subprocess.run(["openssl", "req", "-new", "-x509", "-key", str(PKI / "root_key.pem"),
                    "-subj", "/CN=EDS test root (TEST ONLY)", "-days", "1", "-out", str(pem)],
                   check=True, capture_output=True)
    der = subprocess.run(["openssl", "x509", "-in", str(pem), "-outform", "DER"],
                         check=True, capture_output=True).stdout
    r, out = _gen(pem, tmp_path)
    assert r.returncode == 0, r.stderr
    text = out.read_text()
    assert "#define EDS_AUTH_ROOT_HAS_SUBJECT (1)" in text
    subject = _array(text, "k_eds_auth_root_subject")
    assert subject[0] == 0x30 and subject in der      # the Name TLV, byte for byte
    assert b"EDS test root (TEST ONLY)" in subject

    r, out = _gen(PKI / "root_pub.pem", tmp_path)
    assert r.returncode == 0, r.stderr
    assert "#define EDS_AUTH_ROOT_HAS_SUBJECT (0)" in out.read_text()
    assert "k_eds_auth_root_subject" not in out.read_text()
