# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""The bench-only CAN fault trigger (DIAG_BENCH_CAN_FAULT) stays out of default
builds, and scripts/bench_roe_dtc.py reads a console log the way the
firmware writes it."""

import importlib.util
import pathlib
import struct
import sys

import pytest

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRIPTS = ROOT / "scripts"


def _load(name):
    spec = importlib.util.spec_from_file_location(name, SCRIPTS / f"{name}.py")
    mod = importlib.util.module_from_spec(spec)
    sys.path.insert(0, str(SCRIPTS))
    try:
        spec.loader.exec_module(mod)
    finally:
        sys.path.remove(str(SCRIPTS))
    return mod


hooks = _load("verify_no_test_hooks")
bench = _load("bench_roe_dtc")


# ---- the option stays out of default and release builds ---------------------

@pytest.mark.parametrize("example", ["dual_transport_ecu", "robot_joint_controller_ecu"])
def test_the_option_is_off_by_default(example):
    text = (ROOT / "examples" / example / "CMakeLists.txt").read_text()
    lines = [l for l in text.splitlines() if l.strip().startswith("option(DIAG_BENCH_CAN_FAULT")]
    assert len(lines) == 1 and lines[0].rstrip().endswith("OFF)")


@pytest.mark.parametrize("example", ["dual_transport_ecu", "robot_joint_controller_ecu"])
def test_the_bench_sources_are_built_only_under_the_option(example):
    """Every line that names a bench source sits inside if(DIAG_BENCH_CAN_FAULT)."""
    lines = (ROOT / "examples" / example / "CMakeLists.txt").read_text().splitlines()
    inside = False
    for line in lines:
        s = line.strip()
        if s.startswith("if(DIAG_BENCH_CAN_FAULT)"):
            inside = True
        elif s.startswith(("elseif(", "else(", "endif(")):
            inside = False
        if "bench_can_fault.c" in s or "_bench_can.c" in s:
            assert inside, line


def test_the_tree_passes_the_bench_guard():
    assert hooks.bench_options_in_release_builds(ROOT) == []


def _tree(tmp_path, option_default="OFF", release_line=""):
    ex = tmp_path / "examples" / "demo"
    ex.mkdir(parents=True)
    (ex / "CMakeLists.txt").write_text(
        f'option(DIAG_BENCH_DEMO "Bench only: a demo" {option_default})\n')
    wf = tmp_path / ".github" / "workflows"
    wf.mkdir(parents=True)
    (wf / "release.yml").write_text("jobs: {}\n" + release_line)
    return tmp_path


def test_the_guard_refuses_an_option_on_by_default(tmp_path):
    problems = hooks.bench_options_in_release_builds(_tree(tmp_path, option_default="ON"))
    assert len(problems) == 1 and "DIAG_BENCH_DEMO" in problems[0]


def test_the_guard_refuses_a_release_build_that_sets_one(tmp_path):
    problems = hooks.bench_options_in_release_builds(
        _tree(tmp_path, release_line="  run: west build -- -DDIAG_BENCH_CAN_FAULT=ON\n"))
    assert len(problems) == 1 and "release.yml:2" in problems[0]


def test_the_guard_ignores_a_comment(tmp_path):
    assert hooks.bench_options_in_release_builds(
        _tree(tmp_path, release_line="# never -DDIAG_BENCH_CAN_FAULT=ON here\n")) == []


# ---- the frame and the console log --------------------------------------------

def test_the_trigger_frame_matches_the_header():
    header = (ROOT / "examples" / "common" / "bench" / "bench_can_fault.h").read_text()
    assert "(0x6F0U)" in header and "(0xFAU)" in header
    can_id, dlc, data = struct.unpack(bench.CAN_FMT, bench.frame_for("on"))
    assert (can_id, dlc, data[:2]) == (0x6F0, 2, b"\xFA\x01")
    assert struct.unpack(bench.CAN_FMT, bench.frame_for("off"))[2][:2] == b"\xFA\x00"
    with pytest.raises(ValueError):
        bench.frame_for("auto")


LOG = (
    "*** Booting Zephyr OS build v3.7.1 ***\r\n"
    "[00:00:00.012,000] \x1b[0m<inf> zephyr_port: CAN: functional filter installed (ID=0x7DF, slot 0).\x1b[0m\r\n"
    "[00:00:06.912,500] \x1b[0m<inf> nvm_store: NVM store (append): mounted bank 0, generation 1, "
    "offset 0x001C0000 (2 x 131072 B banks)\x1b[0m\r\n"
    "[00:00:09.100,000] \x1b[0m<inf> dtc_fault: ROE events: sent 2 dropped 0\x1b[0m\r\n"
    "TXPOOL up=10 s tx_bufs free=35/36 tx_pkts free=14 rx_bufs free=36/36\n"
    "[00:00:12.000,000] \x1b[0m<inf> dtc_fault: ROE events: sent 3 dropped 1\x1b[0m\r\n"
    "TXPOOL up=20 s tx_bufs free=36/36 tx_pkts free=14 rx_bufs free=36/36\n"
)


def test_the_last_counter_line_wins():
    assert bench.roe_counters(LOG) == (3, 1)
    assert bench.roe_counters("nothing here") is None


def test_the_txpool_readings_in_order():
    assert bench.txpool_free(LOG) == [35, 36]


def test_a_boot_banner_is_counted():
    assert bench.boot_banners(LOG) == 1


def test_the_first_mount_time_comes_from_the_timestamps():
    (line, gap), = bench.nvm_mounts(LOG)
    assert "mounted bank 0, generation 1" in line
    assert gap == pytest.approx(6900.5)
