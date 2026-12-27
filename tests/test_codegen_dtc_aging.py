# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#827] dtc_settings (operation cycles) and per-DTC aging_threshold in YAML.

Part 1 of EDS#827 adds operation cycles and aging to core behind
CONFIG_EDS_DTC_OPERATION_CYCLE. This is the YAML side:

- dtc_settings.operation_cycle switches it on (codegen prints the Kconfig the
  build needs, as for the #388 pools);
- dtc_settings.aging_threshold is the default for every DTC, a DTC's own
  aging_threshold overrides it, 0 means never;
- an aging_threshold without operation_cycle: true is refused (nothing would
  count the cycles), and so are more than 125 DTCs that age (one NVM record);
- dtc_extended_data content aging_counter (part 2) is a 1-byte record read
  live from the counter: no pool bytes, refused without operation_cycle: true
  or with another length, and named in the --description JSON;
- uds_init.c must call dtc_database_set_aging_threshold(): a template that
  does not is refused instead of building an ECU that never ages;
- config_parser.py applies the same rules (codegen.dtc_aging_errors()).

Runs without the commercial templates: validation happens before rendering.
"""

import os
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
      ecu_name: "AgingEcu"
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
    """
)

_DTCS = textwrap.dedent(
    """\
    dtcs:
      - code: "0xC00100"
        description: "a"
        aging_threshold: 3
      - code: "0xC00200"
        description: "b"
      - code: "0xC00300"
        description: "c"
        aging_threshold: 0
    """
)

_ON = "dtc_settings:\n  operation_cycle: true\n"


def _yaml(settings: str = _ON, dtcs: str = _DTCS, extra: str = "") -> str:
    return _HEAD + settings + dtcs + extra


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


def _many(n: int, threshold: int) -> str:
    return "dtcs:\n" + "".join(
        f'  - code: "0xC0{i:04X}"\n    description: "d"\n    aging_threshold: {threshold}\n'
        for i in range(1, n + 1))


# ── accepted, and what codegen computes ──────────────────────────────────────

def test_switch_on_prints_the_kconfig_the_build_needs(tmp_path):
    r = _run(tmp_path, _yaml())
    assert r.returncode == 0, r.stdout + r.stderr
    assert "CONFIG_EDS_DTC_OPERATION_CYCLE=y" in r.stdout
    assert "1 DTC(s) with an aging threshold" in r.stdout


def test_switch_off_prints_nothing_and_has_no_context(tmp_path):
    for settings in ("", "dtc_settings:\n  operation_cycle: false\n"):
        text = _yaml(settings=settings, dtcs='dtcs:\n  - code: "0xC00100"\n    description: "a"\n')
        r = _run(tmp_path, text)
        assert r.returncode == 0, r.stdout + r.stderr
        assert "CONFIG_EDS_DTC_OPERATION_CYCLE" not in r.stdout
        assert codegen._dtc_aging(_cfg(text, tmp_path)) is None


def test_per_dtc_threshold_and_zero_means_never(tmp_path):
    ctx = codegen._dtc_aging(_cfg(_yaml(), tmp_path))
    assert ctx == {"thresholds": [{"code": "0xC00100", "threshold": 3}]}


def test_default_threshold_applies_to_every_dtc_and_is_overridden(tmp_path):
    settings = "dtc_settings:\n  operation_cycle: true\n  aging_threshold: 40\n"
    ctx = codegen._dtc_aging(_cfg(_yaml(settings=settings), tmp_path))
    assert ctx == {"thresholds": [{"code": "0xC00100", "threshold": 3},
                                  {"code": "0xC00200", "threshold": 40}]}


def test_operation_cycle_without_thresholds_is_accepted(tmp_path):
    text = _yaml(dtcs='dtcs:\n  - code: "0xC00100"\n    description: "a"\n')
    assert codegen._dtc_aging(_cfg(text, tmp_path)) == {"thresholds": []}


def test_125_dtcs_that_age_are_accepted(tmp_path):
    ctx = codegen._dtc_aging(_cfg(_yaml(dtcs=_many(125, 2)), tmp_path))
    assert len(ctx["thresholds"]) == 125


