"""
tests/test_readme_service_list.py: the README's UDS service list must match the
service handlers in core/uds_services/ (EDS#833).

The README's "UDS stack" row names every SID the stack serves and says how many
there are; the architecture sketch repeats the count. Both have to agree with the files
core/uds_services/service_0x<SID>.c, so adding or removing a service without
touching the README fails here. (The deprecated --sovd row's "all 19 services"
describes that generated file's static list, not the stack, and is not checked.)
"""

from __future__ import annotations

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
README = (ROOT / "README.md").read_text(encoding="utf-8")


def _sids_in_code() -> set[str]:
    return {
        "0x" + p.stem.split("_0x", 1)[1].upper()
        for p in (ROOT / "core" / "uds_services").glob("service_0x*.c")
    }


def _readme_service_row() -> tuple[str, str]:
    m = re.search(r"^\| \*\*UDS stack\*\* \| (\d+) services: (.*?) · ", README, re.M)
    assert m, "README.md has no '| **UDS stack** | N services: <SIDs> · ...' row"
    return m.group(1), m.group(2)


def test_readme_lists_exactly_the_services_in_code():
    count, listed = _readme_service_row()
    in_readme = {"0x" + s.upper() for s in re.findall(r"0x([0-9A-Fa-f]{2})\b", listed)}
    in_code = _sids_in_code()
    assert in_readme == in_code, (
        f"README lists {sorted(in_readme)}; core/uds_services/ has {sorted(in_code)}. "
        f"Only in README: {sorted(in_readme - in_code)}; only in code: {sorted(in_code - in_readme)}"
    )
    assert int(count) == len(in_code), (
        f"README says {count} services, core/uds_services/ has {len(in_code)}"
    )


# Documents that state the stack's service count. CODEGEN_ARCHITECTURE.md and the README's
# deprecated --sovd row say "19" about the generated sovd_cda.json's static list, so they are
# not here.
COUNT_DOCS = (
    "README.md",
    "docs/ARCHITECTURE.md",
    "docs/INTEGRATION_GUIDE.md",
    "docs/TESTING_STRATEGY.md",
    "docs/AI_CONTEXT.md",
    "docs/llms.txt",
)
COUNT_RE = re.compile(
    r"\b(\d+) (?:implemented )?(?:UDS )?service handlers\b"
    r"|dispatcher — (\d+) SIDs"
    r"|\bof the (\d+) (?:implemented )?(?:UDS )?services\b"
    r"|\ball (\d+) services ×"
)


def test_docs_state_the_same_service_count():
    n = len(_sids_in_code())
    bad = []
    for rel in COUNT_DOCS:
        for m in COUNT_RE.finditer((ROOT / rel).read_text(encoding="utf-8")):
            found = int(next(g for g in m.groups() if g))
            if found != n:
                bad.append(f"{rel}: '{m.group(0)}'")
    assert not bad, f"core/uds_services/ has {n} handlers; stale counts: {bad}"


def test_architecture_sketch_service_count_agrees():
    n = len(_sids_in_code())
    found = [int(c) for c in re.findall(r"\b(\d+) service handlers\b", README)]
    assert found, "README no longer states 'N service handlers' (architecture sketch); update this test"
    assert all(c == n for c in found), f"README service counts {found}; core/uds_services/ has {n}"


def test_readme_example_count_matches_examples_dir():
    """README states how many ECU examples ship; an ECU example has a diagnostics_config.yaml."""
    n = len(list((ROOT / "examples").glob("*/diagnostics_config.yaml")))
    found = [int(c) for c in re.findall(r"\*\*ECU examples\*\* \| (\d+) in `examples/`", README)]
    found += [int(c) for c in re.findall(r"ardep\\_ecu \((\d+)\)", README)]
    assert len(found) == 2, "README no longer states the example count in both places; update this test"
    assert all(c == n for c in found), f"README example counts {found}; examples/ has {n} ECU examples"
    for d in (ROOT / "examples").glob("*/diagnostics_config.yaml"):
        assert d.parent.name.replace("_", "\\_") in README, f"README does not name examples/{d.parent.name}"
