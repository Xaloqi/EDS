#!/usr/bin/env bash
# =============================================================================
# build_harness.sh  —  Phase 6+7 SocketCAN Integration + MISRA-clean Build
#
# Builds and optionally runs the full UDS integration test harness.
# Phase 7: All sources compile clean under the full MISRA-relevant GCC
# warning set: -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
# -Wstrict-prototypes -Wmissing-prototypes -Wredundant-decls -Wlogical-op
# -Wduplicated-cond -Wimplicit-fallthrough=5 (zero warnings on all sources).
#
# Usage:
#   ./build_harness.sh                        # Build only (MISRA-clean flags)
#   ./build_harness.sh --run                  # Build and run all 68 integration tests
#   ./build_harness.sh --run --hw             # Build for AF_CAN hardware (vcan0)
#   ./build_harness.sh --fast                 # Build without Wpedantic (faster CI)
#   ./build_harness.sh --example sensor_ecu   # Build against examples/sensor_ecu/generated
#
#   NOTE: the 68 assertions target basic_ecu's DIDs and routines, so
#   --example <specialist> builds and runs but does NOT go green -- it
#   reports fixture mismatches, not defects. Use it to check an example's
#   generated sources compile and link. See docs/TESTING_STRATEGY.md "The 68
#   assertions target basic_ecu" and issue #252.
#                                              # instead of the default (basic_ecu). The
#                                              # EXAMPLE env var works the same way.
#
# Requirements:
#   gcc, pthreads (standard Linux development toolchain, gcc >= 8 recommended)
#   For --hw mode: Linux with SocketCAN + vcan module loaded
#
# Output:
#   /tmp/harness_ecu_test_<example>  (override with OUTPUT=/path/to/binary)
# =============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="${SCRIPT_DIR}"
EXAMPLE="${EXAMPLE:-basic_ecu}"
HW_MODE=0
RUN_MODE=0
FAST_MODE=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --run)  RUN_MODE=1;  shift ;;
        --hw)   HW_MODE=1;   shift ;;
        --fast) FAST_MODE=1; shift ;;
        --example)
            if [[ $# -lt 2 ]]; then
                echo "ERROR: --example requires a value, e.g. --example sensor_ecu" >&2
                exit 1
            fi
            EXAMPLE="$2"
            shift 2
            ;;
        --example=*)
            EXAMPLE="${1#--example=}"
            shift
            ;;
        --help)
            echo "Usage: $0 [--run] [--hw] [--fast] [--example <name>]"
            echo "  --run             Build then execute all integration tests"
            echo "  --hw              Build with AF_CAN hardware support (Linux+SocketCAN)"
            echo "  --fast            Omit -Wpedantic for faster incremental CI builds"
            echo "  --example <name>  Build against examples/<name>/generated instead of"
            echo "                    the default (basic_ecu). EXAMPLE env var also works."
            exit 0
            ;;
        *)
            shift
            ;;
    esac
done

# ---------------------------------------------------------------------------
# Resolve which example's generated/ sources to build against (issue #144:
# this used to be hardcoded to basic_ecu for every example, so any other
# example's firmware-backed tests silently ran against basic_ecu's binary).
# ---------------------------------------------------------------------------
EXAMPLE_GENERATED="${ROOT}/examples/${EXAMPLE}/generated"

