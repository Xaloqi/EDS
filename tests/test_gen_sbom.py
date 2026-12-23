"""
tests/test_gen_sbom.py — scripts/gen_sbom.py derives sbom.json's components[]
from the resolved west manifest and the modules the reference builds compile
against (EDS#794 follow-up, Evidence theme).

Runs on synthetic workspaces, so it needs neither west nor a Zephyr tree. The
check of the committed sbom.json against a real workspace is the CI gate in the
zephyr-stm32 job.
"""
from __future__ import annotations

import copy
import json
import re
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
import gen_sbom  # noqa: E402

REV_Z = "v3.7.0"
REV_HAL = "a" * 40
REV_MBED = "b" * 40

MANIFEST = f"""
manifest:
  projects:
  - name: zephyr
    url: https://github.com/zephyrproject-rtos/zephyr
    revision: {REV_Z}
  - name: hal_x
    url: https://github.com/zephyrproject-rtos/hal_x
    revision: {REV_HAL}
    path: modules/hal/x
  - name: other
    url: https://github.com/zephyrproject-rtos/other
    revision: {"c" * 40}
    path: modules/lib/other
  - name: mbedtls
    url: https://github.com/zephyrproject-rtos/mbedtls
    revision: {REV_MBED}
    path: modules/crypto/mbedtls
"""

INFO = {
    "west": {
        "zephyr": {"kind": "zephyr", "type": "framework", "license": "Apache-2.0",
                   "description": "RTOS"},
        "hal_x": {"kind": "linked", "type": "library", "license": "BSD-3-Clause",
                  "license_expression": "BSD-3-Clause AND Apache-2.0",
                  "description": "HAL", "website": "https://example.org/hal"},
        "mbedtls": {"kind": "optional", "type": "library", "license": "Apache-2.0",
                    "description": "crypto", "version": "3.6.0",
                    "version_for_revision": REV_MBED},
    },
    "external": [
        {"type": "framework", "bom-ref": "freertos-kernel@11.3.3", "name": "FreeRTOS-Kernel",
         "version": "11.3.3", "purl": "pkg:github/FreeRTOS/FreeRTOS-Kernel@V11.3.3",
         "scope": "optional"},
    ],
}

CI = '  FREERTOS_KERNEL_VERSION: "V11.3.3"\n'


@pytest.fixture
def ws(tmp_path):
    """A workspace + one build dir that compiles against hal_x only."""
    (tmp_path / "manifest.yml").write_text(MANIFEST)
    for p in ("modules/hal/x", "modules/lib/other", "modules/crypto/mbedtls", "EDS"):
        (tmp_path / p).mkdir(parents=True)
    b = tmp_path / "build"
    b.mkdir()
    mods = [("xaloqi-eds", "EDS"), ("hal_x", "modules/hal/x"),
            ("other", "modules/lib/other"), ("mbedtls", "modules/crypto/mbedtls")]
    (b / "zephyr_modules.txt").write_text(
        "".join(f'"{n}":"{tmp_path / p}":"${{CMAKE}}"\n' for n, p in mods))
    cc = [{"directory": str(b), "file": str(tmp_path / "EDS/main.c"),
           "command": f"gcc -I{tmp_path}/modules/hal/x/include -I{tmp_path}/EDS/core -c main.c"}]
    (b / "compile_commands.json").write_text(json.dumps(cc))
    (tmp_path / "info.json").write_text(json.dumps(INFO))
    (tmp_path / "ci.yml").write_text(CI)
    (tmp_path / "sbom.json").write_text(json.dumps({"bomFormat": "CycloneDX", "components": []}))
    return tmp_path


def derive(ws, info=None, ci=True):
    if info is not None:
        (ws / "info.json").write_text(json.dumps(info))
    return gen_sbom.derive(str(ws / "manifest.yml"), str(ws), [str(ws / "build")],
                           str(ws / "info.json"), str(ws / "ci.yml") if ci else None)


def test_components_are_zephyr_linked_optional_external_in_that_order(ws):
    comps = derive(ws)
    assert [c["name"] for c in comps] == ["zephyr", "hal_x", "mbedtls", "FreeRTOS-Kernel"]
    assert [c.get("scope") for c in comps] == ["required", "required", "optional", "optional"]


def test_zephyr_version_drops_the_v_and_purl_keeps_the_revision(ws):
    z = derive(ws)[0]
    assert z["version"] == "3.7.0"
    assert z["bom-ref"] == "zephyr@3.7.0"
    assert z["purl"] == f"pkg:github/zephyrproject-rtos/zephyr@{REV_Z}"


