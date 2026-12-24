# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""[EDS#796] scripts/wcet_bench.py reads the `[WCET]` console lines of
platform/zephyr/zephyr_wcet.c and fails a run that cannot be trusted: no
ready line, canaries off, a restart in the run, a dropped line, a probe
missing. Output replayed from before the reset (the marker) is not counted.
"""

from __future__ import annotations

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))

import wcet_bench as w  # noqa: E402

READY = "[00:00:00.010,000] <inf> eds_wcet: [WCET] ready: dwt64 freq=480000000 Hz canaries=on"


def line(name: str, n: int, cur: int, mn: int, mx: int, avg: int) -> str:
    return (f"[00:00:01.000,000] <inf> eds_wcet: [WCET] {name}: n={n} cur={cur} "
            f"min={mn} max={mx} avg={avg} cyc")


def doip_log(max_fwd: int = 580000) -> str:
    """A run; the firmware's max= never goes down, so max_fwd >= 580000."""
    return "\n".join([
        "[00:00:09.000,000] <inf> eds_wcet: [WCET] ready: dwt64 freq=480000000 Hz canaries=on",
        "old line from before the reset " + line("doip_forward", 9, 9, 9, 9_999_999, 9),
        w.MARKER,
        READY,
        line("doip_forward", 1, 580000, 580000, 580000, 580000),
        line("doip_forward", 2, 390000, 390000, 580000, 485000),
        line("exec_pass", 1, 9000, 9000, 9000, 9000),
        line("exec_wait", 1, 120000, 120000, 120000, 120000),
        line("exec_path", 1, 300000, 300000, 300000, 300000),
        line("doip_forward", 300, 400000, 360000, max_fwd, 410000),
        line("exec_pass", 299, 9500, 8000, 12000, 9100),
        line("exec_wait", 299, 110000, 90000, 150000, 100000),
        line("exec_path", 299, 280000, 250000, 400000, 290000),
    ])


def test_marker_drops_replayed_output() -> None:
    res = w.parse_console(doip_log())
    assert res["ready_lines"] == 1
    assert res["probes"]["doip_forward"]["max"] == 580000   # not the replayed 9,999,999
    assert res["first"]["doip_forward"] == {1: 580000, 2: 390000}
    assert res["ready"] == {"freq": 480000000, "canaries": "on"}


def test_good_run_passes() -> None:
    res = w.parse_console(doip_log())
    assert w.run_checks(res, w.EXPECT["doip"], False) == []


def test_untrusted_runs_fail() -> None:
    no_canaries = doip_log().replace("canaries=on", "canaries=off")
    assert any("canaries" in f for f in w.run_checks(w.parse_console(no_canaries), w.EXPECT["doip"], False))
    assert w.run_checks(w.parse_console(no_canaries), w.EXPECT["doip"], True) == []

    restarted = doip_log() + "\n" + READY
    assert any("started 2 times" in f for f in w.run_checks(w.parse_console(restarted), [], False))

    dropped = doip_log() + "\n[00:00:02.000,000] <wrn> eds_wcet: [WCET] queue full: 3 lines dropped"
    assert any("queue full" in f for f in w.run_checks(w.parse_console(dropped), [], False))

    no_ready = "\n".join(ln for ln in doip_log().splitlines() if "ready" not in ln)
    assert any("ready" in f for f in w.run_checks(w.parse_console(no_ready), [], False))

    assert w.run_checks(w.parse_console(doip_log()), ["isotp_rx"], False) == ["no `[WCET] isotp_rx` line"]


def test_summary_is_the_worst_of_the_runs() -> None:
    runs = [w.parse_console(doip_log(600000)), w.parse_console(doip_log(612000))]
    s = w.summarize(runs)
    assert s["doip_forward"]["max"] == 612000
    assert s["doip_forward"]["spread_pct"] == 1.96
    assert s["exec_path"]["max"] == 400000
    assert s["exec_path"]["n"] == [299, 299]
    assert s["freq_hz"] == 480000000
    assert s["doip_forward_first"]["routing_activation"] == [580000, 580000]


def test_stack_line() -> None:
    text = "\n".join([w.MARKER, READY,
                      "[00:00:05.000,000] <inf> safeboot_ecu: [WCET] diag_task stack: used=736/4096 bytes",
                      "[00:00:07.000,000] <inf> safeboot_ecu: [WCET] diag_task stack: used=752/4096 bytes"])
    res = w.parse_console(text)
    assert (res["stack_used"], res["stack_size"]) == (752, 4096)


def test_console_must_be_the_stlink_by_id(capsys) -> None:
    import pytest
    with pytest.raises(SystemExit):
        w.check_console_path("/dev/ttyACM0", False)
    w.check_console_path("/dev/ttyACM0", True)
