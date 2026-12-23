#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Generate (or check) the components[] list of sbom.json.  [EDS#794 follow-up]

sbom.json was written by hand, and a hand-written list drifts: EDS#794 found
FreeRTOS-Kernel stated at one version and built at another. This script derives
everything a build can state, and the release gate fails when the committed file
differs from the derivation.

Inputs
  --manifest FILE   `west manifest --resolve` output of the workspace (resolved
                    revisions of every project, Zephyr's imports included)
  --workspace DIR   the west workspace root (module paths are relative to it)
  --build DIR       a build directory; repeatable. Its zephyr_modules.txt names
                    the modules; a module counts as linked when a compile
                    command of that build refers to its directory
  --info FILE       scripts/sbom_components.json (licence, description, and the
                    versions a manifest cannot state)
  --sbom FILE       the sbom.json to compare with / rewrite
  --ci FILE         .github/workflows/ci.yml (FREERTOS_KERNEL_VERSION must match
                    the FreeRTOS-Kernel component)

Modes: `--check` (default) exits 1 with a diff when sbom.json differs;
`--write` rewrites components[] and leaves the rest of the file alone.

Only components[] is derived. The timestamp, serial number and the firmware's own
metadata stay hand-kept; the release bump owns them.
"""
import argparse
import difflib
import json
import os
import re
import sys

import yaml


class SbomError(Exception):
    pass


def read_modules(build_dir):
    """[(name, path)] from build/zephyr_modules.txt: "name":"path":"cmake"."""
    out = []
    with open(os.path.join(build_dir, "zephyr_modules.txt"), encoding="utf-8") as f:
        for line in f:
            parts = line.rstrip("\n").split('":"')
            if len(parts) < 2:
                continue
            out.append((parts[0].strip('"'), parts[1].rstrip('"')))
    if not out:
        raise SbomError(f"{build_dir}: zephyr_modules.txt lists no module")
    return out


def linked_module_paths(build_dir):
    """Module directories that a compile command of the build refers to."""
    with open(os.path.join(build_dir, "compile_commands.json"), encoding="utf-8") as f:
        commands = json.load(f)
    if not commands:
        raise SbomError(f"{build_dir}: compile_commands.json is empty")
    blob = "\n".join(
        c.get("command", "") + " " + " ".join(c.get("arguments", [])) + " " + c.get("file", "")
        for c in commands
    )
    linked = set()
    for _name, path in read_modules(build_dir):
        p = os.path.realpath(path)
        if re.search(re.escape(p) + r"(?=[/\s\"'])", blob):
            linked.add(p)
    return linked


def load_projects(manifest_file, workspace):
    """{realpath: project dict} from a resolved manifest."""
    with open(manifest_file, encoding="utf-8") as f:
        data = yaml.safe_load(f)
    projects = {}
    for p in data["manifest"]["projects"]:
        path = p.get("path", p["name"])
        projects[os.path.realpath(os.path.join(workspace, path))] = p
    return projects


def github_slug(url):
    m = re.match(r"https://github\.com/([^/]+/[^/]+?)(?:\.git)?/?$", url)
    if not m:
        raise SbomError(f"not a GitHub URL, cannot form a purl: {url}")
    return m.group(1)


def west_component(project, info, scope):
    name, rev, url = project["name"], project["revision"], project["url"]
    slug = github_slug(url)
    if "version" in info:
        if info.get("version_for_revision") != rev:
            raise SbomError(
                f"{name}: resolved revision {rev} differs from the one its stated version "
                f"{info['version']} was read at ({info.get('version_for_revision')}); "
                f"re-read the version and update scripts/sbom_components.json"
            )
        version = info["version"]
    elif info.get("kind") == "zephyr":
        version = rev[1:] if re.fullmatch(r"v\d[\w.\-]*", rev) else rev
    else:
        version = rev[:12]
    if info.get("license_expression"):
        lic = [{"expression": info["license_expression"]}]
    else:
        lic = [{"license": {"id": info["license"]}}]
    refs = []
    if info.get("website"):
        refs.append({"type": "website", "url": info["website"]})
    refs.append({"type": "vcs", "url": url})
    purl_ref = rev if not info.get("purl_tag") else info["purl_tag"]
    return {
        "type": info["type"],
        "bom-ref": f"{name}@{version}",
        "name": name,
        "version": version,
        "description": info["description"],
        "licenses": lic,
        "purl": f"pkg:github/{slug}@{purl_ref}",
        "scope": scope,
        "externalReferences": refs,
    }


def derive(manifest_file, workspace, builds, info_file, ci_file=None):
    with open(info_file, encoding="utf-8") as f:
        info = json.load(f)
    projects = load_projects(manifest_file, workspace)
    by_name = {p["name"]: p for p in projects.values()}

    zephyr_info = [(n, i) for n, i in info["west"].items() if i["kind"] == "zephyr"]
    if len(zephyr_info) != 1:
        raise SbomError("sbom_components.json needs exactly one entry of kind zephyr")
    zname, zinfo = zephyr_info[0]
    components = [west_component(by_name[zname], zinfo, "required")]

    linked = set()
    known = set()
    for b in builds:
        linked |= linked_module_paths(b)
        known |= {os.path.realpath(p) for _n, p in read_modules(b)}
    linked = {p for p in linked if p in projects}   # drops the EDS module itself
    seen = {zname}
    for path in sorted(linked, key=lambda p: projects[p]["name"]):
        proj = projects[path]
        n = proj["name"]
        if n not in info["west"] or info["west"][n]["kind"] != "linked":
            raise SbomError(
                f"{n} is linked by a build but scripts/sbom_components.json has no "
                f"'linked' entry for it: add its licence and description"
            )
        components.append(west_component(proj, info["west"][n], "required"))
        seen.add(n)
    for n, i in sorted(info["west"].items()):
        if i["kind"] == "linked" and n not in seen:
            raise SbomError(
                f"{n} has a 'linked' entry but no build links it; remove it, or make it 'optional'"
            )
    for n, i in sorted(info["west"].items()):
        if i["kind"] == "optional":
            if n not in by_name:
                raise SbomError(f"{n}: optional entry, but the manifest has no such project")
            components.append(west_component(by_name[n], i, "optional"))
    components.extend(info["external"])

    if ci_file:
        with open(ci_file, encoding="utf-8") as f:
            m = re.search(r'^\s*FREERTOS_KERNEL_VERSION:\s*"([^"]+)"', f.read(), re.M)
        if not m:
            raise SbomError(f"{ci_file}: FREERTOS_KERNEL_VERSION not found")
        fr = [c for c in components if c["name"] == "FreeRTOS-Kernel"]
        if len(fr) != 1 or fr[0]["purl"].split("@")[-1] != m.group(1):
            raise SbomError(
                f"FreeRTOS-Kernel in sbom_components.json does not match "
                f"FREERTOS_KERNEL_VERSION {m.group(1)} in ci.yml"
            )
    names = [c["bom-ref"] for c in components]
    if len(set(names)) != len(names):
        raise SbomError("duplicate bom-ref in derived components")
    return components


def render(sbom, components):
    sbom = dict(sbom)
    sbom["components"] = components
    return json.dumps(sbom, indent=2, ensure_ascii=False) + "\n"


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--manifest", required=True)
    ap.add_argument("--workspace", required=True)
    ap.add_argument("--build", action="append", required=True)
    ap.add_argument("--info", required=True)
    ap.add_argument("--sbom", required=True)
    ap.add_argument("--ci")
    g = ap.add_mutually_exclusive_group()
    g.add_argument("--check", action="store_true")
    g.add_argument("--write", action="store_true")
    a = ap.parse_args(argv)
    try:
        comps = derive(a.manifest, a.workspace, a.build, a.info, a.ci)
    except SbomError as e:
        print(f"gen_sbom: {e}", file=sys.stderr)
        return 2
    with open(a.sbom, encoding="utf-8") as f:
        current_text = f.read()
    new_text = render(json.loads(current_text), comps)
    if a.write:
        with open(a.sbom, "w", encoding="utf-8") as f:
            f.write(new_text)
        print(f"gen_sbom: wrote {len(comps)} components to {a.sbom}")
        return 0
    if new_text == current_text:
        print(f"gen_sbom: OK, {a.sbom} matches the {len(comps)} derived components")
        return 0
    sys.stderr.writelines(
        difflib.unified_diff(
            current_text.splitlines(True), new_text.splitlines(True),
            "sbom.json (committed)", "sbom.json (derived)",
        )
    )
    print("gen_sbom: sbom.json differs from the derivation; run with --write and review",
          file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