if [[ ! -d "${EXAMPLE_GENERATED}" ]]; then
    echo "ERROR: examples/${EXAMPLE}/generated not found." >&2
    echo "" >&2
    echo "Available examples:" >&2
    for d in "${ROOT}"/examples/*/; do
        [[ -d "${d}generated" ]] && echo "  - $(basename "${d%/}")" >&2
    done
    exit 1
fi

if [[ ! -f "${EXAMPLE_GENERATED}/did_handlers.c" ]]; then
    echo "ERROR: ${EXAMPLE_GENERATED}/did_handlers.c not found." >&2
    echo "" >&2
    echo "Regenerate it with:" >&2
    echo "  python3 tools/codegen.py \\" >&2
    echo "             --config examples/${EXAMPLE}/diagnostics_config.yaml \\" >&2
    echo "             --out examples/${EXAMPLE}/generated/ --safety-wrappers --asil-level B --no-manifest" >&2
    exit 1
fi

# EDS#249: harness_ecu.c pulls in this example's DTCs via
#   #if __has_include("dtc_config.h")
# and falls back to registering basic_ecu's two DTCs when the file is absent.
# That fallback is correct for the basic_ecu family and silently WRONG for any
# other example -- bms_ecu declares 10 DTCs, ardep_ecu 19 -- with no warning,
# so DTC assertions would run against the wrong data.
#
# Since codegen renders dtc_config.h unconditionally (it is emitted even for a
# config with an empty dtcs: list), its absence always means generated/ predates
# that change rather than "this ECU has no DTCs". So fail loudly instead of
# building something quietly incorrect.
if [[ ! -f "${EXAMPLE_GENERATED}/dtc_config.h" ]]; then
    echo "ERROR: ${EXAMPLE_GENERATED}/dtc_config.h not found." >&2
    echo "" >&2
    echo "  Without it the harness would silently register basic_ecu's DTCs" >&2
    echo "  instead of ${EXAMPLE}'s, and any DTC assertion would test the" >&2
    echo "  wrong data (EDS#249)." >&2
    echo "" >&2
    echo "Regenerate it with:" >&2
    echo "  python3 tools/codegen.py \\" >&2
    echo "             --config examples/${EXAMPLE}/diagnostics_config.yaml \\" >&2
    echo "             --out examples/${EXAMPLE}/generated/ --safety-wrappers --asil-level B --no-manifest" >&2
    exit 1
fi

OUTPUT="${OUTPUT:-/tmp/harness_ecu_test_${EXAMPLE}}"

# ---------------------------------------------------------------------------
# Harness sources are a Professional-tier deliverable (issue #68).
# A community clone of this repo does not contain harness/ — fail with a
# clear explanation instead of a page of cc1 fatal errors.
# ---------------------------------------------------------------------------
if [[ ! -f "${ROOT}/harness/harness_main.c" ]]; then
    echo "ERROR: harness/ sources not found."
    echo ""
    echo "The 68-test integration harness is part of the Xaloqi EDS"
    echo "Professional tier and is not included in the public repository."
    echo "It is delivered in the Professional ZIP — extract it into this"
    echo "repo root first (see INSTALL.md Step 2), then re-run this script."
    echo ""
    echo "Tiers and pricing: see COMMERCIAL_NOTICE.md or https://xaloqi.com"
    echo ""
    echo "The public unit test suite needs no commercial files:"
    echo "  bash build_tests.sh"
    exit 1
fi

# ---------------------------------------------------------------------------
# Source files
# ---------------------------------------------------------------------------

# NVM: a harness that ships harness_nvm_store.c gets "flash" that survives its
# modelled ECUReset reboot (EDS-toolchain#182); otherwise the RAM mock.
NVM_STORE_SRC="$ROOT/platform/zephyr/nvm_store_mock.c"
if [[ -f "$ROOT/harness/harness_nvm_store.c" ]]; then
    NVM_STORE_SRC="$ROOT/harness/harness_nvm_store.c"
fi

# Application stand-in: an example whose generated handlers call into its own
# application code (sensor_ecu since #350) needs a host version of it, which
# the harness ships as harness/app_stubs/<example>.c (EDS-toolchain#185).
APP_STUB_SRCS=()
if [[ -f "$ROOT/harness/app_stubs/${EXAMPLE}.c" ]]; then
    APP_STUB_SRCS=("$ROOT/harness/app_stubs/${EXAMPLE}.c")
fi
# The example's 'source: app' DID and routine bodies (EDS#613). They are the
# application's diagnostic handlers, written against its own API, which the
# stand-in above provides on the host.
if [[ -f "$ROOT/examples/${EXAMPLE}/src/diag_app.c" ]]; then
    APP_STUB_SRCS+=("$ROOT/examples/${EXAMPLE}/src/diag_app.c")
fi
HARNESS_SRCS=(
    "$ROOT/harness/harness_main.c"
    "$ROOT/harness/harness_ecu.c"
    "$ROOT/harness/harness_tester.c"
    "$ROOT/harness/socketcan_shim.c"
)

STACK_SRCS=(
    "$ROOT/core/uds_server.c"
    "$ROOT/core/uds_session.c"
    "$ROOT/core/uds_security.c"
    "$ROOT/core/uds_security_algo.c"
    "$ROOT/core/uds_aes_cmac.c"
    "$ROOT/core/uds_access_table.c"
    "$ROOT/core/uds_safety.c"
    "$ROOT/core/uds_comm_control.c"
    "$ROOT/core/uds_services/service_registration.c"
    "$ROOT/core/uds_services/service_0x10.c"
    "$ROOT/core/uds_services/service_0x11.c"
    "$ROOT/core/uds_services/service_0x14.c"
    "$ROOT/core/uds_services/service_0x19.c"
    "$ROOT/core/uds_core_dids.c"       # [EDS#651] DIDs the stack serves itself
    "$ROOT/core/uds_services/service_0x22.c"
    "$ROOT/core/uds_services/service_0x27.c"
    "$ROOT/core/uds_services/service_0x28.c"
    "$ROOT/core/uds_services/service_0x2E.c"
    "$ROOT/core/uds_services/service_0x31.c"
    "$ROOT/core/uds_services/service_0x34.c"
    "$ROOT/core/uds_services/service_0x36.c"
    "$ROOT/core/uds_services/service_0x37.c"
    "$ROOT/core/uds_services/service_0x3E.c"
    "$ROOT/core/uds_services/service_0x85.c"
    "$ROOT/core/uds_services/service_0x86.c"   # [EDS#828] empty without EDS_ROE_ENABLED
    "$ROOT/core/uds_services/service_0x23.c"
    "$ROOT/core/uds_services/service_0x2A.c"
    "$ROOT/core/uds_services/service_0x2F.c"
    "$ROOT/core/uds_services/service_0x35.c"
    "$ROOT/core/uds_services/service_0x3D.c"
    "$ROOT/core/uds_periodic.c"
    "$ROOT/core/uds_roe.c"             # [EDS#828] ResponseOnEvent (empty without EDS_ROE_ENABLED)
    "$ROOT/core/uds_io_control.c"      # [EDS#654] I/O control state + hand-back
    "$ROOT/core/uds_exec.c"            # [EDS#197] the executor core (platform bindings: Zephyr, FreeRTOS)
    "$ROOT/core/uds_transfer_ctx.c"
    "$ROOT/transport/isotp.c"
    "$ROOT/transport/can_transport.c"
    "$ROOT/config/did_database.c"
    "$ROOT/config/dtc_database.c"
    "$ROOT/config/dtc_mirror.c"
    "$ROOT/config/dtc_data_store.c"    # [EDS#388] snapshot / extended data
    "$ROOT/config/routine_database.c"
    "$ROOT/examples/${EXAMPLE}/generated/did_handlers.c"
    "$ROOT/examples/${EXAMPLE}/generated/did_safety_wrappers.c"
    "$ROOT/examples/${EXAMPLE}/generated/routine_handlers.c"
    "${NVM_STORE_SRC}"
    "$ROOT/core/uds_security_nvm.c"
    "$ROOT/platform/uds_flash_ops.c"
    "$ROOT/platform/uds_image_policy.c"
    "$ROOT/platform/zephyr/harness_flash_mock.c"
    "$ROOT/tests/mocks/zephyr_port_mock.c"
)

# ---------------------------------------------------------------------------
# Include paths
# ---------------------------------------------------------------------------
INCLUDES=(
    "-I$ROOT/core"
    "-I$ROOT/core/uds_services"
    "-I$ROOT/transport"
    "-I$ROOT/config"
    "-I$ROOT/platform"
    "-I$ROOT/platform/zephyr"
    "-I$ROOT/examples/${EXAMPLE}/generated"
    "-I$ROOT/examples/${EXAMPLE}/src"   # after generated/; app headers (#488)
    "-I$ROOT/harness"
    "-I$ROOT/tests/mocks"
    "-I$ROOT/tests/runner"
)

# ---------------------------------------------------------------------------
# Compiler flags — Phase 7 MISRA-clean warning set
# ---------------------------------------------------------------------------
CFLAGS=(
    "-std=c11"
    "-g"
    "-O0"
    # Core warnings
    "-Wall"
    "-Wextra"
    "-Wno-unused-parameter"
    # MISRA-relevant additional warnings
    "-Wshadow"
    "-Wconversion"
    "-Wsign-conversion"
    "-Wstrict-prototypes"
    "-Wmissing-prototypes"
    "-Wredundant-decls"
    "-Wlogical-op"
    "-Wduplicated-cond"
    "-Wimplicit-fallthrough=5"
    # Preprocessor defines
    "-DNVM_STORE_HOST_MOCK=1"
    "-DUNIT_TEST=1"
    "-DEDS_TEST_HOOKS=1"   # [EDS#599] test-only accessors
    # Suppress the uds_msg_buf_t _Static_assert: harness runs on the host
    # with a large process stack. The guard is for embedded targets only.
    "-DEDS_MSG_BUF_MAX_STACK_BYTES=8192"
)

# [EDS#769] The snapshot / extended-data pools are sized at build time, in every
# translation unit (config/dtc_data_store.c included). A layout in dtc_config.h
# needs them at least as large as the generated uds_init.c asks for; without a
# layout the macros are absent and the store stays disabled, as before.
# [EDS#734] STORED_DATA: the stored-data pool (0x19 0x05), present only when
# the YAML declares dtc_stored_data records.
for pool in SNAPSHOT EXTDATA STORED_DATA; do
    bytes=$(sed -n "s/^#define GEN_DTC_${pool}_POOL_BYTES  *\\([0-9][0-9]*\\)U*\$/\\1/p" \
            "${EXAMPLE_GENERATED}/dtc_config.h")
    if [[ -n "${bytes}" ]]; then
        CFLAGS+=("-DEDS_DTC_${pool}_POOL_BYTES=${bytes}")
    fi
done

# [EDS#827] dtc_settings.operation_cycle: true. The generated uds_init.c (and
# harness_ecu.c) refuse to build without the switch, as firmware does without
# CONFIG_EDS_DTC_OPERATION_CYCLE=y.
if grep -q '^#define GEN_DTC_OPERATION_CYCLE  *1$' "${EXAMPLE_GENERATED}/dtc_config.h"; then
    CFLAGS+=("-DEDS_DTC_OPERATION_CYCLE=1")
fi

# [EDS#828] uds_settings.roe: SID 0x86, with the settings codegen wrote into
# dtc_config.h (the firmware gets them from the CONFIG_ lines it prints).
if grep -q '^#define GEN_ROE_ENABLED  *1$' "${EXAMPLE_GENERATED}/dtc_config.h"; then
    CFLAGS+=("-DEDS_ROE_ENABLED=1")
    while read -r name value; do
        CFLAGS+=("-D${name}=${value}")
    done < <(sed -n 's/^#define GEN_ROE_CFLAG_\(EDS_[A-Z0-9_]*\)  *\(0x[0-9A-Fa-f]*\|[0-9]*\)$/\1 \2/p' \
             "${EXAMPLE_GENERATED}/dtc_config.h")
fi

# [EDS-toolchain#335] fault_record: the generated did_handlers.c calls the read
# callbacks of core/eds_fault_record.c; harness_fault_record.c is its platform
# part (no retained area: the DIDs answer "no fault").
if grep -q '^#define GEN_FAULT_RECORD  *1$' "${EXAMPLE_GENERATED}/dtc_config.h"; then
    if [[ ! -f "$ROOT/harness/harness_fault_record.c" ]]; then
        echo "ERROR: ${EXAMPLE} uses fault_record, which this harness/ predates (no harness_fault_record.c)." >&2
        echo "Extract the Professional ZIP of the same EDS version (INSTALL.md Step 2)." >&2
        exit 1
    fi
    STACK_SRCS+=("$ROOT/core/eds_fault_record.c" "$ROOT/harness/harness_fault_record.c")
fi

if [[ $FAST_MODE -eq 0 ]]; then
    CFLAGS+=("-Wpedantic")
fi

if [[ $HW_MODE -eq 1 ]]; then
    CFLAGS+=("-DHARNESS_SOCKETCAN_HW=1")
    echo "[build_harness] Hardware SocketCAN mode enabled (AF_CAN / vcan0)"
fi

# ---------------------------------------------------------------------------
# Build
# ---------------------------------------------------------------------------
ALL_SRCS=("${HARNESS_SRCS[@]}" "${STACK_SRCS[@]}" ${APP_STUB_SRCS[@]+"${APP_STUB_SRCS[@]}"})

echo "[build_harness] Phase 7 MISRA-clean build (example: ${EXAMPLE})..."
gcc "${CFLAGS[@]}" "${INCLUDES[@]}" "${ALL_SRCS[@]}" \
    -lpthread \
    -o "$OUTPUT"

echo "[build_harness] Binary: $OUTPUT  (zero warnings)"

# ---------------------------------------------------------------------------
# Run
# ---------------------------------------------------------------------------
if [[ $RUN_MODE -eq 1 ]]; then
    echo "[build_harness] Running 68 integration tests..."
    echo ""
    exec "$OUTPUT"
fi
