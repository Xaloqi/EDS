# Architecture — Xaloqi EDS

**Version:** v1.39.0  
**Status:** Production-ready. All CI jobs passing.

---

## 1. Overview

The Xaloqi EDS is a modular automotive diagnostics stack for Zephyr RTOS and FreeRTOS-based
ECUs. It implements a complete UDS (ISO 14229) server over two transports:

- **ISO-TP (ISO 15765-2)** over CAN — the original and primary transport
- **DoIP (ISO 13400-2)** over Ethernet/TCP — added in v1.6.0, Zephyr and FreeRTOS+LwIP bindings

Both transports use the same UDS server core, ASIL-B-oriented safety wrappers, and YAML-driven code
generation. Transport selection is a one-line change in `diagnostics_config.yaml`. Both can be
active in the same build, but nothing inside the UDS server core serializes concurrent access
to it if you do — see [`docs/threading_guide.md`](threading_guide.md)'s "Dual-Transport
Concurrency" section before combining CAN and DoIP in one ECU.

The system is structured to support:

- Deterministic embedded behavior — no dynamic allocation, no recursion
- ASIL-B-oriented safety design — 5-step mandatory validation on every DID access
- Configuration-driven diagnostics — YAML in, C code out
- Zephyr RTOS native integration — CAN drivers, threading, timers
- Scalable DID and DTC databases — static tables, compile-time bounds

---

## 2. Architectural Principles

**Layered design.** Protocol logic, transport, safety validation, and generated data tables are in
separate layers with explicit interfaces. No layer reaches across into a non-adjacent layer.

**Configuration-driven diagnostics.** Diagnostics behavior is defined in `diagnostics_config.yaml`,
not hardcoded. The code generator produces DID handlers, safety wrappers, DTC tables, and the
complete init sequence. Changing a DID means editing YAML and re-running codegen — not editing C.

**Safety-first.** Every DID access must pass a 5-step ASIL-B-oriented validation chain generated at codegen
time. The chain cannot be disabled by runtime configuration. Violations produce UDS-compliant
negative responses and increment a violation counter accessible for field diagnostics.

**No dynamic memory.** No `malloc` or `free` anywhere in the stack. All buffers are statically
allocated with compile-time bounds. CI enforces this with a `grep`-based no-malloc check.

**No recursion.** All state machines use explicit state variables. The ISO-TP state machine and UDS
session FSM are iterative, not recursive.

**Explicit error model.** Every public API function returns `uds_status_t`. No `void` return on
any safety path. Initialization guards (initialized flags) on all context structures.

---

## 3. High-Level Architecture

```
+----------------------------------------------------------+
|                    ECU Application                       |
|   (vehicle logic, sensors, actuators, DID handlers)      |
+----------------------------------------------------------+
                           │
                           ▼
+----------------------------------------------------------+
|                     UDS Server                           |
|   Service dispatcher — 21 SIDs                           |
|   Session manager (default / extended / programming)     |
|   Security manager (AES-128-CMAC, levels 1–N)            |
+----------------------------------------------------------+
                           │
                           ▼
+----------------------------------------------------------+
|            ASIL-B-oriented Safety Validation             |
|   5-step DID access chain (generated, non-bypassable)    |
|   uds_safety_self_test() callable at boot                |
|   Violation counters + last_violation_code               |
+----------------------------------------------------------+
                           │
                           ▼
+----------------------------------------------------------+
|               Diagnostics Databases                      |
|   DID database — read/write handlers, access rules       |
|   DTC database — status flags, severity                  |
|   NVM DTC mirror — fault history across resets           |
+----------------------------------------------------------+
                           │
                           ▼
+----------------------------------------------------------+
|                 Transport Layer                          |
|                                                          |
|   ┌─────────────────────────┐  ┌──────────────────────┐ |
|   │  ISO-TP (ISO 15765-2)   │  │  DoIP (ISO 13400-2)  │ |
|   │  SF/FF/CF/FC            │  │  TCP/IP              │ |
|   │  N_As/N_Bs/N_Cs/N_Cr   │  │  Routing Activation  │ |
|   │  STmin sub-ms range     │  │  DiagnosticMessage   │ |
|   └────────────┬────────────┘  └──────────┬───────────┘ |
+----------------------------------------------------------+
                 │                           │
                 ▼                           ▼
          CAN bus / loopback         Ethernet (TCP port 13400)
```

---

## 4. Repository Structure