def test_linked_module_uses_resolved_revision_and_expression_licence(ws):
    h = derive(ws)[1]
    assert h["version"] == REV_HAL[:12]
    assert h["purl"] == f"pkg:github/zephyrproject-rtos/hal_x@{REV_HAL}"
    assert h["licenses"] == [{"expression": "BSD-3-Clause AND Apache-2.0"}]
    assert h["externalReferences"][0] == {"type": "website", "url": "https://example.org/hal"}
    assert h["externalReferences"][-1] == {"type": "vcs", "url": "https://github.com/zephyrproject-rtos/hal_x"}


def test_module_the_build_does_not_compile_against_is_left_out(ws):
    assert "other" not in [c["name"] for c in derive(ws)]


def test_eds_module_itself_is_not_a_component(ws):
    assert "xaloqi-eds" not in [c["name"] for c in derive(ws)]


def test_a_path_that_only_shares_a_prefix_is_not_linked(ws):
    cc = json.loads((ws / "build/compile_commands.json").read_text())
    cc[0]["command"] = f"gcc -I{ws}/modules/hal/xtra/include -c main.c"
    (ws / "build/compile_commands.json").write_text(json.dumps(cc))
    with pytest.raises(gen_sbom.SbomError, match="no build links it"):
        derive(ws)


def test_linked_module_without_an_info_entry_is_an_error(ws):
    info = copy.deepcopy(INFO)
    del info["west"]["hal_x"]
    with pytest.raises(gen_sbom.SbomError, match="hal_x is linked by a build"):
        derive(ws, info)


def test_info_entry_for_a_module_no_build_links_is_an_error(ws):
    info = copy.deepcopy(INFO)
    info["west"]["other"] = {"kind": "linked", "type": "library", "license": "MIT",
                             "description": "x"}
    with pytest.raises(gen_sbom.SbomError, match="other has a 'linked' entry but no build links it"):
        derive(ws, info)


def test_stated_version_must_belong_to_the_resolved_revision(ws):
    info = copy.deepcopy(INFO)
    info["west"]["mbedtls"]["version_for_revision"] = "d" * 40
    with pytest.raises(gen_sbom.SbomError, match="mbedtls: resolved revision"):
        derive(ws, info)


def test_optional_entry_missing_from_the_manifest_is_an_error(ws):
    info = copy.deepcopy(INFO)
    info["west"]["ghost"] = {"kind": "optional", "type": "library", "license": "MIT",
                             "description": "x"}
    with pytest.raises(gen_sbom.SbomError, match="ghost: optional entry"):
        derive(ws, info)


def test_freertos_version_must_match_ci_yml(ws):
    (ws / "ci.yml").write_text('  FREERTOS_KERNEL_VERSION: "V11.4.0"\n')
    with pytest.raises(gen_sbom.SbomError, match="does not match FREERTOS_KERNEL_VERSION V11.4.0"):
        derive(ws)


def test_ci_yml_without_the_freertos_variable_is_an_error(ws):
    (ws / "ci.yml").write_text("env: {}\n")
    with pytest.raises(gen_sbom.SbomError, match="FREERTOS_KERNEL_VERSION not found"):
        derive(ws)


def test_empty_module_list_is_an_error_not_an_empty_sbom(ws):
    (ws / "build/zephyr_modules.txt").write_text("")
    with pytest.raises(gen_sbom.SbomError, match="lists no module"):
        derive(ws)


def test_empty_compile_commands_is_an_error(ws):
    (ws / "build/compile_commands.json").write_text("[]")
    with pytest.raises(gen_sbom.SbomError, match="compile_commands.json is empty"):
        derive(ws)


def test_non_github_url_is_an_error(ws):
    (ws / "manifest.yml").write_text(MANIFEST.replace(
        "https://github.com/zephyrproject-rtos/hal_x", "https://example.org/hal_x"))
    with pytest.raises(gen_sbom.SbomError, match="not a GitHub URL"):
        derive(ws)


def test_github_slug_accepts_dot_git_and_trailing_slash():
    assert gen_sbom.github_slug("https://github.com/a/b.git") == "a/b"
    assert gen_sbom.github_slug("https://github.com/a/b/") == "a/b"


def run_cli(ws, *mode):
    return subprocess.run(
        [sys.executable, str(ROOT / "scripts/gen_sbom.py"),
         "--manifest", str(ws / "manifest.yml"), "--workspace", str(ws),
         "--build", str(ws / "build"), "--info", str(ws / "info.json"),
         "--sbom", str(ws / "sbom.json"), "--ci", str(ws / "ci.yml"), *mode],
        capture_output=True, text=True)


