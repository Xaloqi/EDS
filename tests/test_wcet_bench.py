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


def doip_log(max_fwd: int = 600000, second: int = 590000) -> str:
    """A run as the firmware logs it: a line only on a new maximum (or every
    50 samples), so the n=2 line is there only when second > 580000, and
    max_fwd >= max(580000, second)."""
    lines = [
        "[00:00:09.000,000] <inf> eds_wcet: [WCET] ready: dwt64 freq=480000000 Hz canaries=on",
        "old line from before the reset " + line("doip_forward", 9, 9, 9, 9_999_999, 9),
        w.MARKER,
        READY,
        line("doip_forward", 1, 580000, 580000, 580000, 580000),
    ]
    if second > 580000:
        lines.append(line("doip_forward", 2, second, 580000, second, (580000 + second) // 2))
    return "\n".join(lines + [
        line("exec_pass", 1, 9000, 9000, 9000, 9000),
        line("exec_wait", 1, 120000, 120000, 120000, 120000),
        line("exec_path", 1, 300000, 300000, 300000, 300000),
        line("doip_pre", 1, 150000, 150000, 150000, 150000),
        line("doip_post", 1, 20000, 20000, 20000, 20000),
        line("doip_forward", 300, 400000, 360000, max_fwd, 410000),
        line("doip_pre", 299, 100000, 90000, 160000, 101000),
        line("doip_post", 299, 18000, 15000, 30000, 19000),
        line("exec_pass", 299, 9500, 8000, 12000, 9100),
        line("exec_wait", 299, 110000, 90000, 150000, 100000),
        line("exec_path", 299, 280000, 250000, 400000, 290000),
    ])


def test_marker_drops_replayed_output() -> None:
    res = w.parse_console(doip_log())
    assert res["ready_lines"] == 1
    assert res["probes"]["doip_forward"]["max"] == 600000   # not the replayed 9,999,999
    assert {n: r["cur"] for n, r in res["first"]["doip_forward"].items()} == {1: 580000, 2: 590000}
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

    # [EDS#830] An image from before the split probes fails the doip checks.
    old_image = "\n".join(ln for ln in doip_log().splitlines() if "doip_p" not in ln)
    assert w.run_checks(w.parse_console(old_image), w.EXPECT["doip"], False) == [
        "no `[WCET] doip_pre` line", "no `[WCET] doip_post` line"]


def test_summary_is_the_worst_of_the_runs() -> None:
    runs = [w.parse_console(doip_log(600000)), w.parse_console(doip_log(612000))]
    s = w.summarize(runs)
    assert s["doip_forward"]["max"] == 612000
    assert s["doip_forward"]["spread_pct"] == 1.96
    assert s["exec_path"]["max"] == 400000
    assert s["exec_path"]["n"] == [299, 299]
    assert s["freq_hz"] == 480000000
    assert s["doip_forward_first"]["routing_activation"] == [580000, 580000]
    assert s["doip_forward_first"]["first_request"] == [590000, 590000]
    assert s["doip_forward_first"]["first_request_at_most"] == [None, None]


def test_split_line_prints_the_averages(capsys) -> None:
    """[EDS#830] doip_forward's parts, averaged per run, under the table."""
    runs = [w.parse_console(doip_log(600000)), w.parse_console(doip_log(612000))]
    w.print_table("t", w.summarize(runs))
    out = capsys.readouterr().out
    assert ("doip_forward avg per run: 410,000 / 410,000 = doip_pre 101,000 / 101,000"
            " + exec_path 290,000 / 290,000 + doip_post 19,000 / 19,000 cyc") in out


def test_first_request_not_printed_is_a_bound(capsys) -> None:
    """The 2026-12-26 bench, doip-max run 2: the first request did not raise
    the maximum, so the firmware printed no n=2 line. The figure is a bound,
    not missing."""
    runs = [w.parse_console(doip_log(second=622124)), w.parse_console(doip_log(second=500000))]
    assert w.second_sample(runs[1], "doip_forward") == {"cycles": None, "at_most": 580000}
    s = w.summarize(runs)["doip_forward_first"]
    assert s["first_request"] == [622124, None]
    assert s["first_request_at_most"] == [None, 580000]
    w.print_table("t", w.summarize(runs))
    out = capsys.readouterr().out
    assert "first request, per run: 622,124; <= 580,000 (not printed" in out


def test_no_second_sample_is_none() -> None:
    """Only the routing activation in the run: no first request, no bound."""
    text = "\n".join([w.MARKER, READY, line("doip_forward", 1, 580000, 580000, 580000, 580000)])
    assert w.second_sample(w.parse_console(text), "doip_forward") == {"cycles": None, "at_most": None}
    assert w.second_sample(w.parse_console(text), "exec_pass") == {"cycles": None, "at_most": None}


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
