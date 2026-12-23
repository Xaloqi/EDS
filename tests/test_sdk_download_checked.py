"""
tests/test_sdk_download_checked.py — every Zephyr SDK download in CI is checked
against a sha256 pinned in this repo (EDS#823).

`.github/actions/setup-zephyr-sdk/fetch-sdk.sh` downloads the minimal bundle and
the named toolchains, checks them against `sdk-<version>.sha256` next to it and
only then extracts them. These tests fail when the version CI uses has no pinned
sums, or when a workflow downloads from the sdk-ng releases some other way.
The weekly Zephyr-main job (`.github/zephyr-main/install-sdk.sh`) installs the
SDK 1.x that the tree it tests names, checked against that release's own
sha256.sum; it is the one other place allowed to download.
"""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ACTION = ROOT / ".github/actions/setup-zephyr-sdk"
ALLOWED = {ACTION / "fetch-sdk.sh", ROOT / ".github/zephyr-main/install-sdk.sh"}


def _ci_sdk_version():
    ci = (ROOT / ".github/workflows/ci.yml").read_text()
    return re.search(r'^\s*ZEPHYR_SDK_VERSION:\s*"([^"]+)"', ci, re.M).group(1)


def test_the_sdk_version_ci_uses_has_pinned_sums_for_every_file_it_fetches():
    v = _ci_sdk_version()
    sums = ACTION / f"sdk-{v}.sha256"
    assert sums.is_file(), f"no pinned sha256 for Zephyr SDK {v}: add {sums.name}"
    lines = sums.read_text().splitlines()
    names = []
    for line in lines:
        m = re.fullmatch(r"([0-9a-f]{64})  (\S+)", line)
        assert m, f"{sums.name}: not a sha256sum line: {line!r}"
        names.append(m.group(2))
    assert len(names) == len(set(names)), f"{sums.name} lists a file twice"
    for f in (f"zephyr-sdk-{v}_linux-x86_64_minimal.tar.xz",
              "toolchain_linux-x86_64_arm-zephyr-eabi.tar.xz",
              "toolchain_linux-x86_64_x86_64-zephyr-elf.tar.xz"):
        assert f in names, f"{sums.name} does not pin {f}"


def test_no_workflow_downloads_the_sdk_without_the_check():
    hits = []
    for p in list((ROOT / ".github").rglob("*.yml")) + list((ROOT / ".github").rglob("*.sh")) \
            + list((ROOT / "scripts").glob("*.sh")):
        if p in ALLOWED:
            continue
        for n, line in enumerate(p.read_text().splitlines(), 1):
            if line.lstrip().startswith("#"):
                continue
            if "sdk-ng/releases/download" in line or re.search(r"zephyr-sdk-\S*_minimal\.tar", line):
                hits.append(f"{p.relative_to(ROOT)}:{n}: {line.strip()}")
    assert not hits, "SDK downloaded outside fetch-sdk.sh:\n" + "\n".join(hits)


def test_the_action_and_the_doip_job_fetch_through_the_checked_script():
    action = (ACTION / "action.yml").read_text()
    assert 'fetch-sdk.sh" "${SDK_VER}" "${SDK_DIR}" arm-zephyr-eabi' in action
    ci = (ROOT / ".github/workflows/ci.yml").read_text()
    assert ('fetch-sdk.sh "${ZEPHYR_SDK_VERSION}" /opt/zephyr-sdk x86_64-zephyr-elf' in ci)


def test_fetch_script_checks_before_it_extracts():
    s = (ACTION / "fetch-sdk.sh").read_text()
    check = s.index("sha256sum -c --strict")
    assert check < s.index("tar -xf"), "fetch-sdk.sh extracts before the sha256 check"
    assert "set -euo pipefail" in s
