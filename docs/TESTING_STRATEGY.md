# Testing Strategy — Xaloqi EDS

**Version:** v1.39.0  
**Status:** 88/88 unit test modules passing. All CI jobs green — the count is
deliberately not restated here, because a hand-maintained one has now drifted
twice (#97, then again while this line read "25"); `.github/workflows/ci.yml`'s
`jobs:` block is the count. 68/68 harness tests passing — **Professional tier
only**: `harness/` sources are a gitignored
commercial deliverable (#68), absent from a Developer-tier checkout (every
public clone and CI run), which reports the harness suite **BLOCKED**, not a
pass, per ADR-005 (execution-truth semantics — see `xaloqi-knowledge`'s
`decisions/ADR-005-execution-truth-semantics.md`). The canonical Python suite
(`run_python_tests.sh`) executes **2,298 of 3,440** collected cases in a
Developer-tier checkout and **3,418 of 3,440** with the Professional harness
present — see "Canonical whole-suite floors" below for the per-suite
breakdown. FreeRTOS, SafeBoot (Zephyr + FreeRTOS), DoIP, and sensor examples
all covered.

---

## 1. Overview

EDS uses a four-layer testing strategy: unit tests, harness tests, integration tests, and system
tests. All four layers run automatically in CI on every push and pull request.

**Current test counts (v1.39.0):**

| Layer | Count | Framework | Status |
|---|---|---|---|
| Unit tests | 57 modules | Unity (C) | ✅ All passing |
| Harness tests | 68 tests | Shell + GCC | ✅ Passing on Professional tier; BLOCKED (not executed) on Developer tier — `harness/` absent, ADR-005 |
| Integration tests | Per-DID/DTC suite | pytest (Python) | ✅ All passing |
| System tests | native_sim E2E | Zephyr + pytest | ✅ All passing |
| DoIP unit tests | 37 tests (3 modules: test_doip_server + test_doip_lock_required + test_doip_conformance_vectors) | Unity (C) — ZTEST suite | ✅ All passing |
| DoIP integration tests | 10 tests | pytest + xaloqi-tester DoipBus | ✅ Passing (skipped when TestLab absent) |
| Generated pytest suite | Per-DID + per-DTC | testgen.py → pytest | ✅ Generated from YAML — all examples |
| Generated CANoe CAPL | Per-DID + DTC + services | testgen.py → `.can` files | ✅ Generated from YAML |
| FreeRTOS build | QEMU ARM Cortex-M4 | CMake + QEMU | ✅ basic_ecu_freertos CI green |
| SensorECU FreeRTOS build | QEMU ARM Cortex-M4 | CMake + QEMU | ✅ sensor_ecu_freertos CI green |
| DoIP FreeRTOS build | QEMU ARM Cortex-M4 | CMake + QEMU | ✅ basic_ecu_doip_freertos CI green |
| SafeBoot FreeRTOS build | QEMU ARM Cortex-M4 (RAM stub flash) | CMake + QEMU | ✅ safeboot_freertos_ecu CI green (`freertos-safeboot` job) |

### What "the generated pytest suite" (row above) actually runs on a clean checkout

`cd examples/basic_ecu/generated/tests && pytest --collect-only -q` reports **632 tests
collected** for `basic_ecu` (v1.39.0). That is a *collection* count, not a claim that
632 tests execute — and pass — right after `pip install -r tools/requirements.txt`. A
meaningful share need TestLab (the commercial `xaloqi-tester` package), the
(not-publicly-included) `firmware_bus` harness, or the commercial `tools/templates/`
ZIP — none of which are installed by default. Measured 2026-08-31 against a checkout
with only the OSS dependencies from `tools/requirements.txt` installed (no
`xaloqi-tester`, no `tools/templates/`, no `--firmware` toolchain):

| Category | Count | What's needed to run it |
|---|---|---|
| Pure validation — codegen YAML/schema/EDS safety rule checks, SOVD/CDA JSON generation, and other checks that never open a transport | ~292 | Nothing beyond `tools/requirements.txt` |
| Simulator / live-transport — DID read/write, session control, security access, routine control, DTC handling (`test_did_*.py`, `test_services.py`, `test_routine_*.py`, `test_phase1_protocol_edge_cases.py`) | ~136 | The commercial `xaloqi-tester` (TestLab) package. See `examples/*/generated/tests/requirements_testgen.txt`. `pycryptodome` alone is **not** a substitute — the transport primitives (`VirtualBus`, `IsoTpEngine`, `UdsTester`) are built on `xaloqi-tester`, not just its AES-CMAC helper. |
| Firmware-backed (`test_firmware_services.py` and firmware-gated cases in other files) | ~57 | `pytest --firmware` plus a local cross-toolchain and the `firmware_bus` harness (not included in this public repo) |
| Codegen-output-fidelity (`test_robustness_L_codegen_output_fidelity.py` and similar) | ~107 | The commercial `tools/templates/` Jinja2 ZIP — a Developer/Professional deliverable, see [COMMERCIAL_NOTICE.md](../COMMERCIAL_NOTICE.md) |
| Currently fail rather than skip cleanly when `tools/templates/` is absent — a test-classification gap in `test_robustness_A_codegen.py` / `_F_codegen_limits.py` / `_K_error_quality.py`, not a runtime defect | ~40 | Tracked in [#165](https://github.com/Xaloqi/EDS/issues/165) |

**Takeaway:** on a bare public-repo checkout, expect roughly 292 of 632 collected tests
(~46%) to run and pass with no extra install; the rest require TestLab, the firmware
harness, or the commercial templates ZIP, and are designed to skip — mostly cleanly —
when those aren't present. Counts drift as the YAML config and generated suite evolve;
re-run `pytest --collect-only -q` and `pytest -rs` locally for the current numbers.

### Canonical whole-suite floors (`run_python_tests.sh`, ADR-005 rule 3)

The table above covers one example (`basic_ecu`) in isolation. `run_python_tests.sh`
is the canonical entrypoint for the *whole* Python suite — `tests/` plus all 14
`examples/*/generated/tests` directories — and every suite it runs (except `tests/`)
now declares a **floor**: the minimum number of cases it must execute to report
PASS instead of BLOCKED (ADR-005 rule 3). Floors are profile-aware, selected
automatically by whether `harness/harness_main.c` exists:

- **Developer** — `harness/` absent. What CI and every public/community
  checkout sees.
- **Professional** — `harness/` present. The commercial-tier checkout.

Both columns below were measured by running `run_python_tests.sh` once per
profile, under `bash --noprofile --norc -eo pipefail`
(last measured 2026-12-31, after v1.38.0). Of 3,440 collected cases:

| Suite | Developer executed (floor) | Professional executed (floor) |
|---|---|---|
| `tests/` | 0 — **no floor, always BLOCKED** (#260) | 0 — **no floor, always BLOCKED** (#260) |
| `examples/ardep_ecu` | 315 | 453 |
| `examples/basic_ecu` | 440 | 632 |
| `examples/basic_ecu_doip` | 102 | 158 |
| `examples/basic_ecu_doip_freertos` | 102 | 158 |
| `examples/basic_ecu_freertos` | 102 | 158 |
| `examples/bms_ecu` | 242 | 351 |
| `examples/canfd_ecu` | 51 | 86 |
| `examples/dual_transport_ecu` | 102 | 158 |
| `examples/motor_controller_ecu` | 266 | 382 |
| `examples/robot_joint_controller_ecu` | 202 | 290 |
| `examples/safeboot_ecu` | 79 | 128 |
| `examples/safeboot_freertos_ecu` | 79 | 128 |
| `examples/sensor_ecu` | 108 | 168 |
| `examples/sensor_ecu_freertos` | 108 | 168 |
| **Total** | **2,298 of 3,440** | **3,418 of 3,440** |

**What the denominator counts, and what it does not.** 3,440 is the total
collected by the fourteen example suites — the ones that can contribute to a
claim. It is identical in both profiles: the same cases are collected either
way, and the profile decides how many *execute*.

The repo-level `tests/` suite is deliberately outside it. It has no declared
floor in either profile, so ADR-005 rule 3 reports it BLOCKED and it never
counts toward a claim — and a suite that cannot count toward a claim does not
belong in a claim's denominator. It is also the one suite whose collected
count varies with the *environment* rather than the product (Python version,
which optional packages are installed), which is what made the published
denominator drift in the first place.

One consequence worth stating plainly: `examples/basic_ecu` executes **440**
as cloned and **632** in a licensed install, because the robustness suite's
codegen phases skip without the commercial `tools/templates/`. The developer
floor is therefore 440 — the minimum the *declared* environment guarantees,
which is what CI can verify on every PR. `lessons/run-037` is the underlying
class: CI and a paying customer run different products, and a number measured
in one must not be published as if it described the other.

`tests/` keeps no floor in either profile: it executes 0 cases in both (it
needs `xaloqi-tester`'s firmware binary for the DoIP integration tests and
`tools/_license.py` for the license tests — neither present in this checkout
in either profile), and it additionally has a real bug tracked at #260. A
floor of 0 would let it report PASS having executed nothing, which is exactly
what ADR-005 rule 1 forbids, so it stays BLOCKED unconditionally.

The gap between the two profiles' totals (1,120 cases) is cases gated on
commercial prerequisites: the firmware harness and the codegen templates. The
22 cases that no profile executes do not apply to the example's YAML (for
instance, it has no read-secured DID). Neither is a failure. See `test-outcomes.json` (written by
every `run_python_tests.sh` run) for the machine-readable per-suite outcome,
including which profile produced it.

---

## 2. Testing Goals

The test suite verifies:

- Correct UDS protocol behaviour across all 21 implemented service handlers
- Correct ISO-TP transport: SF/FF/CF/FC framing, timing, multi-frame reassembly
- Correct DoIP transport: header encode/decode, routing activation, diagnostic message dispatch, negative acknowledgement generation, alive check (v1.6.0)
- Enforcement of the ASIL-B-oriented 5-step DID access safety chain
- Correct diagnostics code generation from YAML (all 19 templates)
- Correct test generation from YAML (`testgen.py`) — verified for all examples
- NVM DTC mirror persistence across simulated resets
- Zero dynamic memory allocation anywhere in the stack
- Reliable Zephyr RTOS integration on `native_sim` (continuous build, boot,
  and functional-test coverage in CI) and `nucleo_h743zi` (continuous
  compile-only verification in CI — build, link, verify ELF/HEX output;
  never booted or run there, per §14's HiL item). `nucleo_h753zi` separately
  got a one-time, non-continuous hardware WCET measurement campaign
  ([`docs/PERFORMANCE.md`](PERFORMANCE.md)), covering 2 of 16 examples —
  real evidence, but not "integration" testing in the sense this line means
  for the first two targets
- Correct CANoe CAPL test generation from YAML (all three `.can.j2` templates)
- FreeRTOS platform HAL compiles and runs the UDS stack on QEMU ARM Cortex-M4
- SafeBoot codegen: `safeboot.enabled: true` generates `zephyr_flash_ops_init()` correctly; `false` does not regress
- DoIP codegen: `ecu.transport: doip` generates `EDS_DOIP_ONLY_BUILD`-guarded `uds_init.c/.h`; CAN-only configs remain unaffected (v1.6.0)
- `EDS_DOIP_ONLY_BUILD` compile guards are present in all generated `uds_init.c/.h` files and compile cleanly under both DoIP-only and CAN-only build configurations

The suite must detect: protocol violations, security access bypasses, session handling errors,
buffer overflows, incorrect NRC responses, and configuration generation errors.

---

## 3. Test Architecture

```
DoIP Integration Tests (pytest + xaloqi-tester DoipBus — native_sim loopback)
              │
System Tests (native_sim E2E — Zephyr + pytest)
              │
              ▼
Integration Tests (Python ISO-TP/UDS simulation)
              │
              ▼
Harness Tests (68 — GCC build + run on host)
              │
              ▼
Unit Tests (88 modules — Unity on host)
```

Each layer depends on the layer below it passing. CI runs all layers in sequence.

---

## 4. Unit Tests

### Framework

Unity Test Framework (C). Tests run on the host with GCC — no Zephyr build required.
`tests/mocks/ztest_shim.h` maps Zephyr `ztest` macros (`ZTEST`, `ZTEST_SUITE`, `zassert_*`)
to Unity equivalents, so the same test files can also run on Zephyr hardware via native
`ztest` without modification. This is the correct dual-target strategy.

`tests/mocks/zephyr_port_mock.c` provides the minimal platform abstraction needed for host
builds. The `NVM_STORE_HOST_MOCK` flag activates `nvm_store_mock.c` for RAM-backed NVM
simulation, isolating tests from Zephyr's flash driver.

### Canonical test location

```
tests/unit_runnable/
```

> **Note:** `tests/unit/` also exists and is referenced by `tests/CMakeLists.txt` for the Zephyr
> native `ztest` build path. The canonical source for the CI unit-test run is `tests/unit_runnable/`,
> executed by `build_tests.sh`. Consolidation of these two directories is tracked as a
> future clean-up task.

### Running unit tests

```bash
bash build_tests.sh
# Expected: 55 passed, 0 failed
```

### Coverage — 88 unit test modules

**UDS Core (5 modules)**

| Module | Key test scenarios |
|---|---|
| `test_uds_server.c` | Request dispatch, unknown SID → NRC 0x11, buffer bounds |
| `test_uds_session.c` | Session switching, P3 timeout, TesterPresent keep-alive |
| `test_uds_security.c` | AES-128-CMAC seed/key, failed attempt counter, delay timer |
| `test_uds_safety.c` | `uds_safety_self_test()`, violation counter increment, `last_violation_code` |
| `test_uds_safety_preinit.c` | `uds_safety` before `uds_safety_init()` and before the DID database: the not-initialised guards, an empty DID table (own process) |

**UDS Services (17 modules — one per SID, 0x23/0x3D combined)**

| Module | Key test scenarios |
|---|---|
| `test_service_0x10.c` | Session switch to all three sessions, invalid sub-function |
| `test_service_0x11.c` | Hard reset, soft reset, reset in wrong session |
| `test_service_0x14.c` | Clear all DTCs, clear by group, clear with none active |
| `test_service_0x19.c` | Report DTCs by status mask, report DTC count, report specific DTC |
| `test_service_0x22.c` | Valid DID read, unknown DID → NRC 0x31, wrong session → NRC 0x7F |
| `test_service_0x23_0x3D.c` | ReadMemoryByAddress + WriteMemoryByAddress: valid/invalid address-length format, out-of-range access |
| `test_service_0x27.c` | Seed request, valid key → granted, invalid key → NRC 0x35 |
| `test_service_0x28.c` | Enable/disable Rx, enable/disable Tx, wrong session |
| `test_service_0x2A.c` | ReadDataByPeriodicIdentifier: NULL ctx/req, request too short → NRC 0x13, invalid transmissionMode → NRC 0x12, subscribe SLOW/MEDIUM/FAST → SID 0x6A |
| `test_service_0x2F.c` | InputOutputControlByIdentifier: request too short → NRC 0x13, unknown controlParam → NRC 0x12, DID not found → NRC 0x31, returnControlToECU |
| `test_service_0x31.c` | Routine start, stop, request result, unknown routine ID |
| `test_service_0x34.c` | Download request in programming session, rejected in default |
| `test_service_0x35.c` | Upload request: valid readback, read_cb=NULL → NRC 0x22, address range, direction set |
| `test_service_0x36.c` | Valid block transfer (download + upload), wrong block sequence counter → NRC 0x73 |
| `test_service_0x36_block_verify.c` | Per-block readback (EDS#543): corrupted flash write refused at its 0x36 (NRC 0x72); 0x37 compares the read-back region CRC-32 without a second readback; fallback to `verify_cb` |
| `test_service_0x37.c` | Transfer exit, exit without prior download |
| `test_service_0x3E.c` | Tester present with/without response, suppress positive response bit |
| `test_service_0x85.c` | DTCSettingOn/Off in EXTENDED and PROGRAMMING sessions, echoed setting byte, DEFAULT session → NRC 0x7E |
| `test_uds_sid_conformance_vectors.c` | [EDS#374] Independent ISO 14229-1 UDS SID framing vectors ported from `pylessard/python-udsoncan` (MIT) across 10 SIDs — not derived from Xaloqi's own tester. See the file's own header for full provenance and honest scope limits. |

> `0x2E` (WriteDataByIdentifier) is covered both by its own
> `test_service_0x2E.c` (DID write validation, session and security gating,
> response framing) and, at the access-control layer, by
> `test_phase5_access_table.c`, `test_phase5_server_access.c` and
> `test_uds_server.c`.

**Transport Layer (4 modules)**

| Module | Key test scenarios |
|---|---|
| `test_isotp.c` | SF Rx/Tx, FF+CF multi-frame, FC CTS/Wait/Overflow, N_Cr timeout |
| `test_isotp_concurrent.c` | A new request interrupting an in-progress multi-frame reassembly (retransmit / second-request race) |
| `test_isotp_conformance_vectors.c` | [EDS#361] Independent ISO 15765-2 byte-level vectors ported from `pylessard/python-can-isotp` (MIT) — not derived from Xaloqi's own tester. See the file's own header for full provenance and honest scope limits. |
| `test_can_transport.c` | Frame queuing, filter setup, loopback round-trip |
| `test_doip_server.c` | 30 tests — see DoIP section below |
| `test_doip_conformance_vectors.c` | [EDS#361] Independent ISO 13400-2 byte-level vectors ported from `jacobschaer/python-doipclient` (MIT) — not derived from Xaloqi's own tester. See the file's own header for full provenance and honest scope limits. |

**Diagnostics Databases (4 modules)**

| Module | Key test scenarios |
|---|---|
| `test_did_database.c` | DID lookup hit/miss, handler pointer validity, session bitmask |
| `test_dtc_database.c` | DTC status set/clear, status persistence via NVM mock, severity |
| `test_dtc_mirror.c` | DTC NVM mirror persistence — the H3 fix path across power-cycle |
| `test_dtc_data_store.c` | [EDS#388] Snapshot / extended-data capture on testFailed 0→1, update rules, read_cb failure, clear and permanent DTCs, NVM round trip, layout refusals (built with pools) |
| `test_dtc_data_store_power.c` | [EDS#388] The store over the append NVM backend: torn record, power cut at every flash operation of a flush and of a 0x14, compaction |
| `test_fault_record.c` | [EDS#870] Fault record: bytes and CRC, first fault kept, commit to DTC + snapshot, interrupted commit not retried, every flipped bit ignored |
| `test_routine_database.c` | Routine registration, lookup, start/stop/results dispatch |

**Generated Code & Periodic Scheduler (2 modules)**

| Module | Key test scenarios |
|---|---|
| `test_did_handlers.c` | All generated DID read/write handler stubs and their safe-accessor wrappers |
| `test_uds_periodic.c` | SID 0x2A scheduler: subscription lifecycle, timer mechanics, frame-pop behaviour |

**Safety Wrappers (1 module)**

| Module | Key test scenarios |
|---|---|
| `test_did_safety_wrappers.c` | All 5 steps exercised individually; each produces the correct NRC |

**Phase-specific test modules (11 modules in `unit_runnable/`)**

Additional tests added in Phases 2–5 covering: suppress-bit handling, STmin boundary
conditions, session transition matrix, NVM DTC persistence, security algorithm correctness,
DID access table validation, and replay-protection logic — plus the DoIP module (counted
separately above) and the periodic scheduler (counted above under Generated Code).

`test_uds_acl_permissive_opt_in.c` covers the `UDS_ACL_ALLOW_UNLISTED_SERVICES`
opt-in added by [#113](https://github.com/Xaloqi/EDS/issues/113): with the
fail-closed default a service ID absent from the access table is denied in every
session, and with the opt-in compiled in the pre-#113 permissive behaviour is
restored.

---

## 5. DoIP Unit Tests (`test_doip_server.c`)

Added in v1.6.0. 30 tests covering the `transport/doip/doip_server.c` module on the host
via the ZTEST shim (same build path as all other unit test modules).

```bash
bash build_tests.sh
# test_doip_server is included in the standard unit-test run
```

**Test coverage — 30 ZTEST cases:**

Rewritten from the real `ZTEST(...)` names and assertions in
`tests/unit_runnable/test_doip_server.c` (issue #239 — the previous
table matched only 6 of these 24 real names; the other 18 rows named
tests that don't exist in the current file, and 24 of the real 30 tests
had no row at all).

| Test | What it verifies |
|---|---|
| `test_doip_encode_header_valid` | Header byte layout: version, inverse version, payload type, and length all set correctly |
| `test_doip_encode_header_length_field` | All 4 big-endian length bytes populated correctly for a large (0x01020304) length value |
| `test_doip_parse_header_valid` | Parse round-trip — encode then parse returns identical payload type and length |
| `test_doip_parse_header_version_mismatch` | Wrong version byte → `UDS_STATUS_ERR_TP_FRAME_INVALID` |
| `test_doip_parse_header_inv_byte_corrupt` | Corrupt inverse-version byte → `UDS_STATUS_ERR_TP_FRAME_INVALID` |
| `test_doip_header_too_short_rejected` | NULL buffer to `doip_parse_header()`/`doip_encode_header()` → `UDS_STATUS_ERR_NULL_PTR`, both directions |
| `test_doip_handle_routing_activation_default` | Valid default-type Routing Activation → routing active, tester address stored, `DOIP_RA_RESP_OK` sent |
| `test_doip_handle_routing_activation_already_active` | Second Routing Activation on an already-active connection → stays active, responds `DOIP_RA_RESP_OK` (0x10, EDS#726) |
| `test_doip_726_repeat_activation_other_sa_is_0x02_and_close` | Routing Activation with another source address on an activated connection → 0x02, socket closed, registered address kept (EDS#726) |
| `test_doip_770_diagnostic_nack_code_values` | The five diagnostic NACK codes are 0x02 to 0x06, ISO 13400-2:2025 Table 26 (EDS#770) |
| `test_doip_routing_activation_wrong_type_denied` | Non-default activation type → routing stays inactive, `DOIP_RA_RESP_BAD_TYPE` (0x06) sent, socket closed (EDS#726) |
| `test_doip_routing_activation_wrong_source_addr` | An unusual tester address is still stored correctly and activates routing |
| `test_doip_handle_alive_check` | Alive Check Request after activation → Alive Check Response echoes the activated tester's 2-byte address (EDS#368) |
| `test_doip_alive_check_no_routing_activation_needed` | Alive Check succeeds even before routing activation |
| `test_doip_handle_diagnostic_msg_not_activated` | Diagnostic message before routing activation → NACK `DOIP_NACK_INVALID_SRC` (0x02), socket closed (EDS#770) |
| `test_doip_handle_diagnostic_msg_activated` | Diagnostic message after activation → positive ack sent as the first frame |
| `test_doip_handle_diagnostic_negative_ack_invalid_src` | Diagnostic message from a source address that doesn't match the activated tester → NACK `DOIP_NACK_INVALID_SRC` (0x02), socket closed |
| `test_doip_diagnostic_msg_extracts_uds_pdu_correctly` | Positive-ack addressing (src = tester, tgt = ECU) is correct before UDS dispatch |
| `test_doip_diagnostic_msg_calls_uds_core` | `frames_received` counter increments on successful dispatch to the UDS core |
| `test_doip_response_wraps_in_doip_frame` | A UDS response is wrapped in a DiagnosticMessage frame with correct src/tgt addressing (ECU → tester) |
| `test_doip_short_write_reassembles_large_response` | [#105] `doip_send_all()` retries a ~4 KB response through a `tcp_send()` capped at 64 bytes/call, arrives byte-identical |
| `test_doip_short_write_stalled_peer_bounded_retry_gives_up` | [#105] A peer accepting zero bytes ever trips a small, bounded retry cap and returns non-OK (so the caller tears the connection down) instead of hanging |
| `test_doip_short_write_slow_but_progressing_succeeds` | [#105] A slow-but-always-progressing 24-byte/call peer still completes (needs >128 calls — more than a flat attempt cap would allow) |
| `test_doip_max_pdu_size_boundary` | Diagnostic message payload exceeding `UDS_MAX_PAYLOAD_LEN` → NACK `DOIP_NACK_MSG_TOO_LARGE` |
| `test_doip_oversized_response_returns_nrc_0x14` | [#108] A ~4090-byte response (past the 4084-byte DoIP frame budget) downgrades to a UDS NRC 0x14 RESPONSE_TOO_LONG instead of being silently dropped |
| `test_doip_response_4084_bytes_still_sent_positive` | [#108] Exactly 4084 bytes (the largest response that still fits) is sent unmodified as a normal positive response |
| `test_doip_response_4085_bytes_triggers_nrc_0x14` | [#108] Exactly 4085 bytes — one byte past the boundary — triggers the NRC 0x14 downgrade |
| `test_doip_handle_unknown_payload_type_ignored` | Unknown DoIP payload type → `UDS_STATUS_OK`, no frame sent |
| `test_doip_server_init_null_guard` | `eds_doip_server_init(NULL, ...)` → `UDS_STATUS_ERR_NULL_PTR` |
| `test_doip_handle_frame_null_state` | NULL `doip_server_state_t*` → `UDS_STATUS_ERR_NULL_PTR` |
| `test_doip_handle_frame_null_uds` | NULL `uds_server_ctx_t*` → `UDS_STATUS_ERR_NULL_PTR` |
| `test_doip_register_platform_null_guard` | `eds_doip_register_platform(NULL)` → `UDS_STATUS_ERR_NULL_PTR` |

---

## 6. Harness Tests

68 build-and-run tests exercising the compiled stack against specific input sequences.
Run by `build_harness.sh` using GCC on the host.

```bash
bash build_harness.sh
# Expected: 68 tests, 0 failures
```

Harness tests cover scenarios that are difficult to isolate in pure unit tests: multi-module
interaction, end-to-end NRC generation, and the full ISO-TP → UDS → safety wrapper →
handler call chain.

In `--server` mode (what `--can-interface=firmware` drives), the harness also models
what the stack leaves to the integration:
- **ECUReset reboots** (EDS-toolchain#182): once the response is out, the harness
  re-executes itself, a cold boot in which every RAM variable starts over. Its NVM
  (`harness_nvm_store.c`, a file per test) survives, with the security NVM
  callbacks and the DTC mirror wired as generated `uds_init.c` wires them. So the
  SecurityAccess attempt counter and DTC status persist across the reset, and
  session and unlock do not. The test transport reconnects by itself.
- **DTC status is set as an application monitor sets it** (EDS-toolchain#183): a
  harness-only control frame, never on the CAN bus, calls `dtc_database_set_status()`
  (blocked while ControlDTCSetting is off) and saves it to the NVM mirror.
  Tests use `robustness_backend.set_dtc_status()`.
- **Application code an example's handlers call** has a host stand-in
  (`harness/app_stubs/<example>.c`), e.g. sensor_ecu's sensor monitor
  (EDS-toolchain#185).

### What the robustness phases actually cover

The phase table in
[INTEGRATION_GUIDE.md](INTEGRATION_GUIDE.md) lists tests per phase. One
number there is easy to misread, so it is stated plainly here:

**Phase B exercises 10 of the 21 implemented UDS services** — `0x10`, `0x11`,
`0x14`, `0x19`, `0x22`, `0x28`, `0x2E`, `0x31`, `0x3E`, `0x85`. It is the
protocol-behaviour phase: sessions, NRCs, positive and negative responses.

The other ten are covered elsewhere by design, not by omission:

| Not in phase B | Where |
|---|---|
| `0x27` SecurityAccess | phase C — CMAC unlock, lockout, replay |
| `0x34` `0x35` `0x36` `0x37` firmware download | the firmware/DFU tests |
| `0x23` `0x3D` memory access, `0x2A` periodic, `0x2F` IO control | service-specific suites |
| `0x29` Authentication (opt-in, `CONFIG_EDS_AUTH`) | the C unit tests `tests/unit_runnable/test_service_0x29.c`, `test_service_0x29_absent.c`, `test_auth_cert.c`, `test_auth_crypto.c` |

That count is checked automatically. `xaloqi-knowledge`'s
`check_release_docs.py` parses the generated
`test_robustness_B_protocol.py` for the SIDs it actually sends and fails the
docs sweep if the documented figure disagrees — added after the row read
"All 14 UDS services", was corrected to 19 on the assumption it was a stale
total, and turned out to be 10.

#### What the protocol phases verify — the simulator, and the C stack

Phases B, C, E, G, H and I (220 tests in `basic_ecu`) reach their ECU through
`_sim()` / `_req()` in `robustness_backend.py`. Which ECU that is depends on
the mode:

- **Default (`--can-interface=simulator`, public CI):** the generated
  `conftest.py`'s inline **Python model** of EDS. No licence, no harness. A
  claim drawn from this mode is only as good as the model's fidelity to the
  stack.
- **`--can-interface=firmware` (Professional, needs the harness):** each
  `_sim()` starts a fresh compiled harness process, and the same PDUs go to
  the **real C stack** over ISO-TP (#474).

In firmware mode a test cannot read or write the model's state: the ECU handle
has no such attributes. Tests reach state through UDS (session change, a real
seed/key exchange) and observe it through UDS (an all-zero seed means the
level is unlocked; a key for a discarded seed gets 0x24).

Firmware-mode split for `basic_ecu`:

| Phase | Pass on the C stack | Known divergence (strict xfail) | Simulator-only | Total |
|---|---|---|---|---|
| B protocol | 42 | 0 | 1 | 43 |
| C security | 20 | 0 | 0 | 20 |
| E data integrity | 34 | 0 | 1 | 35 |
| G resilience | 34 | 0 | 13 | 47 |
| H protocol precision | 41 | 0 | 0 | 41 |
| I NRC / WDBI / SA | 34 | 0 | 0 | 34 |
| **All** | **205** | **0** | **15** | **220** |

- **Known divergence:** the C stack and the model answer differently. The
  test still runs and is a strict xfail (`@firmware_divergence`) naming the
  issue; when the divergence is fixed it XPASSes and fails the run until the
  mark is removed. **None is open.** The 18 found in October were fixed
  against ISO 14229-1:2026 (#484–#487, #492, #494, EDS-toolchain#178–#181).
- **Simulator-only:** skipped in firmware mode with the reason stated on the
  test:
  - 12 check the model's own DID/routine tables against the YAML.
  - 2 check the model's 0xAA DID fill pattern.
  - 1 sends an empty PDU, which ISO-TP cannot frame.

That fidelity was not checked by anything until 2026-10-16. v1.20.0 changed
the stack's NRCs for 0x22/0x2E/0x31 (EDS#465–#468) and DTC status after a
clear (EDS#448); the model kept the old answers, so these phases went on
asserting behaviour the shipped stack no longer had — 16 tests, green in CI —
along with two long-standing divergences (P2* sent in 10 ms units; 0x35 for a
wrong-length key). The model was corrected and the tests with it.

The tie now: the generated suite runs in `--can-interface=firmware` mode, where
every test is judged by the compiled harness instead of the model, and
EDS-toolchain's release gate requires it to pass for `bms_ecu` (gate 6b), and
the `basic_ecu` robustness phases above to pass the same way (gate 6c). A new
divergence between model and stack therefore fails a release, rather than
passing a qualification count.

### The 68 assertions target `basic_ecu` (#252)

`build_harness.sh --example <name>` builds the harness against another
example's `generated/` sources, which is useful for checking that an
example's generated code compiles and links. **It is not expected to
produce a green run.**

The 68 assertions are written against `basic_ecu`'s specific DIDs and
routines, so against a specialist example they report fixture mismatches
rather than defects:

```bash
bash build_harness.sh --example bms_ecu --run
# 58 pass, 10 fail — all DID/routine fixture mismatches
```

Those ten failures are the correct protocol behaviour. `bms_ecu` does not
declare DIDs `0x0C00`/`0x0500` or routines `0xFF00`/`0xFF01`, so NRC `0x31`
(`requestOutOfRange`) is the right response; the tests simply assume
`basic_ecu`'s fixture. Making the assertions fixture-aware — deriving the
expected DIDs and routines from the selected example's
`diagnostics_config.yaml` — is tracked in #252 and is a considerably larger
change than it looks.

`--example` does still enforce one thing: the selected example must have a
`generated/dtc_config.h`, or the build fails. Without it the harness would
silently register `basic_ecu`'s DTCs instead of the example's own (#249).

---

## 7. Integration Tests

Python tests using `pytest` that simulate a real diagnostic tester sending ISO-TP framed
UDS requests to a running `native_sim` ECU process.

> **No `tests/integration/` directory exists** — the tree below is the real
> layout. Each example's generated suite is a self-contained pytest project;
> there is no single hand-written `tests/integration/` tree to point at.

```
examples/<name>/generated/tests/
├── test_services.py          # Per-service protocol tests
├── test_did_<xxxx>.py        # Per-DID read/write tests (one file per DID)
├── test_firmware_services.py # Same assertions, against the real compiled
│                              # harness instead of the simulator (--firmware)
└── test_robustness_*.py      # 12-phase robustness campaign (A–L)
```

```bash
# One example, simulator mode (no hardware/harness needed)
cd examples/basic_ecu/generated/tests && pytest test_services.py test_did_*.py -v --can-interface=simulator

# Whole repo — this dir's own tests/ + every example, each correctly scoped
bash run_python_tests.sh
```

### Example flow — SecurityAccess denial

```
Tester → ECU  :  2E F1 87 <10 bytes>    (write DID 0xF187 without security unlock)
ECU    → Tester:  7F 2E 33              (NRC 0x33 — securityAccessDenied)
```

---

## 8. DoIP Integration Tests

Added in v1.6.0. 10 pytest tests in `tests/test_doip_integration.py`. They launch the
`basic_ecu_doip` native_sim binary and exercise the ECU over TCP using the
`xaloqi-tester` `DoipBus` transport (Xaloqi TestLab). Tests are automatically skipped
(exit code 5 — treated as success in CI) when TestLab is not installed.

```bash
# Requires basic_ecu_doip native_sim binary built and xaloqi-tester installed
pytest tests/test_doip_integration.py -v --timeout=60
```

**Test coverage:**

| Test | Scenario |
|---|---|
| `test_doip_routing_activation` | Full TCP connect → Routing Activation → positive response |
| `test_doip_read_did_vin` | ReadDataByIdentifier 0xF190 over DoIP — positive response, correct length |
| `test_doip_read_did_serial` | ReadDataByIdentifier 0xF18C over DoIP |
| `test_doip_read_unknown_did` | 0x22 with unknown DID → NRC 0x31 over DoIP |
| `test_doip_session_switch` | DiagnosticSessionControl to extended session over DoIP |
| `test_doip_tester_present` | TesterPresent (suppress bit) — no response, no error |
| `test_doip_security_access_seed` | 0x27 01 → seed response, correct length |
| `test_doip_security_access_denied` | SendKey without RequestSeed → NRC 0x24 |
| `test_doip_read_dtc_information` | 0x19 01 with no active DTCs — empty response |
| `test_doip_concurrent_requests` | Two sequential requests — ECU responds to both without hang |

Environment variables consumed by the test module:

```bash
DOIP_ECU_BINARY        # path to native_sim zephyr.exe (default: build/zephyr/zephyr.exe)
DOIP_ECU_HOST          # ECU IP (default: 127.0.0.1)
DOIP_ECU_PORT          # DoIP port (default: 13400)
DOIP_STARTUP_DELAY_S   # wait before connecting (default: 2.0)
DOIP_TEST_TIMEOUT_S    # per-request timeout (default: 10.0)
```

---

## 9. Code Generation Tests

`tools/testgen.py` generates test suites directly from `diagnostics_config.yaml`. Two output
formats are supported.

### 9.1 pytest output (default)

```bash
python3 tools/testgen.py \
    --config examples/basic_ecu/diagnostics_config.yaml \
    --out    examples/basic_ecu/generated/

cd examples/basic_ecu/generated/tests && pytest . -v
```

Generated test coverage per DID:
- `Read_HappyPath` — positive response, correct SID echo
- `Read_ResponseEcho` — DID bytes echoed at positions [1],[2]
- `Read_ResponseLen` — response length = `data_length + 3` bytes
- `Read_WrongSession` → NRC 0x7F (only generated if `min_session > default`)
- `Read_SecurityLocked` → NRC 0x33 (only generated if `read_security_level > 0`)
- `Read_MultipleTimes` — 5 consecutive reads, consistent length (always generated)
- `Write_HappyPath` — positive write + readback (only generated if write access)
- `Write_WrongLength` → NRC 0x13 (only generated if write access)
- `Write_WrongSession` → NRC 0x7F (only generated if write access + session constraint)
- `Write_SecurityLocked` → NRC 0x33 (only generated if `write_security_level > 0`)

Generated test coverage per DTC:
- Set DTC active → confirm status byte
- Clear DTC → confirm cleared
- `ReadDTCInformation` response includes the DTC

### 9.2 CANoe CAPL output (`--capl` flag)

```bash
# Generate CAPL + pytest:
python3 tools/testgen.py --capl \
    --config examples/basic_ecu/diagnostics_config.yaml \
    --out    examples/basic_ecu/generated/
```

Output in `examples/basic_ecu/generated/tests/capl/`:

| File | Contents |
|---|---|
| `ecu_diagnostics_test_suite.can` | ISO-TP layer, UDS helpers, all service testcases, DID smoke tests, `maintest` |
| `test_did_XXXX.can` | Per-DID exhaustive testcases (conditionally generated per access policy) |
| `test_dtcs.can` | 7 DTC testcases: ClearDTC, RDTCI sub-fns 0x01/0x02/0x06/0x0A, invalid sub-fn |
| `README_CANOE.md` | CANoe workspace import guide, CAN addressing, security key instructions |

**Import into CANoe:** File → New → Test Setup → Add CAPL Test Module → select `ecu_diagnostics_test_suite.can`, then add per-DID and DTC modules. The master module provides the full ISO-TP transport layer so no external CAPL libraries are required.

**Scale:** `basic_ecu` (5 DIDs, 2 DTCs) → 8 `.can` files, 47 `testcase` functions, 8 `testgroup` functions.

---

## 10. System Tests

End-to-end tests running the complete Zephyr firmware on `native_sim`. These validate the
full stack from Zephyr thread scheduling through ISO-TP framing down to DID handler response.

> This describes target end-to-end coverage; there is no `--system` pytest
> flag or `tests/integration/` suite implementing it today. The closest real
> equivalent is `test_firmware_services.py --firmware` (§7 above) — the same
> service/DID assertions run against a real compiled harness binary instead
> of the simulator, though that's a host GCC build, not a `native_sim` Zephyr
> process.

```bash
# Build and run native_sim in background
west build -b native_sim examples/basic_ecu -- -DDIAG_SKIP_CODEGEN=ON \
  -DEXTRA_CONF_FILE=$PWD/boards/native_sim/native_sim.conf \
  -DDTC_OVERLAY_FILE=$PWD/boards/native_sim/native_sim.overlay
west build -t run &

# Target: a system-test suite exercising the running native_sim process
# (not yet implemented — see note above)
```

System test scenarios:

- ECU startup: `uds_generated_init()` completes, DTC mirror loaded from NVM
- Session switching: default → extended → programming → default
- Security unlock: full AES-128-CMAC seed/key exchange
- Multi-DID read: single 0x22 request with multiple DID IDs
- Multi-frame response: DID read triggering FF + CF ISO-TP segmentation
- DTC fault simulation: set DTC active, ReadDTCInformation, ClearDiagnosticInformation

---

## 11. CI Pipeline

All test layers run automatically in GitHub Actions on every push and pull request.

> **This tree is a representative walkthrough, not an exhaustive list** —
> `.github/workflows/ci.yml`'s `jobs:` block is the sole authoritative list
> (22 jobs as of this writing), because a hand-maintained count here has
> already drifted twice (#91, #119). Omitted below on purpose: 7 per-example
> build-verification smoke jobs (`example-ardep`, `example-bms`,
> `example-motor`, `example-sensor`, `example-sensor-frtos`, `example-robot`,
> `example-safeboot` — one per specialist ECU, same shape each time) and
> `zephyr-nxp-s32k` (a second NXP board variant of `zephyr-nxp` below).

```
push / PR
   │
   ├── unit-tests          88 Unity modules via build_tests.sh
   │                       + safety assertion checks (self-test, key gate, write security)
   │
   ├── cmake-ctest-build   The same modules via cmake -S tests + ctest
   │                       + membership assertion vs tests/unit_runnable/
   │
   ├── sanitizers          The same modules via build_tests.sh --sanitize,
   │                       built and run under ASan + UBSan
   │                       + scripts/verify_sanitizer_gate.sh positive gate
   │
   ├── coverage-gate       The same modules via build_tests.sh --coverage (gcov + lcov)
   │                       + per-file line-coverage gate (§12), BLOCKED without lcov
   │
   ├── integration-tests   Generated pytest suite, simulator mode
   │                       + zero dynamic allocation grep gate
   │
   ├── robustness-tests    Robustness Campaign — 439 tests, 12 phases (A–L)
   │
   ├── harness-tests       68 C harness integration tests, MISRA-clean build
   │                       (skips cleanly — Professional tier, sources gitignored)
   │
   ├── sovd-codegen        EDS CDA generation smoke check (no templates needed)
   │
   ├── static-analysis     GCC -fanalyzer
   │
   ├── zephyr-native       Full Zephyr build, native_sim (basic_ecu)
   │
   ├── zephyr-stm32        Cross-compile for STM32 Nucleo-H743ZI2
   │
   ├── zephyr-nxp          Cross-compile for NXP FRDM-MCXN947
   │
   ├── freertos-qemu       FreeRTOS build — QEMU ARM Cortex-M4 (basic_ecu_freertos)
   │
   ├── freertos-safeboot   FreeRTOS OTA DFU compile — QEMU Cortex-M4 (safeboot_freertos_ecu, RAM stub flash)
   │
   └── doip-integration    basic_ecu_doip native_sim build
                           + 32 DoIP unit tests across 2 modules (smoke check via build_tests.sh)
                           + 10 pytest end-to-end tests (skipped when TestLab absent)
```

Every job must pass before a PR can be merged. The tree above names the
test-bearing jobs; the `jobs:` block in `.github/workflows/ci.yml` is the
authoritative list, because a hand-maintained job count here has already
drifted twice (#91, #119) — this line claimed 8.

### FreeRTOS CI job (`freertos-qemu`)

Added in v1.3.0. Builds `examples/basic_ecu_freertos` with `-DEDS_PLATFORM=freertos`
targeting QEMU ARM Cortex-M4. Downloads FreeRTOS-Kernel from GitHub, runs codegen,
builds the ELF, and verifies it exists. The same unit test modules run against the FreeRTOS
platform HAL (they mock the platform layer and are platform-independent).

### SafeBoot CI job (within `unit-tests`)

Added in v1.3.0. Asserts that `zephyr_flash_ops_init()` appears in the generated
`uds_init.c` when `safeboot.enabled: true`. Also verifies that `examples/basic_ecu`
(with `safeboot.enabled` absent/false) does not produce that call — regression guard for
the default path.

### SensorECU FreeRTOS CI job (within `freertos-qemu`)

Added in v1.4.0. Builds `examples/sensor_ecu_freertos` with `-DEDS_PLATFORM=freertos`
targeting QEMU ARM Cortex-M4. Verifies codegen output, asserts the generated DID count
matches the YAML, builds the ELF, and checks binary size.

### FreeRTOS Safeboot CI job (`freertos-safeboot`)

Added in v1.8.0. Compile-only build of `examples/safeboot_freertos_ecu/` targeting
QEMU Cortex-M4 with the RAM stub flash backend (`freertos_flash_ops.c` — no STM32
HAL required). Verifies all 51 translation units compile and `eds_safeboot_freertos.elf`
is produced. Real hardware (STM32H743ZI) path is covered by customer integration.

### DoIP integration CI job (`doip-integration`)

Added in v1.6.0. Three stages:

1. **Build:** `west build -b native_sim examples/basic_ecu_doip` with
   `-DDIAG_SKIP_CODEGEN=ON` (pre-generated files committed). `EDS_DOIP_ONLY_BUILD=1`
   comes from the example's `CMakeLists.txt`, not the command line.
   `-DDIAG_SKIP_CODEGEN=ON` is used because the Jinja2 templates live in the private
   EDS-toolchain repo and are not available in public CI. The committed generated files
   are ground truth and match template output byte-for-byte.

2. **Unit test smoke check:** `bash build_tests.sh` filtered for DoIP tests — verifies
   the 30 `test_doip_server.c` cases pass.

3. **pytest integration:** `tests/test_doip_integration.py` — 10 end-to-end tests over
   TCP loopback using `xaloqi-tester` DoipBus. Exit code 5 (all skipped — xaloqi-tester
   not installed) is treated as success in public CI. Full test run executes in private
   CI where TestLab is present.

---

## 12. Coverage Gate

The CI job **Unit test coverage gate** (`coverage-gate` in
`.github/workflows/ci.yml`) runs on every push and pull request:

```bash
sudo apt-get install lcov            # lcov + genhtml (CI: ubuntu-22.04 package)
bash build_tests.sh --coverage
```

`--coverage` builds the host unit suite (`build_tests.sh`, the same modules as
the `unit-tests` job) with `-fprofile-arcs -ftest-coverage`, runs it, collects
the `.gcda` data with `lcov`, removes system headers, Unity and the test
sources, and writes an HTML report with `genhtml`
(`build_test_host/coverage/html/`). The job uploads that report and the lcov
tracefile as the `unit-test-coverage` artifact. It then checks the line
coverage of every measured source file (`core/`, `transport/`, `config/`,
`platform/` and the `basic_ecu` generated files the suite links) against
`tests/coverage_thresholds.tsv` with `scripts/check_coverage.py`, and writes
the per-file table to the job summary.

| Files | Kind | Minimum line coverage |
|---|---|---|
| `core/uds_safety.c` | hard | 95 % |
| generated `did_safety_*` wrappers | hard | 95 % |
| `config/dtc_mirror.c` | hard | 90 % |
| every other measured file | ratchet | the file's own measured coverage when its row was written (floored to 0.1) |

- A **hard** threshold does not move with the measurement.
- A **ratchet** row may rise and never fall. `check_coverage.py <info> --update`
  raises the rows to a new measurement and adds rows for new files. Lowering a
  row needs a reason in the commit. The table's header states the commit its
  rows were first measured at.
- A measured file with no row fails, and so does a row that matches no file.
- A run without `lcov` or `genhtml` is **BLOCKED** (exit 2) before anything is
  built, never a pass (ADR-005). Before EDS#795, `--coverage` printed a warning
  and exited 0, and no CI job ran it.

The gate measures line coverage only. Branch coverage is in the HTML report
but has no threshold. The numbers are the ones lcov computes on the CI runner;
a local run with another gcc can count a few lines differently, so the CI job
is the gate. Every figure is the line coverage measured on the host suite at a
given commit. It does not say which behaviour is checked: mutation testing
(#359) measures that.

Some of the lines that stay uncovered in `core/uds_safety.c` are defensive
branches no caller can reach (the self-test's own failure returns, a DID count
above `UDS_MAX_DID_COUNT`, the default case of an internal switch). They stay
in the code and in the count; nothing is excluded from the measurement.

### Mutation testing, weekly (#359)

The workflow `mutation weekly` (`.github/workflows/mutation-weekly.yml`, job
"Mutation testing — core slice (Mull)") runs on Saturdays and on demand, not
per PR. It mutates three files, `core/uds_server.c`, `core/uds_session.c` and
`core/uds_security.c`, with [Mull](https://github.com/mull-project/mull)
0.39.2 (clang 18, operator group `cxx_all`), installed from Mull's release
`.deb` files pinned by sha256.

- `scripts/mutation_run.sh` builds `tests/CMakeLists.txt` with clang and the
  Mull IR plugin, checks that the unmutated suite passes, then runs
  `mull-runner` on every CTest executable into one SQLite database. Mull
  mutates the compiled IR, so every mutant builds. The mutant timeout has a
  10 s minimum: Mull's 30 ms default counted slow runs as kills.
- `scripts/mutation_report.py` merges each mutant's rows: **killed** when any
  executable fails, crashes or times out with it; **survived** when none kills
  it and one that runs its line passes; **not-covered** when no executable
  runs its line; **not-executed** otherwise. Survivors that behave exactly
  like the original are listed by hand, with the reason, in
  `tests/mutation/equivalent.tsv` and shown in the job summary as
  **equivalent**. A listed mutant that gets killed fails the job.
- Score = killed / (killed + survived). The floor is in
  `tests/mutation/floor.tsv` (score and executed mutants), declared after the
  first full run (ADR-005). Below the score floor: FAIL. Below the executed
  floor, no floor, a missing tool or a slice file with no mutants: BLOCKED
  (exit 2), never green.

The score, the counts and the survivors go to the job summary and
`test-outcomes.json`, never into the job name. Every figure is measured on the
host suite at a given commit. The test tree is the public checkout.

---

## 13. Fault Injection Testing

The stack must be robust against malformed input. Fault injection scenarios are covered
across unit, harness, and integration layers:

- Malformed UDS requests (wrong SID, truncated payload, extra bytes)
- Incorrect ISO-TP frames (wrong sequence counter, FC with Overflow status)
- Malformed DoIP frames (wrong sync byte, corrupt inverse byte, payload too large, unknown payload type)
- Buffer overflow attempts (request length > static buffer size)
- Invalid session transitions (programming → default without reset)
- Security bypass attempts (send key without prior seed request)
- DID access in wrong session (all 21 services × 3 sessions)
- Rapid repeated SecurityAccess failures (verify lockout delay enforced)
- DoIP DiagnosticMessage before Routing Activation (→ NACK 0x02)

---

## 14. Planned Testing Enhancements

| Enhancement | Phase | Status |
|---|---|---|
| Hardware-in-the-loop (HiL) on Nucleo-H743ZI2 | Phase 10 D2 | Blocked on hardware arrival |
| HiL CI job (self-hosted runner) | Phase 10 D4 | Blocked on D2 |
| `testgen-capl` CI job — render all CAPL templates and verify no `TemplateError` | v1.2 | Planned |
| Fuzz testing of ISO-TP and DoIP state machines | Future | Not yet scheduled |
| WCET measurement from `-fstack-usage` output | Future | Stack usage files generated; analysis script not yet written |
| MISRA C:2012 checker in CI | Future | PC-lint or Polyspace required |
| Formal requirements traceability (REQ-SAFE-* to test IDs) | Future | Part of Safety Manual work product |
