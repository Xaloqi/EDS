#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""Write or verify a release's evidence manifest, evidence.json  [EDS#835]

The manifest lists a release's evidence files with the SHA-256 and size of
each, and the EDS commit they come from. Its format is
schema/evidence.schema.json (Apache-2.0). The manifest does not judge a
result: the gate summary, the MISRA report and the other files hold their own.
It lets a reader check that the files they have are the ones the release
produced.

Write
  gen_evidence_manifest.py --version 1.38.0 --out DIR/evidence.json \\
      --gate-summary F --misra F --coverage F --mutation-floor F \\
      --conformance F [--conformance F ...] --sbom F --spdx F [--spdx F ...] \\
      --performance F [--commit SHA] [--repo DIR] [--base DIR]

  Every file must sit under the base directory (default: the directory of
  --out). The manifest stores each path relative to it, so the manifest and
  its files can be moved together, for example as the assets of a GitHub
  Release. Every kind is required: a manifest with a kind missing is not
  written.

  --commit defaults to HEAD of --repo (default: this repository). Three of the
  files are tracked in the repository: sbom.json, tests/mutation/floor.tsv and
  docs/PERFORMANCE.md. Each must be byte-for-byte the file at --commit, or
  nothing is written; this catches a PERFORMANCE.md from another checkout.

  generated_at is the current UTC time, or SOURCE_DATE_EPOCH when it is set,
  so two runs over the same files write the same bytes.

Verify
  gen_evidence_manifest.py --verify DIR/evidence.json [--base DIR]

  Checks the manifest against the schema when the jsonschema package is
  installed (otherwise says it did not), then hashes every listed file again.
  A file that is missing, has another size or another SHA-256 fails.

