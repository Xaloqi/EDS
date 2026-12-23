#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""Line-coverage gate for the host unit suite (EDS#795).

Reads the lcov tracefile that `bash build_tests.sh --coverage` writes
(build_test_host/coverage/filtered.info) and compares each source file's line
coverage with its row in tests/coverage_thresholds.tsv.

Two kinds of row:

  hard     A fixed minimum that does not move with the measurement. Only the
           three safety modules have one: core/uds_safety.c 95 %, the
           generated did_safety_* wrappers 95 %, config/dtc_mirror.c 90 %.
  ratchet  The file's own measured line coverage when the row was written
           (floored to 0.1). It may go up, never down: a change that lowers a
           file's coverage fails until it adds tests or, with a reason in the
           commit, lowers the row.

A source file in the tracefile with no row fails (a new file gets a ratchet
row in the same PR). A row that matches no file fails too, so the table
cannot keep a file that has gone. A missing or empty tracefile is BLOCKED
(exit 2), never a pass (ADR-005).

The numbers are the ones lcov computes on the CI runner (ubuntu-22.04, its
gcc and lcov). A local run with another gcc can count a few lines
differently; the CI job is the gate.

Usage:
  check_coverage.py INFO [--thresholds TSV] [--summary FILE]
  check_coverage.py INFO --update     raise ratchet rows to the measurement
                                      and add rows for new files
  check_coverage.py --self-test

