#!/usr/bin/env python3
"""Fail if CI fetches xaloqi-tester from PyPI or clones xaloqi-testlab-core per run (IDEA-085).

PyPI downloads of xaloqi-tester and clones of xaloqi-testlab-core are how we
count outside use. Our own CI must not add to them on every run, so:

  * every workflow installs the tester through .github/actions/xaloqi-tester,
    which keeps the pinned wheel in an actions/cache keyed on its version
    (PyPI is hit once per version, on a cache miss);
  * every workflow takes the core repo's files through
    .github/actions/testlab-core, a tag tarball in an actions/cache, never a
    `git clone` of the repo;
  * each use of the tester action pins a version (no floating install).

Only those two action files may name PyPI's xaloqi-tester or the core repo's URL.

Usage: verify_ci_tester_source.py [EDS_ROOT]
"""
import pathlib
import re
import sys

ACTIONS = {".github/actions/xaloqi-tester/action.yml",
           ".github/actions/testlab-core/action.yml"}

PIP_TESTER = re.compile(r"\bpip3?\s+(install|download)\b[^\n]*\bxaloqi-tester\b")
CORE_CLONE = re.compile(r"\bgit\s+clone\b[^\n]*(\\\s*\n\s*)?[^\n]*xaloqi-testlab-core")
USES_TESTER = re.compile(r"uses:\s*\./(?:EDS/)?\.github/actions/xaloqi-tester\s*$")


def main() -> int:
    root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else ".").resolve()
    files = sorted((root / ".github").rglob("*.yml"))
    errors = []
    for path in files:
        rel = path.relative_to(root).as_posix()
        if rel in ACTIONS:
            continue
        text = path.read_text(encoding="utf-8")
        for rx, what in ((PIP_TESTER, "pip installs xaloqi-tester from PyPI"),
                         (CORE_CLONE, "git clones xaloqi-testlab-core")):
            for m in rx.finditer(text):
                line = text.count("\n", 0, m.start()) + 1
                errors.append(f"{rel}:{line}: {what}; use .github/actions/"
                              f"{'xaloqi-tester' if rx is PIP_TESTER else 'testlab-core'}")
        lines = text.splitlines()
        for i, ln in enumerate(lines):
            if not USES_TESTER.search(ln):
                continue
            col = ln.index("uses:")  # the step's key column
            pinned = False
            for nxt in lines[i + 1:]:
                ind = len(nxt) - len(nxt.lstrip(" "))
                if nxt.strip() and (ind < col or nxt.lstrip().startswith("- ")):
                    break  # next step or out of this one
                pinned |= bool(re.match(r"\s*version:\s*\S", nxt))
            if not pinned:
                errors.append(f"{rel}:{i + 1}: xaloqi-tester action without a pinned version")
    for a in sorted(ACTIONS):
        if not (root / a).is_file():
            errors.append(f"{a}: missing")
    if errors:
        print("FAIL: CI would count as an outside user of xaloqi-tester / xaloqi-testlab-core:")
        for e in errors:
            print("  " + e)
        return 1
    print(f"OK: {len(files)} workflow/action files; tester and core come from the cached actions only")
    return 0


if __name__ == "__main__":
    sys.exit(main())