Exit: 0 written / verified, 1 verification failed, 2 bad input (nothing written).
"""
from __future__ import annotations

import argparse
import datetime as _dt
import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path, PurePosixPath

ROOT = Path(__file__).resolve().parent.parent
SCHEMA = ROOT / "schema" / "evidence.schema.json"
MANIFEST_VERSION = "1.0"
PRODUCT = "Xaloqi EDS"
GENERATOR = "EDS scripts/gen_evidence_manifest.py"

# kind -> (CLI option, may repeat, path in the EDS repository or None)
KINDS = {
    "gate_summary": ("--gate-summary", False, None),
    "misra_report": ("--misra", False, None),
    "coverage_report": ("--coverage", False, None),
    "mutation_floor": ("--mutation-floor", False, "tests/mutation/floor.tsv"),
    "conformance_results": ("--conformance", True, None),
    "sbom": ("--sbom", False, "sbom.json"),
    "spdx": ("--spdx", True, None),
    "performance": ("--performance", False, "docs/PERFORMANCE.md"),
}


class InputError(Exception):
    """Bad input: nothing is written (exit 2)."""


def sha256_of(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _git(repo: Path, *args: str, binary: bool = False):
    res = subprocess.run(["git", "-C", str(repo), *args], capture_output=True)
    if res.returncode != 0:
        raise InputError(f"git {' '.join(args)} in {repo}: "
                         f"{res.stderr.decode(errors='replace').strip()}")
    return res.stdout if binary else res.stdout.decode().strip()


def resolve_commit(repo: Path, commit: str | None) -> str:
    sha = _git(repo, "rev-parse", "--verify", f"{commit or 'HEAD'}^{{commit}}")
    if len(sha) != 40:
        raise InputError(f"commit {commit!r} did not resolve to a full SHA-1: {sha!r}")
    return sha


def generated_at() -> str:
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if epoch:
        try:
            t = _dt.datetime.fromtimestamp(int(epoch), _dt.timezone.utc)
        except ValueError:
            raise InputError(f"SOURCE_DATE_EPOCH is not an integer: {epoch!r}") from None
    else:
        t = _dt.datetime.now(_dt.timezone.utc)
    return t.strftime("%Y-%m-%dT%H:%M:%SZ")


def relative_path(path: Path, base: Path) -> str:
    """The path relative to base, POSIX form; refuse one outside base."""
    real = path.resolve()
    try:
        rel = real.relative_to(base.resolve())
    except ValueError:
        raise InputError(f"{path} is not under the base directory {base}") from None
    return PurePosixPath(*rel.parts).as_posix()


def build_manifest(files: dict[str, list[Path]], *, version: str, commit: str,
                   repo: Path, base: Path) -> dict:
    """files: kind -> list of paths. Returns the manifest dict."""
    entries = []
    seen = {}
    for kind, (opt, repeat, repo_path) in KINDS.items():
        paths = files.get(kind) or []
        if not paths:
            raise InputError(f"no {kind} file given ({opt}): every kind is required")
        if len(paths) > 1 and not repeat:
            raise InputError(f"{opt} given more than once")
        for p in paths:
            p = Path(p)
            if not p.is_file():
                raise InputError(f"{kind}: {p} is not a file")
            rel = relative_path(p, base)
            if rel in seen:
                raise InputError(f"{rel} is listed twice ({seen[rel]} and {kind})")
            seen[rel] = kind
            if repo_path is not None:
                at_commit = _git(repo, "show", f"{commit}:{repo_path}", binary=True)
                if p.read_bytes() != at_commit:
                    raise InputError(f"{kind}: {p} differs from {repo_path} at "
                                     f"{commit[:12]}; use the file from that commit")
            entries.append({"kind": kind, "path": rel, "sha256": sha256_of(p),
                            "size": p.stat().st_size})
    order = list(KINDS)
    entries.sort(key=lambda e: (order.index(e["kind"]), e["path"]))
    return {
        "manifest_version": MANIFEST_VERSION,
        "generator": GENERATOR,
        "product": PRODUCT,
        "version": version,
        "commit": commit,
        "generated_at": generated_at(),
        "evidence": entries,
    }


def schema_unchecked_reason() -> str | None:
    """Why the schema cannot be checked here, or None when it can.

    The schema is Draft 2020-12, which jsonschema validates from 4.0. A distro
    Python may carry 3.x (Ubuntu 22.04: 3.2.0); that is treated like no
    jsonschema at all, not a crash (EDS#853).
    """
    try:
        import jsonschema
    except ImportError:
        return "jsonschema is not installed"
    if not hasattr(jsonschema, "Draft202012Validator"):
        version = getattr(jsonschema, "__version__", "?")
        return f"jsonschema {version} cannot check Draft 2020-12 (needs 4.0 or later)"
    return None


def schema_errors(manifest: object) -> list[str] | None:
    """Schema errors, or None when the schema cannot be checked here."""
    if schema_unchecked_reason() is not None:
        return None
    import jsonschema
    schema = json.loads(SCHEMA.read_text(encoding="utf-8"))
    v = jsonschema.Draft202012Validator(schema)
    return [f"{'/'.join(str(x) for x in e.absolute_path) or '(top)'}: {e.message}"
            for e in sorted(v.iter_errors(manifest), key=lambda e: list(e.absolute_path))]


def dump(manifest: dict) -> str:
    return json.dumps(manifest, indent=2) + "\n"


def verify(manifest_path: Path, base: Path | None = None) -> list[str]:
    """Return the problems found; empty when every file matches."""
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as e:
        return [f"cannot read {manifest_path}: {e}"]
    base = base if base is not None else manifest_path.parent
    problems = []
    errs = schema_errors(manifest)
    if errs is None:
        print(f"note: {schema_unchecked_reason()}; the schema was not checked, the hashes are")
    else:
        problems += [f"schema: {e}" for e in errs]
    entries = manifest.get("evidence") if isinstance(manifest, dict) else None
    if not isinstance(entries, list):
        return problems + ["no evidence list"]
    for e in entries:
        try:
            rel, want_sha, want_size = e["path"], e["sha256"], e["size"]
        except (KeyError, TypeError):
            problems.append(f"malformed entry: {e!r}")
            continue
        pp = PurePosixPath(rel)
        if pp.is_absolute() or ".." in pp.parts:
            problems.append(f"{rel}: path leaves the base directory")
            continue
        p = base / Path(*pp.parts)
        if not p.is_file():
            problems.append(f"{rel}: missing")
            continue
        size = p.stat().st_size
        if size != want_size:
            problems.append(f"{rel}: size {size}, manifest says {want_size}")
            continue
        got = sha256_of(p)
        if got != want_sha:
            problems.append(f"{rel}: sha256 {got}, manifest says {want_sha}")
    return problems


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description="Write or verify a release's evidence.json (EDS#835).",
        formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    ap.add_argument("--verify", metavar="MANIFEST", type=Path,
                    help="verify MANIFEST instead of writing one")
    ap.add_argument("--out", type=Path, help="where to write evidence.json")
    ap.add_argument("--base", type=Path,
                    help="directory the paths are relative to (default: the manifest's)")
    ap.add_argument("--version", help="release version, e.g. 1.38.0")
    ap.add_argument("--commit", help="EDS commit (default: HEAD of --repo)")
    ap.add_argument("--repo", type=Path, default=ROOT,
                    help="EDS repository (default: this one)")
    for kind, (opt, repeat, _) in KINDS.items():
        ap.add_argument(opt, dest=kind, type=Path, action="append", metavar="FILE",
                        help=f"{kind} file" + (" (repeatable)" if repeat else ""))
    a = ap.parse_args(argv)

    if a.verify:
        problems = verify(a.verify, a.base)
        for p in problems:
            print(f"FAIL: {p}")
        if problems:
            print(f"FAIL: {a.verify}: {len(problems)} problem(s)")
            return 1
        n = len(json.loads(a.verify.read_text(encoding="utf-8"))["evidence"])
        print(f"PASS: {a.verify}: {n} files match")
        return 0

    try:
        if not a.out or not a.version:
            raise InputError("--out and --version are required to write a manifest")
        base = a.base if a.base is not None else a.out.parent
        commit = resolve_commit(a.repo, a.commit)
        manifest = build_manifest({k: getattr(a, k) for k in KINDS}, version=a.version,
                                  commit=commit, repo=a.repo, base=base)
        errs = schema_errors(manifest)
        if errs:
            raise InputError("the manifest does not match the schema: " + "; ".join(errs))
        if a.out.resolve() in {(base / e["path"]).resolve() for e in manifest["evidence"]}:
            raise InputError(f"--out {a.out} would overwrite an evidence file")
    except InputError as e:
        print(f"ERROR: {e}", file=sys.stderr)
        return 2
    a.out.parent.mkdir(parents=True, exist_ok=True)
    a.out.write_text(dump(manifest), encoding="utf-8")
    print(f"wrote {a.out}: {len(manifest['evidence'])} files, commit {commit[:12]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