```
embedded-diagnostics-suite/
│
├── core/
│   ├── uds_server.c/h          # Central UDS request handler and dispatcher
│   ├── uds_session.c/h         # Session FSM (default / extended / programming)
│   ├── uds_security.c/h        # SecurityAccess manager (AES-128-CMAC)
│   ├── uds_safety.c/h          # Safety self-test, violation counters
│   ├── eds_fault_record.c/h    # Fatal error -> DTC at the next boot (opt-in, EDS#870)
│   └── uds_services/
│       ├── service_0x10.c      # DiagnosticSessionControl
│       ├── service_0x11.c      # ECUReset
│       ├── service_0x14.c      # ClearDiagnosticInformation
│       ├── service_0x19.c      # ReadDTCInformation
│       ├── service_0x22.c      # ReadDataByIdentifier
│       ├── service_0x23.c      # ReadMemoryByAddress
│       ├── service_0x27.c      # SecurityAccess
│       ├── service_0x28.c      # CommunicationControl
│       ├── service_0x2A.c      # ReadDataByPeriodicIdentifier
│       ├── service_0x2e.c      # WriteDataByIdentifier
│       ├── service_0x2F.c      # InputOutputControlByIdentifier
│       ├── service_0x31.c      # RoutineControl
│       ├── service_0x34.c      # RequestDownload
│       ├── service_0x35.c      # RequestUpload
│       ├── service_transfer_common.h  # Shared parse/validate helpers (0x34+0x35)
│       ├── service_0x36.c      # TransferData
│       ├── service_0x37.c      # RequestTransferExit
│       ├── service_0x3D.c      # WriteMemoryByAddress
│       ├── service_0x3e.c      # TesterPresent
│       └── service_0x85.c      # ControlDTCSetting
│
├── transport/
│   ├── isotp.c/h               # ISO-TP state machine (SF/FF/CF/FC)
│   ├── can_transport.c/h       # CAN frame abstraction
│   ├── zephyr_can.c/h          # Zephyr CAN driver binding  [CAN path]
│   └── doip/                   # DoIP transport (v1.6.0)    [DoIP path]
│       ├── doip_server.c/h     # ISO 13400-2 ECU server — platform-agnostic core
│       ├── zephyr_lwip.c/h     # Zephyr BSD-socket binding (zsock_*)
│       └── freertos_lwip.c/h   # FreeRTOS + LwIP binding (lwip_socket)
│
├── config/
│   ├── did_database.c/h        # DID registration and lookup
│   ├── dtc_database.c/h        # DTC registration and status
│   ├── dtc_mirror.c/h          # NVM DTC mirror (fault history across resets)
│   └── dtc_data_store.c/h      # DTC snapshot / extended-data records (EDS#388)
│
├── platform/
│   ├── platform_api.h              # Platform-neutral interface (both HALs implement this)
│   ├── uds_flash_ops.c/h           # Flash ops registration singleton (platform-independent)
│   ├── zephyr/                     # Zephyr RTOS HAL
│   │   ├── zephyr_port.c/h         # CAN init, timestamps, ECU reset, NVM flush
│   │   ├── zephyr_mutex.c/h        # k_mutex wrapper (diag_mutex_t)
│   │   ├── zephyr_timer.c/h        # k_timer + k_sem 1ms tick
│   │   ├── zephyr_wdt.c/h          # Zephyr WDT driver binding
│   │   ├── zephyr_flash_ops.c/h    # MCUboot secondary-slot flash (DFU)
│   │   ├── nvm_store.c/h           # Zephyr NVS backend (production)
│   │   ├── nvm_store_mock.c        # RAM-backed NVM stub (native_sim / host tests)
│   │   ├── platform_doip.h         # eds_doip_platform_start() declaration
│   │   └── platform_doip.c         # DoIP registration shim → zephyr_lwip.c
│   └── freertos/                   # FreeRTOS HAL
│       ├── freertos_platform_api.c # eds_platform_* — reset, NVM flush, uptime, init
│       ├── freertos_can.c/h        # can_transport_ops_t over static ISR-safe queue
│       ├── freertos_nvm.c          # nvm_store_* routing customer NVM ops
│       ├── platform_doip.h         # eds_doip_platform_start_freertos() declaration
│       └── platform_doip.c         # DoIP registration shim → freertos_lwip.c
│
├── generated/                  # !! DO NOT HAND-EDIT — overwritten by codegen !!
│   ├── did_database.c          # Generated DID registration table
│   ├── did_handlers.c/h        # Generated handler declarations
│   ├── did_safety_wrappers.c/h # Generated ASIL-B-oriented 5-step wrapper chain
│   ├── dtc_database.c          # Generated DTC registration table
│   ├── uds_init.c/h            # Generated init sequence
│   ├── config.h                # Generated compile-time constants
│   └── safety_config.h         # Generated ASIL compile-time assertions
│
├── tools/
│   ├── codegen.py              # Main generator: YAML → C/H (19 templates)
│   ├── testgen.py              # Test generator: YAML → pytest + CANoe CAPL (v1.1.0)
│   ├── config_parser.py        # YAML validation and parsing helpers
│   └── templates/              # Jinja2 templates for all generated files
│       ├── *.c.j2 / *.h.j2        C/H templates (codegen.py)
│       ├── *.py.j2                 pytest templates (testgen.py)
│       ├── ecu_diagnostics_test_suite.can.j2   CAPL master suite
│       ├── test_did_XXXX.can.j2                CAPL per-DID tests
│       └── test_dtcs.can.j2                    CAPL DTC tests
│
├── ide/
│   └── vscode-extension/           # VS Code extension (publisher: eds-diagnostics)
│       ├── src/
│       │   ├── extension.ts         # Activation, commands, status bar
│       │   ├── validator.ts         # In-process YAML validation (squiggles)
│       │   ├── hoverProvider.ts     # Key-path resolver + HoverProvider
│       │   ├── hoverDocs.ts         # Documentation for all YAML keys
│       │   └── codegenRunner.ts     # Terminal-based codegen execution
│       ├── schemas/
│       │   └── diagnostics_config.schema.json  # JSON Schema auto-applied to YAML files
│       └── package.json             # publisher: eds-diagnostics; activates on .yaml
├── gui/                        # React/TypeScript configurator + live dashboard
│   ├── src/components/
│   │   ├── ConfiguratorPanel.tsx  # YAML DID/DTC editor + codegen trigger
│   │   ├── CodegenSection.tsx     # Run Codegen button, live terminal output
│   │   └── ...                    # Dashboard panels (overview, dids, dtcs, ...)
│   ├── src/store/
│   │   ├── useDashboardStore.ts   # WebSocket state + codegen event handling
│   │   └── useConfiguratorStore.ts # YAML config state + export/import
│   └── server/bridge.py           # WebSocket bridge: ECU ↔ GUI + codegen runner
│
├── examples/                    # 16 example ECUs total
│   ├── basic_ecu/              # Minimal reference ECU (start here)
│   ├── bms_ecu/                # Battery Management System
│   ├── motor_controller_ecu/   # Motor controller with speed/torque DIDs
│   ├── ardep_ecu/              # ARDEP reference platform with DFU
│   └── ...                     # + 12 more (DoIP, FreeRTOS, SafeBoot, sensor, robot, CAN FD variants)
│
├── tests/
│   ├── unit_runnable/          # Canonical Unity unit tests (88 modules)
│   ├── runner/                 # Shared Unity test-main scaffolding — build_tests.sh
│   │                           # and tests/CMakeLists.txt each link one module's
│   │                           # object against libeds_testable.a (built once) + this
│   ├── mocks/                  # Zephyr port mock + NVM mock for host builds
│   └── CMakeLists.txt          # CTest path — mirrors build_tests.sh's source list
│
├── build_tests.sh              # Runs all 88 unit test modules (repo root, not scripts/)
├── build_harness.sh            # Runs all 68 harness tests (repo root, not scripts/;
│                                # Professional tier — harness/ sources are gitignored)
└── run_python_tests.sh         # Canonical entrypoint for the whole Python suite —
                                 # repo tests/ + every example, each correctly scoped
```

