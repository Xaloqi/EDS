#!/usr/bin/env python3
"""Fail if a production build exports or declares a test-only accessor (EDS#599).

Twelve functions are called by nothing but tests/. They are compiled and
declared only under EDS_TEST_HOOKS, which the test and harness builds define
and no production build does. Rule: a production build is one WITHOUT
EDS_TEST_HOOKS (and without UNIT_TEST, which is a separate switch).

For the six sources that hold them:
  * compiled without EDS_TEST_HOOKS, no object defines any of the twelve, and a
    translation unit that includes their headers can declare a variable of each
    name (it could not if a header still declared the function);
  * compiled with -DEDS_TEST_HOOKS=1, all twelve are defined and declared, so
    the check above is not vacuous.

It checks the race-point hook the same way (EDS#197): core/eds_race_point.h
expands EDS_RACE_POINT(id) to nothing without UNIT_TEST (host tests) or
EDS_RACE_POINTS (the RTOS selftest builds). A probe that uses the macro must
reference eds_race_point_hook with either and with neither not at all; a
production build with EDS_RACE_POINTS, and a build that defines EDS_RACE_POINT
itself, must stop at the header's #error. UNIT_TEST stays host-only: no
firmware build file (examples/, cmake/, tests/zephyr_*, tests/freertos_*)
may define it.

Usage: verify_no_test_hooks.py [EDS_ROOT]
"""
import pathlib
import re
import subprocess
import sys
import tempfile

SOURCES = [
    "core/uds_safety.c",
    "core/uds_security_algo.c",
    "core/uds_server.c",
    "core/uds_session.c",
    "core/uds_session_stats.c",
    "transport/isotp.c",
]
HEADERS = [
    "uds_safety.h", "uds_security_algo.h", "uds_server.h", "uds_session.h",
    "uds_session_stats.h", "isotp.h",
]
TEST_ONLY = [
    "isotp_reset",
    "uds_safety_check_service_in_session",
    "uds_safety_reset_counters",
    "uds_security_algo_derive_key",
    "uds_security_algo_get_sequence",
    "uds_server_get_counters",
    "uds_server_pending_active",
    "uds_session_is_default",
    "uds_session_stats_get",
    "uds_session_stats_init",
    "uds_session_stats_on_change",
    "uds_session_stats_record_security",
]
INCLUDE_DIRS = ["core", "core/uds_services", "transport", "config", "platform",
                "platform/zephyr", "examples/basic_ecu/generated", "transport/doip"]
# Never UNIT_TEST. CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=1 is a firmware dev image (the
# examples' setting): without UNIT_TEST a host build would otherwise count as a
# production image and stop on the placeholder-key gate (SEC-KEY-GATE-01).
BASE = ["gcc", "-std=c11", "-c", "-Wno-unused-function", "-DNVM_STORE_HOST_MOCK=1",
        "-DCONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=1", "-DEDS_MSG_BUF_MAX_STACK_BYTES=8192"]


def defined_symbols(root, tmp, extra):
    inc = [f"-I{root / d}" for d in INCLUDE_DIRS]
    found = set()
    for i, src in enumerate(SOURCES):
        obj = tmp / f"{i}.o"
        subprocess.run(BASE + extra + inc + [str(root / src), "-o", str(obj)], check=True)
        out = subprocess.run(["nm", "--defined-only", "-g", str(obj)],
                             capture_output=True, text=True, check=True).stdout
        found.update(line.split()[-1] for line in out.splitlines() if line.strip())
    return found


def header_declares(root, tmp, extra, name):
    """True if the headers declare `name` as something other than an int."""
    tu = tmp / "decl.c"
    tu.write_text("".join(f'#include "{h}"\n' for h in HEADERS) + f"static int {name};\n")
    inc = [f"-I{root / d}" for d in INCLUDE_DIRS]
    r = subprocess.run(BASE + extra + inc + [str(tu), "-o", str(tmp / "decl.o")],
                       capture_output=True, text=True)
    return r.returncode != 0


RACE_HOOK = "eds_race_point_hook"
RACE_PROBE = ('#include "eds_race_point.h"\n'
              "void eds_race_probe(void);\n"
              "void eds_race_probe(void) { EDS_RACE_POINT(1U); }\n")


def race_point_problems(root, tmp):
    """EDS#197: EDS_RACE_POINT is empty and hook-free in a production build."""
    tu = tmp / "race.c"
    tu.write_text(RACE_PROBE)
    obj = tmp / "race.o"
    inc = [f"-I{root / d}" for d in INCLUDE_DIRS]

    def symbols(extra):
        r = subprocess.run(BASE + extra + inc + [str(tu), "-o", str(obj)],
                           capture_output=True, text=True)
        if r.returncode != 0:
            return None
        return subprocess.run(["nm", str(obj)], capture_output=True, text=True,
                              check=True).stdout.split()

    problems = []
    prod = symbols([])
    if prod is None:
        problems.append("eds_race_point.h: the production probe does not compile")
    elif RACE_HOOK in prod:
        problems.append(f"EDS_RACE_POINT: a production build references {RACE_HOOK}")
    test = symbols(["-DUNIT_TEST=1"])
    if test is None or RACE_HOOK not in test:
        problems.append(f"EDS_RACE_POINT: no {RACE_HOOK} reference even with UNIT_TEST "
                        "(the check above would be vacuous)")
    test = symbols(["-DEDS_RACE_POINTS=1"])
    if test is None or RACE_HOOK not in test:
        problems.append(f"EDS_RACE_POINT: no {RACE_HOOK} reference with EDS_RACE_POINTS")
    if symbols(["-UCONFIG_DIAG_PLACEHOLDER_KEYS_ONLY", "-DCONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=0",
                "-DEDS_RACE_POINTS=1"]) is not None:
        problems.append("EDS_RACE_POINTS: a production build that defines it compiles "
                        "(eds_race_point.h must stop it with #error)")
    if symbols(["-DEDS_RACE_POINT(x)=(void)(x)"]) is not None:
        problems.append("EDS_RACE_POINT: a build that defines it compiles "
                        "(eds_race_point.h must stop it with #error)")
    return problems


