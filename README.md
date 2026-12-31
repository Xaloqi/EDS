# Xaloqi EDS
# Xaloqi Embedded Diagnostics Suite

[![CI](https://github.com/Xaloqi/EDS/actions/workflows/ci.yml/badge.svg)](https://github.com/Xaloqi/EDS/actions/workflows/ci.yml)
[![Version](https://img.shields.io/badge/version-v1.38.0-blue)](https://github.com/Xaloqi/EDS/releases/tag/v1.38.0)
[![License: GPL v2](https://img.shields.io/badge/License-GPL%20v2-blue.svg)](LICENSE)
[![Zephyr](https://img.shields.io/badge/Zephyr-v3.7%2B-brightgreen)](https://zephyrproject.org)
[![Zephyr main (weekly, report-only)](https://github.com/Xaloqi/EDS/actions/workflows/zephyr-main-weekly.yml/badge.svg)](https://github.com/Xaloqi/EDS/actions/workflows/zephyr-main-weekly.yml)

Software Bill of Materials: [sbom.json](sbom.json) (CycloneDX 1.4)

**UDS without AUTOSAR — production-grade ISO 14229 diagnostics for Zephyr RTOS and FreeRTOS, configured in YAML, generated in seconds.**

No AUTOSAR Classic RTE/COM stack to adopt just to get session control,
security access, and DTC handling. Describe your DIDs and DTCs once. Get ISO 14229-compliant C code, ASIL-B-oriented safety wrappers, a full pytest suite, and CANoe CAPL scripts — all from a single `diagnostics_config.yaml`. No boilerplate. No hand-rolled session logic. Runs on `native_sim` in CI and on real CAN hardware the same day.

---

## See it run — no license required

Clone the repo, build the committed `basic_ecu` example, run it under
Zephyr's `native_sim`. No CAN hardware, no commercial license:

```bash
pip install west
west init -m https://github.com/Xaloqi/EDS --mr v1.38.0 eds-workspace
cd eds-workspace && west update   # ~7 GB, about 5 minutes
cd EDS                            # tools/ and examples/ live here, not in eds-workspace/
pip install -r tools/requirements.txt

west build -b native_sim examples/basic_ecu -- -DDIAG_SKIP_CODEGEN=ON \
  -DEXTRA_CONF_FILE=$PWD/boards/native_sim/native_sim.conf \
  -DDTC_OVERLAY_FILE=$PWD/boards/native_sim/native_sim.overlay
west build -t run
```

`examples/basic_ecu/generated/` is committed to the repo, so this builds
and runs on the GPL v2 runtime alone. Regenerating from your *own* YAML is
the licensed step, not evaluating the runtime — see
[Open-core: what's free, what's licensed](#open-core-whats-free-whats-licensed)
below. More boards (STM32 Nucleo, NXP FRDM/S32K) and the full generator
walkthrough: [Quick start](#quick-start).

`-DDIAG_SKIP_CODEGEN=ON` tells the build to use the committed `generated/`
output as-is instead of trying to regenerate it — required here, since a
fresh checkout has no commercial templates. Without it the build fails
outright rather than silently falling back (confirmed against a real CI
checkout — [EDS#198](https://github.com/Xaloqi/EDS/issues/198)).

> **Want to test UDS without writing an ECU first?** →
> [Xaloqi TestLab Core](https://github.com/Xaloqi/xaloqi-testlab-core) — a
> free Python UDS client and ECU simulator, `pip install xaloqi-tester`.

> **Want a complete application built on EDS, not just the runtime?** →
> [Zephyr Reference ECU](https://github.com/Xaloqi/Zephyr-Reference-ECU) — a
> body-control-module app on real NUCLEO-H753ZI hardware: CAN and DoIP
> transports, MCUboot signed-image boot, and Eclipse SOVD/CDA interop, all driven
> from one `diagnostics_config.yaml`.

---

## The problem it solves

Building a UDS diagnostics stack from scratch on Zephyr means solving ISO-TP framing, session state machines, security access, DID dispatch, DTC persistence, and ASIL-B-oriented safety wrappers yourself. Most teams do it once per project, inconsistently, with no reuse.

EDS replaces that with a configuration-driven workflow. Define your ECU's diagnostic interface in YAML. Run the generator. The complete C implementation drops into your Zephyr build.

---

## Open-core: what's free, what's licensed

EDS is dual-licensed. The runtime stack is GPL v2 and the whole thing builds and runs out of the box — the commercial license is for **generating your own configs** and **shipping proprietary firmware**.

| Free — GPL v2 (runtime) / Apache-2.0 (examples) | Licensed — Developer / Professional |
|---|---|
| Full runtime stack: UDS server, ISO-TP, DoIP, security access, ASIL-B-oriented safety chain (`core/`, `transport/`, `config/`, `platform/`) | The code generator's **templates** — `tools/codegen.py` is readable and runs, but needs the commercial `tools/templates/` to produce output |
| Every bundled example **including its committed generated C** — `west build` and run today, no license needed | Test generator (`testgen.py`), ARXML importer, VS Code extension, MCP server, AI assistant |
| Study, modify, and redistribute under GPL v2 | Generating code for **proprietary** firmware; shipping closed-source firmware |
| | Safety documentation package (Professional tier) |

**In short:** clone this repo and you can build, run, and study the full stack and every example for free. A [Developer license](COMMERCIAL_NOTICE.md) adds the generator templates (regenerate from your own YAML) and the right to ship proprietary firmware. Full boundary: [COMMERCIAL_NOTICE.md](COMMERCIAL_NOTICE.md).

**On linking, explicitly:** a commercial license permits you to statically or dynamically link the GPL-licensed runtime stack (`core/`, `transport/`, `config/`, `platform/`) into closed-source ECU firmware and distribute the resulting binary to your OEM or end customer — with no GPL source-disclosure obligation for your own firmware code. Full terms: `LICENSE_COMMERCIAL.txt` §5 ("GPL v2 Runtime and Commercial License Relationship").

---

## 60-second walkthrough

**1. Describe your ECU's diagnostic interface:**

```yaml
# diagnostics_config.yaml
schema_version: 1
metadata:
  ecu_name: "body_controller"
  version: "1.0.0"

can:
  rx_can_id: "0x7E0"   # physical request to this ECU (ASIL-B builds must set both IDs)
  tx_can_id: "0x7E8"

timing:
  p2_server_max_ms:       25
  p2_star_server_max_ms:  5000
  s3_server_timeout_ms:   5000

dids:
  - id: "0xF190"
    name: "VIN"
    data_length: 17
    access: [read]
    min_session: default
    read_security_level: 0
    write_security_level: 0

  - id: "0xF187"
    name: "PartNumber"
    data_length: 10
    access: [read, write]
    min_session: extended
    read_security_level: 0
    write_security_level: 1       # requires SecurityAccess unlock

dtcs:
  - code: "0xD00101"
    description: "Battery voltage above threshold"
    severity: check_at_next_halt
```

**2. Generate everything:**

> **Licensed step** — `tools/codegen.py` requires an EDS Developer or Professional license; the code-generation templates are the commercial deliverable. The runtime stack and the committed example outputs (`examples/*/generated/`) are fully GPL. See [COMMERCIAL_NOTICE.md](COMMERCIAL_NOTICE.md) or [xaloqi.com/eds](https://xaloqi.com/eds).

```bash
python3 tools/codegen.py \
  --config diagnostics_config.yaml \
  --out    generated/ \
  --safety-wrappers \
  --asil-level B \
  --test-gen
```

**3. Build and run:**

```bash
# Simulator (CI, no hardware)
west build -b native_sim examples/basic_ecu -- -DDIAG_SKIP_CODEGEN=ON \
  -DEXTRA_CONF_FILE=$PWD/boards/native_sim/native_sim.conf \
  -DDTC_OVERLAY_FILE=$PWD/boards/native_sim/native_sim.overlay
west build -t run

# STM32 Nucleo-H743ZI2
west build -b nucleo_h743zi examples/basic_ecu -- -DDIAG_SKIP_CODEGEN=ON \
  -DEXTRA_CONF_FILE=$PWD/boards/nucleo_h743zi/nucleo_h743zi.conf \
  -DDTC_OVERLAY_FILE=$PWD/boards/nucleo_h743zi/nucleo_h743zi.overlay
west flash

# NXP FRDM-MCXN947
west build -b frdm_mcxn947/mcxn947/cpu0 examples/basic_ecu -- -DDIAG_SKIP_CODEGEN=ON \
  -DEXTRA_CONF_FILE=$PWD/boards/frdm_mcxn947/frdm_mcxn947.conf \
  -DDTC_OVERLAY_FILE=$PWD/boards/frdm_mcxn947/frdm_mcxn947.overlay
west flash

# NXP MR-CANHUBK3 (S32K344 — also covers S32K312, S32K396)
west build -b mr_canhubk3 examples/basic_ecu -- -DDIAG_SKIP_CODEGEN=ON \
  -DEXTRA_CONF_FILE=$PWD/boards/mr_canhubk3/mr_canhubk3.conf \
  -DDTC_OVERLAY_FILE=$PWD/boards/mr_canhubk3/mr_canhubk3.overlay
west flash
```

The generator produces: DID handler stubs, ASIL-B-oriented safety wrappers, DTC registration tables, a complete UDS init sequence, a pytest suite for every DID and DTC, and optionally CANoe CAPL scripts. Regenerate any time the YAML changes — output is deterministic and CI-verifiable.

---

## Already using Zephyr?

Use EDS as a west module. Add it to your application's `west.yml`:

```yaml
manifest:
  remotes:
    - name: xaloqi
      url-base: https://github.com/Xaloqi

  projects:
    - name: EDS
      remote: xaloqi
      revision: v1.38.0
      path: modules/eds
```

Then run `west update`. Zephyr picks up the Kconfig symbols from `zephyr/module.yml` automatically — `CONFIG_UDS_*`, `CONFIG_ISOTP_*`, and `CONFIG_DIAG_*` are available in your `prj.conf` without any manual include path changes.

The module registers Kconfig only; it does not build any sources for you, and `core/` and `transport/` have no `CMakeLists.txt`. Each EDS example has its own self-contained `CMakeLists.txt` that lists the runtime sources. To add EDS to your own app, list them the same way:

```cmake
# In your app's CMakeLists.txt, after find_package(Zephyr):
set(EDS_ROOT ${ZEPHYR_XALOQI_EDS_MODULE_DIR})   # Zephyr sets this from `name: xaloqi-eds` in zephyr/module.yml
include(${EDS_ROOT}/cmake/eds_service_sources.cmake)
target_sources(app PRIVATE ${EDS_SERVICE_SRCS})
# ...plus the include directories and the rest of the target_sources() list.
```

Start from [`examples/basic_ecu/CMakeLists.txt`](examples/basic_ecu/CMakeLists.txt) (the `DIAG_ROOT` block and `target_sources(app PRIVATE ...)`) or [`docs/INTEGRATION_GUIDE.md`](docs/INTEGRATION_GUIDE.md) Step 3; the file list there is the one that links.

---

## What you get

| Capability | Detail |
|---|---|
| **UDS stack** | 21 services: 0x10 0x11 0x14 0x19 0x22 **0x23** 0x27 0x28 0x29 **0x2A** 0x2E 0x2F 0x31 0x34 0x35 0x36 0x37 **0x3D** 0x3E 0x85 0x86 · SID 0x23: direct memory read · SID 0x29: authentication, opt-in with `CONFIG_EDS_AUTH` (see Security) · SID 0x86: ResponseOnEvent, onDTCStatusChange only, events on CAN and DoIP, opt-in with `CONFIG_EDS_ROE` · SID 0x2A: periodic push (SLOW/MEDIUM/FAST) · SID 0x3D: direct memory write · DIDs served by the stack: 0xF186 (active session), 0xF184 (programming fingerprint, when configured), 0xFF00 (`3.0.0.0`: names the ISO 14229-1 edition implemented, not a conformance claim) · SID 0x19 sub-functions (19): 0x01-0x0E 0x14-0x16 0x1A 0x55 (0x16 and 0x1A with an extended-data layout, 0x05 with stored-data records); not served: 0x17-0x19 (user-defined memory), 0x42 (WWH-OBD), 0x56 (readiness groups); 0x0F-0x13 are not defined in ISO 14229-1:2026 |
| **ISO-TP transport** | SF / FF / CF / FC · N_As / N_Bs / N_Cr timing · STmin sub-ms range |
| **DoIP transport** | DoIP diagnostic server subset (ISO 13400-2 routing activation + diagnostic messaging) — Routing Activation · DiagnosticMessage dispatch · Positive/Negative Ack · Alive Check · UDP discovery (on by default) · Zephyr (zsock_*) and FreeRTOS+LwIP bindings · same UDS core, no code changes. UDP vehicle identification (0x0001–0x0003), vehicle announcement, entity status and diagnostic power mode are implemented; the DoIP Feature Matrix in [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) §6.2 lists what is not (OEM activation type, several TCP clients, TLS, IPv6). **Running DoIP next to a tick task, or next to CAN?** Run the diagnostic executor (`eds_doip_set_executor()`): one thread owns the UDS server and each transport posts its requests to it; [`examples/dual_transport_ecu`](examples/dual_transport_ecu/) is the CAN + DoIP reference and [`docs/threading_guide.md`](docs/threading_guide.md) "Dual-Transport Concurrency" explains it. `eds_doip_set_lock_callbacks()` is deprecated (see [`docs/INTEGRATION_GUIDE.md`](docs/INTEGRATION_GUIDE.md) §5b); production builds need the executor or, for this release, the callbacks. |
| **ASIL-B-oriented safety chain** | 5-step DID validation enforced at codegen time — cannot be bypassed at runtime |
| **Security** | AES-128-CMAC seed / 4-byte key response ([threat model](SECURITY.md#security-architecture-notes)) · configurable per-session levels · lockout with NVM persistence · keys from your code, OTP (Zephyr 4.4+, tested against Zephyr's OTP emulator) or your HSM · opt-in (`CONFIG_EDS_AUTH`): implements SID 0x29 certificate exchange, unidirectional, with an X.509 ECDSA-P256 profile; validity dates are not checked ([guide](docs/INTEGRATION_GUIDE.md#authentication)) · MCUboot examples require a signed image and refuse a lower version (a software check) |
| **Hardware RNG, per board** (Zephyr v3.7) | NUCLEO-H743ZI/H753ZI: yes. FRDM-MCXN947 and MR-CANHUBK3: **no**, so 0x27 seeds are development-only there and 0x29 refuses every challenge; the FRDM-MCXN947 has one on Zephyr 4.4+ ([per board](docs/SECURITY_NOTICE.md#entropy-per-board-zephyr-examples)) |
| **DTC persistence** | NVM mirror survives power cycles · 0x14 ClearDTC · 0x19 ReadDTCInformation |
| **Code generation** | YAML → 19 Jinja2 templates · CLI · reproducible deterministic output |
| **Test generation** | YAML → pytest suite per DID and DTC · simulator mode (no hardware) · firmware harness mode |
| **CANoe CAPL** | YAML → `.can` scripts for CANoe import · per-DID, per-DTC, core services |
| **Machine-readable description** | `--description` flag: YAML → `eds_description.json` — identity, transport, timing, sessions, the services served, DIDs with typed encodings, DTCs with their snapshot and extended-data records, routines · JSON Schema in `schema/` (Apache-2.0) · EDS's own format, not ODX and not an ASAM SOVD capability description |
| **ODX-D export** | `--odx` flag: the description → `<ecu>.pdx`, an ODX-D 2.2.0 export generated with [odxtools](https://github.com/mercedes-benz/odxtools) (optional: `pip install -r tools/requirements-odx.txt`, Python ≥ 3.10) · one base variant, DOPs from the typed encodings, DTCs, snapshot records as ENV-DATA, CAN/DoIP comparams · read back and decoded by odxtools in CI; checked against the ISO schema outside CI, on a licensed copy ([Integration Guide §7c.3](docs/INTEGRATION_GUIDE.md#7c3-what-is-checked)) |
| **SOVD CDA** *(deprecated, use `--description`)* | `--sovd` flag: YAML → `sovd_cda.json` — DIDs, DTCs, routines, transport, all 19 services · SOVD-inspired field names, not a conformant ASAM SOVD / ISO 17978-3 capability description · DoIP ECUs include `logicalAddress` and `port` |
| **VS Code extension** | Inline YAML validation · hover docs · one-click codegen · auto-run on save · status bar indicator |
| **MCP server** | `tools/mcp_server.py` — exposes `generate_did_config`, `run_codegen`, `validate_asil_b`, `explain_uds_error` to Claude, Cursor, and any MCP host. Included with Developer and Professional licenses. |
| **ECU examples** | 16 in `examples/`: basic · basic\_doip · basic\_freertos · basic\_doip\_freertos · basic\_cda\_demo · CAN FD · dual transport (CAN + DoIP) · BMS · motor controller · ARDEP · sensor · sensor\_freertos · safeboot · safeboot\_freertos · robot joint · vehicle state — 5–35 DIDs each, Zephyr and FreeRTOS |
| **Agent skill** | `extras/agent-skill/SKILL.md` — lets an AI agent check a `diagnostics_config.yaml` with the free tools: validate it, run a campaign on the tester's simulator, build an example for native_sim, test it over vcan, and read a release's evidence. CI follows the steps literally in a fresh container. |
| **Wireshark dissector** | `extras/wireshark/eds.lua` — UDS service names · NRC descriptions · ISO-TP frame types · DoIP payload decode · load in 3 steps |
| **CI pipeline** | GitHub Actions — unit tests · integration tests · Zephyr builds (native_sim + STM32) · FreeRTOS ARM · MISRA analysis · DoIP integration · SOVD CDA · full robustness campaign |

**Safety properties verified by CI on every commit:**
- Zero dynamic memory allocation (`malloc`/`free` grep gate)
- `uds_safety_self_test()` present and abort-guarded in every generated init file (ISO 26262-6 §9.4.3)
- `ASIL_B_REQUIRE_WRITE_SECURITY = True` — write-capable DIDs without a security gate are a fatal codegen error
- `GEN_SAFETY_DID_COUNT` in generated headers matches YAML ground truth

---

## Quick start

### Prerequisites

```bash
pip install west
west init -m https://github.com/Xaloqi/EDS --mr v1.38.0 eds-workspace
cd eds-workspace && west update   # ~7 GB, about 5 minutes
cd EDS                            # tools/ and examples/ live here, not in eds-workspace/
pip install -r tools/requirements.txt
```

Every later command in this README runs from `eds-workspace/EDS`.

### Run the basic ECU example

> **No license? Skip the codegen step.** This example's generated code is committed under `examples/basic_ecu/generated/` — pass `-DDIAG_SKIP_CODEGEN=ON` to `west build` (below) to use it as-is on the GPL runtime, no commercial templates needed. The `codegen.py` step below regenerates it and **requires a Developer/Professional license** (templates are commercial — see [COMMERCIAL_NOTICE.md](COMMERCIAL_NOTICE.md)).

```bash
# Generate code from the bundled example config  (licensed step — see note above)
python3 tools/codegen.py \
  --config examples/basic_ecu/diagnostics_config.yaml \
  --out    examples/basic_ecu/generated/ \
  --safety-wrappers --asil-level B --test-gen

# Build and run in simulator  (works without a license — generated/ is committed)
west build -b native_sim examples/basic_ecu -- -DDIAG_SKIP_CODEGEN=ON \
  -DEXTRA_CONF_FILE=$PWD/boards/native_sim/native_sim.conf \
  -DDTC_OVERLAY_FILE=$PWD/boards/native_sim/native_sim.overlay
west build -t run
```

### Run the FreeRTOS example (QEMU ARM Cortex-M4)

```bash
# Clone FreeRTOS kernel
git clone --depth=1 https://github.com/FreeRTOS/FreeRTOS-Kernel.git /opt/freertos-kernel

# Generate code (same YAML as basic_ecu)
# Licensed step — requires a Developer/Professional license (templates are commercial).
# No license? This example's generated/ is committed; skip straight to west build.
python3 tools/codegen.py \
  --config examples/basic_ecu_freertos/diagnostics_config.yaml \
  --out    examples/basic_ecu_freertos/generated/ \
  --safety-wrappers --asil-level B --no-manifest

# Build for QEMU ARM Cortex-M4
cmake -B build_freertos \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain/arm-none-eabi.cmake \
  -DEDS_PLATFORM=freertos \
  -DFREERTOS_DIR=/opt/freertos-kernel \
  -DBOARD=qemu_cortex_m4 \
  -GNinja \
  examples/basic_ecu_freertos
ninja -C build_freertos
```

For the full FreeRTOS integration guide (callbacks, NVM, reset, production porting), see [`docs/INTEGRATION_GUIDE.md`](docs/INTEGRATION_GUIDE.md#4-freertos-integration).

### Independent conformance vectors

Protocol conformance is checked against byte-level vectors **we did not write**,
ported from three independently authored, MIT-licensed projects:

| Standard | Vector source | Test module |
|---|---|---|
| ISO 15765-2 (ISO-TP) | `pylessard/python-can-isotp` | `tests/unit_runnable/test_isotp_conformance_vectors.c` |
| ISO 13400-2 (DoIP) | `jacobschaer/python-doipclient` | `tests/unit_runnable/test_doip_conformance_vectors.c` |
| ISO 14229-1 (UDS SID framing) | `pylessard/python-udsoncan` | `tests/unit_runnable/test_uds_sid_conformance_vectors.c` |

They run as part of `build_tests.sh`, need no hardware, and each module's header
records the exact upstream tag it was ported from.

**Why this exists:** a stack validated only by its own vendor's tester proves
consistency, not conformance. Porting these surfaced three real ISO 13400-2
defects in our own DoIP implementation ([#369](https://github.com/Xaloqi/EDS/issues/369),
[#371](https://github.com/Xaloqi/EDS/issues/371),
[#368](https://github.com/Xaloqi/EDS/issues/368)) on first contact — all three
since fixed.

**Scope limit, stated plainly:** these cover protocol *mechanics* — framing,
NRCs, sequence and timing behaviour. They are not an ISO conformance
certification, and they say nothing about any particular ECU's DID or DTC
content.

### Change one line, watch every artifact move

`diagnostics_config.yaml` is the single source of truth: it generates the C
handlers, the pytest suite, the SOVD CDA descriptor, and (Developer/
Professional tier) the CANoe CAPL suite. "Single source of truth" is an easy
claim to make and a cheap one to check — so here's a script that checks it:

```bash
bash scripts/demo_gtm18_one_did_change.sh
```

Changes one field in a scratch copy of `examples/ardep_ecu`'s config (DID
0xF187's `data_length`, 11 → 14), regenerates every artifact from it, and
shows you the diff. Nothing is staged or faked — same `codegen.py` and
`tools/testgen.py` (when present) as any real run. Public tier gets the C
sources and the SOVD CDA descriptor; the pytest and CAPL sides need the
commercial toolchain, and the script says so plainly rather than silently
doing less than it claims.

**One framing worth stating outright, since it's easy to hear as the opposite
claim:** this generates *to* these four formats *from* a definition we own —
not *from* someone else's schema. `sovd_cda.json` is EDS's own CDA
configuration descriptor, not an ASAM SOVD or ISO 17978 artifact.

### A real SOVD tester, not just our own — a reference target for the OpenSOVD/CDA ecosystem

An EDS ECU is a UDS (ISO 14229-1) component that a SOVD server's classic diagnostic adapter maps as ISO 17978-3 clause 8 describes; shown with the Eclipse OpenSOVD CDA.

The independent conformance vectors above check protocol mechanics against
known-good byte sequences. This checks something different: does EDS
actually interoperate with somebody else's real, independent implementation
of the other side of the wire — the real Eclipse OpenSOVD Classic
Diagnostic Adapter (CDA), not a simulator standing in for it.

```bash
bash scripts/demo_can_sovd_cda_interop.sh
```

One command, no prior Zephyr/west setup required — the only host
prerequisite is Docker. It builds `examples/basic_ecu_cda_demo` for
Zephyr's `native_sim` against a real host SocketCAN device (not Zephyr's
in-process loopback, which can only ever talk to itself), builds the real
[Eclipse OpenSOVD Classic Diagnostic
Adapter](https://github.com/eclipse-opensovd/classic-diagnostic-adapter)
from its own public source, and joins the two over a virtual CAN pair —
all inside containers this script builds and tears down itself. No sudo
required: the virtual CAN pair is created via `docker run
--cap-add=NET_ADMIN`, not a host privilege escalation.

It then exercises what a fictional ODX test fixture can't, because nothing
answers on the other end of one: a real multi-frame ISO-TP read, session
control, SecurityAccess with real AES-128-CMAC cryptography (computed
independently from the real seed EDS sends over the wire), and
RoutineControl — all against real, unmodified `core/`, `transport/` and
`platform/` code, routed entirely through the CDA's own SOVD HTTP API.

**Stated plainly:** this script is CAN only. The real CDA discovers DoIP
gateways exclusively by UDP vehicle identification, which EDS answers since
[EDS#392](https://github.com/Xaloqi/EDS/issues/392) (on by default); this
script does not exercise the CDA over DoIP. And
`examples/basic_ecu_cda_demo` carries two diagnostic IDs chosen to match
the CDA's own shipped test fixture rather than EDS's own convention —
disclosed in that example's own README, not quietly carried. This proves
EDS is a real, runnable test target for SOVD/CDA tooling; it is not a
claim that EDS is "the" SoDeV diagnostics layer.

### Run the test suite

```bash
# 87 Unity unit tests (host-native, no Zephyr SDK needed)
bash build_tests.sh

# 68 harness integration tests (Professional tier — requires harness/ sources)
# bash build_harness.sh

# Generated pytest suite (simulator mode) — needs the free xaloqi-tester package
# (Apache-2.0, `pip install xaloqi-tester`). Live-transport runs (real CAN/DoIP,
# SOVD) need the commercial xaloqi-tester-pro on top; see
# docs/TESTING_STRATEGY.md for what pytest --collect-only's full count breaks down into
# and which subset runs with only tools/requirements.txt installed.
cd examples/basic_ecu/generated/tests
pip install -r requirements_testgen.txt   # xaloqi-tester (free) — separate from tools/requirements.txt
pytest test_services.py test_did_*.py -v --can-interface=simulator
cd -    # back to the repo root

# Whole Python suite (repo tests/ + every example, each correctly scoped) —
# the canonical entrypoint; prints a PASS/BLOCKED/FAIL summary per suite
# (ADR-005 execution-truth semantics — BLOCKED means "ran, but below its
# declared floor or no floor declared", never a silent pass)
bash run_python_tests.sh
```

> A bare `pytest` from the repo root only collects `tests/` (see
> `pytest.ini`) — every example's `generated/tests/` is its own
> self-contained pytest project and must be run scoped to its own
> directory, exactly as shown above. `run_python_tests.sh` runs all of them
> for you. It executes **2,184 of 3,377** collected cases in a Developer-tier
> checkout (the Developer ZIP unpacked into this repo; a plain clone is the
> Community tier, has no `tools/templates` or `testgen.py`, and executes fewer)
> and **3,298 of 3,377** with the
> Professional-tier `harness/` build present — the gap is cases gated on
> commercial prerequisites (TestLab, the firmware harness, or the
> `tools/templates` codegen ZIP), not failures. Not every executed case
> runs the C stack: the robustness campaign's protocol phases (B, C, E, G,
> H, I) check the generated suite's Python simulator, a model of the stack.
> The release gate ties that model to the compiled firmware; see
> [what the protocol phases verify](docs/TESTING_STRATEGY.md#what-the-protocol-phases-verify--the-simulator-and-the-c-stack).
> See [docs/TESTING_STRATEGY.md](docs/TESTING_STRATEGY.md) for the per-suite
> breakdown.

### GUI configurator

> **Included in Developer and Professional tiers** — not part of the open-source runtime.
> [Get access → xaloqi.com/eds](https://xaloqi.com/eds#pricing)

![Xaloqi EDS GUI — live dashboard showing DIDs panel with sensor readings, DTC panel with active faults, Security Access walkthrough, Routines panel, and Raw Frames ISO-TP log](docs/assets/gui_dashboard.svg)

*Eight panels: DIDs (read/write with live sparklines) · DTCs (active faults + status byte) · Security (seed/key exchange) · Routines (start/stop/results) · Raw Frames (ISO-TP log) · Console · Configurator · Overview. Demo mode runs without hardware — no CAN hardware required.*

---

## Architecture

```
diagnostics_config.yaml
        │
        ▼  python3 tools/codegen.py   (licensed — Developer/Professional)
┌─────────────────────────────────────────┐
│  Generated C (ASIL-B-oriented)          │
│  did_handlers.c  did_safety_wrappers.c  │
│  uds_init.c      safety_config.h        │
└────────────────┬────────────────────────┘
                 │
┌────────────────▼────────────────────────┐
│  UDS Server Core  (core/)               │
│  21 service handlers · session FSM      │
│  security manager · ASIL-B-oriented dispatcher   │
└────────────────┬────────────────────────┘
                 │
┌────────────────▼────────────────────────┐
│  Transport (transport/)                 │
│  ┌─────────────────────────────────┐   │
│  │ ISO-TP (isotp.c)                │   │
│  │ SF/FF/CF/FC · full timing       │   │
│  └─────────────────────────────────┘   │
│  ┌─────────────────────────────────┐   │
│  │ DoIP (transport/doip/)          │   │
│  │ ISO 13400-2 · TCP/IP            │   │
│  └─────────────────────────────────┘   │
└────────────────┬────────────────────────┘
                 │
        CAN bus / Ethernet
```

**No dynamic memory. No recursion. Static buffers only.**  
Every DID read or write passes the same ordered checks before its callback runs
(`core/uds_safety.c`; the service handlers and the generated `did_safe_*()` wrappers both call them):

```
Step 1  Pointers valid?                                  → internal error, no DID access
Step 2  DID exists and supports this access
        (read / write) in the active session?            → NRC 0x31 requestOutOfRange
Step 3  Security level unlocked?                         → NRC 0x33 securityAccessDenied
Step 4  Length: write data equals the DID length,
        read buffer holds the DID?                       → NRC 0x13 incorrectMessageLengthOrInvalidFormat
Step 5  The DID callback runs
```

For a write, the length check runs before the security check (ISO 14229-1:2026
Figure 27). A service that the active session or security level does not allow
at all is refused before this chain, by the service access table (NRC 0x7F or
0x33). Details and the requirement behind each step:
[`docs/Safety_Model.md`](docs/Safety_Model.md) §5.

| Directory | Contents |
|---|---|
| `core/` | UDS server, session manager, security manager, service handlers |
| `transport/` | ISO-TP state machine, CAN driver binding · `transport/doip/` — DoIP server (ISO 13400-2), Zephyr and FreeRTOS+LwIP platform bindings |
| `config/` | DID database, DTC database, NVM mirror |
| `platform/` | Platform abstraction layer — `platform/zephyr/` (Zephyr HAL) · `platform/freertos/` (FreeRTOS HAL) · `platform_api.h` (shared interface) |
| `tools/` | `codegen.py`, `testgen.py`, 19 Jinja2 templates |
| `ide/vscode-extension/` | YAML validation, hover docs, Run Codegen command *(Developer/Professional tier)* |
| `examples/` | basic\_ecu · basic\_ecu\_doip · basic\_ecu\_freertos · basic\_ecu\_doip\_freertos · basic\_ecu\_cda\_demo · sensor\_ecu · sensor\_ecu\_freertos · safeboot\_ecu · safeboot\_freertos\_ecu · robot\_joint\_controller\_ecu · canfd\_ecu · vehicle\_state\_ecu · bms\_ecu · motor\_controller\_ecu · dual\_transport\_ecu · ardep\_ecu (16) · each with its own `generated/` subfolder |
| `gui/` | React/TypeScript configurator + live dashboard *(Developer/Professional tier)* |
| `tests/` | 87 Unity unit tests, harness, Python integration tests |

---

## ECU examples

Every example ships with its generated C committed — clone, build, and
inspect without a license.

**Building a BMS?** → [`examples/bms_ecu/`](examples/bms_ecu/) ·
**Motor controller?** → [`examples/motor_controller_ecu/`](examples/motor_controller_ecu/) ·
**Working with DoIP?** → [`examples/basic_ecu_doip/`](examples/basic_ecu_doip/) ·
**CAN and DoIP on one ECU?** → [`examples/dual_transport_ecu/`](examples/dual_transport_ecu/) ·
**Using FreeRTOS?** → [`examples/basic_ecu_freertos/`](examples/basic_ecu_freertos/) ·
**Need safe firmware update?** → [`examples/safeboot_ecu/`](examples/safeboot_ecu/)

| Example | DIDs | DTCs | Routines | Boards | Evidence |
|---|---|---|---|---|---|
| `basic_ecu` | 5 | 2 | 3 | native\_sim, Nucleo-H743ZI2, FRDM-MCXN947, MR-CANHUBK3 | **hardware-validated** (FRDM-MCXN947, an NXP MCX industrial MCU: UDS and ISO-TP conformance vectors, 4000-byte ISO-TP burst and P2 timing over CAN at 500 kbit/s; DTCs stored in internal flash by the append NVM backend survive an ECU reset (`11 01`)); **compile-verified** (Nucleo-H743ZI2, MR-CANHUBK3, native\_sim) |
| `basic_ecu_freertos` | 5 | 2 | 3 | QEMU Cortex-M4, any FreeRTOS MCU | **compile-verified** (QEMU Cortex-M4) |
| `basic_ecu_doip` | 5 | 2 | 3 | NUCLEO-H753ZI, FRDM-MCXN947, MR-CANHUBK3, native\_sim (loopback), any Zephyr Ethernet board | **hardware-validated** (NUCLEO-H753ZI, real Ethernet; FRDM-MCXN947, on-board Ethernet, test random generator, store on real flash with the append backend: 0x14 and the SecurityAccess attempt counter kept over a reset; received frames over 1512 bytes are dropped on Zephyr v3.7.0, #648; a 30 minute DoIP soak passed once with `CONFIG_NET_TC_TX_COUNT=1`, and without it the ECU stopped answering after about 12 minutes of load, #703); **compile-verified** (MR-CANHUBK3; NUCLEO-H753ZI with the DTC mirror on real flash, append backend, which has not run on hardware) |
| `basic_ecu_doip_freertos` | 5 | 2 | 3 | QEMU Cortex-M4, any FreeRTOS + LwIP Ethernet MCU (STM32H7, i.MX RT) | **compile-verified** (QEMU Cortex-M4) |
| `dual_transport_ecu` | 5 | 2 | 3 | native\_sim (SocketCAN and TAP), FRDM-MCXN947, NUCLEO-H753ZI; classic CAN or CAN FD | **compile-verified** (native\_sim; FRDM-MCXN947, classic and FD; NUCLEO-H753ZI); runtime smoke on native\_sim in CI: a CAN tester (vcan) and a DoIP tester (TAP) at once, classic and FD; **run on a board, in part** (FRDM-MCXN947 700-90818 A1, 2026-11-28, EDS 2f24b77: `core_validation` over CAN and over DoIP, session ownership across both buses, a 2 442-request mix on both buses with the ECU's own `request_count` equal, and one CAN FD round trip passed; a 30 minute soak failed three times out of three at about 15 minutes, [EDS#669](https://github.com/Xaloqi/EDS/issues/669), a net TX buffer leak; with `CONFIG_NET_TC_TX_COUNT=1` ([EDS#677](https://github.com/Xaloqi/EDS/pull/677), merged) a clean build passed it on 2026-11-29, one run; NUCLEO-H753ZI not run) |
| `sensor_ecu` | 7 | 4 | 2 | native\_sim, NUCLEO-H743ZI2, any Zephyr sensor board | **compile-verified** (native\_sim; NUCLEO-H743ZI2 with its NVM on the board's flash partition, not run on hardware; FRDM-MCXN947 builds on Zephyr 4.4 or later only, [#645](https://github.com/Xaloqi/EDS/issues/645)) |
| `sensor_ecu_freertos` | 7 | 4 | 2 | QEMU Cortex-M4, STM32F4, Nucleo-H743ZI2 | **compile-verified** (QEMU Cortex-M4) |
| `safeboot_ecu` | 5 | 3 | 2 | NUCLEO-H753ZI, Nucleo-H743ZI2, MR-CANHUBK3 (Zephyr 4.4 or later, sysbuild); MCUboot required | **hardware-validated** (NUCLEO-H753ZI, CAN); **compile-verified** (MR-CANHUBK3, with MCUboot) |
| `safeboot_freertos_ecu` | 5 | 3 | 2 | Nucleo-H743ZI2 (FreeRTOS under MCUboot) / QEMU Cortex-M4 (no bootloader, CRC only) | **compile-verified** (QEMU Cortex-M4; Nucleo-H743ZI2 with MCUboot, signed and `imgtool verify`-ed, not run on hardware) |
| `robot_joint_controller_ecu` | 17 | 6 | 4 | native\_sim (simulated joint; loopback and SocketCAN variants) | **compile-verified** (native\_sim); runtime smoke over vcan in CI; fault record run on a NUCLEO-H753ZI; no joint hardware |
| `canfd_ecu` | 5 | 0 | 0 | native\_sim (loopback and SocketCAN on an MTU-72 vcan), FRDM-MCXN947 (`boards/frdm_mcxn947/frdm_mcxn947_canfd.overlay`) | **hardware-validated** (FRDM-MCXN947: one CAN FD frame with BRS at 500 kbit/s / 2 Mbit/s; the multi-frame FD cases not run on a board); **compile-verified** (native\_sim; NUCLEO-H743ZI2 and FRDM-MCXN947 with the NVM on the board's flash partition, the FRDM one not run on hardware); CAN FD runtime smoke against Linux can-isotp in CI |
| `bms_ecu` | 24 | 10 | 5 | native\_sim, NUCLEO-H743ZI2, FRDM-MCXN947 | **compile-verified** (native\_sim; NUCLEO-H743ZI2 and FRDM-MCXN947 with the NVM on the board's flash partition, not run on hardware) |
| `motor_controller_ecu` | 27 | 8 | 6 | native\_sim, NUCLEO-H743ZI2, FRDM-MCXN947 | **compile-verified** (native\_sim; NUCLEO-H743ZI2 and FRDM-MCXN947 with the NVM on the board's flash partition, not run on hardware) |
| `ardep_ecu` | 35 | 19 | 6 | ardep (Mercedes-Benz ARDEP board, in the ARDEP Zephyr workspace), native\_sim | **compile-verified** (native\_sim, and the `ardep` board in ARDEP's own workspace); not run on an ARDEP board |
| `basic_ecu_cda_demo` | 6 | 2 | 4 | native\_sim (host SocketCAN) | **compile-verified** (native\_sim); the CDA interop script above drives it, run by hand, not in CI |
| `vehicle_state_ecu` | 5 | 2 | 2 | native\_sim (loopback) | **compile-verified** (native\_sim) |

**What the Evidence column means** (added for
[#329](https://github.com/Xaloqi/EDS/issues/329) — before it, nothing in this
repo said which targets had ever been flashed). Each example carries the
strongest label that is true of it:

| Label | Means | Proof |
|---|---|---|
| **hardware-validated** | Flashed onto real silicon and exercised, with measurements recorded | [`docs/PERFORMANCE.md`](docs/PERFORMANCE.md) — DWT cycle-counter figures from a NUCLEO-H753ZI (Cortex-M7 @ 480 MHz, `-Os`): `safeboot_ecu` over CAN/ISO-TP, `basic_ecu_doip` over the board's onboard MAC+PHY |
| **compile-verified** | Compiled and linked in CI for the named target, and **never flashed** | CI jobs `zephyr-native`, `zephyr-stm32`, `zephyr-nxp`, `zephyr-nxp-s32k`, `zephyr-nxp-s32k-mcuboot`, `zephyr-ardep`, `zephyr-stm32-safeboot`, `freertos-safeboot-mcuboot`, `zephyr-examples-native`, `freertos-qemu`, `freertos-safeboot`, `freertos-examples`, `doip-integration` |

**All sixteen examples are now at least compile-verified, and two have been on a
bench.** For the first thirteen that became true on 2026-10-02 and was not true
before (`basic_ecu_cda_demo`, `vehicle_state_ecu` and `dual_transport_ecu` were
added to the CI matrix later), which is worth stating rather than quietly presenting as always-so:

- Until then, **six of the twelve had never been compiled for any target** and a
  seventh, `basic_ecu_doip_freertos`, had no CI coverage at all. Their
  `example-*` jobs validate YAML and committed `generated/` files and never
  invoke a compiler — [#98](https://github.com/Xaloqi/EDS/issues/98) ("7 of 12
  examples are never built by any CI job") was closed by adding exactly those
  jobs, so the gap it named outlived its own fix.
- Compiling them for the first time ([#332](https://github.com/Xaloqi/EDS/pull/332))
  immediately found **three real defects in two examples**
  ([#333](https://github.com/Xaloqi/EDS/issues/333)): `ardep_ecu` used an enum
  deleted by an earlier MISRA cleanup, and `sensor_ecu` listed a source file
  that does not exist *and* guarded its device lookups with `DT_HAS_ALIAS`, which
  is not a Zephyr macro. All three are fixed; the jobs now keep them honest.

Read **compile-verified** literally: it means the committed generated code
compiles and links against the stack on that target. It is not a claim that the
example has run anywhere, and for the `native_sim` entries it is not a claim
about the physical board named in the Boards column. All sixteen ship complete,
committed generated code and are architecturally identical in how they wire the
stack — that is why they are useful as references — but only two have been on a
bench.

`sensor_ecu_freertos` joined this table on 2026-10-02; the example has existed
all along but the table listed only 11 of the 12.

Cross-transport behaviour against a real bus is proven separately, not here:
[`xaloqi-compatibility-tests`](https://github.com/Xaloqi/xaloqi-compatibility-tests)
runs the UDS matrix over a real host `vcan0` and a real DoIP/TCP bridge on
Zephyr targets, and its `COVERAGE.md` states exactly what is and is not claimed.

Fourteen of the sixteen examples ship a generated test suite (`generated/tests/`); `basic_ecu_cda_demo` and `vehicle_state_ecu` do not (the latter has a TestLab campaign in `campaigns/` instead). Run `pytest` against the simulator in under 60 seconds, no CAN hardware needed.

**`TODO [APPLICATION]` convention:** every hardware/NVM-backed DID or routine accessor in these examples is tagged in-code, e.g. `/* TODO [APPLICATION]: Read VIN from NVM. */` in `examples/basic_ecu/src/main.c`. This marks exactly where a customer's application must supply real hardware I/O. The examples demonstrate integration architecture, not complete or certified ECU functionality — do not treat them as evidence that final vehicle behavior is correct.

---

## Safety and compliance

EDS targets ASIL-B candidate status (ISO 26262-6:2018). The following work products are included with the current release:

| Work product | Status |
|---|---|
| Safety Manual (EDS-SM-001) | Peer reviewed — current revision ships in the Professional package (`CUSTOMER_NOTICE.md` lists it) |
| Requirements Traceability Matrix | Every requirement (REQ-SAFE, DFU, DTC, flash, timing, …) with its ASIL, implementation, tests and coverage status |
| MISRA C:2012 deviation log | Complete — zero open violations |
| ASIL-B-oriented 5-step wrapper chain | Generated, CI-verified on every codegen run |
| `uds_safety_self_test()` | Present in every generated init sequence |
| WCET analysis | Cortex-M7 figures measured on a NUCLEO-H753ZI at v1.37.0 for the CAN and DoIP request paths, in [`docs/PERFORMANCE.md`](docs/PERFORMANCE.md): the **maximum observed, not a bound** |

### Release evidence

From v1.38.0, each [GitHub Release](https://github.com/Xaloqi/EDS/releases) carries `evidence.json` and the files it
lists: the release-gate summary, the MISRA report and the line-coverage tracefile of the tag's CI run, the output of
the three conformance-vector modules, `sbom.json`, the SPDX tarballs, the mutation floor and `docs/PERFORMANCE.md`.
The manifest records the SHA-256 and size of each file and the commit of the tag. `scripts/gen_evidence_manifest.py
--verify` checks that the files you downloaded are the ones the release produced; how, in
[INSTALL.md](INSTALL.md#optional-verify-the-release-evidence). The manifest does not judge a result (each file holds
its own) and is not signed: it shows the files agree with each other and with the tag.

**AES key placeholder notice:** `core/uds_security_algo.c` ships with placeholder AES-128 keys. A compile-time gate (`CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY`) and a runtime guard in the generated init sequence prevent accidental deployment. See the Security Integration Guide (Professional tier — xaloqi.com) for the OEM key injection procedure.

---

## Build → Test with Xaloqi

EDS is the **build** side of the Xaloqi workflow. [Xaloqi TestLab Core](https://github.com/Xaloqi/xaloqi-testlab-core)
is the **test** side — a free, Apache-2.0 Python UDS client and ECU
simulator (`pip install xaloqi-tester`).

```text
diagnostics_config.yaml
          │
          ▼
   ┌──────────────┐
   │  Xaloqi EDS  │  BUILD
   └──────┬───────┘
          │ generated C / native_sim / real hardware
          ▼
   ┌──────────────┐
   │   TestLab    │  TEST
   └──────────────┘
```

Not just a diagram: [Xaloqi Compatibility Tests](https://github.com/Xaloqi/xaloqi-compatibility-tests)
runs the same UDS campaign against every combination of transport (CAN,
DoIP) and RTOS (Zephyr, FreeRTOS) this repo ships examples for, using
TestLab Core's Python client against EDS's C runtime — a genuine
cross-language, cross-implementation check, not two halves of one
codebase validating each other. **Honestly:** the virtual-ECU check
there is green and reproducible by anyone; the real-transport matrix
(including this repo's own `DoIP Integration` CI job, see
[EDS#230](https://github.com/Xaloqi/EDS/issues/230)) is still being
wired up — tracked openly rather than claimed prematurely.

Want to test a UDS ECU before implementing one? →
[Xaloqi TestLab Core](https://github.com/Xaloqi/xaloqi-testlab-core)

---

## Licensing

| Tier | License | Price | Includes |
|---|---|---|---|
| **Community** | GPL v2 | Free | Runtime stack + examples |
| **Developer** | Commercial | €690 / year | Codegen + testgen + all examples + integration guide |
| **Professional** | Commercial | €1,990 / year | Developer + Safety Manual + MISRA log + RTM |

The runtime stack (`core/`, `transport/`, `config/`, `platform/`) is GPL v2.  
ECU examples (`examples/`) are Apache 2.0.  
The JSON Schemas in `schema/` (the description, `eds_description.schema.json`, and the release evidence manifest, `evidence.schema.json`) are Apache 2.0.  
Code generation tools and Safety Manual require a commercial license.

The runtime is GPL v2, so you can use it in a product under GPL v2's terms, including its source-disclosure obligations. Shipping it inside closed-source firmware needs a commercial license (see the open-core table above and [COMMERCIAL_NOTICE.md](COMMERCIAL_NOTICE.md)).

→ **[Commercial licenses](https://xaloqi.com/eds#pricing)**  
→ **[License activation & tier details](docs/COMMERCIAL_ONBOARDING.md)**

---

## Documentation

- [`docs/GETTING_STARTED.md`](docs/GETTING_STARTED.md) — zero-to-running in 15 minutes
- [`docs/COMMERCIAL_ONBOARDING.md`](docs/COMMERCIAL_ONBOARDING.md) — license activation, ZIP contents, CI/Docker setup, tier comparison
- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — full module map and design decisions
- [the Security Notice — seed entropy requirements](docs/SECURITY_NOTICE.md) — TRNG requirements, all-zero seed rejection, development-mode LFSR fallback vs. production fail-closed behaviour (see also [`SECURITY.md`](SECURITY.md)). Full OEM key injection and HSM offload guide is included with the Professional tier (xaloqi.com).
- [`docs/Safety_Model.md`](docs/Safety_Model.md) — ASIL-B-oriented architecture, REQ-SAFE-* traceability
- [`docs/TESTING_STRATEGY.md`](docs/TESTING_STRATEGY.md) — test layers, coverage targets, HiL plan
- [`docs/AI_CONTEXT.md`](docs/AI_CONTEXT.md) — MCP server setup, tool reference, Claude/Cursor integration guide
- [`CONTRIBUTING.md`](CONTRIBUTING.md) — contribution guide
- [`SECURITY.md`](SECURITY.md) — vulnerability disclosure policy

---

## Requirements

- **Zephyr RTOS**: v3.7+, West 1.2+, CMake ≥ 3.20
  CI gates on Zephyr 3.7; a weekly report-only job builds against Zephyr `main` with warnings as errors (`basic_ecu` / `basic_ecu_doip` / `safeboot_ecu` on `nucleo_h753zi`, `basic_ecu_doip` on `xenvm`, the `native_sim` examples, plus a deprecation sweep; list in [`.github/zephyr-main/builds.tsv`](.github/zephyr-main/builds.tsv)).
- **FreeRTOS**: FreeRTOS-Kernel (any recent release), `arm-none-eabi-gcc` (CI is pinned to [ARM GNU Toolchain 13.3.rel1](https://developer.arm.com/-/media/Files/downloads/gnu/13.3.rel1/binrel/arm-gnu-toolchain-13.3.rel1-x86_64-arm-none-eabi.tar.xz), which bundles newlib — a separate `libnewlib-arm-none-eabi` package is not required with that toolchain), CMake ≥ 3.20
- **DoIP (optional)**: LwIP 2.x (any MCU with Ethernet) for FreeRTOS targets; Zephyr networking stack (`CONFIG_NETWORKING=y`) for Zephyr targets
- Python 3.9+ with `pyyaml`, `jinja2`, `pytest`
- Node.js 18+ (GUI only)

---

## Start here

**Just want to see an ECU run?**

```bash
west init -m https://github.com/Xaloqi/EDS --mr v1.38.0 eds-workspace
cd eds-workspace && west update && cd EDS
west build -b native_sim examples/basic_ecu -- -DDIAG_SKIP_CODEGEN=ON \
  -DEXTRA_CONF_FILE=$PWD/boards/native_sim/native_sim.conf \
  -DDTC_OVERLAY_FILE=$PWD/boards/native_sim/native_sim.overlay
west build -t run
```

**Want to test UDS without implementing an ECU first?** →
[Xaloqi TestLab Core](https://github.com/Xaloqi/xaloqi-testlab-core)

**Want to generate your own ECU configuration?** →
[xaloqi.com/eds](https://xaloqi.com/eds)