The Python generated/robustness suites (`examples/*/generated/tests/`) are not
shown above — see [TESTING_STRATEGY.md](TESTING_STRATEGY.md) for the full
Python test layout and how to run them.

---

## 5. UDS Server Core

### Service Dispatcher

The central entry point for all UDS requests. Receives a parsed UDS PDU from the ISO-TP layer,
looks up the SID in the dispatch table, and calls the corresponding service handler.

**21 implemented service handlers** (0x29 only with `CONFIG_EDS_AUTH`, 0x86 only with `CONFIG_EDS_ROE`):

| SID  | Service |
|------|---------|
| 0x10 | DiagnosticSessionControl |
| 0x11 | ECUReset |
| 0x14 | ClearDiagnosticInformation |
| 0x19 | ReadDTCInformation |
| 0x22 | ReadDataByIdentifier |
| 0x23 | ReadMemoryByAddress |
| 0x27 | SecurityAccess |
| 0x28 | CommunicationControl |
| 0x29 | Authentication (opt-in, `CONFIG_EDS_AUTH`) |
| 0x2A | ReadDataByPeriodicIdentifier |
| 0x2E | WriteDataByIdentifier |
| 0x2F | InputOutputControlByIdentifier |
| 0x31 | RoutineControl |
| 0x34 | RequestDownload |
| 0x35 | RequestUpload |
| 0x36 | TransferData |
| 0x37 | RequestTransferExit |
| 0x3D | WriteMemoryByAddress |
| 0x3E | TesterPresent |
| 0x85 | ControlDTCSetting |
| 0x86 | ResponseOnEvent (opt-in, `CONFIG_EDS_ROE`; onDTCStatusChange only, EDS#828) |

### ReadDTCInformation (0x19) sub-functions

`core/uds_services/service_0x19.c`. Every supported sub-function checks its
exact request length (NRC 0x13); anything else is NRC 0x12.

| Sub-function | Name | Notes |
|---|---|---|
| 0x01 | reportNumberOfDTCByStatusMask | |
| 0x02 | reportDTCByStatusMask | |
| 0x03 | reportDTCSnapshotIdentification | EDS#388. Stored snapshot records; empty without a layout |
| 0x04 | reportDTCSnapshotRecordByDTCNumber | EDS#388. Without a layout: record 0xFF only, DTC + status; other records NRC 0x31 |
| 0x05 | reportDTCStoredDataByRecordNumber | EDS#734. Stored-data records, their own number space; with `CONFIG_EDS_DTC_STORED_DATA_POOL_BYTES` and a layout that has them, NRC 0x12 otherwise |
| 0x06 | reportDTCExtDataRecordByDTCNumber | EDS#388. Without a layout: record 0xFF only, DTC + status; other records NRC 0x31 |
| 0x07 | reportNumberOfDTCBySeverityMaskRecord | EDS#145 |
| 0x08 | reportDTCBySeverityMaskRecord | EDS#145. DTCFunctionalUnit is always 0x00 |
| 0x09 | reportSeverityInformationOfDTC | EDS#145. Unknown DTC: NRC 0x31 |
| 0x0A | reportSupportedDTC | |
| 0x0B | reportFirstTestFailedDTC | EDS#145, see below |
| 0x0C | reportFirstConfirmedDTC | EDS#145, see below |
| 0x0D | reportMostRecentTestFailedDTC | EDS#145, see below |
| 0x0E | reportMostRecentConfirmedDTC | EDS#145, see below |
| 0x14 | reportDTCFaultDetectionCounter | |
| 0x15 | reportDTCWithPermanentStatus | |
| 0x55 | reportWWHOBDDTCWithPermanentStatus | EDS#602. The 0x15 DTCs for the ECU's one functional group (`wwh_obd.functional_group`); another group: NRC 0x31; none declared: NRC 0x12. A declared group makes every DTCFormatIdentifier 0x04 |

Also served: 0x16 reportDTCExtDataRecordByRecordNumber and 0x1A
reportSupportedDTCExtDataRecord (EDS#145, with extended-data records in the
layout). Not supported (NRC 0x12): 0x17-0x19 (user-defined memory), 0x42
(WWH-OBD), 0x56 (readiness groups); 0x0F-0x13 are not defined in ISO
14229-1:2026.

**Severity.** `severity` in `diagnostics_config.yaml` becomes the DTCSeverity
byte (ISO 14229-1:2026 Annex D.3, Tables D.10-D.12): 0x20 `maintenance_only`, 0x40
`check_at_next_halt` (the default), 0x80 `check_immediately`, 0x00 `none`,
each with bit 0 (DTCClass_0, unclassified) set. `tools/codegen.py`
`_DTC_SEVERITY_BYTES` is the mapping.

**First / most recent records (0x0B-0x0E).** `config/dtc_database.c` updates
them when `dtc_database_set_status()` raises testFailed or confirmedDTC from 0
to 1. They do not age. ClearDiagnosticInformation of all groups empties all
four; clearing one DTC empties those that name it. They are persisted with the
status mirror (`NVM_KEY_DTC_RECORDS`, 19 bytes, CRC-32), so they survive a power
cycle exactly as far as the status bytes do: both are written by
`dtc_mirror_flush_all()`, and a status change not yet flushed is lost for both.

**Snapshot and extended-data records (0x03, 0x04, 0x06; EDS#388).**
`config/dtc_data_store.c` holds two byte pools sized at build time
(`EDS_DTC_SNAPSHOT_POOL_BYTES`, `EDS_DTC_EXTDATA_POOL_BYTES`, default 0: the
module compiles out) and a const layout the application registers: per DTC,
its records, their pool offsets and, for a snapshot, its DIDs. `dtc_entry_t`
does not change. At testFailed 0 to 1, `dtc_database_set_status()` reads the
DTC's snapshot DIDs and application extended data into a stack buffer in the
caller's thread without the DTC lock, then writes the status and copies the
buffer under the lock in one critical section (only if the edge still holds).
0x14 clears a DTC's records with its status; a permanent DTC keeps them. Both
pools are persisted by `dtc_mirror_flush_all()` before the status mirror, each
as one CRC-checked record (`NVM_KEY_DTC_SNAPSHOTS`, `NVM_KEY_DTC_EXTDATA`)
carrying a CRC of the layout, so a record written for another layout is
dropped at load. That order means a power loss between the keys never leaves
a cleared status with old records. No schema bump: new keys, as
`NVM_KEY_DTC_RECORDS`.

### Session Manager (`core/uds_session.c`)

Tracks the active diagnostic session. Handles session switching, P3 timeout management,
and TesterPresent keep-alive. Supported sessions: `default` (0x01), `programming` (0x02),
`extended` (0x03).

### Security Manager (`core/uds_security.c`)

Implements the SecurityAccess (0x27) seed/key protocol. Algorithm: AES-128-CMAC. Tracks
the active security level, enforces the delay timer after failed attempts, and counts
failed attempts per session. The `xor_stub` algorithm is available for development builds
only — it must not be used in production firmware.

**Single security context per process:** `core/uds_security_algo.c` holds all key
material and derivation state (`s_level_keys[]`, `s_sequence`, `s_rng_cb`, `s_derive_cb`,
`s_lfsr`, `s_placeholder_keys[]`) in module-static globals. The module is not
re-entrant or instantiable — there is exactly one active security context per
process/image, by design, matching the one-ECU-personality-per-image deployment model
the stack targets. A binary that tries to run two independent ECU personalities (or
security contexts) in the same process will have the second instance silently share,
and potentially clobber, the first instance's keys and sequence state. A multi-instance
design needs a separate process/image per security context.

---

## 6. Transport Layer (`transport/`)

Two transports share the same UDS server core. Transport selection is a build-system
choice, not a YAML field: it's made in the example's `CMakeLists.txt` (source file
list + the `EDS_DOIP_ONLY_BUILD` compile define — see `examples/basic_ecu_doip/CMakeLists.txt`).
`ecu.transport`/`ecu.doip` in `diagnostics_config.yaml` feeds the generated SOVD CDA
(`sovd_cda.json`) only; it does not affect which transport code a firmware build
compiles (EDS#352).

### 6.1 ISO-TP (ISO 15765-2) — `transport/isotp.c`

Implements ISO 15765-2 in full:

| Frame Type | Direction | Description |
|---|---|---|
| Single Frame (SF) | Rx/Tx | Payload ≤ 7 bytes — single CAN frame |
| First Frame (FF) | Rx/Tx | First segment of a multi-frame message |
| Consecutive Frame (CF) | Rx/Tx | Subsequent segments, sequence-numbered |
| Flow Control (FC) | Rx/Tx | CTS / Wait / Overflow from receiver |

All four timing parameters are implemented: N_As, N_Bs, N_Cs, N_Cr. The state machine is
iterative (no recursion). The Zephyr CAN driver binding in `platform/zephyr/zephyr_can.c` abstracts
the platform-specific CAN API.

**TX padding (`ISOTP_TX_PADDING`, default off):** When enabled, unused bytes in all transmitted
SF, FF (CAN FD escape), CF, and FC frames are padded with `ISOTP_TX_PADDING_BYTE` (default `0xCC`)
and DLC is extended to 8 (Classic CAN) or the next valid CAN FD DLC. Required for OEM testers that
expect fixed-length frames. See [docs/ISOTP_PADDING.md](ISOTP_PADDING.md).

### 6.2 DoIP (ISO 13400-2) — `transport/doip/`

Added in v1.6.0. Implements the ECU (entity) side of the DoIP diagnostics protocol over TCP.

#### DoIP Feature Matrix (current as of EDS#392, ISO 13400-2)

| Feature | Payload type | Status | Notes |
|---|---|---|---|
| TCP server on port 13400 | — | ✅ Implemented | `eds_doip_server_run()`, blocking loop |
| DoIP header version check | — | ✅ Implemented | Version 0x02, inverse byte 0xFD validated on every frame (0x02 is the ISO 13400-2:2012 protocol version) |
| Generic header NACK (TCP) | 0x0000 | ✅ Implemented | [EDS#571] 0x00 bad pattern (then close), 0x01 unknown type (message discarded, connection kept), 0x02 too large (then close, see `doip_server.c`), 0x04 invalid length for the type (then close) |
| Routing Activation Request | 0x0005 | ✅ Implemented | Activation type 0x00 (Default) only |
| Routing Activation Response | 0x0006 | ✅ Implemented | Response codes 0x00 (denied), 0x01 (all sockets registered and active: a second tester while the current one passed an alive check, [EDS#409]), 0x10 (OK), 0x11 (already active) |
| Alive Check Request | 0x0007 | ✅ Implemented | Answered without routing activation requirement. [EDS#409] Also sent: when a second tester connects, the current one gets 0x0007 and has `DOIP_ALIVE_CHECK_TIMEOUT_MS` (500 ms, ISO A_DoIP_Alive_Check) to send any frame, or it is closed and the second tester takes the slot |
| Alive Check Response | 0x0008 | ✅ Implemented | 2-byte source-address field per ISO 13400-2:2019 Table 28 ([EDS#368](https://github.com/Xaloqi/EDS/issues/368), fixed); pre-activation sends 0x0000 (no tester yet accepted — see `doip_send_alive_check_response()`'s comment) |
| Diagnostic Message | 0x8001 | ✅ Implemented | Source/target address validation → `uds_server_process_request()` |
| Diagnostic Message Positive Ack | 0x8002 | ✅ Implemented | Sent before UDS dispatch per ISO 13400-2 §9.5 |
| Diagnostic Message Negative Ack | 0x8003 | ✅ Implemented | NACK codes: 0x03 (invalid src), 0x04 (unknown tgt), 0x05 (too large), 0x07 (not routed) |
| Single active TCP connection | — | ✅ Implemented | Sequential accept; routing state reset on new connection. [EDS#409] Contention: alive check, then replace a dead tester or refuse the newcomer with 0x01 |
| UDP socket on port 13400 | — | ✅ Implemented | [EDS#392] On by default (`CONFIG_EDS_DOIP_DISCOVERY` / `EDS_DOIP_DISCOVERY`); served on the server thread, waited on together with TCP |
| Vehicle Identification Request | 0x0001 | ✅ Implemented | Accepts version 0x02, or the 0xFF default version testers use for this request; answered to the requester's address and port |
| Vehicle Identification Request w/ EID | 0x0002 | ✅ Implemented | Answered only if the EID matches, otherwise silence |
| Vehicle Identification Request w/ VIN | 0x0003 | ✅ Implemented | Answered only if the VIN is available and matches |
| Vehicle Identification Response / Announcement | 0x0004 | ✅ Implemented | VIN via the 0xF190 safety wrapper under the UDS lock (17 × 0x00 + sync status 0x10 when not available), LA, EID = MAC, GID = EID unless configured, further action 0x00. Announced 3× at 500 ms after a 0–500 ms wait (A_DoIP_Announce_*), at start and on IPv4 address add |
| Entity Status Request/Response | 0x4001/0x4002 | ✅ Implemented | Node type 0x01, max sockets 1, open 0/1, max data size 4096 |
| Diagnostic Power Mode Request/Response | 0x4003/0x4004 | ✅ Implemented | 0x01 ready, or an integrator callback |
| Generic header NACK (UDP) | 0x0000 | ✅ Implemented | Codes 0x00/0x01/0x02/0x04; response types (0x0000/0x0004/0x4002/0x4004) never answered. Replies capped at 16/s, 4 datagrams read per wake |
| Activation type 0x01 (OEM-specific) | 0x0005 | ❌ Not implemented | Only Default (0x00) supported |
| Multiple simultaneous TCP clients | — | ❌ Not implemented | One client per server instance; clients queue sequentially |
| TLS transport | — | ❌ Not implemented | Plain TCP only |
| IPv6 | — | ❌ Not implemented | IPv4 only |

**Source references:** `transport/doip/doip_server.h`, `transport/doip/doip_server.c` — `doip_handle_frame()` switch statement.  
**Standard:** ISO 13400-2:2019 §9 (payload types), §9.3 (routing activation), §9.5 (diagnostic message).

**Frame format symmetry:** byte-for-byte compatible with xaloqi-tester `DoipBus`
(TestLab v1.1.0). The same `source_address=0x0E00 / target_address=0xE400 / port=13400`
defaults are used on both sides.

**Platform bindings:**

| File | Platform | API |
|---|---|---|
| `transport/doip/zephyr_lwip.c` | Zephyr | zsock_socket, zsock_poll, zsock_send, zsock_recv |
| `transport/doip/freertos_lwip.c` | FreeRTOS + LwIP | lwip_socket, lwip_select, lwip_send, lwip_recv |

Both bindings implement `eds_doip_platform_ops_t` — doip_server.c never calls
zsock_* or lwip_* directly. The same transport-agnostic core handles all protocol logic.

**YAML configuration:**

```yaml
ecu:
  transport: doip           # "can" (default), "doip", or "both"
  doip:
    logical_address: "0xE400"
    source_address:  "0x0E00"
    port:            13400
```

---

## 7. Tooling

### Wireshark Dissector (`extras/wireshark/eds.lua`)

A single-file Wireshark Lua dissector decodes all three EDS protocol layers — UDS (ISO 14229-1),
ISO-TP (ISO 15765-2), and DoIP (ISO 13400-2) — inline in packet captures taken from vcan
interfaces, real CAN buses, or Ethernet DoIP sessions. Engineers evaluating EDS on hardware can
open a `.pcap` file and read UDS service names, NRC descriptions, ISO-TP PCI frame types, and
DoIP payload type names directly in the Wireshark decode tree without post-processing hex dumps.
Installation takes three steps (copy, reload, optionally Decode As for CAN); see
`extras/wireshark/README.md`. DoIP registration is automatic on TCP and UDP port 13400. ISO-TP
on CAN requires a manual **Analyze → Decode As → eds_isotp** step because CAN arbitration IDs
are application-defined and cannot be auto-detected.

---

## 8. Diagnostics Databases (`config/`)

### DID Database

Static registration table of Data Identifiers. Each entry holds: DID identifier, data length,
read handler pointer, write handler pointer, allowed sessions bitmask, minimum security level.
Lookup is O(n) linear scan over the static table.

### DTC Database

Static registration table of Diagnostic Trouble Codes. Each entry holds: DTC code, name,
severity level, current status byte (test failed, confirmed, pending, etc.).

### NVM DTC Mirror (`config/dtc_mirror.c`)

Persists DTC fault history across ECU resets using Zephyr's NVS (Non-Volatile Storage) API.
`dtc_mirror_init()` initializes the NVS partition. `dtc_mirror_load()` restores the last known
DTC status into the in-RAM DTC database at boot. Both are called by the generated
`uds_generated_init()` sequence.

---

## 9. ASIL-B-oriented Safety Validation Layer

Every DID read or write passes through a generated 5-step chain before the handler is called.
The chain is produced by `tools/codegen.py` and cannot be bypassed by runtime configuration.

```
Step 1 — DID existence          → NRC 0x31 if DID not in database
Step 2 — Session permission     → NRC 0x7F if current session not in DID's allowed list
Step 3 — Security level         → NRC 0x33 if active level < DID's required level
Step 4 — Access permission      → NRC 0x31 if read/write not permitted for this DID
Step 5 — Data length            → NRC 0x13 if request length != DID's defined length
```

Supporting safety mechanisms:

- `uds_safety_self_test()` — callable at boot to verify the safety module is correctly
  initialised before entering the diagnostics loop
- Violation counters — incremented on each failed safety check, readable via DID
- `last_violation_code` — stores the NRC of the most recent violation for field diagnostics
- Compile-time assertions in `generated/safety_config.h` — `GEN_SAFETY_DID_COUNT` must
  match the number of DIDs in the config; CI fails if they diverge

**Requirement traceability tags:** REQ-SAFE-001 through REQ-SAFE-007 in `core/uds_safety.h`.

---

## 10. Code Generation System (`tools/`)

Diagnostics configuration is defined in `diagnostics_config.yaml`. Running `codegen.py`
produces all C/H files in `generated/`. Generated files must not be hand-edited.

### YAML → Generated file mapping

| YAML section | Generated files |
|---|---|
| `dids` | `did_database.c`, `did_handlers.c/h`, `did_safety_wrappers.c/h` |
| `dtcs` | `dtc_database.c` |
| `sessions` + `security_levels` | `config.h`, `safety_config.h` |
| all sections | `uds_init.c/h` |

### Test generation (`tools/testgen.py`)

A separate generator produces a complete test suite from the same YAML config. Two output
formats are supported, controlled by command-line flags.

**pytest output (default)** — placed in `generated/tests/`:

Each DID gets tests for valid read/write, session boundary conditions, and security access
denial. Each DTC gets tests for set, clear, and report operations. Tests run against a
built-in Python ECU simulator — no hardware or CANoe license required.

**CANoe CAPL output (`--capl` flag)** — placed in `generated/tests/capl/`:

| File | Contents |
|---|---|
| `ecu_diagnostics_test_suite.can` | Master suite: full ISO-TP layer, UDS helpers, service TCs, DID smoke TCs |
| `test_did_XXXX.can` | Per-DID exhaustive tests — one file per configured DID |
| `test_dtcs.can` | DTC service tests (0x14 ClearDTC, 0x19 ReadDTCInformation sub-functions) |
| `README_CANOE.md` | CANoe workspace import guide |

Each per-DID `.can` module generates testcases conditionally based on the DID's access policy:
positive read, echo check, response length check, wrong-session gate (NRC 0x7F), security gate
(NRC 0x33), 5-read stability, and write happy-path / wrong-length / wrong-session / security-locked
(only when the DID is writable or has session/security constraints). A `basic_ecu` with 5 DIDs and
2 DTCs produces 47 `testcase` functions across 7 `.can` files.

```bash
# pytest only:
python3 tools/testgen.py --config diagnostics_config.yaml --out generated/

# pytest + CAPL:
python3 tools/testgen.py --capl --config diagnostics_config.yaml --out generated/

# CAPL only:
python3 tools/testgen.py --capl --capl-only --config diagnostics_config.yaml --out generated/
```

---

## 11. GUI Configurator (`gui/`)

A React + TypeScript application with two modes: a **YAML configurator** for building
diagnostics configurations, and a **live dashboard** for monitoring a running ECU.

### Configurator panel (`⊕ CONFIG`)

- Edit DID definitions (id, name, length, sessions, security level, read/write handlers)
- Edit DTC definitions (code, name, severity)
- Import existing `diagnostics_config.yaml` via paste
- Export YAML — copy to clipboard or download as `diagnostics_config.yaml`
- **Run Codegen button** — sends the current YAML to `bridge.py`, which runs
  `tools/codegen.py` as a subprocess and streams stdout/stderr line-by-line back to
  the panel in a terminal-style display. On success, shows the list of generated files
  with colour-coded chips (`.c` green, `.h` blue, test files amber). On failure, shows
  the last error lines from stderr with exit code.

The codegen integration completes the Layer 2 → Layer 3 handoff without leaving the GUI:
configure DIDs → click Generate → C files appear in `generated/` → rebuild firmware.

### Live dashboard panels

Seven panels accessible from the nav bar: Overview (ECU status, session control),
Data IDs (read/write), Security (seed/key), Routines (0x31), DTCs, Raw Frames, Console.

### `server/bridge.py`

WebSocket server (`ws://localhost:8765`) that acts as a bridge between the React frontend
and the ECU. Handles all UDS commands (read DID, write DID, session change, security
access) and the `run_codegen` command. Supports two modes:

- `--mode demo` — synthetic ECU simulation, no hardware required
- `--mode can` — real CAN via python-can and SocketCAN (`vcan0` or PCAN-USB)

The `run_codegen` handler saves the YAML payload to a temp file, resolves the repo root
relative to `bridge.py`'s own path, spawns `codegen.py` as an async subprocess, and
streams each output line as a `codegen_log` WebSocket event. On completion it sends a
`codegen_result` event with success status, generated file list, and duration in ms.

---

## 11.5. VS Code Extension (`ide/vscode-extension/`)

A TypeScript VS Code extension (publisher: `eds-diagnostics`, activates on `onLanguage:yaml`)
that integrates EDS into the developer's editor.

### Features

**Inline validation (squiggles)** — the `src/validator.ts` module runs in-process on every
keystroke and produces `vscode.Diagnostic` objects for:

- Invalid DID ID format (must match `0x[0-9A-Fa-f]{4}`)
- Invalid DTC code format (must match `0x[0-9A-Fa-f]{6}`)
- Duplicate DID IDs or DTC codes within the same file
- `data_length > 64` bytes — ASIL-B `ASIL_B_MAX_DID_DATA_LEN` violation (Error)
- Invalid enum values for `sessions`, `algorithm`, DTC `severity`
- `write_security_level = 0` on a writable DID (EDS safety rule warning)
- `xor_stub` algorithm present (development-only Warning)

**Hover documentation** — `src/hoverDocs.ts` provides Markdown tooltips on every YAML key
with ISO 14229 context, allowed values, UDS wire protocol details, and example snippets.
`src/hoverProvider.ts` resolves the key path under the cursor (normalising `dids[0].id` to
`dids[].id`) and returns the correct tooltip.

**Command palette** (`Ctrl+Shift+P`):

| Command | Action |
|---|---|
| `EDS: Run Codegen` | Runs `python3 tools/codegen.py` on active YAML in a reusable terminal |
| `EDS: Run Codegen (with options)` | QuickPick for flags (`--safety-wrappers`, `--asil-level`, output dir) |
| `EDS: Validate diagnostics_config.yaml` | Forces validation and opens the Problems panel |
| `EDS: Open Documentation` | Opens `AI_CONTEXT.md` in the browser |

**Status bar** — when `diagnostics_config.yaml` is active shows `$(play) EDS: Run Codegen`,
`$(error) EDS: N errors`, or `$(warning) EDS: N warnings`. Click to run codegen.

**JSON Schema** (`schemas/diagnostics_config.schema.json`) — covers all 8 top-level blocks,
13 DID fields, 4 DTC fields, and all routine fields. Auto-applied to `diagnostics_config.yaml`
by the `yamlValidation` contribution point. Works with the Red Hat YAML extension for
autocomplete and schema-driven validation in addition to the in-process validator.

### Settings

| Setting | Default | Description |
|---|---|---|
| `eds.python3Path` | `python3` | Python interpreter path |
| `eds.codegenOutputDir` | `generated/` | Output directory for generated C files |
| `eds.codegenExtraArgs` | `["--safety-wrappers","--asil-level","B"]` | Extra codegen.py arguments |
| `eds.enableHoverDocs` | `true` | Enable hover documentation |
| `eds.enableDiagnostics` | `true` | Enable inline squiggles |
| `eds.autoRunCodegenOnSave` | `false` | Auto-run codegen when YAML is saved (skips if errors present) |

---

## 12. ECU Examples (`examples/`)

| Example | Description | DIDs | DTCs | Routines | Primary target |
|---|---|---|---|---|---|
| `basic_ecu` | Minimal reference ECU — VIN, serial, engine speed, coolant temp | 5 | 2 | 3 | native\_sim, Nucleo-H743ZI2 |
| `basic_ecu_freertos` | Same as basic\_ecu on FreeRTOS (stub CAN loopback) | 5 | 2 | 3 | QEMU Cortex-M4, any FreeRTOS MCU |
| `basic_ecu_doip` | Same as basic\_ecu served over DoIP on Zephyr | 5 | 2 | 3 | native\_sim (loopback), any Zephyr Ethernet board |
| `basic_ecu_doip_freertos` | Same as basic\_ecu served over DoIP on FreeRTOS + LwIP | 5 | 2 | 3 | Any FreeRTOS + LwIP Ethernet MCU |
| `sensor_ecu` | Zone controller with Zephyr sensor API — temperature + voltage → DTCs | 7 | 4 | 2 | native\_sim, any Zephyr sensor board |
| `safeboot_ecu` | MCUboot DFU over UDS (`safeboot.enabled: true`, `platform: zephyr`) | 5 | 3 | 2 | Nucleo-H743ZI2 (MCUboot required) |
| `safeboot_freertos_ecu` | FreeRTOS OTA DFU over UDS — STM32H743 under MCUboot (EDS#319); QEMU build CRC-only (`platform: freertos`) | 5 | 3 | 2 | Nucleo-H743ZI2 / QEMU Cortex-M4 (CI RAM stub) |
| `robot_joint_controller_ecu` | Robot joint controller — position, velocity, torque, soft limits | 17 | 6 | 4 | native\_sim, any Zephyr CAN board |
| `canfd_ecu` | CAN FD channel (`can.fd: true`) — FD single and multi-frame ISO-TP, a 20-byte 0x2A periodic record in one FD frame | 5 | 0 | 0 | native\_sim (MTU-72 vcan) |
| `bms_ecu` | Battery Management System — cell voltages, temperatures, SoC, SoH | 24 | 10 | 5 | native\_sim |
| `motor_controller_ecu` | Motor controller — speed, torque, temperatures, calibration | 27 | 8 | 6 | native\_sim |
| `ardep_ecu` | ARDEP I/O controller — PowerIO, CAN/LIN status, DFU, calibration | 35 | 19 | 6 | native\_sim, ARDEP board |

The first five examples ship with committed generated output (DID handlers, safety wrappers, uds\_init) so the public repo is immediately evaluatable without running codegen. Run `pytest` against the simulator in under 60 seconds — no CAN hardware needed.

**SafeBoot scope boundary:** `safeboot_ecu` and `safeboot_freertos_ecu` demonstrate the
UDS-to-flash bridge — 0x34/0x36/0x37 wiring, CRC-32 verification, and the MCUboot
secondary-slot / STM32H743 dual-bank backend. EDS + SafeBoot are not a complete secure-update
platform: image signing, anti-rollback policy, A/B/transactional apply with power-loss
recovery, and HSM integration are integrator-supplied and out of scope. See
[`docs/INTEGRATION_GUIDE.md` §5](INTEGRATION_GUIDE.md#5-safeboot--ota-dfu-over-uds) for the full boundary
statement.

---

## 13. CI Pipeline (`.github/workflows/ci.yml`)

The `jobs:` block in `.github/workflows/ci.yml` is the authoritative list —
the job count is deliberately not restated here, because a hand-maintained
number drifts (this section once claimed 16 jobs and named ten that no longer
exist; see #91 and #119). Each job's `name:` is what appears as a status check
on a pull request:

| Job | Status-check name |
|---|---|
| `unit-tests` | Unit Tests |
| `cmake-ctest-build` | CMake/CTest Build (parity with build_tests.sh) |
| `sanitizers` | Sanitizers — ASan + UBSan (host unit tests) |
| `coverage-gate` | Unit test coverage gate |
| `integration-tests` | Integration Tests (generated, simulator mode) |
| `static-analysis` | Static Analysis + MISRA C:2012 (zero open violations) |
| `zephyr-native` | Zephyr Build — native_sim |
| `zephyr-stm32` | Zephyr Build — nucleo_h743zi (cross-compile) |
| `zephyr-nxp` | Zephyr Build — frdm_mcxn947/mcxn947/cpu0 (cross-compile) |
| `zephyr-nxp-s32k` | Zephyr Build — mr_canhubk3 / S32K344 (cross-compile) |
| `example-ardep` | ARDEP ECU — generated file validation (35 DIDs) |
| `example-bms` | BMS ECU — generated file validation (24 DIDs) |
| `example-motor` | Motor Controller ECU — generated file validation (27 DIDs) |
| `example-sensor` | Sensor ECU — generated file validation (7 DIDs) |
| `example-sensor-frtos` | Sensor ECU FreeRTOS — generated file validation (7 DIDs) |
| `example-robot` | Robot Joint Controller ECU — generated file validation (17 DIDs) |
| `example-safeboot` | SafeBoot ECU — generated file validation (5 DIDs) |
| `freertos-qemu` | FreeRTOS Build — QEMU ARM Cortex-M4 |
| `freertos-safeboot` | FreeRTOS Safeboot Build — QEMU Cortex-M4 (RAM stub flash) |
| `doip-integration` | DoIP Integration (native_sim + DoipBus) |
| `sovd-codegen` | SOVD CDA Generation |
| `robustness-tests` | Robustness Campaign (439 tests, 12 phases) |
| `harness-tests` | Harness Integration Tests (68 C tests, MISRA-clean build) |

The `unit-tests` job's display name carries no module count on purpose: it is a
required status check, and renaming it whenever the count changes silently
strands the requirement (#119). The count is asserted inside the job's
`Verify test count` step instead.

Global env: `XALOQI_LICENSE_SKIP=1`. This is honoured by `codegen.py` **only** when neither `_license.py` nor `tools/templates/` is present — i.e. a plain public clone, where codegen cannot generate anything regardless. Both are delivered with a purchased licence, and in a licensed install the licence check is mandatory and no environment variable waives it.

---

## 14. Target Hardware

| Board | Use | Status |
|---|---|---|
| `native_sim` (Zephyr) | CI, development, simulation | ✅ All CI jobs pass |
| QEMU `mps2-an386` (FreeRTOS) | FreeRTOS CI build, Cortex-M4 validation | ✅ `freertos-qemu` + `freertos-safeboot` CI jobs green |
| STM32 Nucleo-H743ZI2 | Hardware validation, customer demo | ✅ Overlay written; HiL validation planned |
| FRDM-K64F | Fifth ECU example (planned) | 🔲 Planned |

---

## 14.5. FreeRTOS vs Zephyr Platform Support Matrix

[EDS#215] A side-by-side reference for evaluating which platform port to
commit to — current backend and CI validation depth per subsystem, as of
this release. This documents current state; it is distinct in scope from
the broader hardware-dependent qualification-evidence work already tracked
in #155 (WCET, HiL, fault injection — needs real hardware).

| Subsystem | Zephyr | FreeRTOS |
|---|---|---|
| Transport (CAN / ISO-TP) | `platform/zephyr/zephyr_can.c` — Zephyr CAN driver API | `platform/freertos/freertos_can.c` — customer-provided `can_send` callback |
| Transport (DoIP) | `transport/doip/zephyr_lwip.c` — Zephyr socket API (`zsock_*`) | `transport/doip/freertos_lwip.c` — LwIP BSD-socket API (`lwip_*`) |
| Flash (SID 0x34–0x37 download services) | `platform/zephyr/zephyr_flash_ops.c` — real Zephyr flash API (DTS flash-map, board-backed) | `platform/freertos/freertos_flash_ops.c` — real STM32H743 HAL backend when `STM32H7xx`/`STM32H743xx` is defined; RAM stub otherwise. **A production build now fails to compile if it resolves to the RAM stub — see EDS#215 / SEC-KEY-GATE-01-style guard.** |
| NVM (DID persistence, DTC mirror, session stats) | `platform/zephyr/zephyr_platform_api.c` — wired into real Zephyr `nvm_store_init()` paths | Customer-supplied NVM ops (persistent), or built-in RAM stub if none are supplied. **`eds_platform_init()` now fails closed (`UDS_STATUS_ERR_INVALID_PARAM`) rather than silently starting on the RAM stub in a production build — see EDS#215.** |
| Security (SID 0x27 SecurityAccess) | `core/uds_security_algo.c` — shared, platform-agnostic | Same shared module — see §5 Security Manager and the single-security-context-per-process constraint (EDS#214) |
| CI — simulator/emulator | `zephyr-native` job: `native_sim`, full test suite | `freertos-qemu` / `freertos-safeboot` jobs: QEMU Cortex-M4 (RAM stub flash — `freertos-safeboot` job name says so explicitly) |
| CI — real-hardware cross-compile | `zephyr-stm32` (nucleo_h743zi), `zephyr-nxp` (frdm_mcxn947), `zephyr-nxp-s32k` (mr_canhubk3/S32K344) — 3 boards, compile-only | None — no FreeRTOS cross-compile CI job targets real hardware today |
| HiL validation | Planned (Nucleo-H743ZI2 overlay written — see §14 Target Hardware); not yet executed in CI for either platform | Same — not yet executed in CI for either platform |

**Reading this table:** Zephyr's flash and NVM backends both reach real
hardware-facing code paths in every configuration; FreeRTOS's only do so
when the integrator wires real ops (flash: define `STM32H7xx`/`STM32H743xx`
and use the HAL backend; NVM: supply `read`/`write`/`is_ready` callbacks in
`eds_platform_cfg_t`) — the EDS#215 guards above exist specifically because
that wiring was previously optional even in a build declaring itself
production. Zephyr also currently has broader real-hardware cross-compile
CI coverage (three boards vs. none for FreeRTOS); neither platform has
executed HiL validation yet.

---

## 15. Extensibility

The architecture supports future extensions without structural changes:

- Additional UDS services — add `service_0xNN.c` + register in dispatcher
- New DID or DTC — edit YAML, re-run codegen
- New RTOS port — implement `platform/platform_api.h` and the `nvm_store_*` API for
  the target RTOS. See `platform/freertos/` as a reference implementation.
- Additional transports — DoIP (ISO 13400-2) is shipped in v1.6.0. SOME/IP validator
  is shipped in TestLab v1.2.0. Future: a conformant ASAM SOVD / ISO 17978-3 REST API
  bridge — distinct from today's `--sovd` flat-JSON CDA output (`sovd_cda.json`), which
  uses SOVD-inspired naming but isn't itself a SOVD REST implementation.
- AUTOSAR Classic — the service layer is decoupled from the transport; an AUTOSAR PDU
  router could be substituted below the UDS server without changing service handlers
- Hardware-in-the-loop CI — planned, self-hosted runner on Nucleo

---

## 16. Design Constraints Summary

| Constraint | Enforcement |
|---|---|
| No `malloc` / `free` | CI no-malloc-check job (`grep` in CI) |
| No recursion | Code review + call-graph audit |
| All safety checks mandatory | Generated wrappers — cannot be disabled |
| Static buffer bounds | Compile-time assertions in `safety_config.h` |
| `uds_status_t` on all APIs | Code review; no `void` on safety paths |
| Zephyr v3.7+ | Pinned revision in `west.yml` |
