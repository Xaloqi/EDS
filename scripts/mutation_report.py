#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""Mutation report for the host unit suite, 3-file slice (#359).

Reads the SQLite database that mull-runner writes, one set of rows per test
executable (scripts/mutation_run.sh), merges the rows of each mutant and
sorts it into the ADR-005 outcomes:

  killed         some test executable failed, crashed, exited abnormally or
                 timed out with the mutant active (Mull status Failed,
                 FailFast, Crashed, AbnormalExit, Timedout)
  survived       no executable killed it, and at least one executable that
                 runs the line passed with it active (Passed)
  equivalent     survived, and listed by hand in tests/mutation/equivalent.tsv
                 as behaving exactly like the original (with the reason)
  not-covered    no executable runs the line (NotCovered in every row)
  not-executed   anything else (Invalid, DryRun): never counted as killed
                 or survived

The merge is done here, not by mull-reporter: mull-reporter ranks NotCovered
above Passed, so a mutant that survives in the one executable that runs its
line and is not covered in the others would be reported as not-covered and
the survivor would vanish (Mull 0.39.2, mull-state/src/sqlite.rs
status_priority).

Executed = killed + survived + equivalent. The score is
killed / (killed + survived): equivalent mutants cannot be killed, so they
leave the denominator, and they are listed in the summary, never dropped
silently. Not-covered and not-executed mutants are not in the score; the
line-coverage gate (EDS#795) covers the first.

Aggregate outcome (ADR-005, FAIL > BLOCKED > PASS):
  FAIL     the score is below score_min, or a mutant listed as equivalent
           was killed (the list is wrong)
  BLOCKED  no floor declared in tests/mutation/floor.tsv, executed below
           executed_min, or a slice file has no mutants at all
  PASS     otherwise

The score is the one measured on the host suite at the commit given with
--commit; it is not a claim about the target build.

Usage:
  mutation_report.py MULL_SQLITE [--root DIR] [--floor TSV]
                     [--equivalent TSV] [--summary FILE] [--outcomes FILE]
                     [--commit SHA]
  mutation_report.py --self-test

Exit: 0 pass, 1 fail, 2 blocked.
"""
import argparse
import json
import os
import sqlite3
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SLICE = ("core/uds_server.c", "core/uds_session.c", "core/uds_security.c")
DEFAULT_FLOOR = ROOT / "tests" / "mutation" / "floor.tsv"
DEFAULT_EQUIV = ROOT / "tests" / "mutation" / "equivalent.tsv"
# mull-state/src/execution_status.rs (Mull 0.39.2)
ST_NAMES = {0: "Invalid", 1: "Failed", 2: "Passed", 3: "Timedout", 4: "Crashed",
            5: "AbnormalExit", 6: "DryRun", 7: "FailFast", 8: "NotCovered"}
KILLED = {"Failed", "FailFast", "Crashed", "AbnormalExit", "Timedout"}
SUITE = "mutation-core-slice"


def rel(path, root):
    p = Path(path)
    try:
        return p.resolve().relative_to(root.resolve()).as_posix()
    except ValueError:
        s = p.as_posix()
        for f in SLICE:                       # paths from another checkout
            if s.endswith("/" + f):
                return f
        return s


def merge_status(statuses):
    """One mutant, one status per test executable -> one outcome status."""
    killed = [st for st in statuses if st in KILLED]
    if killed:
        return "Timedout" if all(st == "Timedout" for st in killed) else "Killed"
    if "Passed" in statuses:
        return "Survived"
    if statuses and all(st == "NotCovered" for st in statuses):
        return "NotCovered"
    return "NotExecuted"


def load_mutants(db_path, root):
    """Return a list of dicts: path, line, column, mutator, replacement,
    status (merged over every executable's row), text (the stripped source
    line, read from the checkout at root)."""
    conn = sqlite3.connect(f"file:{db_path}?mode=ro", uri=True)
    rows = conn.execute("SELECT mutant_id, mutation_replacement, mutator, filename, "
                        "line_number, column_number, execution_status FROM mutant").fetchall()
    conn.close()
    by_key = {}
    for mid, repl, mutator, filename, line, col, st in rows:
        m = by_key.setdefault((mid, repl), {
            "path": rel(filename, root), "line": int(line), "column": int(col),
            "mutator": mutator, "replacement": repl or "", "statuses": []})
        m["statuses"].append(ST_NAMES.get(st, "Invalid"))
    sources = {}
    out = []
    for m in by_key.values():
        if m["path"] not in sources:
            f = Path(root, m["path"])
            sources[m["path"]] = f.read_text(encoding="utf-8").split("\n") if f.is_file() else []
        lines = sources[m["path"]]
        m["text"] = lines[m["line"] - 1].strip() if 0 < m["line"] <= len(lines) else ""
        m["status"] = merge_status(m.pop("statuses"))
        out.append(m)
    return out


def parse_tsv(path, ncols):
    rows = []
    if not Path(path).is_file():
        return rows
    with open(path, encoding="utf-8") as f:
        for n, raw in enumerate(f, 1):
            if not raw.strip() or raw.startswith("#"):
                continue
            parts = raw.rstrip("\n").split("\t")
            if len(parts) < ncols:
                raise ValueError(f"{path}:{n}: want {ncols} tab-separated columns")
            rows.append(parts)
    return rows


def load_floor(path):
    """Return {executed_min, score_min} or None when not declared."""
    vals = {}
    for parts in parse_tsv(path, 2):
        vals[parts[0]] = float(parts[1])
    if "executed_min" in vals and "score_min" in vals:
        return vals
    return None


def load_equivalent(path):
    """Rows: path, mutator, source line (stripped), reason. One row stands
    for every mutant of that mutator on that line; the line text, not the
    line number, is the key, so the list survives edits elsewhere."""
    return [{"path": p[0], "mutator": p[1], "text": p[2].strip(), "reason": p[3],
             "hits": []} for p in parse_tsv(path, 4)]


def classify(mutants, equivalent):
    counts = {"killed": 0, "timeout": 0, "survived": 0, "equivalent": 0,
              "not_covered": 0, "not_executed": 0}
    survivors, problems = [], []
    per_file = {f: 0 for f in SLICE}
    for m in mutants:
        if m["path"] in per_file:
            per_file[m["path"]] += 1
        eq = next((e for e in equivalent if e["path"] == m["path"]
                   and e["mutator"] == m["mutator"] and e["text"] == m["text"]), None)
        st = m["status"]
        if st in ("Killed", "Timedout"):
            counts["killed"] += 1
            if st == "Timedout":
                counts["timeout"] += 1
            if eq is not None:
                problems.append(f"FAIL: {m['path']}:{m['line']} {m['mutator']} is listed as "
                                f"equivalent but was killed ({st}): fix tests/mutation/equivalent.tsv")
        elif st == "Survived":
            if eq is not None:
                counts["equivalent"] += 1
                eq["hits"].append(m)
            else:
                counts["survived"] += 1
                survivors.append(m)
        elif st == "NotCovered":
            counts["not_covered"] += 1
        else:
            counts["not_executed"] += 1
    for f, n in per_file.items():
        if n == 0:
            problems.append(f"BLOCKED: no mutants in {f}: the plugin did not mutate it")
    return counts, survivors, per_file, problems


def decide(counts, floor, problems):
    executed = counts["killed"] + counts["survived"] + counts["equivalent"]
    denom = counts["killed"] + counts["survived"]
    score = 100.0 * counts["killed"] / denom if denom else 0.0
    reasons = list(problems)
    if floor is None:
        reasons.append("BLOCKED: no floor declared in tests/mutation/floor.tsv (ADR-005 rule 3)")
    else:
        if score + 1e-9 < floor["score_min"]:
            reasons.append(f"FAIL: score {score:.1f} % < floor {floor['score_min']:.1f} %")
        if executed < floor["executed_min"]:
            reasons.append(f"BLOCKED: {executed} mutants executed < floor "
                           f"{int(floor['executed_min'])}")
    if any(r.startswith("FAIL") for r in reasons):
        outcome = "FAIL"
    elif any(r.startswith("BLOCKED") for r in reasons):
        outcome = "BLOCKED"
    else:
        outcome = "PASS"
    return outcome, executed, score, reasons


def write_summary(fh, a):
    c = a["counts"]
    fh.write(f"## Mutation testing, 3-file slice: {a['outcome']}\n\n")
    fh.write(f"Measured on the host unit suite at commit `{a['commit']}` with Mull "
             "(clang, `cxx_all` operators). A mutant counts as killed when any test "
             "executable kills it.\n\n")
    fh.write("| Outcome | Mutants |\n|---|---:|\n")
    fh.write(f"| killed | {c['killed']} (of which timeout {c['timeout']}) |\n")
    fh.write(f"| survived | {c['survived']} |\n")
    fh.write(f"| equivalent (listed by hand) | {c['equivalent']} |\n")
    fh.write(f"| not-covered | {c['not_covered']} |\n")
    fh.write(f"| not-executed | {c['not_executed']} |\n")
    fh.write(f"| **executed** | **{a['executed']}** |\n\n")
    fl = a["floor"]
    fh.write(f"**Score: {a['score']:.1f} %** = killed / (killed + survived)"
             f" = {c['killed']} / {c['killed'] + c['survived']}. ")
    if fl:
        fh.write(f"Floor: score {fl['score_min']:.1f} %, executed {int(fl['executed_min'])}.\n\n")
    else:
        fh.write("Floor: not declared.\n\n")
    fh.write("| File | Mutants |\n|---|---:|\n")
    for f, n in a["per_file"].items():
        fh.write(f"| `{f}` | {n} |\n")
    fh.write("\n")
    for r in a["reasons"]:
        fh.write(f"- {r}\n")
    if a["equivalent"]:
        fh.write("\n### Equivalent mutants (tests/mutation/equivalent.tsv)\n\n")
        fh.write("| File | Mutator | Line | Matched | Reason |\n|---|---|---|---:|---|\n")
        for e in a["equivalent"]:
            lines = ", ".join(str(m["line"]) for m in e["hits"]) or "none (stale row)"
            fh.write(f"| `{e['path']}` | {e['mutator']} | `{e['text']}` | {lines} | {e['reason']} |\n")
    if a["survivors"]:
        fh.write(f"\n### Survivors ({len(a['survivors'])})\n\n")
        fh.write("| File:line:col | Mutator | Replacement | Source line |\n|---|---|---|---|\n")
        for m in a["survivors"][:300]:
            text = m["text"].replace("|", "\\|")
            repl = m["replacement"].replace("|", "\\|")
            fh.write(f"| `{m['path']}:{m['line']}:{m['column']}` | {m['mutator']} | `{repl}` "
                     f"| `{text}` |\n")
        if len(a["survivors"]) > 300:
            fh.write(f"\n{len(a['survivors']) - 300} more in survivors.tsv (artifact).\n")
    fh.write("\n")


def run(db, root, floor_path, equiv_path, summary, outcomes, commit):
    if not db or not Path(db).is_file() or Path(db).stat().st_size == 0:
        print(f"BLOCKED: no Mull database at {db!r}: nothing was measured (ADR-005).")
        return 2
    mutants = load_mutants(db, root)
    equivalent = load_equivalent(equiv_path)
    floor = load_floor(floor_path)
    counts, survivors, per_file, problems = classify(mutants, equivalent)
    outcome, executed, score, reasons = decide(counts, floor, problems)
    survivors.sort(key=lambda m: (m["path"], m["line"], m["column"]))
    a = {"outcome": outcome, "counts": counts, "executed": executed, "score": score,
         "floor": floor, "per_file": per_file, "reasons": reasons,
         "equivalent": equivalent, "survivors": survivors, "commit": commit}
    write_summary(sys.stdout, a)
    if summary:
        with open(summary, "a", encoding="utf-8") as fh:
            write_summary(fh, a)
    if outcomes:
        out_dir = Path(outcomes).parent
        with open(outcomes, "w", encoding="utf-8") as fh:
            json.dump({"suites": {SUITE: {
                "outcome": outcome, "executed": executed,
                "passed": counts["killed"], "failed": counts["survived"],
                "equivalent": counts["equivalent"], "not_covered": counts["not_covered"],
                "not_executed": counts["not_executed"],
                "score_pct": round(score, 1), "floor": floor, "commit": commit}}},
                fh, indent=2)
        with open(out_dir / "survivors.tsv", "w", encoding="utf-8") as fh:
            fh.write("# path\tline\tcolumn\tmutator\treplacement\tsource line\n")
            for m in survivors:
                fh.write(f"{m['path']}\t{m['line']}\t{m['column']}\t{m['mutator']}\t"
                         f"{m['replacement']}\t{m['text']}\n")
    return {"PASS": 0, "FAIL": 1, "BLOCKED": 2}[outcome]


def self_test():
    with tempfile.TemporaryDirectory() as d:
        root = Path(d, "repo")
        (root / "core").mkdir(parents=True)
        (root / "core" / "uds_server.c").write_text("int a;\nif (p <= NULL) {\nx = y + 1;\n")
        (root / "core" / "uds_session.c").write_text("a\n")
        (root / "core" / "uds_security.c").write_text("a\n")
        db = Path(d, "m.sqlite")
        conn = sqlite3.connect(db)
        conn.execute("CREATE TABLE mutant (mutant_id TEXT, mutator TEXT, filename TEXT, "
                     "directory TEXT, line_number INT, column_number INT, end_line_number INT, "
                     "end_column_number INT, execution_status INT, exit_status INT, duration INT, "
                     "stdout TEXT, stderr TEXT, mutation_replacement TEXT, run_identity TEXT)")
        srv = str(root / "core" / "uds_server.c")

        def add(mid, mutator, path, line, *statuses):
            for st in statuses:            # one row per test executable
                conn.execute("INSERT INTO mutant (mutant_id, mutator, filename, line_number, "
                             "column_number, execution_status, mutation_replacement) "
                             "VALUES (?, ?, ?, ?, 7, ?, 'r')", (mid, mutator, path, line, st))
        add("a", "cxx_le_to_lt", srv, 2, 8, 2, 8)      # survives where covered -> equivalent row
        add("b", "cxx_add_to_sub", srv, 3, 8, 1, 2)    # killed by one executable
        add("c", "cxx_add_to_sub", srv, 3, 8, 2, 8)    # NotCovered elsewhere must not hide it
        add("d", "cxx_sub_to_add", srv, 3, 8, 8, 8)    # nobody runs it
        add("e", "cxx_mul_to_div", srv, 3, 3, 2)       # timeout only
        add("f", "cxx_div_to_mul", srv, 3, 6)          # dry run: not executed
        add("g", "m", "/elsewhere/core/uds_session.c", 1, 4)
        add("h", "m", str(root / "core" / "uds_security.c"), 1, 5)
        conn.commit()
        conn.close()
        ms = load_mutants(db, root)
        assert {m["path"] for m in ms} == set(SLICE), ms
        by = {m["mutator"] + str(m["line"]) + m["status"]: m for m in ms}
        assert by["cxx_le_to_lt2Survived"]["text"] == "if (p <= NULL) {", by
        assert merge_status(["NotCovered", "Passed"]) == "Survived"
        assert merge_status(["Passed", "Failed"]) == "Killed"
        assert merge_status(["NotCovered", "NotCovered"]) == "NotCovered"
        assert merge_status(["DryRun"]) == "NotExecuted"
        eqf = Path(d, "eq.tsv")
        eqf.write_text("# path\tmutator\tline\treason\n"
                       "core/uds_server.c\tcxx_le_to_lt\tif (p <= NULL) {\tpointer vs NULL\n")
        eq = load_equivalent(eqf)
        counts, surv, per_file, pr = classify(ms, eq)
        assert counts == {"killed": 4, "timeout": 1, "survived": 1, "equivalent": 1,
                          "not_covered": 1, "not_executed": 1}, counts
        assert pr == [] and len(surv) == 1 and len(eq[0]["hits"]) == 1, (pr, surv)
        # No floor: BLOCKED, whatever the score.
        o, ex, sc, _ = decide(counts, None, pr)
        assert (o, ex, round(sc, 1)) == ("BLOCKED", 6, 80.0), (o, ex, sc)
        # Floor met: PASS; score floor missed: FAIL; executed floor missed: BLOCKED.
        assert decide(counts, {"score_min": 80.0, "executed_min": 6}, pr)[0] == "PASS"
        assert decide(counts, {"score_min": 80.1, "executed_min": 6}, pr)[0] == "FAIL"
        assert decide(counts, {"score_min": 80.0, "executed_min": 7}, pr)[0] == "BLOCKED"
        # FAIL wins over BLOCKED.
        assert decide(counts, {"score_min": 90.0, "executed_min": 7}, pr)[0] == "FAIL"
        # An equivalent row that matches a killed mutant: FAIL.
        eq2 = load_equivalent(eqf)
        eq2[0]["mutator"] = "cxx_add_to_sub"
        eq2[0]["text"] = "x = y + 1;"
        _, _, _, pr2 = classify(ms, eq2)
        assert any(p.startswith("FAIL") and "equivalent" in p for p in pr2), pr2
        # A slice file with no mutants: BLOCKED.
        _, _, _, pr3 = classify([m for m in ms if m["path"] != "core/uds_session.c"], [])
        assert any("uds_session.c" in p and p.startswith("BLOCKED") for p in pr3), pr3
        # Missing database: BLOCKED.
        assert run(str(Path(d, "none.sqlite")), root, Path(d, "f"), eqf, None, None, "x") == 2
        # End to end: floor file parsed, outcomes written.
        fl = Path(d, "floor.tsv")
        fl.write_text("# key\tvalue\tnote\nscore_min\t80.0\t\nexecuted_min\t6\t\n")
        oj = Path(d, "o.json")
        with open(os.devnull, "w") as null:
            old, sys.stdout = sys.stdout, null
            try:
                rc = run(str(db), root, fl, eqf, None, str(oj), "abc")
            finally:
                sys.stdout = old
        assert rc == 0, rc
        got = json.loads(oj.read_text())["suites"][SUITE]
        assert got["outcome"] == "PASS" and got["executed"] == 6 and got["score_pct"] == 80.0, got
        assert Path(d, "survivors.tsv").read_text().count("\n") == 2
    print("self-test: PASS")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("db", nargs="?")
    ap.add_argument("--root", default=str(ROOT))
    ap.add_argument("--floor", default=str(DEFAULT_FLOOR))
    ap.add_argument("--equivalent", default=str(DEFAULT_EQUIV))
    ap.add_argument("--summary", default=os.environ.get("GITHUB_STEP_SUMMARY"))
    ap.add_argument("--outcomes")
    ap.add_argument("--commit", default="unknown")
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args()
    if a.self_test:
        return self_test()
    return run(a.db, Path(a.root), a.floor, a.equivalent, a.summary, a.outcomes, a.commit)


if __name__ == "__main__":
    sys.exit(main())
