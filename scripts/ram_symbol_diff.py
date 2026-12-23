#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""RAM-symbol diff of two Zephyr builds of the same example.  [EDS#683]

Lists the data/bss symbols (nm types b B d D) that only the second build has, or
that grew, largest first, with their sum. Used by scripts/auth_crypto_size_delta.sh
to say where the RAM delta of CONFIG_EDS_AUTH_CRYPTO_PSA goes.

  ram_symbol_diff.py <base-build-dir> <other-build-dir> [--top N]

nm is the build's own (CMAKE_NM in CMakeCache.txt). Symbol sizes come from the
ELF symbol table, so padding between symbols and sections is not seen; the table
therefore accounts for most of the delta, not necessarily all of it, and the
last line says how much is left.
"""
import argparse
import re
import subprocess
import sys


def cmake_nm(build):
    with open(f"{build}/CMakeCache.txt", encoding="utf-8") as f:
        m = re.search(r"^CMAKE_NM:[A-Z]*=(.+)$", f.read(), re.M)
    if not m:
        raise SystemExit(f"ram_symbol_diff: no CMAKE_NM in {build}/CMakeCache.txt")
    return m.group(1)


def ram_symbols(build):
    out = subprocess.run(
        [cmake_nm(build), "-S", "-C", f"{build}/zephyr/zephyr.elf"],
        check=True, capture_output=True, text=True,
    ).stdout
    syms = {}
    for line in out.splitlines():
        parts = line.split(None, 3)
        if len(parts) == 4 and parts[2] in ("b", "B", "d", "D"):
            syms[parts[3]] = syms.get(parts[3], 0) + int(parts[1], 16)
    return syms


def diff(base, other):
    rows = []
    for name, size in other.items():
        d = size - base.get(name, 0)
        if d != 0:
            rows.append((d, name, base.get(name, 0), size))
    shrunk = [r for r in rows if r[0] < 0]
    grown = sorted((r for r in rows if r[0] > 0), reverse=True)
    return grown, shrunk


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("base")
    ap.add_argument("other")
    ap.add_argument("--top", type=int, default=20)
    a = ap.parse_args(argv)
    grown, shrunk = diff(ram_symbols(a.base), ram_symbols(a.other))
    print("| symbol | base | other | delta |")
    print("|---|---|---|---|")
    for d, name, b, o in grown[: a.top]:
        print(f"| `{name}` | {b} | {o} | +{d} |")
    print(f"\nSymbols that grew or are new: {len(grown)}, sum +{sum(r[0] for r in grown)} B"
          f"; symbols that shrank: {len(shrunk)}, sum {sum(r[0] for r in shrunk)} B")
    return 0


if __name__ == "__main__":
    sys.exit(main())
