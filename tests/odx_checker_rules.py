# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""A checker for the part of the ODX checker rules our export can break.

ISO 22901-1:2008 Annex B lists numbered checker rules (error or warning) that
ODX data must satisfy. This module implements the ones whose elements our
export emits, each in our own words, named B<id>. It reads the files of a
PDX with the standard library only and returns (rule, message) pairs.

What this is not: a schema validation (the XSD of Annex C is not available to
us as a file) and not the full rule list: the rules about elements the export
never emits (flash, ECU-MEM, vehicle info, tables, MUX, ...) are not here, and
the extract of Annex B we worked from skips some ID ranges (21-34, 64-77,
93-105, 135-148, 176-189 and 231-237). See tests/test_odx_checker_rules.py.
"""
from __future__ import annotations

import re
import xml.etree.ElementTree as ET
from collections import Counter, defaultdict
from typing import Iterable

_XSI_TYPE = "{http://www.w3.org/2001/XMLSchema-instance}type"
_NUMERIC = {"A_INT32", "A_UINT32", "A_FLOAT32", "A_FLOAT64"}
_ORDERED = _NUMERIC | {"A_BYTEFIELD"}
_UNIT_ODX_STRINGS = {"A_ASCIISTRING", "A_UTF8STRING", "A_UNICODE2STRING"}
_NUM_PATTERN = {
    "A_INT32": re.compile(r"^[+-]?\d+$"),
    "A_UINT32": re.compile(r"^\+?\d+$"),
    "A_FLOAT32": re.compile(r"^[+-]?(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?$|^[+-]?(INF|NaN)$"),
    "A_FLOAT64": re.compile(r"^[+-]?(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?$|^[+-]?(INF|NaN)$"),
    "A_BYTEFIELD": re.compile(r"^([0-9A-Fa-f]{2})*$"),
}


def _text(el: ET.Element | None) -> str | None:
    return None if el is None or el.text is None else el.text.strip()


def _number(s: str | None):
    try:
        return float(s)  # type: ignore[arg-type]
    except (TypeError, ValueError):
        return None


def check_pdx_files(files: dict[str, bytes]) -> list[tuple[str, str]]:
    """files: name -> bytes of every .odx-* file of one PDX."""
    roots = {n: ET.fromstring(b) for n, b in files.items() if n.startswith(("odx", "ODX")) or ".odx" in n}
    out: list[tuple[str, str]] = []
    # SHORT-NAMEs that exist anywhere in the package, for the SNREF check.
    names = {_text(e) for r in roots.values() for e in r.iter("SHORT-NAME")}
    for fname, root in sorted(roots.items()):
        for rule, msg in _check_root(root, names):
            out.append((rule, f"{fname}: {msg}"))
    return out


def _check_root(root: ET.Element, names: set[str | None]) -> Iterable[tuple[str, str]]:
    # B224: every SNREF names an element that exists in the package.
    for el in root.iter():
        if el.tag.endswith("-SNREF") and el.get("SHORT-NAME") not in names:
            yield "B224", f"{el.tag} {el.get('SHORT-NAME')!r} refers to nothing"

    # B39: a diag layer hierarchy contains a protocol layer. The export puts
    # one PROTOCOL in its own file and the BASE-VARIANT has a PARENT-REF to it.
    for bv in root.iter("BASE-VARIANT"):
        if bv.find("PARENT-REFS/PARENT-REF") is None:
            yield "B39", f"BASE-VARIANT {_text(bv.find('SHORT-NAME'))} has no parent (no protocol layer)"

    # B41, B51-free: SERVICE-ID parameter at most once per request / response.
    for tag in ("REQUEST", "POS-RESPONSE", "NEG-RESPONSE", "GLOBAL-NEG-RESPONSE"):
        for el in root.iter(tag):
            n = sum(1 for p in el.iter("PARAM") if p.get("SEMANTIC") == "SERVICE-ID")
            if n > 1:
                yield "B41", f"{tag} {_text(el.find('SHORT-NAME'))} has {n} SERVICE-ID parameters"

    # DIAG-CODED-TYPE rules.
    for ct in root.iter("DIAG-CODED-TYPE"):
        base = ct.get("BASE-DATA-TYPE")
        kind = ct.get(_XSI_TYPE)
        # B42: IS-HIGHLOW-BYTE-ORDER is not for string/bytefield types, except a leading length type.
        if (base in {"A_BYTEFIELD", "A_ASCIISTRING", "A_UTF8STRING"}
                and ct.get("IS-HIGHLOW-BYTE-ORDER") is not None and kind != "LEADING-LENGTH-INFO-TYPE"):
            yield "B42", f"IS-HIGHLOW-BYTE-ORDER on {base}"
        # B12: MIN-LENGTH <= MAX-LENGTH.
        lo, hi = _number(_text(ct.find("MIN-LENGTH"))), _number(_text(ct.find("MAX-LENGTH")))
        if lo is not None and hi is not None and lo > hi:
            yield "B12", f"MIN-LENGTH {lo:g} > MAX-LENGTH {hi:g}"
        # B114: a numeric base type uses a standard or param-length-info length type.
        if base in _NUMERIC and kind not in (None, "STANDARD-LENGTH-TYPE", "PARAM-LENGTH-INFO-TYPE"):
            yield "B114", f"numeric {base} with length type {kind}"
        # B213: CONDENSED=true needs a BIT-MASK.
        if ct.get("CONDENSED") == "true" and ct.find("BIT-MASK") is None:
            yield "B213", "CONDENSED without BIT-MASK"
        # B214 (coded values): CODED-VALUE of the sibling parameter matches the base type.
    for param in root.iter("PARAM"):
        ct = param.find("DIAG-CODED-TYPE")
        cv = _text(param.find("CODED-VALUE"))
        if ct is not None and cv is not None:
            pat = _NUM_PATTERN.get(ct.get("BASE-DATA-TYPE", ""))
            if pat is not None and not pat.match(cv):
                yield "B214", f"CODED-VALUE {cv!r} is not a valid {ct.get('BASE-DATA-TYPE')}"

    # DATA-OBJECT-PROP rules (and the same type rules for DTC-DOP).
    for tag in ("DATA-OBJECT-PROP", "DTC-DOP"):
        for dop in root.iter(tag):
            nm = _text(dop.find("SHORT-NAME"))
            ct, pt = dop.find("DIAG-CODED-TYPE"), dop.find("PHYSICAL-TYPE")
            cbase = ct.get("BASE-DATA-TYPE") if ct is not None else None
            pbase = pt.get("BASE-DATA-TYPE") if pt is not None else None
            if tag == "DTC-DOP" and pbase != "A_UINT32":                        # B38
                yield "B38", f"DTC-DOP {nm}: physical type {pbase}, not A_UINT32"
            if pt is not None:
                if pt.get("DISPLAY-RADIX") is not None and pbase != "A_UINT32":   # B11
                    yield "B11", f"{nm}: DISPLAY-RADIX on {pbase}"
                if pt.find("PRECISION") is not None and pbase not in {"A_FLOAT32", "A_FLOAT64"}:
                    yield "B11", f"{nm}: PRECISION on {pbase}"
            cm = dop.find("COMPU-METHOD")
            cat = _text(cm.find("CATEGORY")) if cm is not None else None
            if cat == "IDENTICAL" and cbase and pbase:                             # B59
                same = cbase == pbase or (cbase in {"A_ASCIISTRING", "A_UTF8STRING"} and pbase == "A_UNICODE2STRING")
                if not same:
                    yield "B59", f"{nm}: IDENTICAL with coded {cbase} and physical {pbase}"
            if cat in {"LINEAR", "SCALE-LINEAR", "TAB-INTP", "RAT-FUNC", "SCALE-RAT-FUNC"}:  # B60
                for t, what in ((cbase, "internal"), (pbase, "physical")):
                    if t not in _NUMERIC:
                        yield "B60", f"{nm}: {cat} with {what} type {t}"
            if cat == "TEXTTABLE" and pbase != "A_UNICODE2STRING":                 # B61
                yield "B61", f"{nm}: TEXTTABLE with physical type {pbase}"
            if cat in {"LINEAR", "SCALE-LINEAR"} and cm is not None:               # B165
                for sc in cm.iter("COMPU-SCALE"):
                    nn = len(sc.findall("COMPU-RATIONAL-COEFFS/COMPU-NUMERATOR/V"))
                    nd = len(sc.findall("COMPU-RATIONAL-COEFFS/COMPU-DENOMINATOR/V"))
                    if nn not in (1, 2) or nd not in (0, 1):
                        yield "B165", f"{nm}: LINEAR with {nn} numerator and {nd} denominator values"
            if tag == "DTC-DOP":                                                    # B18
                tc = Counter(_text(d.find("TROUBLE-CODE")) for d in dop.iter("DTC"))
                for code, n in tc.items():
                    if n > 1:
                        yield "B18", f"DTC-DOP {nm}: TROUBLE-CODE {code} {n} times"

    # B122, B172: limits are ordered; equal limits are both CLOSED; a lone LOWER-LIMIT is CLOSED.
    for sc in root.iter():
        lo, hi = sc.find("LOWER-LIMIT"), sc.find("UPPER-LIMIT")
        if lo is None and hi is None:
            continue
        if lo is not None and hi is not None:
            a, b = _number(_text(lo)), _number(_text(hi))
            if a is not None and b is not None:
                if a > b:
                    yield "B122", f"{sc.tag}: LOWER-LIMIT {a:g} > UPPER-LIMIT {b:g}"
                elif a == b and (lo.get("INTERVAL-TYPE", "CLOSED") != "CLOSED" or hi.get("INTERVAL-TYPE", "CLOSED") != "CLOSED"):
                    yield "B122", f"{sc.tag}: equal limits {a:g} not CLOSED"
        elif lo is not None and sc.tag == "COMPU-SCALE" and lo.get("INTERVAL-TYPE", "CLOSED") != "CLOSED":
            yield "B172", "COMPU-SCALE: lone LOWER-LIMIT is not CLOSED"

    # B192: one STATE-CHART per SEMANTIC within a layer.
    for layer in root.iter("BASE-VARIANT"):
        sem = Counter(_text(c.find("SEMANTIC")) for c in layer.iter("STATE-CHART"))
        for s, n in sem.items():
            if n > 1:
                yield "B192", f"{n} STATE-CHARTs with SEMANTIC {s!r}"

    # B217: ENV-DATA SHORT-NAMEs are unique within an ENV-DATA-DESC.
    for desc in root.iter("ENV-DATA-DESC"):
        c = Counter(_text(e.find("SHORT-NAME")) for e in desc.iter("ENV-DATA"))
        for nm, n in c.items():
            if n > 1:
                yield "B217", f"ENV-DATA {nm} {n} times"

    # B56 (narrowed): the SHORT-NAME of a data object is unique within its kind in one layer.
    for tag in ("DIAG-SERVICE", "REQUEST", "POS-RESPONSE", "NEG-RESPONSE", "DATA-OBJECT-PROP",
                "DTC-DOP", "STRUCTURE", "END-OF-PDU-FIELD", "UNIT", "STATE-CHART"):
        seen: dict[str, int] = defaultdict(int)
        for el in root.iter(tag):
            seen[_text(el.find("SHORT-NAME")) or ""] += 1
        for nm, n in seen.items():
            if n > 1:
                yield "B56", f"{tag} SHORT-NAME {nm!r} {n} times"
    # B56 for PARAMs: unique within one parameter list.
    for plist in root.iter("PARAMS"):
        c = Counter(_text(p.find("SHORT-NAME")) for p in plist.findall("PARAM"))
        for nm, n in c.items():
            if n > 1:
                yield "B56", f"PARAM {nm!r} {n} times in one list"