def test_uds_init_context_carries_the_thresholds(tmp_path):
    ctx = codegen.build_uds_init_context(_cfg(_yaml(), tmp_path))
    assert ctx["dtc_aging"] == {"thresholds": [{"code": "0xC00100", "threshold": 3}]}


def test_dtc_config_context_carries_the_thresholds_for_the_harness(tmp_path):
    # [EDS#827 part 2] dtc_config.h tells build_harness.sh to turn the switch
    # on, and harness_ecu.c to set the thresholds as uds_init.c does.
    assert codegen.build_dtc_config_context(_cfg(_yaml(), tmp_path))["dtc_aging"] == \
        {"thresholds": [{"code": "0xC00100", "threshold": 3}]}
    off = _yaml(settings="", dtcs='dtcs:\n  - code: "0xC00100"\n    description: "a"\n')
    assert codegen.build_dtc_config_context(_cfg(off, tmp_path))["dtc_aging"] is None


# ── refused ──────────────────────────────────────────────────────────────────

def test_threshold_without_operation_cycle_is_refused(tmp_path):
    _refused(tmp_path, _yaml(settings=""), "dtcs[0] (0xC00100)", "operation_cycle",
             "EDS#827")


def test_default_threshold_without_operation_cycle_is_refused(tmp_path):
    settings = "dtc_settings:\n  aging_threshold: 40\n"
    _refused(tmp_path, _yaml(settings=settings,
                             dtcs='dtcs:\n  - code: "0xC00100"\n    description: "a"\n'),
             "dtc_settings set 'aging_threshold'", "operation_cycle")


def test_more_than_125_dtcs_that_age_are_refused(tmp_path):
    _refused(tmp_path, _yaml(dtcs=_many(126, 2)), "126 DTCs", "at most 125",
             "NVM_KEY_DTC_AGING")


@pytest.mark.parametrize("value", [255, -1, "3", True, 2.5])
def test_bad_threshold_is_refused(tmp_path, value):
    dtcs = f'dtcs:\n  - code: "0xC00100"\n    description: "a"\n    aging_threshold: {value!r}\n'
    dtcs = dtcs.replace("'3'", '"3"')
    _refused(tmp_path, _yaml(dtcs=dtcs), "aging_threshold", "1 to 254")


def test_unknown_settings_key_and_bad_switch_are_refused(tmp_path):
    _refused(tmp_path, _yaml(settings="dtc_settings:\n  operation_cycles: true\n"),
             "unknown key(s) ['operation_cycles']")
    _refused(tmp_path, _yaml(settings="dtc_settings:\n  operation_cycle: yes please\n"),
             "operation_cycle must be true or false")
    _refused(tmp_path, _yaml(settings="dtc_settings: [1]\n"), "must be a mapping")


# ── dtc_extended_data content aging_counter (part 2) ─────────────────────────

_AGING_EXT = ('dtc_extended_data:\n  - record_number: "0x01"\n    content: occurrence_counter\n'
              '  - record_number: "0x02"\n    content: aging_counter\n')
_AGING_DTCS = ('dtcs:\n  - code: "0xC00100"\n    description: "a"\n    aging_threshold: 3\n'
               '    extended_data: ["0x02", "0x01"]\n')


def test_aging_counter_record_takes_no_pool_bytes(tmp_path):
    layout = codegen._dtc_data_layout(_cfg(_yaml(dtcs=_AGING_DTCS, extra=_AGING_EXT), tmp_path))
    assert layout["extdata"] == [
        {"dtc_code_int": 0xC00100, "record_number": 0x01,
         "content": "DTC_EXTDATA_OCCURRENCE_COUNTER", "offset": 0, "length": 1},
        {"dtc_code_int": 0xC00100, "record_number": 0x02,
         "content": "DTC_EXTDATA_AGING_COUNTER", "offset": 0, "length": 1},
    ]
    assert layout["extdata_pool_bytes"] == 2   # the occurrence counter's alone
    assert layout["capture_bytes"] == 0        # not captured


