"""`authentication:` in diagnostics_config.yaml: validation and template context
(EDS#52 A4).

codegen reads the root PEM itself (relative to the YAML) and hands uds_init.c.j2
the root key, the root subject (certificate PEM only), the role OID as DER
content bytes and the role -> 0x27 level map. No block, or `enabled: false`,
gives None: the generated code is then what it was before.
"""
from __future__ import annotations

import sys
from pathlib import Path

import pytest

_REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(_REPO_ROOT / "tools"))
sys.path.insert(0, str(_REPO_ROOT / "scripts"))

import codegen  # noqa: E402
import gen_auth_root_key  # noqa: E402

_ROOT_CERT = _REPO_ROOT / "examples" / "common" / "auth" / "test_root_cert.pem"
_ROOT_PUB = _REPO_ROOT / "tests" / "auth_cert" / "pki" / "root_pub.pem"
_OID = "2.25.312377264427627816602938339680700398068"
_FIXTURES = _REPO_ROOT / "tests" / "auth_cert" / "test_cert_fixtures.h"


def _cfg(block, config_dir=_REPO_ROOT):
    cfg = {"_config_dir": str(config_dir)}
    if block is not None:
        cfg["authentication"] = block
    return cfg


def _ok_block(**kw):
    b = {"enabled": True, "root_pem": str(_ROOT_CERT), "role_oid": _OID,
         "roles": {"calibration": 1, "viewer": 3}}
    b.update(kw)
    return b


def test_absent_or_disabled_is_none():
    assert codegen._authentication(_cfg(None)) is None
    assert codegen._authentication(_cfg(_ok_block(enabled=False))) is None


def test_context_from_a_certificate_pem():
    ctx = codegen._authentication(_cfg(_ok_block()))
    point, subject = gen_auth_root_key.root_from_pem(_ROOT_CERT.read_text())
    assert bytes(ctx["root_pubkey"]) == point and len(point) == 65
    assert bytes(ctx["root_subject"]) == subject                # 0x52 check needs it
    assert ctx["roles"] == [{"name": "calibration", "level": 1}, {"name": "viewer", "level": 3}]
    assert ctx["role_oid"] == _OID


def test_public_key_pem_has_no_subject_and_matches_a2():
    ctx = codegen._authentication(_cfg(_ok_block(root_pem=str(_ROOT_PUB))))
    assert ctx["root_subject"] is None
    point, subject = gen_auth_root_key.root_from_pem(_ROOT_PUB.read_text())
    assert bytes(ctx["root_pubkey"]) == point and subject is None


def test_oid_bytes_match_the_a2_fixture():
    """The OID encoder gives the bytes A2's parser tests use."""
    text = _FIXTURES.read_text()
    body = text[text.index("k_test_role_oid"):].split("{", 1)[1].split("}", 1)[0]
    want = bytes(int(x, 16) for x in body.replace("U", "").replace(",", " ").split())
    assert codegen._oid_content(_OID) == want
    assert codegen._oid_content("1.2.840.10045.2.1") == bytes.fromhex("2a8648ce3d0201")


def test_root_pem_is_relative_to_the_yaml(tmp_path):
    (tmp_path / "keys").mkdir()
    (tmp_path / "keys" / "root.pem").write_text(_ROOT_CERT.read_text())
    ctx = codegen._authentication(_cfg(_ok_block(root_pem="keys/root.pem"), config_dir=tmp_path))
    assert len(ctx["root_pubkey"]) == 65


@pytest.mark.parametrize("block,needle", [
    ("calibration", "must be a mapping"),
    (_ok_block(colour="red"), "unknown 'authentication.colour'"),
    (_ok_block(enabled="yes"), "'authentication.enabled' must be true or false"),
    (_ok_block(root_pem=None), "'authentication.root_pem' is required"),
    (_ok_block(root_pem="nope.pem"), "'authentication.root_pem' nope.pem"),
    (_ok_block(root_pem=str(_REPO_ROOT / "tests" / "auth_cert" / "pki" / "p384_key.pem")),
     "'authentication.root_pem'"),
    (_ok_block(role_oid="calibration"), "'authentication.role_oid'"),
    (_ok_block(role_oid="3.1"), "'authentication.role_oid'"),
    (_ok_block(role_oid=1.2), "'authentication.role_oid' must be a dotted OID"),
    (_ok_block(roles={}), "'authentication.roles' must map"),
    (_ok_block(roles={"calibration": 2}), "must be an odd 0x27 level"),
    (_ok_block(roles={"calibration": 0}), "must be an odd 0x27 level"),
    (_ok_block(roles={"calibration": True}), "must be an odd 0x27 level"),
    (_ok_block(roles={"x" * 33: 1}), "1..32 printable"),
    (_ok_block(roles={'a"b': 1}), "without quotes"),
])
def test_validation_refusals(block, needle, capsys):
    with pytest.raises(SystemExit) as exc:
        codegen._authentication(_cfg(block))
    assert exc.value.code == 1
    assert needle in capsys.readouterr().err


def test_examples_that_use_it(tmp_path):
    """Exactly the two examples built with auth.conf carry the block, and both
    give the root of examples/common/auth/."""
    users = []
    for y in sorted((_REPO_ROOT / "examples").glob("*/diagnostics_config.yaml")):
        cfg = codegen.load_config(y)
        if codegen._authentication(cfg) is not None:
            users.append(y.parent.name)
            assert (y.parent / "auth.conf").is_file()
    assert users == ["basic_ecu_doip", "dual_transport_ecu"]


def test_generated_init_carries_the_yaml_roles():
    """The committed generated/uds_init.c of each user matches its YAML (the
    full comparison is EDS-toolchain's freshness test, which has the templates)."""
    for ex in ("basic_ecu_doip", "dual_transport_ecu"):
        text = (_REPO_ROOT / "examples" / ex / "generated" / "uds_init.c").read_text()
        assert "#if EDS_AUTH_ENABLED" in text
        assert "status = eds_auth_configure(&k_gen_auth_cfg);" in text
        assert '{ "calibration", (uint8_t)0x01U }' in text
        assert '{ "viewer", (uint8_t)0x03U }' in text
    sensor = (_REPO_ROOT / "examples" / "sensor_ecu" / "generated" / "uds_init.c").read_text()
    assert "eds_auth" not in sensor                       # untouched without the block

