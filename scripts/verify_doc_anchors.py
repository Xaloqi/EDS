#!/usr/bin/env python3
"""
verify_doc_anchors.py - links to a heading in the repo's Markdown must resolve on GitHub (#702).

Checks every tracked *.md file:
  - no "{#id}" after a heading or paragraph (GitHub prints it and creates no anchor);
  - every relative link with a fragment ("#x", "file.md#x") points at a heading
    slug or an explicit <a id="x"></a> in the target file.

Links to other repositories and to non-Markdown files are not checked.
Exit status 1 if anything fails.
"""
from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path
from urllib.parse import unquote

ROOT = Path(__file__).resolve().parent.parent

FENCE = re.compile(r"^\s*(```|~~~)")
HEADING = re.compile(r"^ {0,3}#{1,6}\s+(.*?)(?:\s+#+)?\s*$")
EXPLICIT = re.compile(r"<a\s+(?:id|name)=\"([^\"]+)\"")
LINK = re.compile(r"\]\(\s*<?([^()\s>]*#[^()\s>]*)>?(?:\s+\"[^\"]*\")?\s*\)")
CODE_SPAN = re.compile(r"(`+)(?:(?!\1).)+\1")
ATTR_ID = re.compile(r"\{#[A-Za-z0-9_-]+\}")


def slug(heading: str) -> str:
    """The anchor GitHub generates for a heading."""
    text = re.sub(r"!?\[([^\]]*)\]\([^)]*\)", r"\1", heading)  # links -> their text
    text = re.sub(r"<[^>`]+>(?=(?:[^`]*`[^`]*`)*[^`]*$)", "", text)  # HTML tags outside code
    text = text.replace("`", "").replace("*", "")
    text = text.strip().lower()
    text = re.sub(r"[^\w\- ]", "", text)
    return text.replace(" ", "-")


def prose_lines(path: Path):
    """(line number, line) for every line outside fenced code blocks."""
    fence = None
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        m = FENCE.match(line)
        if fence is None and m:
            fence = m.group(1)
        elif fence is not None:
            if m and m.group(1) == fence:
                fence = None
        else:
            yield number, line


def anchors(path: Path) -> set[str]:
    found: set[str] = set()
    seen: dict[str, int] = {}
    for _, line in prose_lines(path):
        found.update(EXPLICIT.findall(line))
        m = HEADING.match(line)
        if m:
            s = slug(m.group(1))
            n = seen.get(s, 0)
            seen[s] = n + 1
            found.add(s if n == 0 else f"{s}-{n}")
    return found


def main() -> int:
    listed = subprocess.run(["git", "ls-files", "-z", "*.md"], cwd=ROOT, check=True,
                            capture_output=True, text=True).stdout
    files = [ROOT / name for name in listed.split("\0") if name]
    cache: dict[Path, set[str]] = {}
    errors: list[str] = []
    checked = 0

    for path in files:
        rel = path.relative_to(ROOT)
        for number, line in prose_lines(path):
            bare = CODE_SPAN.sub("", line)
            if ATTR_ID.search(bare):
                errors.append(f"{rel}:{number}: {{#id}} is not supported by GitHub")
            for target in LINK.findall(bare):
                if "://" in target or target.startswith("mailto:"):
                    continue
                file_part, fragment = target.split("#", 1)
                dest = (path.parent / unquote(file_part)).resolve() if file_part else path
                if dest.suffix.lower() != ".md":
                    continue
                checked += 1
                if not dest.is_file():
                    errors.append(f"{rel}:{number}: {target}: file not found")
                    continue
                if dest not in cache:
                    cache[dest] = anchors(dest)
                if unquote(fragment) not in cache[dest]:
                    errors.append(f"{rel}:{number}: {target}: no such anchor")

    for e in errors:
        print(e)
    if not checked:
        print("no anchor links found: the check is broken")
        return 1
    print(f"{checked} anchor links in {len(files)} files, {len(errors)} problem(s)")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