FIRMWARE_BUILD_GLOBS = ["examples/*/CMakeLists.txt", "examples/**/*.conf", "cmake/**/*.cmake",
                        "tests/zephyr_*/**/CMakeLists.txt", "tests/zephyr_*/**/*.conf",
                        "tests/freertos_*/**/CMakeLists.txt"]


def unit_test_in_firmware_builds(root):
    """EDS#197: UNIT_TEST is host-only (uds_security_algo.c relies on it)."""
    problems = []
    for pattern in FIRMWARE_BUILD_GLOBS:
        for path in sorted(root.glob(pattern)):
            for n, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                code = line.split("#", 1)[0]
                if "UNIT_TEST" in code:
                    problems.append(f"{path.relative_to(root)}:{n}: a firmware build defines "
                                    "UNIT_TEST (host-only; use EDS_RACE_POINTS for race points)")
    return problems


# [bench] Release files: what the release workflow builds and publishes.
RELEASE_BUILD_FILES = [".github/workflows/release.yml", "scripts/build_spdx.sh",
                       "scripts/ci_publish_release.sh"]
BENCH_OPTION = re.compile(r"option\(\s*(DIAG_BENCH_\w+)\b(.*)\)")


BENCH_SOURCE = re.compile(r"common/bench\b|bench_\w+\.c\b")


def bench_sources_without_option(root):
    """Every bench source and include path in an example's CMakeLists.txt is
    inside an if(DIAG_BENCH_*) block, so a default build does not compile it."""
    problems = []
    for path in sorted(root.glob("examples/*/CMakeLists.txt")):
        blocks = []
        for n, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            code = line.split("#", 1)[0].strip()
            if re.match(r"if\s*\(", code):
                blocks.append(code)
            elif re.match(r"else(if)?\s*\(", code) and blocks:
                blocks[-1] = code
            elif re.match(r"endif\s*\(", code) and blocks:
                blocks.pop()
            elif BENCH_SOURCE.search(code) and not any(
                    re.match(r"(else)?if\s*\(\s*DIAG_BENCH_\w+\s*\)", b) for b in blocks):
                problems.append(f"{path.relative_to(root)}:{n}: a bench source outside "
                                "an if(DIAG_BENCH_*) block")
    return problems


def bench_options_in_release_builds(root):
    """Bench-only CMake options (DIAG_BENCH_*: a fault trigger, a slow routine, a
    permanent DTC) are OFF by default in every example, and no release build
    file turns one on: a default build, which is what a release ships and the
    SPDX reference builds are, never has bench code."""
    problems = []
    for path in sorted(root.glob("examples/*/CMakeLists.txt")):
        for n, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            m = BENCH_OPTION.search(line.split("#", 1)[0])
            if m and not m.group(2).rstrip().endswith("OFF"):
                problems.append(f"{path.relative_to(root)}:{n}: bench option {m.group(1)} "
                                "is not OFF by default")
    for rel in RELEASE_BUILD_FILES:
        path = root / rel
        if not path.exists():
            continue
        for n, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            if "DIAG_BENCH_" in line.split("#", 1)[0]:
                problems.append(f"{rel}:{n}: a release build file sets a bench option")
    return problems


def main():
    root = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else
                        pathlib.Path(__file__).resolve().parent.parent).resolve()
    problems = []
    with tempfile.TemporaryDirectory() as t:
        tmp = pathlib.Path(t)
        prod = defined_symbols(root, tmp, [])
        hooks = defined_symbols(root, tmp, ["-DEDS_TEST_HOOKS=1"])
        for name in TEST_ONLY:
            if name not in hooks:
                problems.append(f"{name}: not defined even with EDS_TEST_HOOKS (stale list?)")
            if name in prod:
                problems.append(f"{name}: a production build exports it")
            if not header_declares(root, tmp, ["-DEDS_TEST_HOOKS=1"], name):
                problems.append(f"{name}: not declared with EDS_TEST_HOOKS (stale list?)")
            if header_declares(root, tmp, [], name):
                problems.append(f"{name}: a production build declares it")
        problems += race_point_problems(root, tmp)
    problems += unit_test_in_firmware_builds(root)
    problems += bench_sources_without_option(root)
    problems += bench_options_in_release_builds(root)
    if problems:
        print("FAIL: test-only or bench code reaches a production build:")
        for p in problems:
            print("  " + p)
        sys.exit(1)
    print(f"PASS: none of the {len(TEST_ONLY)} test-only accessors is defined or declared "
          "without EDS_TEST_HOOKS; all are present with it")
    print("PASS: EDS_RACE_POINT is empty without UNIT_TEST or EDS_RACE_POINTS, calls the hook "
          "with either, stops a production build with EDS_RACE_POINTS, and cannot be defined "
          "outside eds_race_point.h")
    print("PASS: no firmware build file defines UNIT_TEST")
    print("PASS: every DIAG_BENCH_* option is OFF by default, no release build file sets one, "
          "and every bench source needs one")


if __name__ == "__main__":
    main()