def test_check_fails_with_a_diff_then_write_then_check_passes(ws):
    r = run_cli(ws, "--check")
    assert r.returncode == 1
    assert "+++ sbom.json (derived)" in r.stderr and "hal_x" in r.stderr
    assert run_cli(ws, "--write").returncode == 0
    r = run_cli(ws, "--check")
    assert r.returncode == 0 and "OK" in r.stdout


def test_default_mode_is_check(ws):
    assert run_cli(ws).returncode == 1


def test_write_keeps_everything_but_components(ws):
    (ws / "sbom.json").write_text(json.dumps(
        {"bomFormat": "CycloneDX", "serialNumber": "urn:uuid:x", "components": []}))
    assert run_cli(ws, "--write").returncode == 0
    out = json.loads((ws / "sbom.json").read_text())
    assert out["serialNumber"] == "urn:uuid:x" and len(out["components"]) == 4


def test_a_hand_edited_component_fails_the_check(ws):
    run_cli(ws, "--write")
    s = json.loads((ws / "sbom.json").read_text())
    s["components"][0]["version"] = "9.9.9"
    (ws / "sbom.json").write_text(json.dumps(s, indent=2) + "\n")
    r = run_cli(ws, "--check")
    assert r.returncode == 1 and "9.9.9" in r.stderr


def test_derivation_error_exits_2_with_the_reason(ws):
    (ws / "ci.yml").write_text('  FREERTOS_KERNEL_VERSION: "V1"\n')
    r = run_cli(ws, "--check")
    assert r.returncode == 2 and "gen_sbom:" in r.stderr


# ---- the real files -------------------------------------------------------

def test_committed_info_file_has_the_pieces_the_generator_needs():
    info = json.loads((ROOT / "scripts/sbom_components.json").read_text())
    kinds = [i["kind"] for i in info["west"].values()]
    assert kinds.count("zephyr") == 1
    for name, i in info["west"].items():
        assert i["description"] and i["type"], name
        assert i.get("license") or i.get("license_expression"), name


def test_committed_sbom_is_cyclonedx_with_unique_bom_refs():
    sbom = json.loads((ROOT / "sbom.json").read_text())
    refs = [c["bom-ref"] for c in sbom["components"]]
    assert len(refs) == len(set(refs))
    assert sbom["components"][0]["name"] == "zephyr"


def test_committed_zephyr_version_is_the_one_west_yml_pins():
    # The pin is a release tag (v3.7.2) or, when a fix is only on the LTS branch, a full
    # commit id (SECURITY.md). A commit's version is the `git describe` form stated in
    # sbom_components.json for exactly that commit.
    pinned = re.search(r"^\s*revision:\s*(v[\d.]+|[0-9a-f]{40})\s*$",
                       (ROOT / "west.yml").read_text(), re.M).group(1)
    sbom = json.loads((ROOT / "sbom.json").read_text())
    z = sbom["components"][0]
    assert z["name"] == "zephyr" and z["purl"].endswith("@" + pinned)
    if pinned.startswith("v"):
        assert z["version"] == pinned[1:]
    else:
        info = json.loads((ROOT / "scripts/sbom_components.json").read_text())
        stated = [v for v in info["west"].values() if v.get("kind") == "zephyr"]
        assert len(stated) == 1 and stated[0]["version_for_revision"] == pinned
        assert z["version"] == stated[0]["version"]
        assert re.fullmatch(r"\d+\.\d+\.\d+(-rc\d+)?-\d+-g" + pinned[:11], z["version"])


def test_release_workflow_builds_with_the_sdk_version_ci_uses():
    pat = r'ZEPHYR_SDK_VERSION:\s*"([^"]+)"'
    ci = re.search(pat, (ROOT / ".github/workflows/ci.yml").read_text()).group(1)
    rel = re.search(pat, (ROOT / ".github/workflows/release.yml").read_text()).group(1)
    assert ci == rel


def _publish(*args):
    return subprocess.run(["bash", str(ROOT / "scripts/ci_publish_release.sh"), *args],
                          capture_output=True, text=True)


def test_publish_script_refuses_a_missing_attachment_before_touching_github(tmp_path):
    r = _publish("v1.0.0", "--attach", str(tmp_path / "nope.tar.gz"))
    assert r.returncode == 2 and "missing or empty" in r.stderr


def test_publish_script_refuses_attach_without_files():
    r = _publish("v1.0.0", "--attach")
    assert r.returncode == 2 and "needs at least one file" in r.stderr


def test_publish_script_refuses_a_stray_argument():
    r = _publish("v1.0.0", "bogus")
    assert r.returncode == 2 and "unexpected argument" in r.stderr