Exit: 0 pass, 1 fail, 2 blocked.
"""
import argparse
import fnmatch
import math
import os
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_TSV = ROOT / "tests" / "coverage_thresholds.tsv"
HEADER = "# path\tkind\tmin_line_pct\tnote\n"


def parse_info(path, root):
    """Return {repo-relative path: (lines hit, lines found)}."""
    out = {}
    current = None
    hit = found = 0
    with open(path, encoding="utf-8") as f:
        for raw in f:
            line = raw.strip()
            if line.startswith("SF:"):
                p = Path(line[3:])
                try:
                    current = p.resolve().relative_to(root.resolve()).as_posix()
                except ValueError:
                    current = p.as_posix()
                hit = found = 0
            elif line.startswith("LH:"):
                hit = int(line[3:])
            elif line.startswith("LF:"):
                found = int(line[3:])
            elif line == "end_of_record" and current is not None:
                h, n = out.get(current, (0, 0))
                out[current] = (h + hit, n + found)
                current = None
    return out


def parse_tsv(path):
    rows = []
    with open(path, encoding="utf-8") as f:
        for n, raw in enumerate(f, 1):
            if not raw.strip() or raw.startswith("#"):
                continue
            parts = raw.rstrip("\n").split("\t")
            if len(parts) < 3 or parts[1] not in ("hard", "ratchet"):
                raise ValueError(f"{path}:{n}: want path<TAB>hard|ratchet<TAB>pct[<TAB>note]")
            rows.append({"path": parts[0], "kind": parts[1], "min": float(parts[2]),
                         "note": parts[3] if len(parts) > 3 else ""})
    return rows


def floor1(pct):
    return math.floor(pct * 10.0 + 1e-9) / 10.0


def row_for(path, rows):
    for r in rows:                      # an exact path wins over a pattern
        if r["path"] == path:
            return r
    for r in rows:
        if fnmatch.fnmatchcase(path, r["path"]):
            return r
    return None


def check(cov, rows):
    """Return (results, problems). results: (path, pct, row, ok)."""
    results, problems = [], []
    used = set()
    for path in sorted(cov):
        hit, found = cov[path]
        if found == 0:
            continue
        pct = 100.0 * hit / found
        row = row_for(path, rows)
        if row is None:
            problems.append(f"{path}: {pct:.1f} %, no row in the thresholds table "
                            "(add a ratchet row: check_coverage.py INFO --update)")
            continue
        used.add(id(row))
        ok = pct + 1e-9 >= row["min"]
        results.append((path, pct, row, ok))
        if not ok:
            problems.append(f"{path}: {pct:.1f} % < {row['kind']} {row['min']:.1f} %")
    for r in rows:
        if id(r) not in used:
            problems.append(f"{r['path']}: row matches no measured file (remove it)")
    return results, problems


def report(results, problems, summary_path):
    lines = []
    for path, pct, row, ok in results:
        flag = "OK  " if ok else "LOW "
        rise = ""
        if ok and row["kind"] == "ratchet" and floor1(pct) > row["min"]:
            rise = f"  (ratchet can rise to {floor1(pct):.1f})"
        lines.append(f"  {flag} {path:<55s} {pct:6.1f} %  {row['kind']:<7s} {row['min']:5.1f}{rise}")
    print("\n".join(lines))
    print("")
    for p in problems:
        print(f"  FAIL: {p}")
    verdict = "FAIL" if problems else "PASS"
    print(f"{verdict}: line coverage gate, {len(results)} files, "
          f"{sum(1 for r in results if r[2]['kind'] == 'hard')} with a hard threshold.")
    if summary_path:
        with open(summary_path, "a", encoding="utf-8") as s:
            s.write(f"### Host unit suite line coverage: {verdict}\n\n")
            s.write("| file | lines | kind | minimum |\n|---|---:|---|---:|\n")
            for path, pct, row, ok in results:
                mark = "" if ok else " **LOW**"
                s.write(f"| `{path}` | {pct:.1f} %{mark} | {row['kind']} | {row['min']:.1f} % |\n")
            if problems:
                s.write("\n" + "\n".join(f"- {p}" for p in problems) + "\n")
            s.write("\n")
    return 1 if problems else 0


def update(cov, rows, tsv):
    """Raise ratchet rows to the measurement, add rows for new files,
    drop ratchet rows for files that are gone. Hard rows are left alone."""
    by_path = {r["path"]: r for r in rows}
    measured = {p: 100.0 * h / n for p, (h, n) in cov.items() if n > 0}
    for path, pct in measured.items():
        row = row_for(path, rows)
        if row is None:
            by_path[path] = {"path": path, "kind": "ratchet", "min": floor1(pct), "note": ""}
        elif row["kind"] == "ratchet" and floor1(pct) > row["min"]:
            row["min"] = floor1(pct)
    keep = []
    for r in by_path.values():
        if r["kind"] == "ratchet" and r["path"] not in measured:
            continue
        keep.append(r)
    keep.sort(key=lambda r: (r["kind"] != "hard", r["path"]))
    with open(tsv, encoding="utf-8") as f:
        preamble = [l for l in f if l.startswith("#")]
    with open(tsv, "w", encoding="utf-8") as f:
        f.writelines(preamble or [HEADER])
        for r in keep:
            f.write(f"{r['path']}\t{r['kind']}\t{r['min']:.1f}\t{r['note']}\n")
    print(f"updated {tsv}: {len(keep)} rows")
    return 0


def self_test():
    root = Path("/x")
    info = ("SF:/x/core/a.c\nLH:95\nLF:100\nend_of_record\n"
            "SF:/x/core/b.c\nLH:50\nLF:100\nend_of_record\n"
            "SF:/x/gen/did_safety_w.c\nLH:9\nLF:10\nend_of_record\n")
    with tempfile.TemporaryDirectory() as d:
        ip = Path(d, "t.info")
        ip.write_text(info)
        cov = parse_info(ip, root)
    assert cov == {"core/a.c": (95, 100), "core/b.c": (50, 100),
                   "gen/did_safety_w.c": (9, 10)}, cov

    def rows(*spec):
        return [{"path": p, "kind": k, "min": m, "note": ""} for p, k, m in spec]

    # Pass: hard met exactly, ratchet met, pattern row.
    _, pr = check(cov, rows(("core/a.c", "hard", 95.0), ("core/b.c", "ratchet", 50.0),
                            ("gen/did_safety_*", "hard", 90.0)))
    assert pr == [], pr
    # Fail: ratchet went down.
    _, pr = check(cov, rows(("core/a.c", "hard", 95.0), ("core/b.c", "ratchet", 50.1),
                            ("gen/did_safety_*", "hard", 90.0)))
    assert len(pr) == 1 and "core/b.c" in pr[0], pr
    # Fail: hard threshold not met (the pattern row applies).
    _, pr = check(cov, rows(("core/a.c", "hard", 95.0), ("core/b.c", "ratchet", 50.0),
                            ("gen/did_safety_*", "hard", 95.0)))
    assert len(pr) == 1 and "did_safety_w.c" in pr[0], pr
    # Fail: a file with no row, and a row with no file.
    _, pr = check(cov, rows(("core/a.c", "hard", 95.0), ("gen/did_safety_*", "hard", 90.0),
                            ("core/gone.c", "ratchet", 10.0)))
    assert len(pr) == 2 and any("no row" in p for p in pr) and any("gone" in p for p in pr), pr
    # An exact row wins over a pattern.
    r = row_for("core/a.c", rows(("core/*", "ratchet", 1.0), ("core/a.c", "hard", 95.0)))
    assert r["kind"] == "hard"
    # Floor, never round up: 94.99 must not become a 95.0 minimum.
    assert floor1(94.99) == 94.9 and floor1(95.0) == 95.0
    # Update: raises a ratchet, adds a new file, keeps the hard row.
    with tempfile.TemporaryDirectory() as d:
        t = Path(d, "t.tsv")
        t.write_text(HEADER + "core/a.c\thard\t95.0\t\ncore/b.c\tratchet\t40.0\t\n")
        update({"core/a.c": (95, 100), "core/b.c": (50, 100), "core/new.c": (1, 3)},
               parse_tsv(t), t)
        got = {r["path"]: (r["kind"], r["min"]) for r in parse_tsv(t)}
    assert got == {"core/a.c": ("hard", 95.0), "core/b.c": ("ratchet", 50.0),
                   "core/new.c": ("ratchet", 33.3)}, got
    print("self-test: PASS")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("info", nargs="?")
    ap.add_argument("--thresholds", default=str(DEFAULT_TSV))
    ap.add_argument("--summary", default=os.environ.get("GITHUB_STEP_SUMMARY"))
    ap.add_argument("--update", action="store_true")
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args()
    if a.self_test:
        return self_test()
    if not a.info or not Path(a.info).is_file() or Path(a.info).stat().st_size == 0:
        print(f"BLOCKED: no coverage tracefile at {a.info!r}: nothing was measured (ADR-005).")
        return 2
    cov = parse_info(a.info, ROOT)
    if not any(n > 0 for _, n in cov.values()):
        print(f"BLOCKED: {a.info} has no measured lines (ADR-005).")
        return 2
    rows = parse_tsv(a.thresholds)
    if a.update:
        return update(cov, rows, a.thresholds)
    results, problems = check(cov, rows)
    return report(results, problems, a.summary)


if __name__ == "__main__":
    sys.exit(main())
