# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#828] uds_settings.roe: SID 0x86 ResponseOnEvent from the YAML.

- the block (empty or not) turns 0x86 on: codegen prints CONFIG_EDS_ROE=y and
  a CONFIG_ line for each setting that is not the default;
- clients is a list of request sources, each below EDS_ROE_MAX_CLIENTS (2):
  core keeps one logic per source, so another one is refused;
- each setting keeps the range of its Kconfig option (Kconfig is the build's
  check, codegen the YAML's: they must agree);
- the uds_init.c context carries the macros the generated #error checks use;
- config_parser.py applies the same rules (codegen.roe_errors()).

Runs without the commercial templates: validation happens before rendering.
"""

import os
import re
import subprocess
import sys
import textwrap
from pathlib import Path

import pytest

_REPO_ROOT = Path(__file__).resolve().parent.parent
_CODEGEN = _REPO_ROOT / "tools" / "codegen.py"
sys.path.insert(0, str(_REPO_ROOT / "tools"))
import codegen  # noqa: E402
import config_parser  # noqa: E402

_HEAD = textwrap.dedent(
    """\
    schema_version: 1
    metadata:
      ecu_name: "RoeEcu"
      version: "1.0.0"
    timing:
      p2_server_max_ms: 25
      p2_star_server_max_ms: 5000
      s3_server_timeout_ms: 5000
    can:
      interface: vcan0
      rx_can_id: "0x7E0"
      tx_can_id: "0x7E8"
    dids:
      - id: "0x0100"
        name: "Voltage"
        access: ["read"]
        min_session: default
        read_security_level: 0
        write_security_level: 0
        data_length: 2
    dtcs:
      - code: "0xC00100"
        description: "a"
    """
)


def _run(tmp_path: Path, text: str) -> subprocess.CompletedProcess:
    cfg = tmp_path / "diagnostics_config.yaml"
    cfg.write_text(text, encoding="utf-8")
    env = dict(os.environ, XALOQI_LICENSE_SKIP="1")
    return subprocess.run(
        [sys.executable, str(_CODEGEN), "--config", str(cfg),
         "--out", str(tmp_path / "out"), "--dry-run", "--no-manifest"],
        capture_output=True, text=True, cwd=str(_REPO_ROOT), timeout=120, env=env,
    )


def _refused(tmp_path: Path, text: str, *needles: str) -> None:
    r = _run(tmp_path, text)
    out = r.stdout + r.stderr
    assert r.returncode == 1, out
    for n in needles:
        assert n in out, f"{n!r} not in: {out}"


def _cfg(text: str, tmp_path: Path) -> dict:
    path = tmp_path / "diagnostics_config.yaml"
    path.write_text(text, encoding="utf-8")
    cfg = codegen.load_config(path)
    codegen.validate_config(cfg)
    return cfg


def _macros(ctx: dict) -> dict:
    return {m["name"]: m["value"] for m in ctx["macros"]}


# ── accepted ────────────────────────────────────────────────────────────────

@pytest.mark.parametrize("block", ["uds_settings:\n  roe: {}\n", "uds_settings:\n  roe:\n"])
def test_empty_block_turns_0x86_on_with_the_defaults(tmp_path, block):
    r = _run(tmp_path, _HEAD + block)
    assert r.returncode == 0, r.stdout + r.stderr
    assert "ResponseOnEvent (SID 0x86): on. The build needs CONFIG_EDS_ROE=y" in r.stdout
    assert "CONFIG_EDS_ROE_" not in r.stdout and "CONFIG_EDS_EXEC_EVENT_TTL_MS" not in r.stdout
    ctx = codegen._roe(_cfg(_HEAD + block, tmp_path))
    assert _macros(ctx) == {"EDS_ROE_CLIENT_MASK": 0xFF, "EDS_ROE_SCHEDULER_RATE_MS": 10,
                            "EDS_ROE_MAX_STRT_RESPONSE": 7, "EDS_ROE_FIFO_DEPTH": 8,
                            "EDS_EXEC_EVENT_TTL_MS": 50}
    assert ctx["max_client"] == 1


def test_no_block_means_no_0x86(tmp_path):
    r = _run(tmp_path, _HEAD)
    assert r.returncode == 0, r.stdout + r.stderr
    assert "CONFIG_EDS_ROE" not in r.stdout
    assert codegen._roe(_cfg(_HEAD, tmp_path)) is None


def test_settings_that_are_not_the_default_print_their_kconfig(tmp_path):
    text = _HEAD + textwrap.dedent("""\
        uds_settings:
          roe:
            clients: [0]
            scheduler_rate_ms: 20
            max_strt_response: 7
            fifo_depth: 4
            event_ttl_ms: 100
        """)
    r = _run(tmp_path, text)
    assert r.returncode == 0, r.stdout + r.stderr
    for line in ("CONFIG_EDS_ROE=y", "CONFIG_EDS_ROE_CLIENT_MASK=0x01",
                 "CONFIG_EDS_ROE_SCHEDULER_RATE_MS=20", "CONFIG_EDS_ROE_FIFO_DEPTH=4",
                 "CONFIG_EDS_EXEC_EVENT_TTL_MS=100"):
        assert line in r.stdout, r.stdout
    assert "CONFIG_EDS_ROE_MAX_STRT_RESPONSE" not in r.stdout   # the default
    ctx = codegen._roe(_cfg(text, tmp_path))
    assert _macros(ctx)["EDS_ROE_CLIENT_MASK"] == 0x01 and ctx["max_client"] == 0


def test_client_one_alone_is_mask_two(tmp_path):
    text = _HEAD + "uds_settings:\n  roe:\n    clients: [1]\n"
    ctx = codegen._roe(_cfg(text, tmp_path))
    assert _macros(ctx)["EDS_ROE_CLIENT_MASK"] == 0x02 and ctx["max_client"] == 1


# ── refused ─────────────────────────────────────────────────────────────────

def test_client_at_or_above_max_clients_is_refused(tmp_path):
    _refused(tmp_path, _HEAD + "uds_settings:\n  roe:\n    clients: [0, 2]\n",
             "source(s) [2] not below EDS_ROE_MAX_CLIENTS (2)")


@pytest.mark.parametrize("clients", ["[]", "[0, 0]", "[true]", "'0'", "[-1]"])
def test_bad_clients_are_refused(tmp_path, clients):
    _refused(tmp_path, _HEAD + f"uds_settings:\n  roe:\n    clients: {clients}\n",
             "uds_settings.roe.clients")


@pytest.mark.parametrize("key,value", [
    ("scheduler_rate_ms", 0), ("scheduler_rate_ms", 65536),
    ("max_strt_response", 2), ("max_strt_response", 17),
    ("fifo_depth", 0), ("fifo_depth", 256),
    ("event_ttl_ms", 0), ("event_ttl_ms", "50"),
])
def test_out_of_range_setting_is_refused(tmp_path, key, value):
    _refused(tmp_path, _HEAD + f"uds_settings:\n  roe:\n    {key}: {value!r}\n",
             f"uds_settings.roe.{key} must be an integer")


def test_unknown_keys_are_refused(tmp_path):
    _refused(tmp_path, _HEAD + "uds_settings:\n  roe:\n    store_event: true\n",
             "uds_settings.roe: unknown key(s) ['store_event']")
    _refused(tmp_path, _HEAD + "uds_settings:\n  rdbpi: {}\n",
             "uds_settings: unknown key(s) ['rdbpi']")
    _refused(tmp_path, _HEAD + "uds_settings:\n  roe: 3\n", "uds_settings.roe must be a mapping")


# ── Kconfig and codegen agree ───────────────────────────────────────────────

def _kconfig_ranges() -> dict:
    text = (_REPO_ROOT / "Kconfig").read_text(encoding="utf-8")
    out = {}
    for m in re.finditer(r"^config (\w+)\n((?:[ \t].*\n|\n)*?)(?=^\S)", text, re.M):
        body = m.group(2)
        default = re.search(r"^\s+default (\S+)", body, re.M)
        rng = re.search(r"^\s+range (\S+) (\S+)", body, re.M)
        if default and rng:
            out["CONFIG_" + m.group(1)] = tuple(int(v, 0) for v in
                                                (default.group(1), *rng.groups()))
    return out


def test_every_setting_has_the_kconfig_default_and_range():
    ranges = _kconfig_ranges()
    for _key, macro, default, lo, hi in codegen.ROE_SETTINGS:
        assert ranges["CONFIG_" + macro] == (default, lo, hi), macro
    assert ranges["CONFIG_EDS_ROE_CLIENT_MASK"][0] == codegen.ROE_CLIENT_MASK_DEFAULT


def test_max_clients_matches_core():
    header = (_REPO_ROOT / "core" / "uds_roe.h").read_text(encoding="utf-8")
    m = re.search(r"#define EDS_ROE_MAX_CLIENTS\s+\((\d+)U\)", header)
    assert m and int(m.group(1)) == codegen.ROE_MAX_CLIENTS


# ── description and config_parser ───────────────────────────────────────────

def test_config_parser_refuses_what_codegen_refuses():
    import yaml
    good = yaml.safe_load(_HEAD + "uds_settings:\n  roe:\n    clients: [0, 1]\n")
    assert config_parser.validate_config(good) == []
    bad = yaml.safe_load(_HEAD + "uds_settings:\n  roe:\n    clients: [3]\n")
    assert any("EDS_ROE_MAX_CLIENTS" in e for e in config_parser.validate_config(bad))
    assert "roe" in config_parser.CONFIG_SCHEMA["properties"]["uds_settings"]["properties"]


@pytest.mark.parametrize("name", ["robot_joint_controller_ecu", "dual_transport_ecu"])
def test_examples_that_use_roe_validate_and_list_0x86(name):
    import yaml
    path = _REPO_ROOT / "examples" / name / "diagnostics_config.yaml"
    cfg = yaml.safe_load(path.read_text(encoding="utf-8"))
    assert config_parser.validate_config(cfg) == []
    assert codegen._roe(cfg) is not None
    sids = {s["sid"] for s in codegen.build_description(cfg)["services"]}
    assert "0x86" in sids