def test_aging_counter_alone_keeps_a_one_byte_pool(tmp_path):
    ext = 'dtc_extended_data:\n  - record_number: "0x02"\n    content: aging_counter\n'
    dtcs = _AGING_DTCS.replace('["0x02", "0x01"]', '["0x02"]')
    layout = codegen._dtc_data_layout(_cfg(_yaml(dtcs=dtcs, extra=ext), tmp_path))
    assert layout["extdata"][0]["content"] == "DTC_EXTDATA_AGING_COUNTER"
    assert layout["extdata_pool_bytes"] == 1   # the store is compiled only with a pool


def test_aging_counter_without_operation_cycle_is_refused(tmp_path):
    dtcs = _AGING_DTCS.replace("    aging_threshold: 3\n", "")
    _refused(tmp_path, _yaml(settings="", dtcs=dtcs, extra=_AGING_EXT),
             "dtc_extended_data[1]", "aging_counter", "operation_cycle: true")


def test_aging_counter_with_a_length_is_refused(tmp_path):
    ext = _AGING_EXT.replace("content: aging_counter\n", "content: aging_counter\n    length: 2\n")
    _refused(tmp_path, _yaml(dtcs=_AGING_DTCS, extra=ext), "aging_counter is 1 byte",
             "drop 'length'")


def test_aging_counter_is_in_the_description(tmp_path):
    import json
    import jsonschema
    cfg = _cfg(_yaml(dtcs=_AGING_DTCS, extra=_AGING_EXT), tmp_path)
    desc = codegen.build_description(cfg)
    dtc = next(d for d in desc["dtcs"] if d["code"] == "0xC00100")
    assert {"record_number": "0x02", "content": "aging_counter", "length": 1} \
        in dtc["extended_data"]
    schema = json.loads((_REPO_ROOT / "schema" / "eds_description.schema.json").read_text())
    jsonschema.validate(desc, schema)


# ── uds_init.c must set the thresholds ───────────────────────────────────────

def _render(tmp_path: Path, template: str, text: str) -> None:
    tdir = tmp_path / "templates"
    tdir.mkdir()
    (tdir / "uds_init.c.j2").write_text(template, encoding="utf-8")
    codegen.render_and_write(_cfg(text, tmp_path), tdir, tmp_path / "gen")


def test_template_without_the_threshold_calls_is_refused(tmp_path, capsys):
    with pytest.raises(SystemExit):
        _render(tmp_path, "/* an older template */\n", _yaml())
    assert "predates EDS#827" in capsys.readouterr().err


def test_template_with_the_threshold_calls_renders(tmp_path):
    template = ("{% if dtc_aging %}{% for t in dtc_aging.thresholds %}"
                "(void)dtc_database_set_aging_threshold({{ t.code }}UL, {{ t.threshold }}U);\n"
                "{% endfor %}{% endif %}")
    _render(tmp_path, template, _yaml())
    out = (tmp_path / "gen" / "uds_init.c").read_text(encoding="utf-8")
    assert "dtc_database_set_aging_threshold(0xC00100UL, 3U);" in out


def test_old_template_is_fine_without_thresholds(tmp_path):
    text = _yaml(dtcs='dtcs:\n  - code: "0xC00100"\n    description: "a"\n')
    _render(tmp_path, "/* an older template */\n", text)


# ── config_parser.py applies the same rules ─────────────────────────────────

def test_config_parser_refuses_what_codegen_refuses(tmp_path):
    import yaml
    good = yaml.safe_load(_yaml())
    assert config_parser.validate_config(good) == []
    bad = yaml.safe_load(_yaml(settings=""))
    errors = config_parser.validate_config(bad)
    assert any("operation_cycle" in e for e in errors), errors
    assert "aging_threshold" in config_parser.DTC_ENTRY_SCHEMA["properties"]
    assert "dtc_settings" in config_parser.CONFIG_SCHEMA["properties"]
    contents = config_parser.CONFIG_SCHEMA["properties"]["dtc_extended_data"]["items"]
    assert "aging_counter" in contents["properties"]["content"]["enum"]
