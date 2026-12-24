#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# fetch-sdk.sh <sdk version> <sdk dir> <toolchain> [<toolchain> ...]   [EDS#823]
#
# Downloads the Zephyr SDK minimal bundle and the named toolchains from the sdk-ng GitHub
# Release, checks each against the sha256 pinned in this directory (sdk-<version>.sha256),
# and only then extracts them into <sdk dir>. setup.sh skips the download of a toolchain
# whose directory already exists, so nothing it would fetch goes unchecked.
#
# The sums were read from the release's sha256.sum on 2026-12-23 and match a copy of the
# minimal bundle and arm toolchain downloaded earlier. They stop a changed or truncated
# download; they do not show what the release was built from (GHSA-hqx8-4cqp-7hxg, EDS#815).
# A version with no sdk-<version>.sha256 here fails: add its sums with the version bump.
set -euo pipefail
V=$1; DIR=$2; shift 2
SUMS="$(cd "$(dirname "$0")" && pwd)/sdk-${V}.sha256"
[ -f "$SUMS" ] || { echo "::error::no pinned sha256 for Zephyr SDK $V ($SUMS); add it with the version bump" >&2; exit 1; }
# SDK_BASE_URL is for testing this script against a local copy; the sums apply all the same.
BASE="${SDK_BASE_URL:-https://github.com/zephyrproject-rtos/sdk-ng/releases/download/v${V}}"
FILES=("zephyr-sdk-${V}_linux-x86_64_minimal.tar.xz")
for t in "$@"; do FILES+=("toolchain_linux-x86_64_${t}.tar.xz"); done
TMP=$(mktemp -d)
: > "$TMP/wanted.sum"
for f in "${FILES[@]}"; do
  n=$(grep -cE "^[0-9a-f]{64}  ${f//./\\.}\$" "$SUMS" || true)
  [ "$n" = 1 ] || { echo "::error::$SUMS must list $f exactly once (found $n)" >&2; exit 1; }
  grep -E "^[0-9a-f]{64}  ${f//./\\.}\$" "$SUMS" >> "$TMP/wanted.sum"
  echo "=== Downloading $f ==="
  wget -q "$BASE/$f" -O "$TMP/$f"
done
( cd "$TMP" && sha256sum -c --strict wanted.sum )
mkdir -p "$DIR"
tar -xf "$TMP/${FILES[0]}" --strip-components=1 -C "$DIR"
for f in "${FILES[@]:1}"; do tar -xf "$TMP/$f" -C "$DIR"; done
rm -rf "$TMP"
for t in "$@"; do [ -d "$DIR/$t" ] || { echo "::error::$DIR/$t missing after extraction" >&2; exit 1; }; done
[ -f "$DIR/setup.sh" ] || { echo "::error::setup.sh not found in $DIR" >&2; ls -la "$DIR" >&2; exit 1; }
