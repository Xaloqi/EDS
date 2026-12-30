#!/usr/bin/env python3
"""read_evidence.py [vX.Y.Z | latest] [--verify]: a release's evidence manifest.

Prints evidence.json of an EDS GitHub release: version, commit, and each
evidence file with its kind and sha256. --verify downloads each file and checks
its sha256. Schema: schema/evidence.schema.json (Apache-2.0).
"""
import hashlib
import json
import sys
import urllib.request

REPO = "Xaloqi/EDS"


def get(url: str) -> bytes:
    req = urllib.request.Request(url, headers={"User-Agent": "eds-agent-skill"})
    with urllib.request.urlopen(req, timeout=60) as r:
        return r.read()


def main() -> int:
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    tag = args[0] if args else "latest"
    if tag == "latest":
        tag = json.loads(get(f"https://api.github.com/repos/{REPO}/releases/latest"))["tag_name"]
    base = f"https://github.com/{REPO}/releases/download/{tag}"
    ev = json.loads(get(f"{base}/evidence.json"))
    print(f"{ev['product']} {ev['version']} (commit {ev['commit'][:12]}, generated {ev['generated_at']})")
    bad = 0
    for e in ev["evidence"]:
        line = f"  {e['kind']:<24} {e['path']:<48} {e['sha256'][:16]}…"
        if "--verify" in sys.argv:
            ok = hashlib.sha256(get(f"{base}/{e['path']}")).hexdigest() == e["sha256"]
            bad += not ok
            line += "  OK" if ok else "  SHA256 MISMATCH"
        print(line)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
