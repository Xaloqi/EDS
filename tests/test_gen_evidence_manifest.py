# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""scripts/gen_evidence_manifest.py and schema/evidence.schema.json (EDS#835).

Runs on a synthetic release directory and a throwaway git repository, so it
needs no gate run. Covers: the schema file, a written manifest validating
against it, determinism, the repository-file check, and verification: an
untouched release passes, a tampered, truncated or missing file fails, and so
does a manifest whose hash was edited.
"""
from __future__ import annotations

import copy
import hashlib
import importlib.util
import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "scripts" / "gen_evidence_manifest.py"
SCHEMA_PATH = ROOT / "schema" / "evidence.schema.json"
sys.path.insert(0, str(ROOT / "scripts"))
import gen_evidence_manifest as gem  # noqa: E402

_HAVE_JSONSCHEMA = importlib.util.find_spec("jsonschema") is not None
needs_jsonschema = pytest.mark.skipif(not _HAVE_JSONSCHEMA, reason="jsonschema not installed")

REPO_FILES = {
    "sbom.json": '{"bomFormat": "CycloneDX"}\n',
    "tests/mutation/floor.tsv": "score_min\t99.4\nexecuted_min\t552\n",
    "docs/PERFORMANCE.md": "# Performance\n\n0x37 1.57 ms\n",
}
DIST_FILES = {
    "gate-summary.txt": "Gate 1 ... 7b: PASS\n",
    "misra_report.json": '{"open_violations": 0}\n',
    "coverage/filtered.info": "SF:core/uds_safety.c\nend_of_record\n",
    "conformance/isotp.log": "test_isotp_conformance_vectors PASS\n",
    "conformance/doip.log": "test_doip_conformance_vectors PASS\n",
    "spdx/eds-basic_ecu-spdx.tar.gz": "spdx a",
    "spdx/eds-basic_ecu_doip-spdx.tar.gz": "spdx b",
}


def test_jsonschema_is_installed_in_ci() -> None:
    if os.environ.get("CI") and not _HAVE_JSONSCHEMA:
        pytest.fail("jsonschema is not installed: add it to the CI pip install line")


def _run(*args: str, env: dict | None = None) -> subprocess.CompletedProcess:
    return subprocess.run([sys.executable, str(SCRIPT), *args], capture_output=True,
                          text=True, env={**os.environ, **(env or {})})


@pytest.fixture
def release(tmp_path: Path) -> dict:
    """A git repo holding the tracked files, and a dist dir with all the
    evidence copied in, the way a release build would lay it out."""
    repo = tmp_path / "eds"
    for rel, text in REPO_FILES.items():
        (repo / rel).parent.mkdir(parents=True, exist_ok=True)
        (repo / rel).write_text(text)
    g = ["git", "-C", str(repo), "-c", "user.name=t", "-c", "user.email=t@t",
         "-c", "commit.gpgsign=false"]
    subprocess.run(["git", "init", "-q", str(repo)], check=True)
    subprocess.run(g + ["add", "."], check=True)
    subprocess.run(g + ["commit", "-q", "-m", "x"], check=True)
    commit = subprocess.run(g + ["rev-parse", "HEAD"], check=True, capture_output=True,
                            text=True).stdout.strip()
    dist = tmp_path / "dist"
    for rel, text in {**DIST_FILES, **REPO_FILES}.items():
        (dist / rel).parent.mkdir(parents=True, exist_ok=True)
        (dist / rel).write_text(text)
    args = ["--version", "1.38.0", "--repo", str(repo), "--out", str(dist / "evidence.json"),
            "--gate-summary", str(dist / "gate-summary.txt"),
            "--misra", str(dist / "misra_report.json"),
            "--coverage", str(dist / "coverage/filtered.info"),
            "--mutation-floor", str(dist / "tests/mutation/floor.tsv"),
            "--conformance", str(dist / "conformance/isotp.log"),
            "--conformance", str(dist / "conformance/doip.log"),
            "--sbom", str(dist / "sbom.json"),
            "--spdx", str(dist / "spdx/eds-basic_ecu-spdx.tar.gz"),
            "--spdx", str(dist / "spdx/eds-basic_ecu_doip-spdx.tar.gz"),
            "--performance", str(dist / "docs/PERFORMANCE.md")]
    return {"repo": repo, "dist": dist, "commit": commit, "args": args,
            "manifest": dist / "evidence.json"}


def _write(release: dict, *extra: str, env: dict | None = None) -> dict:
    r = _run(*release["args"], *extra, env={"SOURCE_DATE_EPOCH": "1798761600", **(env or {})})
    assert r.returncode == 0, r.stdout + r.stderr
    return json.loads(release["manifest"].read_text())


def _verify(release: dict, *extra: str) -> subprocess.CompletedProcess:
    return _run("--verify", str(release["manifest"]), *extra)


def _schema() -> dict:
    return json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))


def _strict_validate(manifest: dict) -> None:
    """Strict: additionalProperties false, so an undocumented key fails here
    while the published schema stays open for 1.x readers."""
    import jsonschema
    s = copy.deepcopy(_schema())
    s["additionalProperties"] = False
    s["$defs"]["entry"]["additionalProperties"] = False
    jsonschema.Draft202012Validator(s).validate(manifest)


# ── the schema file ──────────────────────────────────────────────────────────

@needs_jsonschema
def test_schema_is_valid_2020_12() -> None:
    import jsonschema
    s = _schema()
    assert s["$schema"] == "https://json-schema.org/draft/2020-12/schema"
    jsonschema.Draft202012Validator.check_schema(s)


def test_schema_is_licensed_apache_and_says_so() -> None:
    assert "SPDX-License-Identifier: Apache-2.0" in _schema()["$comment"]


def test_schema_and_script_name_the_same_kinds() -> None:
    s = _schema()
    assert s["$defs"]["kind"]["enum"] == list(gem.KINDS)
    required = [c["contains"]["properties"]["kind"]["const"]
                for c in s["properties"]["evidence"]["allOf"]]
    assert required == list(gem.KINDS)


def test_every_schema_property_is_described() -> None:
    s = _schema()
    for name, prop in s["properties"].items():
        assert prop.get("description"), name
    for name, prop in s["$defs"]["entry"]["properties"].items():
        assert prop.get("description") or "$ref" in prop, name


# ── writing ──────────────────────────────────────────────────────────────────

@needs_jsonschema
def test_written_manifest_is_schema_valid(release: dict) -> None:
    m = _write(release)
    _strict_validate(m)
    assert m["commit"] == release["commit"]
    assert m["version"] == "1.38.0"
    assert m["generated_at"] == "2027-01-01T00:00:00Z"


def test_hashes_sizes_and_paths_match_the_files(release: dict) -> None:
    m = _write(release)
    import hashlib
    paths = []
    for e in m["evidence"]:
        data = (release["dist"] / e["path"]).read_bytes()
        assert e["sha256"] == hashlib.sha256(data).hexdigest(), e["path"]
        assert e["size"] == len(data)
        paths.append(e["path"])
    assert sorted(paths) == sorted({**DIST_FILES, **REPO_FILES})
    kinds = [e["kind"] for e in m["evidence"]]
    assert kinds == sorted(kinds, key=list(gem.KINDS).index)
    assert kinds.count("spdx") == 2 and kinds.count("conformance_results") == 2


def test_same_files_same_bytes(release: dict) -> None:
    _write(release)
    first = release["manifest"].read_bytes()
    release["manifest"].unlink()
    _write(release)
    assert release["manifest"].read_bytes() == first


@pytest.mark.parametrize("opt", [o for o, _, _ in gem.KINDS.values()])
def test_a_missing_kind_writes_nothing(release: dict, opt: str) -> None:
    args, out = [], release["args"]
    i = 0
    while i < len(out):
        if out[i] == opt:
            i += 2
            continue
        args.append(out[i])
        i += 1
    r = _run(*args)
    assert r.returncode == 2
    assert "every kind is required" in r.stderr
    assert not release["manifest"].exists()


def test_single_kind_given_twice_is_refused(release: dict) -> None:
    r = _run(*release["args"], "--misra", str(release["dist"] / "gate-summary.txt"))
    assert r.returncode == 2 and "more than once" in r.stderr


def test_file_outside_base_is_refused(release: dict, tmp_path: Path) -> None:
    stray = tmp_path / "elsewhere.txt"
    stray.write_text("x")
    args = list(release["args"])
    args[args.index("--gate-summary") + 1] = str(stray)
    r = _run(*args)
    assert r.returncode == 2 and "not under the base directory" in r.stderr


def test_performance_from_another_commit_is_refused(release: dict) -> None:
    (release["dist"] / "docs/PERFORMANCE.md").write_text("# Performance\n\nstale\n")
    r = _run(*release["args"])
    assert r.returncode == 2
    assert "differs from docs/PERFORMANCE.md" in r.stderr
    assert not release["manifest"].exists()


def test_explicit_commit_is_resolved_to_full_sha(release: dict) -> None:
    m = _write(release, "--commit", release["commit"][:10])
    assert m["commit"] == release["commit"]


def test_unknown_commit_is_refused(release: dict) -> None:
    r = _run(*release["args"], "--commit", "f" * 40)
    assert r.returncode == 2


# ── verifying ────────────────────────────────────────────────────────────────

def test_untouched_release_verifies(release: dict) -> None:
    _write(release)
    r = _verify(release)
    assert r.returncode == 0, r.stdout
    assert f"{len(DIST_FILES) + len(REPO_FILES)} files match" in r.stdout


def test_tampered_file_fails_verification(release: dict) -> None:
    # The fail-first case of EDS#835: same size, one byte changed.
    _write(release)
    p = release["dist"] / "misra_report.json"
    data = bytearray(p.read_bytes())
    data[-3] ^= 0x01
    p.write_bytes(bytes(data))
    r = _verify(release)
    assert r.returncode == 1
    assert "misra_report.json: sha256" in r.stdout


def test_truncated_file_fails_verification(release: dict) -> None:
    _write(release)
    (release["dist"] / "docs/PERFORMANCE.md").write_text("# Performance\n")
    r = _verify(release)
    assert r.returncode == 1 and "docs/PERFORMANCE.md: size" in r.stdout


def test_missing_file_fails_verification(release: dict) -> None:
    _write(release)
    (release["dist"] / "spdx/eds-basic_ecu-spdx.tar.gz").unlink()
    r = _verify(release)
    assert r.returncode == 1 and "eds-basic_ecu-spdx.tar.gz: missing" in r.stdout


def test_edited_manifest_hash_fails_verification(release: dict) -> None:
    m = _write(release)
    m["evidence"][0]["sha256"] = "0" * 64
    release["manifest"].write_text(json.dumps(m))
    assert _verify(release).returncode == 1


@needs_jsonschema
def test_manifest_with_a_kind_removed_fails_the_schema(release: dict) -> None:
    m = _write(release)
    m["evidence"] = [e for e in m["evidence"] if e["kind"] != "performance"]
    release["manifest"].write_text(json.dumps(m))
    r = _verify(release)
    assert r.returncode == 1 and "schema:" in r.stdout


def test_path_escaping_base_fails_verification(release: dict) -> None:
    m = _write(release)
    m["evidence"][0]["path"] = "../eds/sbom.json"
    release["manifest"].write_text(json.dumps(m))
    r = _verify(release)
    assert r.returncode == 1 and "leaves the base directory" in r.stdout


def test_moved_release_verifies_with_base(release: dict, tmp_path: Path) -> None:
    _write(release)
    moved = tmp_path / "downloaded"
    release["dist"].rename(moved)
    r = _run("--verify", str(moved / "evidence.json"))
    assert r.returncode == 0, r.stdout


def test_old_jsonschema_skips_the_schema_check_instead_of_crashing(tmp_path, monkeypatch) -> None:
    # EDS#853: jsonschema 3.x (Ubuntu 22.04's python3-jsonschema) has no
    # Draft202012Validator. Treat it like no jsonschema: a note, hashes still checked.
    import types
    old = types.ModuleType("jsonschema")
    old.__version__ = "3.2.0"
    monkeypatch.setitem(sys.modules, "jsonschema", old)
    (tmp_path / "a.txt").write_text("a")
    m = tmp_path / "evidence.json"
    m.write_text(json.dumps({"evidence": [{"kind": "sbom", "path": "a.txt", "size": 1,
                                           "sha256": hashlib.sha256(b"a").hexdigest()}]}))
    assert gem.verify(m) == []
    assert gem.schema_errors({"evidence": []}) is None
    assert gem.schema_unchecked_reason() == "jsonschema 3.2.0 cannot check Draft 2020-12 (needs 4.0 or later)"
    (tmp_path / "a.txt").write_text("b")
    assert any("sha256" in p for p in gem.verify(m))
