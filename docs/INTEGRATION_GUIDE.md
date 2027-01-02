# Integration Guide

## Xaloqi EDS — Zephyr RTOS, FreeRTOS, DoIP, and SOVD (v1.39.0)

| Field | Value |
|---|---|
| Stack version | 1.39.0 |
| Zephyr version | v3.7 LTS, v3.7-branch commit `f59f0907367` (pinned in `west.yml`) |
| FreeRTOS version | FreeRTOS-Kernel (any recent release; tested with HEAD) |
| ISO standard | ISO 14229-1:2020 (UDS), ISO 15765-2:2016 (ISO-TP), ISO 13400-2 (DoIP) |
| Safety target | ASIL-B candidate |
| Last updated | 2026-08-30 |

---

## Contents

1. [Supported Scope Matrix](#1-supported-scope-matrix)
2. [RAM and Flash Footprint](#2-ram-and-flash-footprint)
3. [Five Steps to Integrate into Your Zephyr ECU](#3-five-steps-to-integrate-into-your-zephyr-ecu)
4. [FreeRTOS Integration](#4-freertos-integration)
   - 4b: [Fatal faults and resets](#4b-fatal-faults-and-resets) (4b.4: [native_sim reboot](#4b4-native_sim-a-reboot-starts-the-ecu-again-eds869), 4b.5: [fault record](#4b5-fault-record-a-fatal-error-becomes-a-dtc-eds870))
5. [SafeBoot — MCUboot DFU over UDS](#5-safeboot--ota-dfu-over-uds)
   - 5b: [DoIP Integration — Ethernet/TCP transport](#5b-doip-integration--ethernettcp-transport)
   - 5c: [SID 0x29 Authentication](#authentication)
6. [Board Compatibility Matrix](#6-board-compatibility-matrix)
7. [SOVD CDA — EDS Capability Description](#7-sovd-cda--eds-capability-description)
   - 7b: [Machine-readable description (`--description`)](#7b-machine-readable-description)
   - 7c: [ODX-D export (`--odx`)](#7c-odx-d-export)
   - 7d: [Description and ODX export: the workflow](#7d-description-and-odx-export)
8. [Testing Your ECU — Simulator, Harness, and Robustness Campaign](#8-testing-your-ecu--simulator-harness-and-robustness-campaign)

---

## 1. Supported Scope Matrix

### 1.1 UDS Services (ISO 14229-1)

The following table covers every service defined in ISO 14229-1:2020. "Implemented" means the service handler exists, is registered in the dispatch table, and is exercised by the firmware integration test suite. "Out of scope" means the service is not compiled — requests return NRC 0x11 (serviceNotSupported).

| SID | Service Name | Status | Sub-functions / Notes |
|-----|---|---|---|
| 0x10 | DiagnosticSessionControl | **Implemented** | Sub-fn 0x01 Default, 0x02 Programming, 0x03 Extended, 0x04 SafetySystem (opt-in: `ecu.sessions.safety_system: true` or `uds_session_set_safety_system_enabled()`; NRC 0x12 otherwise, #494). suppressPosRspMsgIndicationBit (bit 7) honoured. P2/P2\* timing encoded per ISO §7.2 (P2\* field = ms/10). Optional strict gate (v1.7.2): `uds_session_set_strict_programming(ctx, true)` rejects Default→Programming directly (OEM toolchain compliance). |
| 0x11 | ECUReset | **Implemented** | Sub-fn 0x01 hardReset, 0x02 keyOffOnReset, 0x03 softReset. All three map to `sys_reboot()` on Zephyr. suppressPosRspMsgIndicationBit honoured. |
| 0x14 | ClearDiagnosticInformation | **Implemented** | groupOfDTC 0xFFFFFF (all groups) and any 3-byte DTC group code. NVM-backed status cleared via `dtc_mirror_clear_all()`. |
| 0x19 | ReadDTCInformation | **Implemented** | Sub-fn 0x01 reportNumberOfDTCByStatusMask, 0x02 reportDTCByStatusMask, 0x03 reportDTCSnapshotIdentification, 0x04 reportDTCSnapshotRecordByDTCNumber, 0x05 reportDTCStoredDataByRecordNumber (EDS#734; stored-data records, their own number space, built with `CONFIG_EDS_DTC_STORED_DATA_POOL_BYTES` and served only with a layout that has them, NRC 0x12 otherwise; see §1.4), 0x06 reportDTCExtDataRecordByDTCNumber (records from the snapshot / extended-data store when a layout is registered, EDS#388, see §1.4; without one, no records), 0x16 reportDTCExtDataRecordByRecordNumber and 0x1A reportSupportedDTCExtDataRecord (EDS#145; served only with a layout that has extended-data records, NRC 0x12 otherwise), 0x07-0x09 severity, 0x0B-0x0E first/most recent failed or confirmed DTC, 0x0A reportSupportedDTCs, 0x14 reportDTCFaultDetectionCounter, 0x15 reportDTCWithPermanentStatus, 0x55 reportWWHOBDDTCWithPermanentStatus (when `wwh_obd.functional_group` is declared, EDS#602). All 8 DTC status bits supported (availability mask 0xFF). ISO 14229-1 DTC format (format ID 0x01), or SAE J2012-DA format 04 (0x04) once a WWH-OBD functional group is declared. 19 sub-functions served. Not served (NRC 0x12): 0x17-0x19 user-defined memory, 0x42 WWH-OBD, 0x56 readiness groups; 0x0F-0x13 are not defined in ISO 14229-1:2026. |
| 0x22 | ReadDataByIdentifier | **Implemented** | Multi-DID requests (multiple DID pairs in one request) fully supported. ASIL-B-oriented 5-step safety wrapper enforced per DID. Max 64 DIDs configurable. |
| 0x23 | ReadMemoryByAddress | **Implemented** | Programming session + Level 1 security required (enforced by ACL table). Parses `addressAndLengthFormatIdentifier` (1–4 byte address and size fields), validates the address range against the registered readable memory map (`uds_flash_ops_t`) before invoking `read_cb`. Request length is validated exactly against the address+size fields (no request-side data payload). An invalid `addressAndLengthFormatIdentifier` (a nibble of 0 or above 4) is answered NRC 0x31, checked before the length (0x13) and before the flash-ops check (0x22). |
| 0x27 | SecurityAccess | **Implemented** | Odd sub-function = requestSeed, even = sendKey. Levels 1 and 2 active (0x01/0x02 and 0x03/0x04 sub-functions). AES-128-CMAC key derivation (RFC 4493). 8-byte seed with embedded sequence counter (replay protection). Lockout after configurable failed attempts: one counter and one delay for all levels. An undefined level is NRC 0x12, and a key for a level with no pending seed is 0x24. suppressPosRspMsgIndicationBit (bit 7) honoured (#486). Key injection via `uds_security_algo_set_level_key()`. |
| 0x28 | CommunicationControl | **Implemented** | Sub-fn 0x00 enableRxAndTx, 0x01 enableRxAndDisableTx, 0x02 disableRxAndEnableTx, 0x03 disableRxAndTx. communicationType byte: 0x01 normalCommunication, 0x02 nmCommunication, 0x03 both. State is reset to enabled on return to Default Session. suppressPosRspMsgIndicationBit (bit 7) honoured (v1.7.0). |
| 0x29 | Authentication | **Implemented, opt-in** (`CONFIG_EDS_AUTH`, EDS#52) | APCE unidirectional (PKI certificate exchange, ECDSA P-256): 0x00 deAuthenticate, 0x01 verifyCertificateUnidirectional, 0x03 proofOfOwnership, 0x08 authenticationConfiguration (returns APCE); other sub-functions NRC 0x12. One X.509 profile, one level (tester certificate signed by the root compiled into the image), the role in one configurable extension; certificate dates and revocation are not checked. A role maps to an equivalent 0x27 level: access passes if 0x27 unlocked that level or the request's source holds a role mapped to it. One state per request source, ended by deAuthenticate, `CONFIG_EDS_AUTH_TIMEOUT_MS` without a request from that source, ECUReset or that source's disconnect; not by a session change. In a build with 0x29 a refused secured request from a source that is neither unlocked nor authenticated answers NRC 0x34 instead of 0x33. Refused certificates (0x51/0x52/0x54/0x55) and proofs (0x58) count in the 0x27 lockout. No RNG: NRC 0x59. Without `CONFIG_EDS_AUTH`: not registered, NRC 0x11, and nothing else changes. |
| 0x2A | ReadDataByPeriodicIdentifier | **Implemented** | transmissionMode 0x01 SLOW (1000 ms), 0x02 MEDIUM (100 ms), 0x03 FAST (10 ms), 0x04 stopSending. One-time subscription; the ECU autonomously pushes `[0x6A, periodicId, dataRecord...]` without repeated tester requests. Subscriptions are bulk-cancelled on return to Default Session. Up to 8 simultaneous subscriptions (configurable via `UDS_PERIODIC_MAX_SUBSCRIPTIONS`). DID access validated at subscription time via the 5-step safety chain. Requires `uds_periodic_tick_1ms()` and `uds_periodic_pop_due()` drain loop in the application poll loop — see §3.4. |
| 0x2E | WriteDataByIdentifier | **Implemented** | ASIL-B-oriented 5-step safety wrapper enforced per DID. Data length validated against DID definition. |
| 0x2F | InputOutputControlByIdentifier | **Implemented** | Non-default session + Level 1 security required. Four `inputOutputControlParameter` values: `returnControlToECU` (0x00), `resetToDefault` (0x01), `freezeCurrentState` (0x02), `shortTermAdjustment` (0x03). DID must set `DID_ACCESS_IO_CONTROL` flag and provide `io_control_cb` (YAML: `io_control: true` on a `source: app` DID). `io_control_cb == NULL` returns NRC 0x31. EDS hands control back itself when the session ends (EDS#654, see below). |
| 0x31 | RoutineControl | **Implemented** | Sub-fn 0x01 startRoutine, 0x02 stopRoutine (optional per routine descriptor), 0x03 requestRoutineResults (optional). Session and security level enforced per-routine via `routine_entry_t.min_session` and `.security_level`. Routine option record forwarded to callback. Status record (0–64 bytes) appended to positive response. requestRoutineResults before any start, or stopRoutine while not running, is NRC 0x24 (ISO 14229-1:2026 Table 430, #484). The RID is checked before the sub-function (Figure 31, #492). suppressPosRspMsgIndicationBit (bit 7) honoured (#486; earlier versions answered 0x12 despite this table). A long startRoutine can opt in to NRC 0x78 with `routine_database_set_deferral()` (#282, see [Response pending](#response-pending-nrc-0x78-drive-uds_server_poll-from-your-loop)). |
| 0x34 | RequestDownload | **Implemented** | Programming session + Level 1 security required (enforced by ACL table). Validates `dataFormatIdentifier` (0x00 only — no compression/encryption), parses `addressAndLengthFormatIdentifier` (1–4 byte address and size fields), validates target address range against the registered flash memory map (`uds_flash_ops_t`), erases flash, and initialises the block-transfer state machine. An invalid `addressAndLengthFormatIdentifier` (a nibble of 0 or above 4) is answered NRC 0x31, checked before the length (0x13) and before the flash-ops check (0x22); 0x35 does the same. Returns `maxNumberOfBlockLength`. **Requires** `uds_flash_ops_register()` before the first 0x34 request (see Step 5 integration note). |
| 0x35 | RequestUpload | **Implemented** | Programming session + Level 1 security required (same gates as 0x34). ECU-to-tester data readback. Validates address range, requires `read_cb` registered in `uds_flash_ops_t` (NRC 0x22 if NULL — backward-compatible). Initialises the transfer state machine in upload direction. No flash erase. Block data returned in 0x36 responses. |
| 0x36 | TransferData | **Implemented** | Programming session required. Direction-aware: in download mode accumulates payload into flash via `flash_write_cb`; in upload mode reads memory via `read_cb` and returns data in the response. Validates block sequence counter (starts at 0x01, rolls over 0xFF → 0x00 per ISO 14229-1 and REQ-DL-001). Maintains a running CRC-32 accumulator (download only). When `uds_flash_ops_t.verify_step_cb` is registered (the Zephyr flash ops do), each chunk is read back right after it is written and a block that reads back wrong is NRC 0x72 (EDS#543). |
| 0x37 | RequestTransferExit | **Implemented** | Requires an active transfer (NRC 0x24 requestSequenceError otherwise) and `bytes_remaining == 0` (NRC 0x31 if the tester sent fewer bytes than declared — REQ-DL-002). Optional 4-byte CRC-32 transferRequestParameterRecord, validated against the accumulated CRC if present; flushes the write buffer, then requires the written region to read back with the received data's CRC-32: from the per-block readback when `verify_step_cb` is registered (no second pass over the region, EDS#543), otherwise by invoking `flash_verify_cb`. Transfer context reset to IDLE on exit. |
| 0x38 | RequestFileTransfer | **Out of scope** | — |
| 0x3D | WriteMemoryByAddress | **Implemented** | Programming session + Level 1 security required (enforced by ACL table). Parses `addressAndLengthFormatIdentifier`, validates the address range against the registered writable memory map (`uds_flash_ops_t`) before invoking `write_cb`. Request length is validated exactly against address+size fields plus the declared data payload. An invalid `addressAndLengthFormatIdentifier` (a nibble of 0 or above 4) is answered NRC 0x31, checked before the length (0x13) and before the flash-ops check (0x22). |
| 0x3E | TesterPresent | **Implemented** | Sub-fn 0x00 only (bits 6:0 must be 0x00). suppressPosRspMsgIndicationBit (bit 7) honoured. Resets S3Server session timeout. |
| 0x85 | ControlDTCSetting | **Implemented** | Sub-fn 0x01 DTCSettingOn, 0x02 DTCSettingOff. dtcSettingControlOptionRecord bytes accepted but ignored (state is global). State auto-reset on return to Default Session. suppressPosRspMsgIndicationBit (bit 7) honoured (v1.7.0). |
| 0x86 | ResponseOnEvent | **onDTCStatusChange** (opt-in, `CONFIG_EDS_ROE`) | Off by default: NRC 0x11. With `uds_settings.roe` in the YAML: setup (0x01), start (0x05), stop (0x00), clear (0x06) and report (0x04), eventWindowTime 0x02 (infinite) only, no storeEvent (NRC 0x31). The STRT is a 0x19 report of fixed size or a 0x22 read, at most 6 B; `19 02` is refused. Other event types are NRC 0x12. See [ResponseOnEvent](#responseonevent-sid-0x86-optional-eds828). |
| 0x87 | LinkControl | **Out of scope** | — |

**0x2F and an application safe state.** `io_control_cb` runs for every `inputOutputControlParameter` of a request, including `returnControlToECU` (0x00) and `resetToDefault` (0x01), after the DID, session and security checks have passed (`core/uds_services/service_0x2F.c`). Whatever it returns is the answer: `UDS_STATUS_ERR_CONDITIONS_NOT_MET` becomes NRC 0x22 and the output is left alone. The one exception is `returnControlToECU` for a DID the tester does not control: it is answered positively (ISO 14229-1:2026 clause 12.2.1), a refusal is not an error there, and there is nothing to hand back. Since EDS#654 EDS keeps a record of which DIDs are under tester control (`core/uds_io_control.c`: set by a positive 0x01, 0x02 or 0x03, cleared by a positive 0x00; at most `EDS_IO_CONTROL_MAX_DIDS`, default 16, a request that would exceed it is NRC 0x22 before your callback runs) and **ends control itself**: on a return to the default session (`10 01`, the S3Server timeout, a transport disconnect that ends the session) and on ECUReset it calls `io_control_cb(0x00, NULL, 0, buf, &len)` once for every DID under control (ISO 14229-1:2026 clause 9.2.1: the server hands control back); on a change between two non-default sessions, which re-locks security, it does so for DIDs whose 0x2F access needs a security level (`write_security_level` above 0) and for DIDs the new session no longer allows 0x2F on (the access table's session mask for 0x2F, or the DID's minimum session), and other control continues; after a `0x27` unlock it does so for every DID the new level no longer allows, for example when level 3 is unlocked while level 1 holds an output (EDS#731). Control also ends with the `0x29` role that allowed it (deAuthenticate, inactivity timeout, a DoIP disconnect), for every DID that the session, the `0x27` level and the roles still held no longer allow (EDS#739). EDS forgets the DID whatever the callback returns, and there is no response to refuse: a refusal is counted (`uds_io_control_end_refusals()`) and reported to an optional `uds_io_control_set_end_notify()` callback. Your callback must therefore put the output back into a state your application keeps safe, not refuse and leave it: bringing the actual output back stays your obligation, EDS only ends its own record. It runs where 0x2F requests run (the executor thread, or under the transport lock), so do not call into the UDS server from it. A session your application changes by calling `uds_session_transition()` itself, outside the server, is not seen; an application that does that ends control itself. YAML: `io_control: true` on a `source: app` DID (extended session, security level at most 1) generates the `DID_ACCESS_IO_CONTROL` flag and the prototype `did_io_control_<name>()` you implement; `examples/robot_joint_controller_ecu` has one (0xA020). A 0x2F request in the default session, or without the DID's security level, never reaches the callback (NRC 0x7F and NRC 0x33).

**Services not listed** (e.g. 0x24 ReadScalingDataByIdentifier, 0x2C DynamicallyDefineDataIdentifier; 0x29 Authentication unless `CONFIG_EDS_AUTH=y`) are all out of scope and return NRC 0x11. 0x23 ReadMemoryByAddress and 0x3D WriteMemoryByAddress ARE implemented -- see the table above, not this exclusion list (EDS#237).

---

### 1.2 ISO-TP Transport (ISO 15765-2)

| Feature | Status | Notes |
|---|---|---|
| Single Frame (SF) | **Implemented** | Max 7 bytes payload. |
| First Frame (FF) | **Implemented** | Total length up to 4095 bytes. |
| Consecutive Frame (CF) | **Implemented** | Sequence number validated (0x1–0xF, wraps). |
| Flow Control (FC) | **Implemented** | CTS (FS=0), Wait (FS=1) and Overflow (FS=2) all handled. BlockSize and STmin extracted from FC and applied. The FC the ECU sends advertises BS = half the CAN RX queue (16 by default) and STmin 0, so a tester cannot overrun the queue (EDS#558; see §3 Step 5, "The receive rule for custom loops"). |
| STmin 0x00–0x7F | **Implemented** | 0–127 ms inter-frame delay (1 ms resolution). |
| STmin 0xF1–0xF9 | **Implemented** | 100–900 µs; rounded up to 1 ms tick interval. |
| STmin 0x80–0xF0, 0xFA–0xFF | **Implemented** | Reserved values treated as 0 ms (CTS-immediate). |
| Normal addressing (11-bit CAN ID) | **Implemented** | Default: RX=0x7DF, TX=0x7E8. Configurable in `diagnostics_config.yaml`. Unless a functional ID is configured (next row), every request, 0x7DF included, is handled as physically addressed. |
| Physical addressing | **Implemented** | Zephyr: `zephyr_port_cfg_t.physical_rx_id` (e.g. 0x7E0) installs a physical RX filter next to 0x7DF. |
| Periodic messages (SID 0x2A, ISO 14229-3:2022 §8.5) | **Implemented, needs a CAN ID** | Periodic data is a UUDT frame `[pDID, data]` (no PCI, no 0x6A; at most 8 bytes on classic CAN, up to TX_DL (64) as one CAN FD frame on an FD channel (`can.fd`), so a periodic DID's record may be TX_DL - 1 bytes, DLC rounded up to a valid FD length and padded) on its own CAN ID, written to the driver without ISO-TP: drain `uds_periodic_pop_due()` into `isotp_transmit_uudt()` (the examples do). Set `can.periodic_tx_can_id` (becomes `isotp_cfg_t.periodic_tx_can_id` and `uds_periodic_set_tx_can_id()`); **there is no default**: without it 0x2A answers NRC 0x22 to a subscription, and codegen refuses a 0xF2xx DID in a config without it. |
| Functional addressing (ISO 14229-1:2026 §7.7) | **Implemented, opt-in** | Set `isotp_cfg_t.functional_rx_can_id` (0x7DF) and, in the ISO-TP rx callback, pass `isotp_get_rx_addressing()` to `uds_server_process_request_ex()`. Functional requests then get no NRC 0x11/0x12/0x31/0x7E/0x7F (Table 4); a functional Single Frame such as the `3E 80` keep-alive no longer aborts a physical multi-frame reception (§7.7.6); a functional FF/CF/FC is ignored. Default 0: behaviour unchanged. The bundled FreeRTOS poll task is already wired. |
| Receive validation (ISO 15765-2:2024 §9.6) | **Implemented** | Ignored without an FC: FF with CAN_DL < 8, FF_DL below FF_DLmin, escape FF with FF_DL <= 4095. A CF shorter than RX_DL is ignored unless it is the last one and carries every remaining byte. Classic CAN SF must be padded (CAN_DL 8) or optimised (CAN_DL = SF_DL + 1); `CONFIG_ISOTP_RX_PADDING_MODE` / `ISOTP_RX_PADDING_MODE` narrows this to one form. The escape FF is accepted on Classic CAN too (FF_DL > buffer → FC.Overflow). |
| Extended addressing (29-bit) | **Out of scope** | `is_extended_id` field exists in `uds_can_frame_t` but 29-bit addressing is not tested and not officially supported: ISO-TP never sets the flag on a frame it sends, and the Zephyr port installs standard-ID filters, so an ECU configured with one would answer nothing. `codegen.py` refuses a CAN ID above 0x7FF (EDS#766). |
| Mixed addressing | **Out of scope** | — |
| CAN FD (ISO 15765-2 §9.8) | **Implemented** | YAML `can.fd: true` (optional `can.fd_tx_dl`, default 64; `can.fd_brs`, default false); build with `ISOTP_ENABLE_CAN_FD=1` and, on Zephyr, `CONFIG_CAN_FD_MODE=y` (the generated `uds_init.c` refuses to build without the first). On an FD channel **every** frame the ECU sends is a CAN FD frame: SF up to 7 bytes with the 4-bit PCI, 8..TX_DL-2 bytes as an escape SF, longer messages as FF + CFs of TX_DL bytes, the last CF padded to the next valid FD length, the Flow Control too (a receiver bound to CAN FD, e.g. Linux can-isotp with an MTU-72 socket, ignores classic frames). BRS (`fd_brs`) sets the bit rate switch on every frame; the data bit rate is the board's (Zephyr devicetree `bus-speed-data`). Reception follows the sender's RX_DL either way. Hand-written integrations: `isotp_cfg_t.use_fd`, `.tx_dl`, `.brs`. Interop with Linux can-isotp in both directions is a CI job (`examples/canfd_ecu`, EDS#557). **This is a transport-layer limit only** — the UDS application-layer buffer (`uds_msg_buf_t` in `core/uds_types.h`, `data[UDS_MAX_PAYLOAD_LEN]` + `uint16_t length`) is still capped at 4095 data bytes regardless of what CAN FD ISO-TP can reassemble underneath; see "Max PDU length" below. |
| Max PDU length | **4095 bytes** | Defined by `UDS_MAX_PAYLOAD_LEN` in `core/uds_types.h`. Reducible at compile time to save RAM (see §2). |
| Per-direction state and recovery | **Implemented** (unreleased) | RX and TX are independent state machines. `isotp_get_rx_state()` / `isotp_get_tx_state()` report each direction faithfully; `isotp_reset_rx()` / `isotp_reset_tx()` recover one direction without disturbing a transfer in flight in the other. `isotp_get_state()` is retained unchanged for source compatibility, but it collapses both directions — it reports the TX state whenever a transmit is in progress, so an RX error is invisible through it for the duration of that transmit. Prefer the directional accessors in new code. |

---

### 1.3 Configuration Limits

| Parameter | Default | Maximum | How to change |
|---|---|---|---|
| DID count | Per YAML | 64 (EDS safety rule) | `UDS_MAX_DID_COUNT` in `uds_types.h`; the EDS safety rules enforce ≤ 64 |
| DTC count | Per YAML | 128 | `UDS_MAX_DTC_COUNT` in `uds_types.h` |
| Max DID data length | Per YAML | 64 bytes (EDS safety rule) | `ASIL_B_MAX_DID_DATA_LEN` in `codegen.py`; builds without the safety rules allow up to 4095 bytes |
| Max PDU length | 4095 bytes | 4095 bytes | `UDS_MAX_PAYLOAD_LEN` in `uds_types.h` — reducing this saves RAM directly |
| Security levels | 2 | 2 | `ALGO_MAX_LEVELS` in `uds_security_algo.c` |
| P2 server max | 25 ms | Any uint16 | `timing.p2_server_max_ms` in `diagnostics_config.yaml` |
| P2\* server max | 5000 ms | Any uint16 | `timing.p2_star_server_max_ms` in YAML |
| S3 server timeout | 5000 ms | Any uint32 | `timing.s3_server_timeout_ms` in YAML |
| Diagnostics task stack | 4096 bytes | Unlimited | `CONFIG_DIAG_TASK_STACK_SIZE` in `prj.conf` |

---

### 1.4 Known Limitations

- **Functional addressing is opt-in**: 0x7DF is handled as a physical request ID until `isotp_cfg_t.functional_rx_can_id` is set (see §1.2). The generated `uds_init.c` does not set it yet.
- **Single-ECU only**: no gateway routing. Multi-ECU addressing (ISO 15765-3 normal fixed addressing to 0x7Ex/0x18DAxxxx) is not implemented.
- **CAN FD available but opt-in**: `ISOTP_ENABLE_CAN_FD=1` enables CAN FD ISO-TP (SF escape up to 62 bytes, FF escape for PDU > 4095 bytes). Disabled by default — classic CAN remains the tested default transport. See §1.2 above for details. **This raises the transport's own ceiling, not the application-layer one**: `uds_msg_buf_t` (`core/uds_types.h`) is a fixed `data[4095]` + `uint16_t length`, so a single diagnostic PDU is still capped at 4095 bytes at the UDS/service layer no matter how large a PDU CAN FD ISO-TP can carry. Anything larger than that (e.g. large-payload OTA) needs a streaming transfer-manager layered on top of the UDS download services (0x34/0x36/0x37) — CAN FD alone does not make single-PDU large-payload transfers work end-to-end through the UDS service layer as-is.
- **DoIP available** — a DoIP diagnostic server subset (ISO 13400-2 routing activation +
  diagnostic messaging, plus vehicle discovery over UDP: identification, announcement,
  entity status and power mode, on by default since EDS#392): see Section 5b (DoIP
  Integration) below. CAN and DoIP
  use the same UDS core — `ecu.transport: doip` in YAML selects the DoIP path.
- **Strict programming session gate (optional, v1.7.2)**: some OEM toolchains (BMW, VAG) require Extended session before Programming. Enable after init:
  ```c
  uds_session_set_strict_programming(&session_ctx, true);
  /* Default→Programming now returns NRC 0x25; Default→Extended→Programming OK */
  ```
  Default is permissive (ISO 14229-1 §7.4.2.3 does not normatively require Extended first).
- **Security levels fixed at 2**: AES-CMAC keys for levels 1 and 2. More levels require changing `ALGO_MAX_LEVELS`.
- **SID 0x19/0x14 — reportDTCFaultDetectionCounter: application-managed counters.** The fault detection counter for each DTC is initialised to `0x00` and must be driven by your application via `dtc_database_set_fault_counter(dtc_code, counter)`. The counter range is `0x00`–`0xFE`; `0xFF` is reserved (confirmed, excluded from the response per ISO 14229-1 §11.3.11). Only DTCs with `testFailed == 0` and `counter < 0xFF` appear in the 0x14 response. If your debouncing logic does not populate counters, the response will be an empty list (2-byte header — valid per spec).
- **SID 0x14 — session rule (EDS#724).** The default access table allows ClearDiagnosticInformation in every session, as ISO 14229-1:2026 Table 22 does; before this change it answered NRC 0x7F in the default session. A project that wants the stricter rule passes its own table in `uds_server_cfg_t` (`access_table`, `access_table_count`) with a `UDS_SID_CLEAR_DIAGNOSTIC_INFO` entry whose `session_mask` is `UDS_ACL_SESSION_NON_DEFAULT`. The table replaces the default one, so list every service the project serves.
- **SID 0x19/0x15 — reportDTCWithPermanentStatus: application-managed permanent flag.** A DTC is marked permanent via `dtc_database_set_permanent(dtc_code, true)`. Permanent DTCs are not cleared by SID 0x14 (`ClearDiagnosticInformation`); they survive until the application calls `dtc_database_set_permanent(dtc_code, false)` after a successful drive-cycle healing sequence. The `is_permanent` flag is not persisted to NVM — it is transient and must be re-evaluated by the application on each boot, before diagnostic requests are served: until it is set again, a `14 FF FF FF` clears that DTC. The DTC's status byte is persisted, and a clear-all leaves it unchanged in NVM as well as in RAM (EDS#534), so it is available to re-derive the flag from.
- **SID 0x19/0x03, 0x04, 0x06 — snapshot and extended-data records (EDS#388).** `config/dtc_data_store.h` keeps, per DTC,
  snapshot records (DIDs read at the fault) and extended-data records (an occurrence counter, or bytes your application
  supplies). The store is off by default and costs nothing: set `CONFIG_EDS_DTC_SNAPSHOT_POOL_BYTES` /
  `CONFIG_EDS_DTC_EXTDATA_POOL_BYTES` (or `-DEDS_DTC_..._POOL_BYTES=`) and register a `dtc_data_store_layout_t` with
  `dtc_data_store_set_layout()` after the DTCs and DIDs are registered and before `dtc_mirror_load()`. With codegen
  (EDS#388 D3) the YAML declares it and the generated `uds_init.c` registers it (Step 5.4):

  ```yaml
  dtc_snapshots:                 # snapshot records, shared by name
    - name: pack
      record_number: "0x01"      # 0x01-0xEF or 0xF1-0xFE
      update: latest             # or first: required, the standard leaves it to you
      dids: ["0xDB00", "0xDB01"] # readable YAML DIDs; their data back to back
  dtc_extended_data:             # extended-data records, by number
    - record_number: "0x01"      # 0x01-0x8F
      content: occurrence_counter
    - record_number: "0x10"
      content: app               # your dtc_extdata_app_read() (uds_init.h) fills it
      length: 1
  dtc_data_persist:              # optional; both default true (one NVM record each, at most 499 bytes)
    snapshots: true
    extended_data: true
  dtcs:
    - code: "0xD10100"
      snapshots: [pack]
      extended_data: ["0x01", "0x10"]
  ```

  Codegen refuses, with the reason, what `dtc_data_store_set_layout()` would refuse at boot (record numbers out of
  range or repeated on a DTC, more than 16 records or `CONFIG_EDS_DTC_CAPTURE_MAX_BYTES` of capture on one DTC, a
  persisted pool over one NVM record, a pool over 4096 bytes, a 0x19 response over 4095 bytes) and the YAML mistakes
  it cannot see (an unknown, unreadable or stack-served DID, an unknown name or record, an unknown key, no `update`).
  It prints the three Kconfig values the layout needs; the generated `uds_init.c` stops the build with `#error` if
  `CONFIG_EDS_DTC_SNAPSHOT_POOL_BYTES`, `CONFIG_EDS_DTC_EXTDATA_POOL_BYTES` or `CONFIG_EDS_DTC_CAPTURE_MAX_BYTES` is
  smaller. `examples/bms_ecu` has a layout; `scripts/e2e_dtc_records.py` drives it on native_sim. Without codegen, write
  the layout by hand (see `tests/unit_runnable/test_dtc_data_store.c`).
  Records are captured when `dtc_database_set_status()` raises testFailed from 0 to 1, cleared by 0x14 with their DTC (a
  permanent DTC keeps them, as it keeps its status), and persisted with the DTC mirror (`NVM_KEY_DTC_SNAPSHOTS`,
  `NVM_KEY_DTC_EXTDATA`, at most 499 bytes each; `snapshots_persist = false` keeps a pool in RAM). Record numbers:
  snapshot 0x01-0xEF and 0xF1-0xFE, extended data 0x01-0x8F. A supported record not yet captured answers the
  DTCAndStatusRecord alone; any other number is NRC 0x31. An aging-counter record (`content: aging_counter`) is read live, not captured; see [Operation cycles and aging](#operation-cycles-and-aging).
  - **Snapshot `read_cb` thread contract.** The capture runs in **the thread that calls `dtc_database_set_status()`**
    (your monitor), not in the UDS thread: the DIDs a snapshot names are read through their `read_cb`, and the
    extended-data callback (`dtc_data_store_set_extdata_cb()`) is called, in that thread, before the DTC lock is
    taken, so the values are the ones at the fault and no application code runs under the lock. Such a `read_cb` (and
    the extended-data callback) must therefore be safe to call from the monitor's thread **while the UDS thread may be
    calling the same `read_cb` for SID 0x22**; must not block (it delays your monitor); must not call any
    `dtc_database_*` function; and must return exactly the DID's `data_length` bytes (otherwise that record is not
    stored, and the previous capture stays). With a monitor thread, register the DTC lock callbacks
    (`dtc_database_set_lock_callbacks()`): the pools are read and written under them. The monitor's stack needs
    `CONFIG_EDS_DTC_CAPTURE_MAX_BYTES` (default 64) more bytes.
  - **Flash wear.** A DTC with records also writes NVM on every testFailed 0 to 1 (its occurrence counter or a `latest`
    snapshot changes), at most once per `DTC_MIRROR_FLUSH_INTERVAL_MS`. An intermittent fault reaches that cap sooner
    than a confirmed one; size the NVM partition or raise the interval.
  - **Not a safety reaction.** testFailed is diagnostic status (ISO 14229-1:2026 Annex D.2); it must not drive a
    failsafe reaction, and neither must a snapshot. The capture runs after your monitor has decided; keep the failsafe
    path on its own monitor status.
- **SID 0x19/0x05 — stored-data records (EDS#734).** Stored-data records are a number space of their own (ISO
  14229-1:2026 §11.3.1.5 note 1, §11.3.1.6): a DTC's snapshot 0x01 and its stored-data 0x01 are two records. EDS keeps
  them in a third pool of the same store, captured as snapshots are. Set `CONFIG_EDS_DTC_STORED_DATA_POOL_BYTES` (default
  0: no code, no RAM, 0x05 answers NRC 0x12 and the layout's stored-data fields are not read) and fill the last three
  fields of `dtc_data_store_layout_t` (`stored_data`, `stored_data_count`, `stored_data_persist`; a layout written
  positionally before them has none). A record (`dtc_stored_data_layout_t`) has the shape of a snapshot record. In YAML:

  ```yaml
  dtc_stored_data:               # stored-data records, by number
    - record_number: "0x01"      # 0x01-0xFE; 0x00 is the legislated record (EDS has none), 0xFF means all
      update: latest             # or first: required, as for a snapshot
      dids: ["0xDB00"]           # readable YAML DIDs; their data back to back
  dtc_data_persist:
    stored_data: true            # optional, default true: NVM_KEY_DTC_STORED_DATA, at most 499 bytes
  dtcs:
    - code: "0xD10100"
      stored_data: ["0x01"]
  ```

  `19 05 <recNo>` answers `59 05 {recNo DTC(3) status nIds {DID data}*}*`: that record of every DTC that has it stored,
  in layout order; `19 05 FF` answers every stored record of every DTC. A supported number with nothing stored answers
  `59 05 <recNo>` alone; a number no DTC has, 0x00 included, is NRC 0x31. Codegen and `dtc_data_store_set_layout()`
  refuse what the snapshot rules refuse, plus 0x00 and 0xFF, and count stored-data records and bytes in the per-DTC
  limits (16 records of all kinds, `CONFIG_EDS_DTC_CAPTURE_MAX_BYTES`); the `19 05 FF` response with every record stored
  must fit 4095 bytes, so there is no NRC 0x14 (Table 336). Codegen prints `CONFIG_EDS_DTC_STORED_DATA_POOL_BYTES>=N`.
  The toolchain templates (EDS-toolchain, from the release after v1.37.0) emit the stored-data layout in
  `uds_init.c` (Step 5.4) and its harness copy in `dtc_config.h`; codegen refuses an older template set with
  `dtc_stored_data` in the YAML rather than build an ECU that does not keep them. `--description` lists `stored_data`
  per DTC (schema 1.3.0); `--odx` leaves stored data out (ODX has no stored-data record).
  - **Example.** `examples/robot_joint_controller_ecu` gives 0xA00101 stored-data record 0x01 (`update: first`: motor
    temperature and position at the first failure since the last clear) next to its snapshot 0x01 (`latest`, the
    same two DIDs, copied from one read). `scripts/e2e_dtc_stored_data.py` drives it on native_sim with NVS (CI,
    next to `e2e_dtc_aging.py`): the answers before any failure, the capture, first against latest at a second
    failure, a power cut, 0x14, and a new capture after it.
  - **Capture.** At the same testFailed 0 to 1 edge, in the same thread, under the same **`read_cb` thread contract**
    as snapshots (above). Each DID is read once per capture: a DID that a snapshot of the DTC, or an earlier
    stored-data record of it, names is copied from those bytes; if that read failed, the stored-data record keeps its
    previous capture. Cleared by 0x14 with the DTC; persisted with the mirror.
- **SID 0x19/0x55 — reportWWHOBDDTCWithPermanentStatus (EDS#602).** Declare the ECU's FunctionalGroupIdentifier in `diagnostics_config.yaml` with `wwh_obd: { functional_group: "0x33" }` (a byte, `0x00`-`0xFE`; the values are defined in ISO 14229-1 Annex D.5). `uds_generated_init()` passes it to `dtc_database_set_functional_group()`. `19 55 <group>` then reports the same permanent DTCs as 0x15, with the group, the availability mask and DTCFormatIdentifier 0x04; any other group is NRC 0x31. Without the key, 0x55 is NRC 0x12. A declared group also makes 0x01 and 0x07 report DTCFormatIdentifier 0x04, because a server reports one format. One group per ECU; per-DTC groups are not supported.

### 1.5 Several testers on one CAN bus

An 11-bit request/response pair carries no tester identity, so on CAN there is one session per ECU, not one per
tester. Every request goes to the server as source 0, and the session ownership rule of EDS#197 (§5b.2a) never
applies between two CAN testers.

- **Every request restarts S3**, from whichever tester sent it: a negative answer (an unknown DID, a service
  refused in the session, a service the ECU does not support) restarts it, and so does a functionally addressed one.
  The restart happens before the handler lookup and the access check. Measured on `dual_transport_ecu` (native_sim, S3 = 5000 ms, CAN on a vcan): a second tester that polled
  `22 F1 90` every 2 s, an unknown DID every 2 s, or `22 F1 90` on 0x7DF every 2 s kept a first tester's extended session
  open for as long as it kept polling. This describes EDS's behaviour only; it is not a statement about the standard.
- **Why this is a limitation, not a design choice.** ISO 14229-2 §9.5 (last paragraph) gives the session and its S3
  timer to the client that opened it, and says requests from any other client must not affect the timer. EDS knows a
  client by transport and address. Testers that share one 11-bit CAN ID pair look like one client, so EDS cannot keep
  them apart: a known limitation of shared addressing. EDS hosts one CAN tester channel (one request/response ID pair), so
  this cannot be removed inside EDS today: keep one active tester per ID pair, or use a monitor that pauses while another tester
  works (Safety Manual AoU-13). A separate ID pair per tester would let EDS tell testers apart; EDS does not support that yet. Across transports (CAN and DoIP on one ECU) EDS does tell clients
  apart, and a request from the other transport never restarts S3 (§5b.2a).
- **A monitor that must not hold a session open** reads `22 F1 86` first in every cycle. When the answer is not `01`
  (default session), it sends nothing else for S3 + 1 s. The ROS 2 bridge does this. `22 F1 86` is answered in every
  session without SecurityAccess, and a request that is exactly `22 F1 86` does not restart S3 when it comes from a
  source that does not own the session (CAN and DoIP on one ECU, §5b.2a). On a CAN-only ECU it is one more request on
  the same session, so it does restart S3: the pause is what keeps the owner's session free to run out.
- **Keeping a second tester from holding a workshop session open** is the integrator's job today: keep a monitor
  silent while a session is open (the pause above), or put it on its own bus. Treat this as an assumption about how the
  ECU is used.
- **29-bit CAN IDs** do not give a per-tester source today either: §1.2, "Extended addressing (29-bit)", is out of scope.

---

## 2. RAM and Flash Footprint

All measurements are from **host GCC compilation** (`-O0 -std=c11`) of the production stack sources without Zephyr. The Zephyr cross-compiler (`arm-zephyr-eabi-gcc -O2`) produces smaller code; the figures below are conservative upper bounds.

### 2.1 RAM — Static Allocations

These are `bss` / `data` objects that exist for the lifetime of the ECU:

| Object | Type | Size | Notes |
|---|---|---|---|
| `s_req_buf` | `uds_msg_buf_t` | **4 098 B** | UDS request buffer. `data[4095]` + 2 B length + 1 B padding. |
| `s_resp_buf` | `uds_msg_buf_t` | **4 098 B** | UDS response buffer. |
| `uds_server_ctx_t` | Service dispatch context | **8 272 B** | Includes service table pointer array and ACL state. |
| `uds_session_ctx_t` | Session state machine | **32 B** | Current session, S3server counter. |
| `uds_security_ctx_t` | Security state machine | **64 B** | Attempt counter, pending seed, lockout timer. |
| `isotp_ctx_t` | ISO-TP state + rx_buf | **4 168 B** | Includes `rx_buf[4095]` reassembly buffer. |
| **Subtotal (BSS)** | | **~20 732 B** | **~20 KB** |

### 2.2 RAM — Stack

| Object | Size | Notes |
|---|---|---|
| Diagnostics task stack | **4 096 B** | `CONFIG_DIAG_TASK_STACK_SIZE` in `prj.conf`. |
| Worst-case stack depth | **~1 600 B** | Measured with `-fstack-usage`: path is `on_isotp_rx_complete → uds_server_process_request → service_0x22_handler → s_did_safe_read`. Gives 2.5× safety margin on a 4096-byte stack. |
| The thread that calls `uds_generated_init()` (`main` in the examples) | **560 B** at a boot that restores NVM | NUCLEO-H753ZI, maximum observed, one sitting (2026-12-29): `robot_joint_controller_ecu` with aging and the data-store pools, append backend, a stored DTC, aging counters and stored data in NVM; `CONFIG_INIT_STACKS=y`, of `CONFIG_MAIN_STACK_SIZE=1024`. Before EDS#860 the same boot needed 1,032 B and overflowed. Keep at least 1 KB for this thread. |

### 2.3 Total RAM Summary

| Scenario | RAM |
|---|---|
| Default (4095 B max PDU) | **~24 KB** |
| Reduced PDU (512 B max PDU) | **~6 KB** *(reduce `UDS_MAX_PAYLOAD_LEN` to 512 in `uds_types.h`)* |
| Reduced PDU (256 B max PDU) | **~4 KB** |

> **Tip**: The two `uds_msg_buf_t` buffers and the `isotp_ctx_t` rx_buf account for ~12 KB of the default total. If your ECU's largest DID response is under 512 bytes (which covers all ISO 14229-1 Annex F standard DIDs and most sensor DIDs), set `UDS_MAX_PAYLOAD_LEN 512` to reduce RAM by ~18 KB at zero functional cost.

### 2.4 Flash

Flash consumption depends heavily on compiler optimisation level, LTO settings, and which Zephyr subsystems are enabled. The following figures are from the harness binary (GCC -O0, host x86-64) and a representative Zephyr cross-compile estimate:

| Component | Host binary (GCC -O0) | Zephyr ARM (estimated, -O2) |
|---|---|---|
| UDS stack `.text` | ~55 KB | ~25–35 KB |
| ISO-TP transport `.text` | ~6 KB | ~3–5 KB |
| Platform port (Zephyr) | ~5 KB (POSIX stubs) | ~8 KB (Zephyr APIs) |
| Generated code (5 DIDs) | ~4 KB | ~2 KB |
| **Total stack flash** | **~70 KB** | **~38–50 KB** |

> **Note**: The harness binary `.text` section is 88 KB; this includes the test harness, POSIX platform shims, and the full integration test runner — not representative of the production Zephyr build. For a production Zephyr ECU with `CONFIG_SIZE_OPTIMIZATIONS=y` and `CONFIG_LTO=y`, expect the stack to occupy 38–50 KB flash.

---

## 3. Five Steps to Integrate into Your Zephyr ECU

This section assumes you have an existing Zephyr application that builds successfully. The integration adds the diagnostics stack as a source-only module — no separate library, no shared library versioning, no ABI compatibility concerns.

### Step 1 — Add EDS to Your West Workspace

In your project's `west.yml`, add EDS as a module:

```yaml
manifest:
  projects:
    # ... your existing projects ...

    - name: embedded-diagnostics-suite
      url: https://github.com/your-org/embedded-diagnostics-suite
      revision: v1.39.0            # pin to a release tag
      path: eds
```

Then fetch:

```bash
west update
```

Alternatively, without west: clone the repository and set `EDS_ROOT` to its path in your `CMakeLists.txt`.

---

### Step 2 — Create Your Diagnostics Configuration

Create `your_ecu/diagnostics_config.yaml`. Start from the example most similar to your domain:

- **EV / battery development** → start from `examples/bms_ecu/diagnostics_config.yaml` (24 DIDs, BMS-specific address map, OV/UV threshold write with range validation)
- **I/O controller / gateway / ARDEP** → start from `examples/ardep_ecu/diagnostics_config.yaml` (35 DIDs, PowerIO, CAN/LIN status, calibration, DFU)
- **Minimal / generic ECU** → start from `examples/basic_ecu/diagnostics_config.yaml` (5 DIDs)

Minimal structure:

```yaml
metadata:
  ecu_name:    "YourECU"
  version:     "1.1.0"

timing:
  p2_server_max_ms:       25
  p2_star_server_max_ms:  5000
  s3_server_timeout_ms:   5000

dids:
  - id:   "0xF190"
    name: "VehicleIdentificationNumber"
    access: [read]
    min_session: "default"
    read_security_level:  0
    write_security_level: 1
    data_length: 17

  # ... add your ECU-specific DIDs ...

dtcs:
  - code:        "0xC00100"
    description: "CAN bus communication loss"
    severity:    "check_at_next_halt"

  # ... add your ECU-specific DTCs ...
```

**Identification DIDs the stack serves itself (EDS#651).** `0xF186` ActiveDiagnosticSession is answered by
`core/uds_core_dids.c`: one byte, the active session as `10` numbers it, in every session, no SecurityAccess, read
only. `0xFF00` UDSVersionDataIdentifier is answered the same way: `03 00 00 00`, naming the ISO 14229-1 edition (2026)
the stack implements. It is not a conformance claim. Do not declare any of them in `dids`: codegen refuses a YAML entry
for `0xF186`, `0xF184` and `0xFF00`. If you list the stack's source files yourself, add `core/uds_core_dids.c`. The other
`0xF180`–`0xF19F` identification DIDs stay in your YAML. Codegen checks two formats: the date DIDs (`0xF18B`, `0xF199`,
`0xF19B`, `0xF19D`) must be year-month-day in unsigned numeric, ASCII or BCD (at least 3 bytes; a `default_value` needs
month 1–12 and day 1–31, the year is not checked), and `0xF18F` (RxSWIN) must hold entries of
`<length byte><regulation identifier><space><software identification>` in printable ASCII.

**Programming fingerprint, `0xF184` ApplicationSoftwareFingerprint (EDS#651).** Declare it in YAML:

```yaml
programming:
  fingerprint:
    write_did: "0xF15A"   # the DID your tester writes; no default, the number is yours
    length: 9             # bytes; layout is yours, EDS stores them as written (CONFIG_EDS_FINGERPRINT_MAX_BYTES, default 32)
    security_level: 1     # 0x2E needs level 1 anyway (access table)
```

The tester writes the fingerprint with `2E <write_did> <bytes>` in the **programming session** (another session: NRC
0x31; wrong length: 0x13; locked: 0x33). EDS keeps it in RAM only. When `0x37` accepts the download (per-block verify,
image policy and its commit hook passed) the fingerprint is written to NVM (`NVM_KEY_SW_FINGERPRINT`, CRC-checked) and
`22 F1 84` returns it, in every session, from then on and across resets. A failed `0x37`, an aborted transfer, a
session change, the S3 timeout, a disconnect or a reset before that drops it, and `F184` keeps the previous value; before
the first completed download it is `length` bytes of `0x00`. A failed NVM write does not change the `0x37` answer (the
image is in place); `uds_fingerprint_commit_failures()` counts it. The generated `uds_init.c` calls
`uds_fingerprint_configure()` (Step 4.5); `nvm_store_init()` must have run before. `safeboot_ecu` and
`safeboot_freertos_ecu` declare `0xF15A`, 9 bytes.

**Generate C sources and test suite:**

```bash
python3 eds/tools/codegen.py \
    --config  your_ecu/diagnostics_config.yaml \
    --out     your_ecu/generated/ \
    --safety-wrappers \
    --asil-level B \
    --test-gen
```

This produces under `your_ecu/generated/`:
- `generated_config.h` — CAN IDs, timing constants, DID/DTC counts
- `did_handlers.h/.c` — one handler stub per DID, except DIDs with `source: app`, whose
  `did_read_<name>()` / `did_write_<name>()` your application defines (see `docs/AI_CONTEXT.md`
  Pattern 1). Do not edit the stubs in `generated/`; declare `source: app` instead.
- `routine_handlers.h/.c` — the routine table and a stub per routine callback, except routines
  with `source: app`, whose `routine_start_<name>()` (and `routine_stop_<name>()` /
  `routine_results_<name>()` when supported) your application defines. Codegen refuses (exit 1)
  to overwrite a `generated/` file that contains `[APP HOOK]` unless you pass `--force`
  (EDS#613).
- `did_safety_wrappers.h/.c` — ASIL-B-oriented 5-step validation before every DID access
- `uds_init.h/.c` — full stack wiring: databases → session → security → server → ISO-TP
- `safety_config.h` — compile-time ASIL-B-oriented assertions
- `tests/` — pytest integration tests (simulator + firmware-backed)

#### Optional: say what the bytes mean (`encoding:`)

A DID is `data_length` raw bytes. To record what they mean (type, byte order, scaling, unit, enum and bit names)
for tools that read the YAML, add an `encoding:` block. It is optional, `schema_version` stays 1, and an existing
config stays valid. It is description only: codegen checks it and then ignores it, so the generated C is
byte-identical with and without it. Nothing generated from it ships yet.

Rules, enforced by `codegen.py` and `config_parser.py` (exit 1, with the DID named):

- the DID needs `data_length`, and the encoding's width must equal it;
- `type` is one of `uint8 uint16 uint32 int8 int16 int32 float32 ascii bytes enum bitfield`;
- `byte_order` is `big` (the default, as in UDS) or `little`; not for `ascii`/`bytes`;
- `scale` (not 0), `offset` and `unit` apply to the numeric types only: physical = raw × scale + offset; `unit` is a display string;
- `enum` needs `values: {<raw>: NAME}` (each raw value must fit the width, names unique); `bitfield` needs `bits: {<index>: NAME}`
  (bit 0 is the least significant bit; every index below width × 8, names unique); both are 1 to 4 bytes;
- a DID made of several values uses `fields:` instead of `type:`; each field has a `name` (unique) and a `type`, plus
  `length` (bytes) for `ascii`, `bytes`, `enum` and `bitfield`; the widths must add up to `data_length`; one level only.

```yaml
dids:
  - {id: "0xA000", name: Position,   data_length: 4,  access: [read],
     encoding: {type: int32, scale: 0.001, unit: deg}}            # int32 big-endian, 0.001 deg per bit
  - {id: "0xA001", name: Counter,    data_length: 2,  access: [read],
     encoding: {type: uint16, byte_order: little}}                # uint8 .. int32 work the same way
  - {id: "0xA002", name: Voltage,    data_length: 4,  access: [read],
     encoding: {type: float32, unit: V}}
  - {id: "0xA003", name: Serial,     data_length: 8,  access: [read],
     encoding: {type: ascii}}
  - {id: "0xA004", name: Blob,       data_length: 6,  access: [read],
     encoding: {type: bytes}}
  - id: "0xA005"
    name: Mode
    data_length: 1
    access: [read]
    encoding:
      type: enum
      values: {0: IDLE, 1: RUN, 255: FAULT}
  - id: "0xA006"
    name: Status
    data_length: 1
    access: [read]
    encoding:
      type: bitfield
      bits: {0: ENABLED, 2: FAULT_ACTIVE}
  - id: "0xA007"
    name: Version
    data_length: 4
    access: [read]
    encoding:
      fields:
        - {name: Major, type: uint8}
        - {name: Minor, type: uint8}
        - {name: Tag, type: ascii, length: 2}

routines:
  - id: "0xFF10"
    name: Calibrate
    support: ["start", "results"]
    parameters:                       # same field syntax; not tied to a data_length
      - {name: Target, type: int32, scale: 0.001, unit: deg}
    results:
      - {name: Offset, type: uint16}

dtcs:
  - code: "0xA00101"
    description: "Axis 0 motor over-temperature (> 85 degC)"
    text: MotorOverTemp               # optional short name, at most 128 characters
```

A DID, field or parameter with no `encoding:` simply stays raw bytes. Type only what the DID's description already
states, and when it states nothing, add the one line first; see `examples/robot_joint_controller_ecu`,
`motor_controller_ecu`, `bms_ecu` and `basic_ecu`.

A DID may also say what kind of data it is, with `category:` (optional): `identData` (fixed identification, such as
a part number or the VIN), `currentData` (a value that changes, such as a measurement), `storedData` (a parameter the
tester reads and writes) or `sysInfo` (system resources, such as CPU load). These are the data categories of
ISO 17978-3 (SOVD). Without it, a DID in the ISO 14229-1 identification ranges 0xF100–0xF1FF is `identData` and any
other DID `currentData`. Only the description and the `--odx` export carry it (§7b, §7c.4); the firmware is the same.

```yaml
  - {id: "0xA010", name: KpGain, data_length: 2, access: [read, write], category: storedData}
```

---

### Step 3 — Wire into CMakeLists.txt

In your application's `CMakeLists.txt`, add the EDS sources. If using west, reference the module path; otherwise use an absolute `EDS_ROOT`:

```cmake
# Point to the EDS repository root
set(EDS_ROOT "${ZEPHYR_BASE}/../eds")   # adjust path for your workspace layout

# Include paths
target_include_directories(app PRIVATE
    ${EDS_ROOT}/core
    ${EDS_ROOT}/core/uds_services
    ${EDS_ROOT}/transport
    ${EDS_ROOT}/config
    ${EDS_ROOT}/platform
    ${EDS_ROOT}/platform/zephyr
    ${CMAKE_CURRENT_SOURCE_DIR}/generated   # your generated/ directory
)

# Stack sources
target_sources(app PRIVATE
    # UDS core
    ${EDS_ROOT}/core/uds_server.c
    ${EDS_ROOT}/core/uds_session.c
    ${EDS_ROOT}/core/uds_security.c
    ${EDS_ROOT}/core/uds_safety.c
    ${EDS_ROOT}/core/uds_security_algo.c
    ${EDS_ROOT}/core/uds_aes_cmac.c
    ${EDS_ROOT}/core/uds_access_table.c
    ${EDS_ROOT}/core/uds_comm_control.c
    ${EDS_ROOT}/core/uds_session_stats.c
    ${EDS_ROOT}/core/uds_security_nvm.c
    ${EDS_ROOT}/core/uds_periodic.c                       # periodic scheduler (SID 0x2A)
    ${EDS_ROOT}/core/uds_core_dids.c                      # DIDs the stack serves itself (0xF186, 0xF184, 0xFF00)
    ${EDS_ROOT}/core/uds_io_control.c                     # I/O control state + hand-back (SID 0x2F, EDS#654)
    ${EDS_ROOT}/core/uds_exec.c                           # diagnostic executor (EDS#197)

    # UDS service handlers
    ${EDS_ROOT}/core/uds_services/service_registration.c
    ${EDS_ROOT}/core/uds_services/service_0x10.c
    ${EDS_ROOT}/core/uds_services/service_0x11.c
    ${EDS_ROOT}/core/uds_services/service_0x14.c
    ${EDS_ROOT}/core/uds_services/service_0x19.c
    ${EDS_ROOT}/core/uds_services/service_0x22.c
    ${EDS_ROOT}/core/uds_services/service_0x23.c
    ${EDS_ROOT}/core/uds_services/service_0x27.c
    ${EDS_ROOT}/core/uds_services/service_0x28.c
    ${EDS_ROOT}/core/uds_services/service_0x2A.c
    ${EDS_ROOT}/core/uds_services/service_0x2E.c
    ${EDS_ROOT}/core/uds_services/service_0x2F.c
    ${EDS_ROOT}/core/uds_services/service_0x31.c
    ${EDS_ROOT}/core/uds_services/service_0x34.c
    ${EDS_ROOT}/core/uds_services/service_0x35.c
    ${EDS_ROOT}/core/uds_services/service_0x36.c
    ${EDS_ROOT}/core/uds_services/service_0x37.c
    ${EDS_ROOT}/core/uds_services/service_0x3D.c
    ${EDS_ROOT}/core/uds_services/service_0x3E.c
    ${EDS_ROOT}/core/uds_services/service_0x85.c

    # ISO-TP / CAN transport
    ${EDS_ROOT}/transport/isotp.c
    ${EDS_ROOT}/transport/can_transport.c
    ${EDS_ROOT}/platform/zephyr/zephyr_can.c

    # Databases
    ${EDS_ROOT}/config/did_database.c
    ${EDS_ROOT}/config/dtc_database.c
    ${EDS_ROOT}/config/dtc_mirror.c
    ${EDS_ROOT}/config/dtc_data_store.c                   # snapshot / extended data (0x19, EDS#388)
    ${EDS_ROOT}/config/routine_database.c

    # Fault record (§4b.5): do not list it. With CONFIG_EDS_FAULT_RECORD=y the EDS module
    # adds ${EDS_ROOT}/core/eds_fault_record.c and its Zephyr part to the app target.

    # DFU / firmware download support
    ${EDS_ROOT}/core/uds_transfer_ctx.c
    ${EDS_ROOT}/platform/uds_flash_ops.c
    ${EDS_ROOT}/platform/uds_image_policy.c
    # Platform flash driver — choose ONE:
    # ${EDS_ROOT}/platform/zephyr/zephyr_flash_ops.c   # MCUboot secondary-slot (recommended)
    # Or implement your own flash_ops_t and call uds_flash_ops_register() in main.c.
    # MCUboot image verification (optional; see examples/safeboot_ecu/CMakeLists.txt):
    # ${EDS_ROOT}/platform/uds_sha256.c
    # ${EDS_ROOT}/platform/uds_mcuboot_image.c
    # ${EDS_ROOT}/platform/uds_mcuboot_image_policy.c
    # ${EDS_ROOT}/platform/zephyr/zephyr_mcuboot_image_policy.c
    # SID 0x29 Authentication (optional; CONFIG_EDS_AUTH=y). One call adds the
    # service, the certificate parser, the crypto provider and the root key
    # header; it does nothing without CONFIG_EDS_AUTH (EDS#52 A3):
    #   include(${EDS_ROOT}/cmake/eds_auth.cmake)
    #   eds_auth_sources(${EDS_ROOT} ${CMAKE_CURRENT_SOURCE_DIR}/keys/root_cert.pem)
    # then eds_auth_crypto_zephyr_init(), an RNG (uds_security_algo_set_rng_cb())
    # and eds_auth_configure() at start-up (examples/common/auth/example_auth.c).
    # The crypto provider alone (CONFIG_EDS_AUTH_CRYPTO_PSA=y, and
    # zephyr_include_directories(${EDS_ROOT}/platform/crypto) so mbedTLS finds
    # eds_mbedtls_user_config.h; see examples/basic_ecu/CMakeLists.txt). The
    # root public key comes from a PEM at build time:
    #   include(${EDS_ROOT}/cmake/eds_auth_root_key.cmake)
    #   eds_auth_root_key(${CMAKE_CURRENT_SOURCE_DIR}/keys/root_pub.pem)
    # ${EDS_ROOT}/core/uds_services/service_0x29.c       # the service (A3)
    # ${EDS_ROOT}/core/eds_auth_crypto.c
    # ${EDS_ROOT}/core/eds_auth_cert.c                    # X.509 profile parser (A2)
    # ${EDS_ROOT}/platform/uds_sha256.c
    # ${EDS_ROOT}/platform/crypto/eds_auth_crypto_psa.c
    # ${EDS_ROOT}/platform/zephyr/zephyr_auth_crypto.c
    # SID 0x86 ResponseOnEvent (optional; CONFIG_EDS_ROE=y, onDTCStatusChange
    # only; events go out through the executor's CAN producer, EDS#828). Both
    # files are empty without CONFIG_EDS_ROE:
    # ${EDS_ROOT}/core/uds_roe.c                          # event logic, trigger, scheduler
    # ${EDS_ROOT}/core/uds_services/service_0x86.c       # the service

    # Zephyr platform
    ${EDS_ROOT}/platform/zephyr/zephyr_port.c
    ${EDS_ROOT}/platform/zephyr/zephyr_mutex.c
    ${EDS_ROOT}/platform/zephyr/zephyr_timer.c
    ${EDS_ROOT}/platform/zephyr/zephyr_wdt.c
    ${EDS_ROOT}/platform/zephyr/zephyr_platform_api.c

    # Generated sources
    ${CMAKE_CURRENT_SOURCE_DIR}/generated/did_handlers.c
    ${CMAKE_CURRENT_SOURCE_DIR}/generated/did_safety_wrappers.c
    ${CMAKE_CURRENT_SOURCE_DIR}/generated/routine_handlers.c
    ${CMAKE_CURRENT_SOURCE_DIR}/generated/uds_init.c
)

# NVM store: real Zephyr NVS on hardware, RAM mock on native_sim.
# Flash that Zephyr NVS cannot mount uses platform/zephyr/nvm_store_append.c instead of nvm_store.c:
# the STM32H7 boards (128 KB sectors) and the FRDM-MCXN947 (128-byte write block; NVS takes 32 at most).
# Pass the append backend two banks: sector_size = half the partition, sector_count = 2.
if(CONFIG_BOARD_NATIVE_SIM)
    target_sources(app PRIVATE ${EDS_ROOT}/platform/zephyr/nvm_store_mock.c)
else()
    target_sources(app PRIVATE ${EDS_ROOT}/platform/zephyr/nvm_store.c)
endif()
```

**Append backend on the STM32H7: mount times.** NUCLEO-H753ZI, maximum observed, one sitting (2026-12-29),
`robot_joint_controller_ecu`, partition `diag_nvs` at 0x081C0000 (two 128 KB banks):

| Boot | Mount (`NVM store (append): mounted` line, from the line before it) |
|---|---|
| First boot after a full chip erase (both banks erased, EDS#709/#716) | 5,544 ms (a second flash: 5,398 ms) |
| Later boots, with the DTC mirror, aging counters and stored data in the bank | 1–2 ms |

Requests sent during the first mount are answered late, not dropped. With the store mounted, the longest round trip
of the aging and stored-data rows (N5, N6: `31 01 FF 10`, `19 06`, `19 05`, `14 FF FF FF`, each one an NVM write or
read) was 4.3 ms; no compaction ran.

---

### Step 4 — Add the CAN Alias and Kconfig to Your Board Files

**Device Tree overlay** — map `can0` to your board's CAN controller:

```dts
/* boards/your_board/your_board.overlay  */
/ {
    aliases {
        can0 = &fdcan1;   /* adjust node label for your SoC */
    };
};

&fdcan1 {
    status     = "okay";
    bitrate    = <500000>;   /* ISO 15765-4 default */
    sample-point = <875>;    /* CiA 601: 87.5% */
    can-transceiver {
        max-bitrate = <1000000>;
    };
};
```

**Kconfig** — add to your `boards/your_board/your_board.conf` or `prj.conf`:

```kconfig
# CAN driver (adjust for your SoC family)
CONFIG_CAN=y
CONFIG_CAN_INIT_PRIORITY=80
CONFIG_STATS=y
CONFIG_CAN_STATS=y

# 1 ms tick (required for ISO-TP timer accuracy)
CONFIG_SYS_CLOCK_TICKS_PER_SEC=1000
CONFIG_TICKLESS_KERNEL=n

# NVS flash (for NVM-backed DTC persistence and security counters)
CONFIG_FLASH=y
CONFIG_FLASH_MAP=y
CONFIG_NVS=y

# Diagnostics task stack
CONFIG_DIAG_TASK_STACK_SIZE=4096   # increase if using large DIDs or deep call chains

# Safety hardening (recommended)
CONFIG_ASSERT=y
CONFIG_STACK_CANARIES=y
CONFIG_STACK_SENTINEL=y

# No heap (ASIL-B / MISRA-21.3 compliance)
CONFIG_HEAP_MEM_POOL_SIZE=0
```

---

### Step 5 — Initialize the Stack in Your Application

Copy the pattern from `examples/basic_ecu/src/main.c`. The minimum integration is:

```c
#include "uds_init.h"
#include "generated_config.h"
#include "uds_security_algo.h"
#include <zephyr/drivers/can.h>

#define DIAG_CAN_DEV   DEVICE_DT_GET(DT_ALIAS(can0))
#define DIAG_RX_ID     GEN_CAN_RX_ID   /* 0x7DF */
#define DIAG_TX_ID     GEN_CAN_TX_ID   /* 0x7E8 */

/* 1. Initialize the platform CAN transport */
const zephyr_port_cfg_t port_cfg = { .can_dev = DIAG_CAN_DEV };
can_transport_t *can;
zephyr_port_init(&port_cfg, &can);

/* 2. (Production) Inject OEM AES-128 keys before stack init. The four key
 *    sources (placeholder, your function, OTP, HSM) are CONFIG_EDS_KEYS_*:
 *    examples/safeboot_ecu/README.md "SecurityAccess keys". Do not edit the
 *    key array in uds_security_algo.c (EDS#687). */
uint8_t key_l1[16] = { /* load from OTP / NVM */ };
uds_security_algo_set_level_key(0x01U, key_l1);
memset(key_l1, 0, sizeof(key_l1));

/* 3. Initialize the full stack (session, security, services, ISO-TP) */
uds_generated_init(can, DIAG_RX_ID, DIAG_TX_ID);

/* 4. Get context pointers for the poll loop */
uds_server_ctx_t *srv = uds_generated_get_server();
isotp_ctx_t      *tp  = uds_generated_get_isotp();

/* 5. Init periodic scheduler and register session-change callback */
uds_periodic_init();
uds_session_register_change_cb(srv->cfg.session_ctx, s_on_session_change);
/* s_on_session_change calls uds_periodic_cancel_all() when new_sess == DEFAULT */

/* 6. Run the 1 ms poll loop (in a dedicated thread — see threading_guide.md) */
while (true) {
    uds_can_frame_t frame; bool ready = true;
    /* Drain the RX queue, at most its depth (EDS#558; see "The receive rule" below) */
    for (uint32_t n = 0U; ready && (n < EDS_CAN_RX_QUEUE_DEPTH); n++) {
        ready = false;
        if ((can_transport_receive(can, &frame, &ready) == UDS_STATUS_OK) && ready) {
            isotp_process_rx_frame(tp, &frame, on_rx_complete, srv);
        }
    }
    isotp_tick_1ms(tp);
    uds_server_tick_1ms(srv);
    uds_periodic_tick_1ms();                       /* advance periodic timers */

    /* Drain all subscriptions that fired this tick (SID 0x2A periodic push) */
    static uds_msg_buf_t s_periodic_frame;
    while (uds_periodic_pop_due(&s_periodic_frame) == UDS_STATUS_OK) {
        isotp_transmit(tp, s_periodic_frame.data, s_periodic_frame.length);
    }

    k_sleep(K_MSEC(1));
}
```

#### The receive rule for custom loops (EDS#558)

The CAN driver hands frames to the loop through a software queue of `EDS_CAN_RX_QUEUE_DEPTH` frames (default 32; Zephyr `CONFIG_EDS_CAN_RX_QUEUE_DEPTH`, elsewhere `-DEDS_CAN_RX_QUEUE_DEPTH=N`). A frame that arrives while it is full is dropped, and a dropped Consecutive Frame means no answer to the request. If you write your own loop:

1. **Drain the queue every iteration**: call `can_transport_receive()` until it reports no frame, at most `EDS_CAN_RX_QUEUE_DEPTH` times (the bound keeps the iteration's WCET fixed). One frame per iteration is not enough: at 500 kbit/s a classic CF arrives every ~0.25 ms.
2. **Keep the Flow Control BlockSize within the queue**: the ECU's FC tells the tester how many CFs it may send before waiting for the next FC (ISO 15765-2 FlowControl BS; 0 = no limit) and the minimum gap between them (STmin). EDS sends the next FC only after the loop has taken the block's last CF out of the queue, so a BS of at most the queue depth means a tester can never overrun it, at any STmin and any bus speed. The default `ISOTP_DEFAULT_BLOCK_SIZE` is half the depth (16); the other half leaves room for functional requests such as `3E 80` on the same queue. The build fails if it is 0 or above the depth. STmin stays 0 by default (`ISOTP_DEFAULT_STMIN_MS`).
3. **Size it for throughput or for RAM.** Each block costs one loop iteration of latency for the FC. At the default (depth 32, BS 16) a 4000-byte classic-CAN request takes ~180 ms on a NUCLEO-H753ZI at 500 kbit/s, about 20% over the ~150 ms the frames need on the wire; at depth 8 (BS 4) it takes ~290 ms. The queue costs `sizeof(struct can_frame)` per entry: 16 B classic, 72 B with CAN FD (512 B / 2.3 KB at 32). A RAM-tight ECU can set `CONFIG_EDS_CAN_RX_QUEUE_DEPTH=8`; BS follows. BS 0 is never the answer while frames pass through a bounded queue.

These defaults set `isotp_cfg_t.block_size` / `.stmin_ms` in the generated `uds_init.c`; a value you set at runtime in `isotp_cfg_t` is not build-checked, so keep it within the same bound.

**Implement your DID handlers** — open `generated/did_handlers.c` and replace each stub body with a real sensor read. These run synchronously from task context (`diag_task` for CAN, `doip_thread` for DoIP), never from an ISR, and EDS holds no lock while calling them — synchronizing access to any shared application state inside your handler is your responsibility. See [`docs/threading_guide.md`](threading_guide.md)'s "Callback Execution Context" section for the full contract:

```c
/* Generated stub — replace with real sensor read: */
uds_status_t your_ecu_read_coolanttemperature(uint8_t *buf)
{
    int32_t temp_raw;
    adc_channel_read(ADC_CH_COOLANT, &temp_raw);
    uint8_t encoded = (uint8_t)(temp_raw + 40);   /* offset encoding */
    buf[0] = encoded;
    return UDS_STATUS_OK;
}
```

The ASIL-B-oriented safety wrappers in `generated/did_safety_wrappers.c` call your handler only after passing the 5-step validation chain (DID exists → session valid → security level met → access permission → length matches). You do not need to add your own guards.

#### Response pending (NRC 0x78): drive `uds_server_poll()` from your loop

A service that cannot answer within P2server_max defers the rest of the request to the server (`uds_server_defer()`, #282): the server answers `7F sid 78` at once and runs the job in bounded steps when you poll it. Today that is RequestDownload's chunked erase (when the flash ops provide `erase_step_cb`) and any routine you opt in. Poll once per loop iteration, under the same lock as `uds_server_process_request()`, and report each frame you managed to send:

```c
static uds_msg_buf_t s_pending_frame;          /* static: never a stack uds_msg_buf_t */

diag_mutex_lock(&s_session_lock);
if (uds_server_poll(srv, &s_pending_frame) == UDS_POLL_FRAME) {
    if (isotp_transmit(tp, s_pending_frame.data, s_pending_frame.length) == UDS_STATUS_OK) {
        uds_server_frame_sent(srv);            /* busy? the next poll returns the same frame */
    }
}
diag_mutex_unlock(&s_session_lock);
```

Over DoIP there is nothing to add: the DoIP server polls the job itself after it sends the 0x78. What the tester sees while a job is pending:

| Situation | Answer |
|---|---|
| The request that defers | `7F sid 78` within P2, then the final response (sent even with SPRMIB set) |
| No frame for `UDS_SERVER_PENDING_KEEPALIVE_MS` (default P2\*server_max / 2, clamped to S3 / 2) | another `7F sid 78` |
| Any other physically addressed request, 0x10 and 0x11 included | `7F xx 21` busyRepeatRequest, nothing changes |
| A functionally addressed request | nothing (dropped) |
| `3E 80` | nothing; S3 restarted |
| Job still running after `UDS_SERVER_MAX_PENDING_MS` (default 120 s) | job aborted, `7F sid 10` |
| A functionally addressed request that would defer | `7F sid 22` (no functional deferral) |

Each job declares `step_max_ms`, the worst case of one step, below P2\*server_max. A frame cannot go out during a step, so a keepalive can be up to `keepalive + step_max_ms` after the previous frame. With the defaults (2500 ms + at most 2000 ms for the bench routine, 4000 ms for an STM32H7 sector erase that also triggers a 0x78 after every step) that stays under 5000 ms. The server credits `step_max_ms` after each step, so ticks your loop missed while a step blocked it cannot delay a keepalive. If nothing polls, no frame restarts S3: the session runs out and the job is aborted.

To make a routine answer 0x78, register it as usual, then:

```c
static const routine_deferral_t erase_deferral = {
    .step_cb     = erase_memory_step,   /* one bounded step; UDS_STEP_IN_PROGRESS / DONE / FAILED */
    .abort_cb    = erase_memory_abort,  /* cap, S3 expiry, DoIP disconnect */
    .step_max_ms = 1000U,               /* ASSUMPTION: worst case of one step */
};
(void)routine_database_set_deferral(0xFF00U, &erase_deferral);
```

`start_cb` still runs first and decides every NRC except 0x78. Then `step_cb` runs from `uds_server_poll()` until it is done, and its routineStatusRecord goes into `71 01 <RID> ...`. Where your tester supports it, start plus `requestRoutineResults` (0x03) is still the better pattern. Deferral is for OEM flash sequences that expect one synchronous answer. Deprecated, and removed in the next minor release: `uds_service_0x34_pending_tick()` and `eds_doip_set_pending_callback()`.

**Firmware download (SID 0x34/0x36/0x37) — SafeBoot:**

The simplest way to enable DFU is to add `safeboot: enabled: true` to your `diagnostics_config.yaml` and regenerate:

```yaml
safeboot:
  enabled: true
  platform: zephyr
  max_block_length: 256
```

Codegen then generates the platform flash ops init automatically into `uds_init.c` (`zephyr_flash_ops_init()` for `platform: zephyr`, `freertos_flash_ops_init()` for `platform: freertos`). Add the matching source file to your CMakeLists. No other application code changes required.

See the `examples/safeboot_ecu/` example and [`docs/INTEGRATION_GUIDE.md` — SafeBoot section](#5-safeboot--ota-dfu-over-uds) for the full DFU sequence, Python flash script, and MCUboot setup requirements.

**Manual flash ops registration (advanced / custom flash backend):**

If you need a custom flash backend (non-MCUboot, external SPI flash, encrypted images), implement the `uds_flash_ops_t` interface declared in `platform/uds_flash_ops.h` and call `uds_flash_ops_register()` directly before `uds_generated_init()`:

```c
#include "zephyr_flash_ops.h"

/* Call this before uds_generated_init(). */
/* Registers the MCUboot secondary-slot erase/write/verify callbacks. */
zephyr_flash_ops_init();
```

Without flash ops registered (and without `safeboot.enabled: true`), any `0x34 RequestDownload` is rejected with NRC 0x22 — this is intentional and safe.

<a id="operation-cycles-and-aging"></a>
### Operation cycles and aging (optional, EDS#827)

By default the application writes the whole DTC status byte with `dtc_database_set_status()`, and core never
changes a bit on its own: bits 1 and 6 never restart, and only 0x14 clears confirmedDTC. Operation cycles change
that. Aging is the manufacturer's choice (ISO 14229-1:2026 D.2.1 and D.7 give the bit meanings and an aging-counter
example, not a required algorithm); EDS offers one, and the status bits follow Annex D.

**Switch it on.**

```yaml
dtc_settings:
  operation_cycle: true    # default false: the build is as before
  aging_threshold: 40      # optional default for every DTC; absent or 0 = never ages
dtcs:
  - code: "0xA00101"
    description: "Joint over-temperature"
    aging_threshold: 3     # 1..254 operation cycles; 0 = never; overrides the default
```

Codegen prints `CONFIG_EDS_DTC_OPERATION_CYCLE=y`: add it to `prj.conf` (or define `EDS_DTC_OPERATION_CYCLE=1`
without Kconfig). It refuses an `aging_threshold` without `operation_cycle: true`, and more than 125 DTCs that age
(their counters are one NVM record). The generated `uds_init.c` calls `dtc_database_set_aging_threshold()` for each
DTC that ages, before `dtc_mirror_load()`, and stops the build with `#error` if the switch is off (codegen refuses
a template that does not make the calls, rather than build an ECU that never ages). Without codegen, make the same
calls yourself. Cost with the switch on: 2 bytes of RAM per DTC slot
(`UDS_MAX_DTC_COUNT`), the code (CHANGELOG has the measured sizes) and one more NVM record; with it off the build is
unchanged.

**When to call it.** The application decides what a cycle is: power-up to power-down, ignition on to off, one robot
mission. Call `dtc_database_operation_cycle_start()` when one starts. For a power-up cycle, call it once after
`uds_stack_init()` (`uds_generated_init()`). There is no end call: the start of a cycle also ends the previous one,
so a cycle cut short by a power loss is still evaluated, at the next start. The call returns:

- `UDS_STATUS_ERR_NOT_INITIALIZED` before `dtc_mirror_load()` has run (the restored counters would be stepped over);
- `UDS_STATUS_ERR_CONDITIONS_NOT_MET` while ControlDTCSetting is off (Annex D.2.1: no status transition then). Nothing
  changes; the cycle's results carry into the next one, so a failure in either stops the aging step.

**Who owns which bit** (with the switch on):

| Bit | Name | Owner | Rule |
|---|---|---|---|
| 0 | testFailed | application | the latest result; carries over a cycle start |
| 1 | testFailedThisOperationCycle | core | set by a report with bit 0 = 1; stays set until the next cycle start, even if the application writes 0 (Table D.3) |
| 2 | pendingDTC | application sets it | core clears it at a cycle start after a cycle in which the test ran and did not fail (Table D.4) |
| 3 | confirmedDTC | application sets it | your confirmation rule; core clears it when the aging threshold is reached |
| 4 | testNotCompletedSinceLastClear | core | cleared by any report; set again only by 0x14 |
| 5 | testFailedSinceLastClear | core | set by a report with bit 0 = 1; cleared only by 0x14, not by aging |
| 6 | testNotCompletedThisOperationCycle | core | cleared by any report; set at each cycle start |
| 7 | warningIndicatorRequested | application | not touched |

Whatever the application writes into bits 1, 4, 5 and 6 is ignored. A DTC that has aged reads bit 5 set and bits 0, 2
and 3 clear: failed once, healed since.

**At a cycle start**, for each DTC: pendingDTC as above; then, for a DTC with a threshold, a failure in the cycle that
ended (bit 1, or bit 0 still set) resets the aging counter to 0; otherwise, while confirmedDTC is set, a cycle in
which the test ran steps it by 1, and at the threshold confirmedDTC clears and the counter holds there until the next
failure or a 0x14. A cycle in which the test did not run leaves the counter. Then bit 1 clears and bit 6 sets. The
first/most recent confirmed DTC records (0x19 0x0C/0x0E) keep naming an aged DTC until 0x14 (§11.3.1.13), and so do
its snapshot and extended data. 0x14 sets the counters of the DTCs it clears to 0.

**Reading the counter over UDS.** Give the DTC an extended-data record with `content: aging_counter`:

```yaml
dtc_extended_data:
  - record_number: "0x02"
    content: aging_counter   # 1 byte; no length
dtcs:
  - code: "0xA00101"
    extended_data: ["0x02"]
    aging_threshold: 3
```

0x19 0x06 (and 0x16) then report the DTC's aging counter, read from `dtc_database_get_aging()` at the request
(`DTC_EXTDATA_AGING_COUNTER` in a hand-written layout). It takes no pool bytes, is never captured, and is not kept by
the snapshot / extended-data store: the counter itself persists with the mirror, as below. It is always stored: before
the first failure it reads 0. 0x14 reads it back as 0. Codegen and `dtc_data_store_set_layout()` refuse it without
`operation_cycle: true` (and `CONFIG_EDS_DTC_OPERATION_CYCLE=y`), and with a `length`.

**Example.** `examples/robot_joint_controller_ecu` ages 0xA00101 (joint over-temperature) after 3 cycles. Its
`src/main.c` starts a cycle at boot, after `uds_generated_init()`, and routine 0xFF10 StartOperationCycle (`source:
app`, extended session) starts the next one, because a robot's cycle is a mission rather than a power cycle; the
routine answers NRC 0x22 while ControlDTCSetting is off. Its monitor (`src/joint_sim.c`) reports every 100 ms with
`dtc_database_update_status()`, so the DTC reads 0x00 rather than 0x50 once the monitor has run.
`scripts/e2e_dtc_aging.py` drives it on native_sim with NVS: four routine calls (counter 0, 1, 2, 3), the 0x19
reads, and a power cut.

**Use `dtc_database_update_status(code, set_mask, clear_mask)`**, not `dtc_database_get_entry()` followed by
`dtc_database_set_status()`, to change one bit, for example "test passed again":

```c
(void)dtc_database_update_status(DTC_JOINT_OVERTEMP, 0U, DTC_STATUS_TEST_FAILED);
```

It reads and writes the byte in one critical section. With the two-call pattern, a cycle start between the read and
the write is undone by the stale byte, and an aged confirmedDTC comes back. `dtc_database_set_status(code, b)` is
`update_status(code, b, 0xFF)`; both are refused while ControlDTCSetting is off.

**Persistence and the flush window.** The counters persist under `NVM_KEY_DTC_AGING`, written with the DTC mirror
(`config/dtc_mirror.h`, WHAT IS GUARANTEED). A rise of bit 1 (a failure in the cycle) is a write trigger, as a change
of bit 3 or 5 is; so is a cycle start that changes bit 1, bit 3 or a counter. Each is written at most
`DTC_MIRROR_FLUSH_INTERVAL_MS` later. A power loss inside that window loses the change. Losing a counter step only
delays aging by one cycle. Losing a bit-1 rise can age the DTC one cycle early, because the next cycle start then sees
a cycle without a failure: the same window confirmedDTC already has. A test that ran and passed clears bit 6, and
that is not a write trigger: after a power loss, the interrupted cycle counts as tested only if some mirror write
landed after the monitor's first report in it. Otherwise it is settled as untested and the counter does not step, so
the DTC ages one cycle later (`scripts/e2e_dtc_aging.py` shows both). A missing or corrupt aging record loads as all
counters 0 (aging starts again; the DTC stays confirmed longer). Per confirmed fault, aging writes at most
threshold + 1 times.

**The fault detection counter stays yours.** Core does not reset the FDC at a cycle start. Figure D.10 shows it at 0
when a new cycle starts; that is an example, and resetting it is the manufacturer's choice
(`dtc_database_set_fault_counter()`).

### ResponseOnEvent (SID 0x86, optional, EDS#828)

Instead of polling `19 02` once a second, a host can arm the ECU to send a report when a DTC status changes:
onDTCStatusChange (ISO 14229-1:2026 §9.9). The ECU sends nothing while nothing changes.

**Switch it on.** Add the block to the YAML (every key is optional; an empty `roe: {}` uses the defaults):

```yaml
uds_settings:
  roe:
    clients: [0, 1]         # request sources that may use 0x86 (default: all); each must be below 2
    scheduler_rate_ms: 10   # ResponseOnEventSchedulerRate: how often changes are checked
    max_strt_response: 7    # longest event response; a longer one is sent as 7F <sid> 14
    fifo_depth: 8           # changes queued per client before the overflow report
    event_ttl_ms: 50        # executor: an event no transport takes in time is dropped
```

Codegen prints `CONFIG_EDS_ROE=y`, plus a `CONFIG_` line for each value that is not the default. Add them to
`prj.conf`. The generated `uds_init.c` stops the build with `#error` if the build and the YAML disagree. Codegen
refuses a client source of 2 or more, because core keeps one event logic per source 0 and 1 and would answer any
other with NRC 0x11. Without the block, 0x86 is not compiled and answers NRC 0x11. `--description` lists 0x86, with
`kconfig: CONFIG_EDS_ROE`, only when the block is set.

**Arming it.** From the host, in any session (the default session too, so the host needs no TesterPresent):

```text
86 01 02 09 19 0D   setup: eventWindowTime 02 (infinite), DTCStatusMask 09, STRT 19 0D  ->  C6 01 00 02 09 19 0D
86 05 02            start                                                                  ->  C6 05 00 02
                    ...each change: 59 0D <availability mask> <DTC 3 B> <status>, one frame
86 04 02            report the active events                    ->  C6 04 01 01 02 09 19 0D  (C6 04 00 when none)
86 00 02 / 86 06 02 stop / clear
```

An event is a change of `status & mask` on one DTC, in either direction. Each change gives one event per tick,
oldest first. A change that comes back within a tick gives none. When more than `fifo_depth` changes are waiting,
the queue is emptied and a single `C6 01 FF 02 <mask> <STRT>` is sent: re-read the DTCs with `19 02`. With STRT
`19 0D` (testFailed) or `19 0E` (confirmedDTC) the event names the DTC that changed. Another STRT (a 0x19 report of
fixed size, or `22` + DIDs) runs its handler and sends what it answers. Such an STRT run restarts no S3, changes no
session owner, and is not counted in the request statistics.

**The mask.** `0x09` (testFailed | confirmedDTC) reports a fault when it appears, when it is confirmed, and when it
heals. With operation cycles on, avoid bits 1 and 6 (testFailedThisOperationCycle,
testNotCompletedThisOperationCycle): the cycle start changes them, but a cycle start is never an event (nor is aging,
0x14, or the restore at boot: Table 139). A host that masks them would miss those changes and believe stale bits. Bit
3 cleared by aging is likewise not an event: re-read with `19 02` after you start a cycle.

**The heartbeat.** No event is stored (storeEvent is NRC 0x31). An ECU reset or a power cut therefore ends the event
silently, and on CAN the host cannot see a reset. Send `86 04 02` every 10 s. If it reports 0 events, re-arm (setup +
start) and re-read with `19 02`. The answer is 8 B, so on classic CAN it is a first frame, a flow control and a
consecutive frame.

**Sessions and S3 (rule e).** A DiagnosticSessionControl into any non-default session, by any client, stops every
client's event. On the return to the default session (`10 01`, the S3 timeout, a disconnect), the events that were
started in the default session start again. One started in a non-default session stays stopped. So a tester
that opens the extended session for a flash or a routine pauses the host's events, and they resume when the tester
is done. `scripts/e2e_roe.py` shows both returns.

**Transports.** On CAN the event is a normal diagnostic response on the physical response ID. It waits while a
request is being received or a response is still being sent (rule b), so a multi-frame response always completes
first. Over DoIP it is a 0x8001 diagnostic message from the ECU's logical address to the tester's, sent only with
routing active. The logic belongs to the DoIP source, not to one TCP connection: it survives a reconnect. While it
is started, the DoIP server's idle wait runs in 10 ms slices (`DOIP_EVENT_POLL_MS`) instead of 1 s, and the
inactivity timers count elapsed time, so their bounds are unchanged. A waiting event goes out after such a slice
passes with nothing received, and before each wait for the next frame, so a tester that never pauses 10 ms gets it
too, between two of its exchanges (#857). Every transport is **fire and forget**:

- an event that cannot be sent is dropped and counted, with no retry;
- DoIP drops it before routing activation (`doip_server_t.events_dropped`);
- the executor drops one that no transport takes within `event_ttl_ms`, for example DoIP with no connection
  (`uds_exec_stats_t.event_dropped`);
- the single loop holds it while ISO-TP is busy (the next change waits behind it) and drops it only if
  `isotp_transmit()` refuses it.

The heartbeat and a `19 02` re-read after a reconnect are how the host recovers.

**SID 0x29.** An event's STRT runs with the client's request source but without an authentication check: the access
table is not consulted. The STRT services, 0x19 and 0x22, need no authentication in the default table, and 0x22
still applies each DID's own gates. If your access table gives 0x19 or 0x22 an authentication role, an armed event
still reads the data the role guards.

**Integration.** With the executor (`examples/dual_transport_ecu`) nothing more is needed: the executor runs the
scheduler and hands the event to the transport that owns the client. In a single loop
(`examples/robot_joint_controller_ecu`), call `uds_roe_tick_1ms()` from your 1 ms tick. After the periodic drain,
when ISO-TP is idle in both directions, call `uds_roe_pop_due_copy()` and send the frame with `isotp_transmit()`.
It builds the event in the server's `tx_buf`, which is free whenever no request is pending, and copies it into your
buffer of `UDS_ROE_EVENT_MAX_LEN` (11) bytes, so it needs no 4 KB frame of its own.

**Bus load.** `scripts/measure_roe_busload.py`, `robot_joint_controller_ecu` on native_sim over a vcan, 60 s, one
fault set at 20 s and cleared at 40 s. Every frame on the bus is counted, both directions:

| Host | Frames | Payload bytes | Load at 500 kbit/s | Fault seen | Heal seen |
|---|---|---|---|---|---|
| Polling `19 02 AF` + `22 F1 86` at 1 Hz (the ROS 2 bridge today) | 240 | 1,176 | 0.069 % | 1,004 ms | 1,003 ms |
| ROE `86 01 02 09 19 0D`, `86 05 02`, `86 04 02` every 10 s | 26 | 130 | 0.0075 % | 104 ms | 104 ms |

ROE sends 9.2 times fewer frames, and the host sees a change about 100 ms after the fault (the example reads its fault input
every 100 ms), instead of up to one polling period later. Bits are 47 + 8 × DLC per frame, without stuff bits.

On a board, NUCLEO-H753ZI, maximum observed, one sitting (2026-12-29): `dual_transport_ecu` built with the bench CAN fault
trigger, classic CAN at 500 kbit/s through an SN65HVD230, a CANable2 as the host, `scripts/bench_roe_dtc.py n4` (60 s per
run). "Seen" is the time from the trigger frame to the answer or event that shows the change.

| Host | Frames | Payload bytes | Load at 500 kbit/s | Fault seen | Heal seen |
|---|---|---|---|---|---|
| Polling `19 02 AF` + `22 F1 86` at 1 Hz | 240 | 1,260 | 0.0712 % | 4 ms | 4 ms |
| ROE `86 01 02 09 19 0D`, `86 05 02`, `86 04 02` every 10 s | 26 | 130 | 0.0075 % | 54 ms | 54 ms |

The frame counts match native_sim. The fault is seen sooner because the bench trigger sets it at once (the native
example polls a file every 100 ms); the polling times depend on where the trigger falls in the 1 s period.

---

## 4. FreeRTOS Integration

This section covers everything needed to run EDS on a FreeRTOS target. The same YAML configuration, the same codegen, and the same UDS services work identically — only the platform layer differs.

### 4.1 Overview

On FreeRTOS, EDS uses a callback-based integration model. You provide:
- A **CAN send function** — called when the stack needs to transmit a frame
- An optional **NVM ops table** — for persistent DTC/security counter storage
- An optional **reset callback** — for PMIC or custom power sequencing

You wire:
- Your **CAN RX interrupt** to call `eds_platform_can_input()` whenever a diagnostic frame arrives

Everything else (ISO-TP assembly, UDS dispatch, session management, security, DTC persistence) is handled by the stack internally.

**Task lifetime with the diagnostic executor (`freertos_exec.h`).** Create producer and waiter tasks at boot and do
not delete them at runtime. A task that must be deleted must not be waiting on a slot
(`freertos_exec_wait()` / `freertos_exec_wait_event()`), and must be deleted by a task of a priority below
`EDS_EXEC_PRIORITY`, so that a completion notification already under way has been delivered.

### 4.2 Five-Step Integration

#### Step 1 — Implement your CAN send function

> **Contract: this callback must be CONFIRMED, not queued.** Do not return
> `UDS_STATUS_OK` as soon as the frame is handed to a TX mailbox/queue — wait
> until the controller confirms the frame was actually placed on the bus (or
> the transmission has definitively failed). EDS's ISO-TP layer arms its
> N_As/N_Ar timers (ISO 15765-2 Table 5, 25 ms by default) immediately before
> calling this function and disarms them the instant it returns, so a
> queued-only implementation silently defeats those timers instead of
> failing loudly — see the contract note on `eds_can_send_fn_t` in
> `platform_api.h`. This mirrors what the reference Zephyr port does (it
> blocks in `can_send()` until the controller confirms the frame, up to a
> 25 ms timeout).

```c
#include "platform_api.h"

/* Called by the EDS stack when it needs to transmit a CAN frame.
 * Replace the body with your MCU's CAN peripheral call. */
static uds_status_t my_can_send(const eds_can_frame_t *frame)
{
    /* STM32 HAL example: */
    CAN_TxHeaderTypeDef hdr = {
        .StdId = frame->id,
        .DLC   = frame->dlc,
        .IDE   = CAN_ID_STD,
        .RTR   = CAN_RTR_DATA,
    };
    uint32_t mailbox;
    uint32_t start_ms = HAL_GetTick();

    if (HAL_CAN_AddTxMessage(&hcan1, &hdr, frame->data, &mailbox) != HAL_OK) {
        return UDS_STATUS_ERR_CAN_TX_FAILED;
    }

    /* HAL_CAN_AddTxMessage() only enqueues the frame into a TX mailbox — it
     * does not wait for the bus to carry it. Poll the mailbox until it
     * clears (confirmed) or the N_As/N_Ar budget elapses (failed). A
     * production, interrupt-driven implementation should instead wait on a
     * semaphore signalled from HAL_CAN_TxMailboxCompleteCallback(). */
    while (HAL_CAN_IsTxMessagePending(&hcan1, mailbox)) {
        if ((HAL_GetTick() - start_ms) > 20U) {
            return UDS_STATUS_ERR_CAN_TX_FAILED;
        }
    }

    return UDS_STATUS_OK;
}
```

#### Step 2 — Initialise the EDS platform layer

```c
#include "platform_api.h"
#include "freertos_can.h"

void app_init(void)
{
    uds_status_t rc = eds_platform_init(&(eds_platform_cfg_t){
        .can_send            = my_can_send,
        /* Optional: provide NVM ops for persistent DTC + security counters.
         * If omitted, a RAM stub is used (data lost on reset). */
        .nvm = {
            .read     = my_flash_read,
            .write    = my_flash_write,
            .is_ready = my_flash_is_ready,
            /* .remove = my_flash_delete,   // optional; omit if your flash
             *                              // driver has no native per-record
             *                              // delete — a documented sentinel-
             *                              // write fallback is used instead */
        },
        .uds_task_stack_size = 2048U,
        .uds_task_priority   = 5U,
    });
    configASSERT(rc == UDS_STATUS_OK);
}
```

#### Step 3 — Initialise the UDS stack

```c
#include "uds_init.h"
#include "generated_config.h"
#include "freertos_can.h"

    /* Identical call to the Zephyr integration. */
    uds_status_t rc = uds_generated_init(
        freertos_can_get_transport(),
        GEN_CAN_RX_ID,   /* 0x7DF */
        GEN_CAN_TX_ID    /* 0x7E8 */
    );
    configASSERT(rc == UDS_STATUS_OK);
```

#### Step 4 — Start the UDS poll task

`eds_freertos_start()` creates the UDS poll task using static allocation (no heap). It encapsulates the poll loop, ISO-TP RX completion callback, and static buffer storage — there is nothing to copy.

```c
#include "platform_api.h"

    uds_status_t rc = eds_freertos_start();
    configASSERT(rc == UDS_STATUS_OK);
```

The poll task:
- Runs every 1 ms (`vTaskDelay(1)` — requires `configTICK_RATE_HZ=1000`)
- Drains the CAN RX queue (up to `EDS_CAN_RX_QUEUE_DEPTH` frames per iteration, EDS#558) and feeds frames to the ISO-TP reassembler
- Calls `isotp_tick_1ms()`, `uds_server_tick_1ms()`, and `uds_periodic_tick_1ms()` each iteration, then drains the `uds_periodic_pop_due()` queue for SID 0x2A periodic push
- On ISO-TP RX completion, dispatches to `uds_server_process_request()` and transmits the response

#### Step 5 — Start the FreeRTOS scheduler

```c
    vTaskStartScheduler();   /* does not return */
```

**Complete minimal `main()`:**

```c
int main(void)
{
    eds_platform_init(&(eds_platform_cfg_t){
        .can_send            = my_can_send,
        .uds_task_stack_size = 2048U,
        .uds_task_priority   = 5U,
    });

    uds_generated_init(
        freertos_can_get_transport(),
        GEN_CAN_RX_ID,
        GEN_CAN_TX_ID);

    eds_freertos_start();

    vTaskStartScheduler();

    for (;;) { }   /* unreachable */
}
```

Call `eds_platform_can_input()` from your CAN RX interrupt handler or callback whenever a frame matching a diagnostic CAN ID arrives. The function is ISR-safe — it posts to an internal queue without calling the UDS stack directly.

```c
/* STM32 HAL example — CAN RX interrupt callback */
void HAL_CAN_RxFifo0MsgPendingCallback(CAN_HandleTypeDef *hcan)
{
    CAN_RxHeaderTypeDef hdr;
    uint8_t             data[8];

    if (HAL_CAN_GetRxMessage(hcan, CAN_RX_FIFO0, &hdr, data) != HAL_OK) {
        return;
    }

    eds_can_frame_t frame = {
        .id          = hdr.StdId,
        .dlc         = (uint8_t)hdr.DLC,
        .is_extended = false,
    };
    memcpy(frame.data, data, hdr.DLC);

    /* Thread-safe, ISR-safe. */
    eds_platform_can_input(&frame);
}
```

**CAN ID filtering:** Only pass frames with IDs `0x7DF` (ISO 15765-4 functional broadcast) and your ECU's physical RX ID (e.g. `0x7E0`) to `eds_platform_can_input()`. Configure your CAN controller's hardware acceptance filter accordingly. Passing non-diagnostic frames is harmless but wastes queue space.

### 4.3 ECU reset — TX confirmation contract

`eds_platform_ecu_reset()` triggers an immediate hardware reset. The caller is responsible for ensuring the positive `0x51` response has been fully transmitted over CAN before calling this function. The correct sequence is:

```c
/* 1. Transmit the positive response. */
isotp_transmit(tp, resp.data, resp.length);

/* 2. Wait for the ISO-TP TX state machine to return to IDLE.
 *    This confirms the last CAN frame has left the TX mailbox
 *    and the N_As timer has not expired. */
isotp_state_t tx_st;
uint32_t wait_ms = 0U;
do {
    vTaskDelay(1);
    isotp_tick_1ms(tp);
    isotp_get_tx_state(tp, &tx_st);   /* [#132] TX direction only */
    wait_ms++;
} while ((tx_st != ISOTP_STATE_IDLE) && (wait_ms < 50U));  /* 50ms max */

/* 3. Flush NVM (DTC mirror, session stats, lifecycle counter). */
eds_platform_nvm_flush();

/* 4. Reset. Does not return on success. */
eds_platform_ecu_reset(reset_type);
```

**Do not use a fixed `vTaskDelay()` as a substitute for step 2.** A fixed delay is unreliable: it may expire before the CAN peripheral completes frame transmission on a loaded bus (ISO 15765-2 N_As = 25 ms), and it wastes time on an idle bus. The ISO-TP TX pump is the correct confirmation mechanism.

### 4.4 Optional: custom reset callback

By default, `eds_platform_ecu_reset()` writes to the ARM Cortex-M SCB AIRCR register (works on all Cortex-M targets). If your platform requires PMIC control, a GPIO power latch, or a watchdog-triggered reset, register a custom callback before `eds_platform_init()`:

```c
static void my_reset_callback(uint8_t reset_type)
{
    /* reset_type: 0x01 hardReset, 0x02 keyOffOnReset, 0x03 softReset */
    my_pmic_shutdown(reset_type);   /* must not return */
}

/* Call before eds_platform_init(). */
eds_platform_set_reset_cb(my_reset_callback);
```

### 4.5 CMake build

Use the provided toolchain file to cross-compile. It handles the bare-metal probe issue that causes CMake to fail with `cannot find crt0.o` when using `arm-none-eabi-gcc` without a sysroot.

```bash
cmake -B build \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain/arm-none-eabi.cmake \
  -DEDS_PLATFORM=freertos \
  -DFREERTOS_DIR=/path/to/FreeRTOS-Kernel \
  -DBOARD=qemu_cortex_m4 \
  -GNinja \
  examples/basic_ecu_freertos

ninja -C build
```

For custom boards, pass `-DFREERTOS_CONFIG_DIR=<dir containing FreeRTOSConfig.h>`. The key `FreeRTOSConfig.h` requirement for EDS is `configTICK_RATE_HZ=1000` — ISO-TP timing requires 1 ms tick resolution.

### 4.6 NVM ops for persistent storage

If you omit `.nvm` in `eds_platform_cfg_t`, EDS uses a RAM-backed stub. DTC fault history, security attempt counters, and session statistics are lost on every reset. For production targets, provide a flash-backed implementation:

```c
/* Minimal interface — key is a uint16_t (NVM_KEY_* from nvm_store.h).
 * Max record size: NVM_MAX_RECORD_BYTES (512 bytes).
 * Any key-value flash driver works — the EDS stack never erases the
 * underlying flash directly. */

static uds_status_t my_nvm_read(uint16_t key, uint8_t *buf,
                                 size_t len, size_t *out_len)
{
    return my_kvstore_read(key, buf, len, out_len);
}

static uds_status_t my_nvm_write(uint16_t key, const uint8_t *buf, size_t len)
{
    return my_kvstore_write(key, buf, len);
}

static bool my_nvm_is_ready(void)
{
    return my_kvstore_is_initialized();
}
```

Populate all three pointers in `.nvm` — if any is NULL, the RAM stub is used instead.

### 4.7 FreeRTOSConfig.h requirements

| Setting | Required value | Reason |
|---|---|---|
| `configTICK_RATE_HZ` | `1000` | ISO-TP N_Cr/N_As/N_Bs timing needs 1 ms resolution |
| `configSUPPORT_STATIC_ALLOCATION` | `1` | EDS uses static queue and task allocation (no heap) |
| `configUSE_MUTEXES` | `1` | Required by FreeRTOS queue internals |
| `configUSE_COUNTING_SEMAPHORES` | `1` | Required by `xQueueSendFromISR` path |

A minimal `FreeRTOSConfig.h` for QEMU Cortex-M4 is provided at `examples/basic_ecu_freertos/boards/qemu_cortex_m4/FreeRTOSConfig.h`. Copy and adapt it for your MCU.

---

## 4b. Fatal faults and resets

What happens today when the firmware hits a fatal error, what survives the reset that follows, and how to supply
your own handler (EDS#868). By default EDS installs no fatal-error handler and keeps no record of a fault;
`CONFIG_EDS_FAULT_RECORD` (§4b.5) adds both.
Zephyr source below is quoted at the pin `f59f0907`.

### 4b.1 What happens today, per target

**Zephyr's path.** A fatal error enters `z_fatal_error()` (`kernel/fatal.c`). It locks interrupts
(`arch_irq_lock()`), logs `>>> ZEPHYR FATAL ERROR <reason>: <text>` and the current thread, runs `coredump()`, then
calls `k_sys_fatal_error_handler(reason, esf)`. The default handler is `__weak`: `LOG_PANIC()`,
`LOG_ERR("Halting system")`, then `arch_system_halt(reason)`. The weak `arch_system_halt()` locks interrupts and
spins forever. The reasons are `K_ERR_CPU_EXCEPTION`, `K_ERR_SPURIOUS_IRQ`, `K_ERR_STACK_CHK_FAIL`,
`K_ERR_KERNEL_OOPS` and `K_ERR_KERNEL_PANIC`, with architecture-specific values above them.

| Target | What a fatal error does with the default handler | What is left afterwards |
|---|---|---|
| NUCLEO-H753ZI, FRDM-MCXN947 (Zephyr) | The CPU halts with interrupts locked. Nothing feeds the watchdog, so the armed watchdog resets the board: the 100 ms window of `CONFIG_DIAG_WDT_WINDOW_MS` (`boards/*/<board>.conf` set `CONFIG_WATCHDOG=y` and `CONFIG_WDT_DISABLE_AT_BOOT=n`; `platform/zephyr/zephyr_wdt.c` installs the channel with `WDT_FLAG_RESET_SOC`). On the STM32 the IWDG is also armed at boot with `CONFIG_IWDG_STM32_INITIAL_TIMEOUT` (default 100 ms, `drivers/watchdog/wdt_iwdg_stm32.c`) | A fresh ECU. No DTC and no snapshot record the fault; the tester sees a gap of about 100 ms plus the boot. The fault dump may not reach the console before the reset (EDS#860). On the NUCLEO, the RCC reset flags show a watchdog reset |
| native_sim (Zephyr) | `arch/posix/core/fatal.c` replaces `arch_system_halt()` with `posix_print_error_and_exit("Exiting due to fatal error\n")`. The process ends. (`CONFIG_WATCHDOG=n` on native_sim.) | Nothing runs until something starts the process again. A reboot is different (EDS#869): Zephyr's weak `sys_arch_reboot()` in `arch/posix/core/cpuhalt.c` prints a warning and calls `posix_exit(1)`, but EDS replaces it by default (§4b.4), so an ECUReset or a `sys_reboot()` starts the ECU again in the same process |
| FreeRTOS examples | `vApplicationStackOverflowHook()` and `vApplicationMallocFailedHook()` (`examples/safeboot_freertos_ecu/boards/nucleo_h743zi/freertos_hooks.c`) and `configASSERT()` in the example `FreeRTOSConfig.h` files call `taskDISABLE_INTERRUPTS()` and spin. A HardFault goes to `Default_Handler` in the board's `startup.c`, which spins. The qemu_cortex_m4 boards set `configCHECK_FOR_STACK_OVERFLOW 0`, so a stack overflow there is not caught at all | The CPU spins until a watchdog resets it. No EDS FreeRTOS example arms one; your board's watchdog, if you arm it, does the reset |

**If your handler returns,** Zephyr does not halt: `z_fatal_error()` aborts the current thread (for a fault in an
ISR, the thread the ISR interrupted) and the system runs on without it. With `CONFIG_ASSERT`, an `__ASSERT` fires on
a return from a kernel panic. EDS's diagnostics thread may be the one aborted, and the watchdog then resets the
board when its feeds stop. Do not rely on a return; end the handler in a reboot or a halt.

**Zephyr 4.5** adds `CONFIG_RESET_ON_FATAL_ERROR` (`lib/os/Kconfig`, `select REBOOT`, off unless you set it). With
it, the default handler calls `sys_reboot(SYS_REBOOT_WARM)` in place of `arch_system_halt()`. It is not in v3.7,
which EDS pins. Code that supplies its own handler works the same on both.

### 4b.2 What survives a reset, and what survives a power loss

| State | Software or watchdog reset | Power loss |
|---|---|---|
| RAM: session, security state, the DTC table, `.bss` and `.data` | Lost (re-initialised at boot) | Lost |
| NVM written by EDS: the DTC mirror, the snapshot and extended-data pools (EDS#388), the aging counters (EDS#827), the security attempt counters, the session statistics | Kept, once written | Kept, once written |
| A DTC status change not yet written | Lost. A monitor-path change is written at most `DTC_MIRROR_FLUSH_INTERVAL_MS` (1,000 ms) after it, plus one NVM write (`config/dtc_mirror.h`, EDS#632). 0x14 and a controlled ECUReset (0x11) write at once. A fatal error inside that window loses the change | Lost, the same window |
| A RAM area kept out of the linker's RAM (a `zephyr,retained-ram` area, or a `.noinit` section) | Kept on a warm reset, if the SoC does not clear SRAM on that reset. On the NUCLEO-H753ZI the DTCM kept it over a software reset and an IWDG reset (2026-12-31). Not tried on the FRDM-MCXN947. `CONFIG_EDS_FAULT_RECORD` uses such an area (§4b.5) | Lost (the STM32H7's backup SRAM keeps its content with VBAT; it is disabled by default) |
| native_sim, default build | NVM is the RAM mock (`platform/zephyr/nvm_store_mock.c`): lost at a reboot (§4b.4) and when the process ends | — |
| native_sim with the flash simulator (`examples/robot_joint_controller_ecu/boards/native_sim/native_sim_bench_nvs.conf`, `examples/bms_ecu/boards/native_sim/native_sim_nvs.conf`) | `flash.bin` in the working directory keeps NVS across a reboot (§4b.4) and across a restart of the process | — |

**A fault during boot cannot be reported by any record.** EDS#860 is the example: after a power cycle, the
robot example's main thread overflowed its stack inside `dtc_mirror_load()`, before the UDS loop ran. The board
rebooted every 100 ms or so (1,252 boots in 2 minutes) and never answered a tester. Only a debugger and the RCC reset
flags showed why. A handler can store the fault in retained RAM, but nothing reads it out while the ECU never gets
as far as answering UDS. Size the main stack for the restoring boot (EDS#861), and measure it on the board.

### 4b.3 Supplying your own handler

Define a strong `k_sys_fatal_error_handler()` in your application. It replaces Zephyr's weak one:

```c
#include <zephyr/fatal.h>
#include <zephyr/sys/reboot.h>

void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
    ARG_UNUSED(esf);

    /* Optional: plain stores of reason, esf->basic.pc etc. into a retained RAM
     * area that your next boot reads. Nothing else. */
    (void)reason;

    sys_reboot(SYS_REBOOT_WARM);   /* does not return; EDS turns CONFIG_REBOOT on */
}
```

The handler runs with interrupts locked, possibly on a damaged stack or in an ISR. **It must not:**

- **write flash.** An erase or a write takes milliseconds, can need the flash driver's lock, and is what the NVM path
  does in a thread. Leave persistence to the next boot.
- **take a lock or wait.** No mutex, semaphore, `k_sleep()` or busy wait on a peripheral: the lock may be held by
  the thread that faulted, and with interrupts locked nothing will release it.
- **feed the watchdog.** Then a handler that hangs still ends in the watchdog reset, as it does today. A reboot from
  the handler only makes the reset earlier.
- **log after `LOG_PANIC()`.** If you call `LOG_PANIC()` to get Zephyr's fault dump out, each later log call is
  written out at once, with interrupts locked. On the NUCLEO, the 100 ms watchdog reset the board during that flush
  in EDS#860.

`sys_reboot()` (`lib/os/reboot.c`) locks interrupts and calls `sys_arch_reboot()`. It disables the caches first only
with `CONFIG_ARCH_CACHE`, and the NUCLEO-H753ZI build does not set that while its data cache is on (`CONFIG_DCACHE=y`).
So a store to a retained area in cached SRAM can still sit in the data cache when the reset comes, and be lost.
Clean the area's lines with CMSIS `SCB_CleanDCache_by_Addr()` before the reboot, or place the area in memory the
cache does not hold (the H7's DTCM). To halt for a debugger in place of a reboot, call `k_fatal_halt(reason)`;
on a board with the watchdog armed, the board still resets about 100 ms later.

**On FreeRTOS** the same rules apply to `vApplicationStackOverflowHook()`, `vApplicationMallocFailedHook()`,
`configASSERT()` and your HardFault handler. FreeRTOS has no retention subsystem: keep a record in a `.noinit`
section with a CRC of your own, and reset with `NVIC_SystemReset()` or by letting your watchdog expire.

### 4b.4 native_sim: a reboot starts the ECU again (EDS#869)

`CONFIG_EDS_NATIVE_SIM_REBOOT_REEXEC` (default y on native_sim; boards do not offer it) replaces Zephyr's
`sys_arch_reboot()` for native_sim (`platform/zephyr/native_sim/`, added by the module's CMake entry
`cmake/eds_native_sim_reboot.cmake`). On an ECUReset (11 01), a watchdog reset or any `sys_reboot()`, the native
simulator runner prints `EDS: sys_arch_reboot called with type <n>: re-executing`, closes every descriptor from 3
up, and `execv()`s `/proc/self/exe` with the same command line. Its exit tasks do not run, as on a board reset.

| Kept | Starts again |
|---|---|
| The PID, stdout and stderr, the working directory, the command line | RAM, every thread, the session (default) |
| `./flash.bin` of the flash simulator, so NVS keeps the DTC mirror and the security counters | The CAN socket, a DoIP listener, a TAP, any other descriptor (opened again at boot) |

A tester sees what it sees on a board: the positive response, a gap while the ECU boots, then answers again in the
default session. `scripts/e2e_native_sim_reboot.py` checks that in CI (`bms_ecu`, twice in a row; about 100 ms from
`51 01` to the first answer to TesterPresent, measured on one Linux development host on 2026-12-30). A fatal error still ends the process: its path is
`arch_system_halt()` (§4b.1), not a reboot, unless your handler calls `sys_reboot()`.

Set `CONFIG_EDS_NATIVE_SIM_REBOOT_REEXEC=n` for the old behaviour (the process exits with 1 at a reboot). The build is
then the same as before the option existed. `tests/zephyr_doip_selftest/selftest.conf` does this, because its
watchdog selftest ends at the first reset.

### 4b.5 Fault record: a fatal error becomes a DTC (EDS#870)

`CONFIG_EDS_FAULT_RECORD` (default n, Zephyr only) keeps the first fatal error over a warm reset and reports it as
one DTC with a snapshot. It is diagnostic information, not a safety mechanism. Off, the build is unchanged.

**1. Turn it on.** The record needs 64 bytes of RAM outside the linker's RAM, the devicetree node
`eds_fault_record`. Without the node, Kconfig prints a warning and leaves the switch off, and the calls below do not
link. Three overlays are ready; add one with `-DEXTRA_DTC_OVERLAY_FILE=`:

| Overlay | Area | RAM it takes |
|---|---|---|
| `boards/nucleo_h753zi/nucleo_h753zi_fault_record.overlay` | The top of the DTCM, which the data cache does not hold (§4b.3) | 64 bytes of DTCM |
| `boards/frdm_mcxn947/frdm_mcxn947_fault_record.overlay` | The top of `sram0` | 1 KB: Zephyr counts the main SRAM in KB |
| `boards/native_sim/native_sim_fault_record.overlay` | `./fault_record.bin`, a mapped host file; delete it for a power cycle | none |

For another board, copy one: a `zephyr,retention` node of 64 bytes, `prefix = [45 46]`, `checksum = <2>`, 32-byte
aligned, in a `zephyr,retained-ram` node. The build checks these. If the area is in cached RAM, the handler cleans its
cache lines on a Cortex-M; on another CPU with a data cache it needs `CONFIG_CACHE_MANAGEMENT=y`.

**2. Call the handler** (`platform/zephyr/zephyr_fault_record.h`):

```c
#include "zephyr_fault_record.h"

void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
    eds_fault_record_handler(reason, esf);   /* does not return */
}
```

It stores Zephyr's reason, the PC and LR, the thread name and the uptime, then reboots, or halts with
`CONFIG_EDS_FAULT_RECORD_ON_FATAL_HALT=y`. It keeps the rules of §4b.3 and does not call `LOG_PANIC()`. With deferred
logging, Zephyr's own fault dump is therefore lost at the reboot. If a record is already waiting, it keeps that one
(the first fault is usually the cause) and counts the new one.

**3. Declare the DTC, its snapshot and the DIDs** in `diagnostics_config.yaml`, and name them in `fault_record:`
(EDS-toolchain#335; `examples/robot_joint_controller_ecu` is the complete example):

```yaml
dids:
  - id: "0xFD00"
    name: "FatalErrorClass"
    source: fault_record      # the value comes from core/eds_fault_record.c
    access: ["read"]          # and data_length as in the table below
    min_session: "default"
    read_security_level: 0
    write_security_level: 0
    data_length: 1
  # ... 0xFD01 to 0xFD04 likewise
dtc_snapshots:
  - {name: fatal, record_number: "0x20", update: latest, dids: ["0xFD00", "0xFD01", "0xFD02", "0xFD03", "0xFD04"]}
dtcs:
  - {code: "0xD00100", description: "Restarted after a fatal error", severity: "check_at_next_halt", snapshots: [fatal]}
fault_record:
  dtc: "0xD00100"
  snapshot_record: "0x20"
  dids: {class: "0xFD00", pc: "0xFD01", thread: "0xFD02", count: "0xFD03", cause: "0xFD04"}
  on_fatal: reboot            # or halt, with CONFIG_EDS_FAULT_RECORD_ON_FATAL_HALT=y
```

Only `class` is required. codegen refuses a DID that is writable, used twice or of the wrong length, a DTC or a
snapshot that is not declared, and a snapshot that has another DID before these. It warns about a DID that the
snapshot does not hold: 0x22 answers it only until the next reboot. The generated `uds_init.c` stops the build
without `CONFIG_EDS_FAULT_RECORD`, or if `on_fatal` and the build disagree. Without the YAML, register them yourself
like any other DTC and DID, with the callbacks of `core/eds_fault_record.h`. Multi-byte values are big-endian.

| DID (example) | Callback | Bytes | Content |
|---|---|---|---|
| 0xFD00 | `eds_fault_record_read_class` | 1 | Zephyr's reason (`K_ERR_*`, or the architecture's value above them); 0xFF: no fault |
| 0xFD01 | `eds_fault_record_read_pc` | 8 | PC, then LR; 0: not available. You need the ELF to map them to a function |
| 0xFD02 | `eds_fault_record_read_thread` | 12 | Thread name, truncated. For a fault in an ISR, the thread it interrupted |
| 0xFD03 | `eds_fault_record_read_count` | 2 | Fatal errors since the last commit, this one included |
| 0xFD04 | `eds_fault_record_read_cause` | 4 | `hwinfo_get_reset_cause()` flags; 0: unknown (FRDM-MCXN947 on v3.7, native_sim). On the STM32 the flags add up until your application clears them |

The PC and LR tell a tester where your code runs. If your security analysis does not allow that, leave the `pc` DID
out: of `fault_record.dids`, of the snapshot and of `dids:`. Raising its `read_security_level` is not enough. That level
guards 0x22 only: `19 04` returns a stored snapshot without checking the read levels of its DIDs, and the default access
table needs no level for 0x19. To keep the DID but restrict it, raise its read level and also require a level for 0x19 in
your own access table, which then covers every 0x19 sub-function (and for 0x86, if `CONFIG_EDS_ROE` is on).

**4. Commit once per boot,** after `uds_generated_init()` and `dtc_database_operation_cycle_start()` if you use it,
and before the UDS loop:

```c
eds_fault_record_result_t result;
eds_fault_record_t rec;
uds_status_t rc = eds_fault_record_commit(uds_generated_fault_record(), &result, &rec);
```

`uds_generated_fault_record()` is in the generated `uds_init.h`. Without the YAML block, pass your own
`eds_fault_record_cfg_t`. Without this call a stored fault is never reported.

| Found at boot | What the commit does |
|---|---|
| A record | Sets the DTC (testFailed, confirmedDTC and bits 1, 2 and 5), which captures the snapshot, writes the DTC mirror to NVM, and clears the area |
| A record whose commit did not finish | Clears the area first, then sets the DTC without a new snapshot. It does not try again, because reading the snapshot may be what failed |
| Nothing, or a record with a wrong CRC | Reports the DTC's test as passed: testFailed clears and confirmedDTC stays, so the DTC can age (EDS#827). The DIDs answer the last stored snapshot |

**What it does not cover:**

- a fault on every boot before the commit (EDS#860): the record waits, but nothing reads it;
- a power loss before the commit;
- on native_sim, the PC (no fatal error passes an exception frame there) and memory faults, which end the process;
- a read or write through a NULL pointer that raises nothing. On the STM32H7, address 0 is the ITCM. Zephyr's
  `CONFIG_NULL_POINTER_EXCEPTION_DETECTION_*` (off by default) can catch it; EDS does not turn it on.

After a stack overflow the PC and LR can be 0 or wrong: the CPU could not store the exception frame.

`tests/zephyr_fault_record` runs it through real fatal errors and reboots on native_sim, in CI.
`scripts/e2e_fault_record.py` does it from the tester's side on the robot example, also in CI. The TestLab campaigns
`examples/robot_joint_controller_ecu/testlab/fault_injection.yaml` and
`examples/robot_arm_three_joints/testlab/fault_joint2.yaml` are the same test in YAML.

**Run on a NUCLEO-H753ZI** on 2026-12-31, with the robot example, its fault injection routine and `fault_injection.yaml`
over CAN:

| Checked | Result |
|---|---|
| Classes 0x02, 0x03, 0x04 and 0x23, `on_fatal: reboot` | DTC and snapshot as injected, for each class. The ECU answered again 8 ms after the request (0x04, 5 runs) |
| The same four, halted until the watchdog reset | The same. 107 to 108 ms (0x04, 5 runs) |
| Main stack (1,024 B, painted) over a whole boot | 584 B without a fault, 656 B with a commit |
| Power off and on, no fault stored | Boots and answers. No fault DTC |

These are measurements of one board, not limits, and not an FDTI or FHTI. The example's YAML says `reboot`; the halt
build was a scratch copy, set to halt. The FRDM-MCXN947 has not been tested yet.

---

## 5. SafeBoot — OTA DFU over UDS

SafeBoot integrates platform flash storage with UDS download services
(0x34 RequestDownload / 0x36 TransferData / 0x37 RequestTransferExit) via
a single YAML flag. Codegen handles the wiring automatically.

**Scope boundary.** EDS + SafeBoot provide the diagnostic transfer plumbing and
boot-integration hooks: the 0x34/0x36/0x37 wiring, CRC-32 verification before image
acceptance, and the MCUboot secondary-slot / STM32H743 dual-bank flash backend. SafeBoot
is **not** a complete secure-update platform. Image **signing**, **anti-rollback policy**,
**A/B or transactional apply with power-loss recovery**, and **HSM integration** are out
of scope and must be supplied by the integrator — typically via MCUboot's own
image-signing tooling (for the `zephyr` platform path) or a dedicated update-management
stack layered on top. Treat SafeBoot as the UDS-to-flash bridge, not a turnkey OTA
security solution.

Two platform paths are available:

| `safeboot.platform` | Flash driver | MCUboot | Reference example |
|---|---|---|---|
| `zephyr` (default) | `zephyr_flash_ops.c` — MCUboot `image_1` secondary slot | Required | `examples/safeboot_ecu/` |
| `freertos` | `freertos_flash_ops.c` — STM32H743 Bank 2 as the second slot | Used by the example on `nucleo_h743zi` (EDS#319); not on `qemu_cortex_m4` (CRC only) | `examples/safeboot_freertos_ecu/` |

### 5.1 Enable SafeBoot

Add to your `diagnostics_config.yaml`:

```yaml
safeboot:
  enabled: true
  platform: zephyr          # "zephyr" (MCUboot, default) or "freertos" (STM32H743 dual-bank, v1.8.0)
  max_block_length: 256     # bytes per TransferData block (CAN classical: 256)
```

Regenerate:

```bash
python3 tools/codegen.py \
  --config your_ecu/diagnostics_config.yaml \
  --out    your_ecu/generated/ \
  --safety-wrappers --asil-level B --no-manifest
```

Add the appropriate platform flash ops source to your `CMakeLists.txt`:
- Zephyr: `platform/zephyr/zephyr_flash_ops.c`
- FreeRTOS: `platform/freertos/freertos_flash_ops.c`

That is the complete integration — no application code changes.

### 5.2 What codegen generates

With `safeboot.enabled: true`, `generated/uds_init.c` includes the platform
flash ops init at Step 5.7:

**Zephyr (`platform: zephyr`):**
```c
#include "zephyr_flash_ops.h"

/* Inside uds_generated_init(): */
status = zephyr_flash_ops_init();   /* registers MCUboot image_1 slot */
if (status != UDS_STATUS_OK) { return status; }
```

**FreeRTOS (`platform: freertos`):**
```c
#include "freertos_flash_ops.h"

/* Inside uds_generated_init(): */
status = freertos_flash_ops_init(); /* registers STM32H743 Bank 2 (0x08100000) */
if (status != UDS_STATUS_OK) { return status; }
```

The three download services (0x34/0x36/0x37) then accept requests. No other
changes to `main.c` or any other file.

### 5.3 DFU sequence

The tester tool, CI script, or production-line fixture performs these steps:

```
1.  DiagnosticSessionControl  0x10 0x02        → programming session
2.  SecurityAccess             0x27 0x01        → request seed
3.  SecurityAccess             0x27 0x02 <key>  → unlock Level 1
4.  RequestDownload            0x34 ...         → erase image_1, get block size
5.  TransferData               0x36 × N         → write firmware blocks
6.  RequestTransferExit        0x37             → verify CRC-32, accept image
7.  ECUReset                   0x11 0x01        → reboot → MCUboot swap
```

After the reset, MCUboot detects a valid image in `image_1`, copies it to
`image_0`, and boots the new firmware.

### 5.4 Safety properties

| Property | Mechanism |
|---|---|
| Programming session required | ACL table enforces session 0x02 for 0x34 |
| Security Level 1 required | ACL table enforces unlock before 0x34 |
| Address range validated | Zephyr: `zephyr_flash_ops.c` bounds-checks against `image_1`. FreeRTOS: `freertos_flash_ops.c` bounds-checks against Bank 2 (0x08100000–0x081DFFFF) |
| CRC-32 verified | `service_0x37` reads back written bytes and checks CRC before accepting |
| Primary slot never written | Zephyr: `image_0` is read-only; MCUboot performs the swap. FreeRTOS (`safeboot_freertos_ecu`): slot0 is written only in MCUboot's trailer, to confirm the running image; MCUboot performs the swap (EDS#319) |

### 5.5 Platform requirements

**Zephyr (`platform: zephyr`):**
- `CONFIG_FLASH_MAP=y`, `CONFIG_FLASH=y` in board conf
- `image_1` partition defined in board DTS (flash map)
- MCUboot installed in the primary slot before application firmware
- See `examples/safeboot_ecu/boards/nucleo_h743zi/` for a complete working board overlay

**FreeRTOS (`platform: freertos`, v1.8.0+):**
- STM32H743ZI (or compatible dual-bank STM32H7) with HAL enabled (`-DSTM32H743xx`)
- Bank 2 (0x08100000, 896 KB) used as OTA staging area
- A bootloader verifies and swaps at reset. The example uses MCUboot (RSA-2048, downgrade prevention) with
  `platform/uds_mcuboot_image_policy.c` and `platform/freertos/freertos_mcuboot.c`: see its README for the layout
  and the [security boundary](../examples/safeboot_ecu/README.md#security-boundary-what-this-actually-guarantees-232-319)
- CI/QEMU: RAM stub activates automatically when `STM32H743xx` is not defined — no STM32 HAL needed
- See `examples/safeboot_freertos_ecu/` for a complete working example

### 5.6 Python flash script

```python
# Minimal DFU example using udsoncan + python-can
# pip install udsoncan python-can

import can, udsoncan
from udsoncan.client import Client

bus    = can.Bus(channel="can0", interface="socketcan", bitrate=500_000)
config = {"request_timeout": 5.0, "p2_timeout": 5.0, "p2_star_timeout": 25.0}

with open("firmware.bin", "rb") as f:
    firmware = f.read()

with Client(bus, request_id=0x7DF, response_id=0x7E8, config=config) as c:
    c.change_session(udsoncan.services.DiagnosticSessionControl.Session.programmingSession)
    seed = c.request_seed(0x01).service_data.seed
    c.send_key(0x02, derive_key(seed))           # your key derivation
    result = c.request_download(
        udsoncan.MemoryLocation(0, len(firmware), 32, 32),
        dfi=udsoncan.DataFormatIdentifier(0, 0),
    )
    block_size = result.service_data.max_length
    offset, seq = 0, 1
    while offset < len(firmware):
        c.transfer_data(seq, firmware[offset:offset+block_size])
        offset += block_size; seq = (seq % 0xFF) + 1
    c.request_transfer_exit()
    c.ecu_reset(udsoncan.services.ECUReset.ResetType.hardReset)
```

See `examples/safeboot_ecu/README.md` for the complete annotated script.

---

## 5b. DoIP Integration — Ethernet/TCP transport

DoIP (ISO 13400-2) was added in EDS v1.6.0. EDS implements a **DoIP diagnostic server
subset** — routing activation and diagnostic messaging (the entity/server side that a
tester talks to), plus vehicle discovery over UDP (5b.7) — not the full ISO 13400-2
surface (see the DoIP Feature Matrix in [`docs/ARCHITECTURE.md`](ARCHITECTURE.md) §6.2 for
the complete implemented/not-implemented list). It uses the same UDS server core and ASIL-B
safety chain as the CAN/ISO-TP transport. **Selecting DoIP is a build-system change,
not a YAML one** — see 5b.1a below (EDS#352).

### 5b.1 YAML configuration

Add an `ecu` block to your `diagnostics_config.yaml`:

```yaml
ecu:
  transport: doip           # "can" (default) | "doip" | "both"
  doip:
    logical_address: "0xE400"   # This ECU's DoIP logical address
    source_address:  "0x0E00"   # Expected tester address (xaloqi-tester default)
    port:            13400       # Standard DoIP TCP port (ISO 13400)
    # tester_addresses: ["0x0E00"]   # optional: refuse other tester addresses, see 5b.5
```

This block feeds the generated SOVD CDA (`sovd_cda.json`) only. It does not select
which transport code your firmware build compiles — see 5b.1a.

### 5b.1a Build configuration (the part that actually selects DoIP)

Transport selection happens in your `CMakeLists.txt`, following
`examples/basic_ecu_doip/CMakeLists.txt`:

1. Omit `transport/isotp.c`, `transport/can_transport.c`, and the CAN platform binding
   from your source list; add `transport/doip/doip_server.c` and the DoIP platform
   binding (`zephyr_lwip.c` or `freertos_lwip.c`) instead.
2. Define `EDS_DOIP_ONLY_BUILD=1` so the generated `uds_init.c` skips `isotp_init()`
   and your `main.c` can pass `NULL` for the CAN transport (§5b.2).

Keep this in sync with your YAML `ecu.transport` value by hand — nothing currently
derives one from the other. Existing CAN-only configs need no changes on either side.

### 5b.2 Zephyr integration (6 steps)

**Step 1 — Enable networking in `prj.conf`:**

```
CONFIG_NETWORKING=y
CONFIG_NET_IPV4=y
CONFIG_NET_TCP=y
CONFIG_NET_SOCKETS=y
CONFIG_POSIX_API=y
CONFIG_NET_LOOPBACK=y    # native_sim
CONFIG_NET_NATIVE=y      # native_sim
```

**Step 2 — Add `EDS_DOIP_ONLY_BUILD=1` to `CMakeLists.txt`** (DoIP-only builds):

```cmake
target_compile_definitions(app PRIVATE
    EDS_MSG_BUF_MAX_STACK_BYTES=8192
    EDS_DOIP_ONLY_BUILD=1           # skips isotp_init() in generated uds_init.c
)
```

**Step 3 — Add DoIP sources to `target_sources`:**

```cmake
target_sources(app PRIVATE
    # ... existing UDS core sources ...
    ${DIAG_ROOT}/transport/doip/doip_server.c
    ${DIAG_ROOT}/transport/doip/zephyr_lwip.c
    ${DIAG_ROOT}/platform/zephyr/platform_doip.c
    # NOTE: omit isotp.c, can_transport.c, zephyr_can.c for DoIP-only
)
```

**Step 4 — Include paths:**

```cmake
target_include_directories(app PRIVATE
    ${DIAG_ROOT}/transport/doip
    ${DIAG_ROOT}/platform/zephyr
)
```

**Step 5 — Call `eds_doip_platform_start()` in `main.c`:**

```c
#include "platform_doip.h"
#include "doip_server.h"    // DOIP_PORT

// After uds_generated_init(NULL, 0, 0):
status = eds_doip_platform_start(0xE400U, DOIP_PORT, uds_generated_get_server());
// DoIP server thread starts automatically via K_THREAD_DEFINE
```

See `examples/basic_ecu_doip/` for the complete working example.

**Step 6 — Run the diagnostic executor (EDS#197).** A DoIP build needs a 1 ms tick for S3 session
timeout and the SecurityAccess lockout (EDS#191), and the DoIP thread calls the server too. Without
something in between, the tick and the DoIP thread race on the same `uds_server_ctx_t`. The
executor is that something: one thread owns the server, and DoIP posts its requests to it. Before
`eds_doip_platform_start()`:

```c
#include "zephyr_exec.h"

static const uds_exec_producer_cfg_t producers[] = {
    { .src = (uint8_t)EDS_DOIP_UDS_SRC, .periodic_tx = false },
};
const zephyr_exec_cfg_t ec = {
    .srv = uds_generated_get_server(), .producers = producers, .producer_count = 1U,
    .reset = my_ecu_reset,        /* optional: flush NVM, let the response leave, reset */
    .after_pass = my_wdt_feed,    /* optional: runs on the executor after every pass */
};
zephyr_exec_start(&ec);
eds_doip_set_executor(zephyr_exec_get(), zephyr_exec_wait_event);
```

`examples/basic_ecu_doip` is the complete version. The executor thread has a 4096-byte stack
(`EDS_EXEC_STACK_SIZE`), since every dispatch runs on it. The DoIP thread waits at most
`DOIP_EXEC_WAIT_MS` (10 s) for the executor, then closes the connection. In a production build
(`EDS_BUILD_IS_PRODUCTION`), `eds_doip_server_run()` refuses to run unless an executor is set (or, for this
release, the deprecated lock callbacks).

> **Migrating from the lock callbacks (deprecated).** `eds_doip_set_lock_callbacks(lock_cb,
> unlock_cb)` (EDS#353, EDS#358) is deprecated by `eds_doip_set_executor()`: a call warns at build
> time, and the next minor release removes it. During this release a production build accepts
> either. To migrate, delete the tick task and the lock pair, start the executor as above and
> register it. If you keep the callbacks for now, they must be the *same* lock your tick task takes
> around `uds_server_tick_1ms()`/`uds_periodic_tick_1ms()`. See
> [`docs/threading_guide.md`](threading_guide.md), "Dual-Transport Concurrency".

### 5b.2a CAN and DoIP on one ECU

`examples/dual_transport_ecu` is the reference for a build with both transports (Zephyr; CAN
classic or CAN FD, with `fd.conf`). Do not compile `EDS_DOIP_ONLY_BUILD`: keep CAN's sources
(`isotp.c`, `can_transport.c`, `zephyr_can.c`) next to DoIP's, as that example's `CMakeLists.txt`
does. Then:

1. Set `transport: both` in `diagnostics_config.yaml` (codegen emits the DoIP discovery as for
   `doip`; it emits no executor wiring, EDS#357, so `main.c` starts it).
2. List both producers in `uds_exec_producer_cfg_t` (CAN `src` 0 with `periodic_tx = true`, DoIP
   `EDS_DOIP_UDS_SRC` with `periodic_tx = false`) and start the executor.
3. Run CAN as a producer, not as a second caller: post each reassembled request with
   `uds_exec_submit()`, keep draining RX and ticking ISO-TP while it runs, answer `REJECT_BUSY`
   with `7F sid 21` yourself, and call `uds_exec_release()` on every exit path
   (`examples/dual_transport_ecu/src/can_producer.c`). A CAN-only build needs none of this.
4. A session belongs to the transport that opened it: while one is open, the other transport's
   physical requests are answered `7F sid 21`.

The CAN-only examples are unchanged: one thread is already serialized.

### 5b.3 FreeRTOS + LwIP integration (6 steps)

Same structure as Zephyr but using the LwIP platform binding:

**Step 1 — LwIP TCP must be enabled.** Call `lwip_init()` and bring up the netif
before `vTaskStartScheduler()`.

**Step 2 — Add `EDS_DOIP_ONLY_BUILD=1`** to compile definitions (same as Zephyr).

**Step 3 — Add DoIP sources:**

```cmake
target_sources(app PRIVATE
    ${DIAG_ROOT}/transport/doip/doip_server.c
    ${DIAG_ROOT}/transport/doip/freertos_lwip.c
    ${DIAG_ROOT}/platform/freertos/platform_doip.c
)
```

**Step 4 — Call `eds_doip_platform_start_freertos()` before `vTaskStartScheduler()`:**

```c
#include "platform_doip.h"    // platform/freertos/platform_doip.h
#include "doip_server.h"

// After uds_generated_init(NULL, 0, 0):
status = eds_doip_platform_start_freertos(
    0xE400U,                        // logical address
    DOIP_PORT,                      // 13400
    uds_generated_get_server(),
    4096U,                          // task stack bytes (0 = use default)
    6U                              // task priority (0 = use default)
);
vTaskStartScheduler();
```

**Step 5 — Ensure LwIP netif is up** before the DoIP task unblocks (500 ms startup delay
is built into `freertos_lwip.c` to give LwIP time to initialise after scheduler start).

See `examples/basic_ecu_doip_freertos/` for the complete working example.

**Step 6 — Run the diagnostic executor (EDS#197).** The same reason as on Zephyr: before
`eds_doip_platform_start_freertos()` call `freertos_exec_start()` (the server, the producers, the
optional `reset` and `after_pass`), then `eds_doip_set_executor(freertos_exec_get(),
freertos_exec_wait_event)`. `examples/basic_ecu_doip_freertos` shows it. The executor is a static
task with a 4096-byte stack, woken by a task notification. A production build refuses to run
without it. The lock callbacks are deprecated, as in the Zephyr note above.

### 5b.4 Testing with xaloqi-tester

With the ECU running on native_sim or hardware, use the xaloqi-tester `DoipBus`:

```python
import asyncio
from xaloqi.tester import UdsTester, DoipBus, Session

async def main():
    async with UdsTester(
        DoipBus("127.0.0.1"),    # or your ECU's IP
        rx_id=0xE400,
        tx_id=0x0E00,
    ) as ecu:
        await ecu.change_session(Session.EXTENDED)
        vin = await ecu.read_did(0xF190)
        print("VIN:", vin)

asyncio.run(main())
```

Default `DoipBus` parameters match the EDS defaults:
`source_address=0x0E00, target_address=0xE400, port=13400`.

### 5b.5 Tester source-address filtering

By default the DoIP server accepts any source address in a Routing Activation Request
(`transport/doip/doip_server.c` stores it, and the `source_address` YAML key does not
filter): any tester that reaches the ECU's TCP port can activate routing. That is fine
for development and lab environments where network access is already controlled.

To switch the check on, list the tester addresses the ECU knows (EDS#773):

```yaml
ecu:
  doip:
    tester_addresses: ["0x0E00", "0x0E80-0x0EFF"]   # addresses and inclusive ranges, at most 16
```

A routing activation request from an address outside the list gets response code `0x00`
("unknown source address") and the socket is closed (ISO 13400-2:2025 Figure 23, Table 56,
DoIP-059). The check comes before the activation-type check. Without the key nothing
changes. The standard does not say what makes an address known, and it defines no default
table: the list is your definition. Table 13 of the standard (which ranges are for external
test equipment, which for in-vehicle equipment) is a reference for choosing it, not a default
here. codegen emits the list; apply it before the server starts, like the discovery
configuration:

```c
(void)uds_generated_doip_tester_addresses();   /* eds_doip_set_tester_addresses() */
```

Without codegen, call `eds_doip_set_tester_addresses(ranges, count)` yourself (the table
holds `DOIP_TESTER_RANGES_MAX` ranges). The list is a filter on a claimed address, not
authentication: for production also isolate the network (firewall, VLAN).

### 5b.6 "transport: both" — CAN and DoIP simultaneously

For ECUs that must serve diagnostics on both CAN and Ethernet simultaneously
(e.g. a zonal gateway), set `transport: both` in YAML and include all CAN and DoIP
sources. Both transports drive the same `uds_server_ctx_t` — session state is shared.
Do not set `EDS_DOIP_ONLY_BUILD=1` in this configuration.

### 5b.7 Vehicle discovery over UDP (EDS#392)

Testers that find gateways by broadcast (the Eclipse OpenSOVD CDA, python-doipclient's
`get_entity()`) send an ISO 13400-2 vehicle identification request to UDP port 13400.
Both bindings open a UDP socket on that port next to the TCP server and answer, **on by
default**:

| Request | Answer |
|---|---|
| 0x0001 vehicle identification (version 0x02, or 0xFF) | 0x0004: VIN, logical address, EID, GID, further action |
| 0x0002 by EID / 0x0003 by VIN | 0x0004 only on a match; otherwise nothing |
| 0x4001 entity status | 0x4002: node, max 1 socket, 0 or 1 open, max data size 4096 |
| 0x4003 power mode | 0x4004: ready (0x01), or your callback |
| malformed datagram | generic header NACK 0x0000 |

The entity also announces itself: 3 × 0x0004 to 255.255.255.255:13400, 500 ms apart, after
a random 0–500 ms wait (ISO 13400-2 A_DoIP_Announce_* defaults), when the server starts and
again when you call `eds_doip_announce_request()`. The Zephyr binding calls it on
`NET_EVENT_IPV4_ADDR_ADD`; on FreeRTOS + lwIP, call it once the netif is up (see
`examples/basic_ecu_doip_freertos/src/eds_net.c`).

**Where the values come from**

- **VIN:** your `get_vin` callback, called for each response, on the executor (or, with the
  deprecated `eds_doip_set_lock_callbacks()` pair, on the DoIP thread between its locks). Read it through the 0xF190 safety wrapper with the
  server's own contexts, as both DoIP examples do:
  ```c
  static uds_status_t doip_vin_from_f190(uds_server_ctx_t *ctx, uint8_t vin[DOIP_VIN_LEN])
  {
      uint16_t len = 0U;
      uds_status_t rc = did_safe_read_vehicle_identification_number(
          ctx->cfg.session_ctx, ctx->cfg.security_ctx, vin, (uint16_t)DOIP_VIN_LEN, &len);
      if ((rc == UDS_STATUS_OK) && (len != (uint16_t)DOIP_VIN_LEN)) {
          rc = UDS_STATUS_ERR_BUFFER_OVERFLOW;
      }
      return rc;
  }
  ```
  If the wrapper refuses (say, 0xF190 is restricted to a non-default session) or no
  callback is set, the VIN is sent as 17 × 0x00 with VIN/GID sync status 0x10 ("VIN not
  available"), and a request by VIN never matches. Discovery never reads the DID around
  the safety chain.
- **Logical address:** the one passed to `eds_doip_platform_start()`.
- **EID:** the interface MAC (Zephyr `net_if_get_link_addr()`, lwIP `netif_default->hwaddr`),
  or `eid` in the configuration. Loopback has no MAC, so the EID is all zeros there.
- **GID:** `gid` in the configuration, otherwise the EID. **Further action:** 0x00.

```c
static const eds_doip_discovery_cfg_t s_doip_discovery = {
    .enabled  = true,           /* false: no UDP socket at all */
    .announce = true,           /* false: answer requests, never announce */
    .get_vin  = doip_vin_from_f190,
    .further_action = DOIP_FURTHER_ACTION_NONE,
};
eds_doip_set_discovery(&s_doip_discovery);   /* before eds_doip_platform_start() */
```

**Opting out.** At run time: `.enabled = false` (or `.announce = false` for announcements
only). At build time, compiling the UDP code out: `CONFIG_EDS_DOIP_DISCOVERY=n` (Zephyr) or
`-DEDS_DOIP_DISCOVERY=0` (FreeRTOS). Compiled out, the server makes exactly the socket
calls it made before EDS#392.

**Protocol version.** The server supports one DoIP protocol version, 0x02 by default (the 2012
edition, what testers default to). `CONFIG_EDS_DOIP_PROTOCOL_VERSION` (Zephyr) or
`-DEDS_DOIP_PROTOCOL_VERSION=n` (FreeRTOS) selects 3 (2019) or 4 (2019/Amd1, 2025) for a network
whose testers send it. All responses and announcements carry that version; a header with any other
version is answered with a generic header NACK 0x00 and, on TCP, the socket is closed. Only vehicle
identification requests may carry 0xFF. Change it only when every tester on the network sends the
new value (ISO 13400-2 DoIP-195).

**What it exposes, and the bounds.** Discovery answers anyone on the segment, without
authentication: the VIN, logical address, MAC and whether a tester holds the slot. A reply
is about 5× its request, so replies (NACKs included) are capped at 16 per second
(`DOIP_UDP_MAX_REPLIES_PER_S`) and the server reads at most 4 datagrams per wake
(`DOIP_UDP_MAX_PER_WAKE`) before looking at TCP again. Discovery is not served while the
server is inside a frame or a response-pending job (a firmware download, say); requests
queue in the socket and are answered afterwards. If the VIN must not be broadcast,
restrict 0xF190 or leave `get_vin` unset. If the ECU must not be discoverable at all,
opt out as above.

**Resources.** One more socket (Zephyr: one `NET_MAX_CONTEXTS` entry and one fd; lwIP: one
UDP PCB, `LWIP_UDP=1`) and about 120 bytes of static state.


---

<a id="authentication"></a>

## 5c. SID 0x29 Authentication

Optional. It implements SID 0x29 certificate exchange, unidirectional (APCE), with an X.509
ECDSA-P256 profile. A tester sends its certificate, signs the ECU's challenge, and its role then
stands for a 0x27 level. What is not checked: certificate validity dates, revocation, intermediate
CAs; no bidirectional authentication, no secured communication. The full list is in
[`SECURITY.md`](../SECURITY.md#security-architecture-notes).

1. **A hardware RNG.** Register it with `uds_security_algo_set_rng_cb()`. Without one every
   challenge is refused (NRC 0x59) ([per board](SECURITY_NOTICE.md#entropy-per-board-zephyr-examples)).
2. **Your root certificate and roles**, in `diagnostics_config.yaml`:

   ```yaml
   authentication:
     enabled: true
     root_pem: keys/root_cert.pem      # P-256; your own root, never the example's
     role_oid: "<the extension OID your PKI puts the role in>"
     roles:
       calibration: 1                  # role -> the odd 0x27 level it is equivalent to
   ```

   Regenerate. The generated `uds_init.c` calls `eds_auth_configure()` (Step 8.1), compiled only
   in a build with 0x29.
3. **CMake and Kconfig.** `include(${EDS_ROOT}/cmake/eds_auth.cmake)`,
   `eds_auth_sources(${EDS_ROOT})`, and `CONFIG_EDS_AUTH=y` (see an example's `auth.conf`).
4. **At start-up, before `uds_generated_init()`:** your RNG callback and
   `eds_auth_crypto_zephyr_init()`, as in `examples/common/auth/example_auth.c`.
5. **Behaviour your tester sees.** In a build with 0x29, a refused secured request from a source
   that is neither unlocked nor authenticated answers NRC 0x34, not 0x33. The role is per request
   source, survives a session change, and ends on deAuthenticate, after
   `CONFIG_EDS_AUTH_TIMEOUT_MS` (5 s) without a request from that source, on ECUReset and on that
   source's disconnect.
6. **Timing, and who finishes the request.** A verification takes about 225 ms on a Cortex-M7 at
   480 MHz, so on Zephyr it runs on its own thread (`CONFIG_EDS_AUTH_VERIFY_THREAD`, default y;
   `CONFIG_EDS_AUTH_VERIFY_STACK_SIZE`, 4096) and 0x01 and 0x03 answer 0x78 first. Your integration
   must drive the pending job with `uds_server_poll()`: the diagnostic executor does; a loop of your
   own has to (see [Response pending](#response-pending-nrc-0x78-drive-uds_server_poll-from-your-loop) above). The tester must wait through 0x78.
   A functionally addressed 0x01 or 0x03 is refused (0x22).
7. **Test it.** TestLab's `authenticate` action and `core/examples/authentication/` (from the
   first TestLab release after 1.5.13). The examples' root, `examples/common/auth/`, is
   TEST-ONLY.

---

## 6. Board Compatibility Matrix

### 6.1 Tested in CI (every commit)

| Board | Platform | Build Type | CAN Driver | Test Level |
|---|---|---|---|---|
| Linux host simulation | Zephyr `native_sim` | `ZEPHYR_TOOLCHAIN_VARIANT=host` | `CONFIG_CAN_LOOPBACK` (virtual) | Full: unit tests + firmware integration tests + simulator tests |
| ST Nucleo H743ZI | Zephyr `nucleo_h743zi` | ARM Cortex-M7 cross-compile | `st,stm32h7-fdcan` | Compile-only (no hardware in CI) |
| NXP FRDM-MCXN947 | Zephyr `frdm_mcxn947/mcxn947/cpu0` | ARM Cortex-M33 cross-compile | `nxp,flexcan` (FlexCAN0, PIO1_10/PIO1_11) | Compile-only (`zephyr-nxp` CI job) |
| NXP MR-CANHUBK3 (S32K344) | Zephyr `mr_canhubk3` | ARM Cortex-M7 cross-compile | `nxp,flexcan-fd` (FlexCAN0, PTA6/PTA7, on-board TJA1443) | Compile-only (`zephyr-nxp-s32k` CI job) |
| QEMU `mps2-an386` (Cortex-M4) | FreeRTOS | `arm-none-eabi-gcc` cross-compile | Stub loopback | Build + binary size check (`freertos-qemu` CI job, `freertos-safeboot` CI job) |

### 6.2 Validated by Example (not in CI)

| Board | Zephyr Identifier | Notes |
|---|---|---|
| Mercedes-Benz ARDEP | `ardep` (in ARDEP workspace) | STM32G4-series, onboard FDCAN + LIN. Overlay: `examples/ardep_ecu/boards/ardep/ardep.overlay`. Full example: `examples/ardep_ecu/`. |
| Generic BMS ECU (STM32H7 or any CAN) | `nucleo_h743zi` / any | 24-DID BMS configuration. Native_sim overlay provided. Full example: `examples/bms_ecu/`. |

### 6.3 Expected to Work — Not Tested

These boards use CAN drivers that the EDS Zephyr CAN abstraction layer (`platform/zephyr/zephyr_can.c`) is compatible with. The API calls are `can_add_rx_filter_msgq()`, `can_send()`, `can_start()` — all part of the stable Zephyr CAN API. No board-specific code exists in the EDS stack.

| Board family | Zephyr CAN driver | Notes |
|---|---|---|
| STM32H5 / STM32U5 / STM32G0 | `st,stm32h7-fdcan` | Same FDCAN driver as nucleo_h743zi. May need clock source Kconfig adjustment. |
| STM32F series (bxCAN) | `st,stm32-bxcan` | Classic bxCAN, 11-bit only, 1 Mbps max. No FD. |
| NXP S32K1xx | `nxp,flexcan` | FlexCAN driver. Used by Eclipse OpenBSW reference platform. S32K3xx family is now in the CI table above. |
| NXP IMXRT | `nxp,flexcan` | Same driver family as FRDM-MCXN947. |
| Nordic nRF52840 / nRF5340 | `nordic,nrf-can` (via MCP2515 SPI) | nRF52840 has no onboard CAN; requires external transceiver. |
| Renesas RA | `renesas,ra-canfd` | Renesas RA CANFD driver, Zephyr ≥ 3.6. |
| Microchip SAM E51/E54 | `atmel,sam-can` | Bosch M_CAN, same register map as STM32 FDCAN. |
| QEMU (virt) | `zephyr,can-loopback` | Same as native_sim. Useful for CI without native_posix build. |

### 6.4 FRDM-MCXN947 Wiring Reference

| FRDM-MCXN947 Pin | Signal       | CAN Transceiver (TJA1051) |
|------------------|--------------|---------------------------|
| J2-2 (PIO1_10)   | CAN0_TXD     | TXD                       |
| J2-4 (PIO1_11)   | CAN0_RXD     | RXD                       |
| J3-4 (3.3V)      | VCC          | VCC                       |
| J3-14 (GND)      | GND          | GND                       |
| —                | CANH / CANL  | → OBD-II / CAN bus        |

Build command:
```bash
west build -b frdm_mcxn947/mcxn947/cpu0 examples/basic_ecu \
  -- -DDIAG_SKIP_CODEGEN=ON \
     -DEXTRA_CONF_FILE=$PWD/boards/frdm_mcxn947/frdm_mcxn947.conf \
     -DDTC_OVERLAY_FILE=$PWD/boards/frdm_mcxn947/frdm_mcxn947.overlay
west flash
```

J-Link onboard provides the debug serial (LPUART4, 115200 baud, 8N1). No separate USB-UART adapter needed. The `zephyr-nxp` CI job verifies this target compiles on every pull request.

### 6.5 MR-CANHUBK3 / S32K344 Reference

The NXP MR-CANHUBK3 evaluation module uses an S32K344 SoC (Cortex-M7 @ 160 MHz, 4 MB flash, 6× FlexCAN-FD). EDS targets FlexCAN0 with the on-board TJA1443 transceiver — no external components needed.

| MR-CANHUBK3 Signal | Pin  | Notes |
|--------------------|------|-------|
| CAN0_RX (PTA6)     | J10  | On-board TJA1443 connected |
| CAN0_TX (PTA7)     | J10  | On-board TJA1443 connected |
| CAN0 D-Sub9        | J18  | CANH / CANL to bus |
| Debug UART (LPUART2) | USB J28 | 115200 baud, 8N1 — on-board USB-to-serial |

Build command:
```bash
west build -b mr_canhubk3 examples/basic_ecu \
  -- -DDIAG_SKIP_CODEGEN=ON \
     -DEXTRA_CONF_FILE=$PWD/boards/mr_canhubk3/mr_canhubk3.conf \
     -DDTC_OVERLAY_FILE=$PWD/boards/mr_canhubk3/mr_canhubk3.overlay
west flash
```

The same overlay applies to S32K312 and S32K396 variants — only clock-source Kconfig values may need adjustment for non-default PLL configurations. The `zephyr-nxp-s32k` CI job verifies this target compiles on every pull request.

**Flash partition layout** (4048 KiB available after 48 KiB Secure Boot Assist Firmware; erase block = 8 KiB):

| Offset     | Size     | Label        | Purpose |
|------------|----------|--------------|---------|
| `0x000000` | 256 B    | `ivt-header` | S32K3 IVT / ABCB boot header. Drives `CONFIG_IVT_HEADER_OFFSET` and `CONFIG_IVT_HEADER_SIZE` in the S32K3 linker — **must not be removed from the partition table**. Application code (`rom_start`) begins at physical `0x402000`. |
| `0x002000` | 1792 KiB | `image-0`    | Primary firmware slot (`zephyr,code-partition`). |
| `0x1C2000` | 1792 KiB | `image-1`    | OTA staging slot; `platform/zephyr/zephyr_flash_ops.c` writes DFU payloads here via `FIXED_PARTITION_ID(image_1)`. |
| `0x382000` | 472 KiB  | `diag_nvs`   | Zephyr NVS — security counters, DTC mirror, session stats. 59 × 8 KiB sectors. |

Total: `0x3F8000` = 4048 KiB ✓. All EDS partition starts are 8 KiB aligned.

**Hardware boot note:** S32K3 hardware requires an Application Boot Configuration Block (ABCB) prepended to the firmware binary before flashing. See NXP AN13033 for ABCB generation. The CI build validates compilation only; the ABCB step is part of the OEM integration process.

### 6.6 Porting to a New Board

If your board is not in the list above, three things are required:

1. **CAN driver**: Your SoC must have a Zephyr CAN driver (`CONFIG_CAN=y`). Check `zephyr/drivers/can/` in your Zephyr installation.

2. **Device Tree alias**: Add `can0 = &<your_can_node>` to your board overlay. See `boards/native_sim/native_sim.overlay` or `examples/ardep_ecu/boards/ardep/ardep.overlay` for examples.

3. **Kconfig**: Enable `CONFIG_CAN=y`, `CONFIG_SYS_CLOCK_TICKS_PER_SEC=1000`, `CONFIG_NVS=y` (for DTC persistence). The CAN driver itself is usually selected from devicetree once `CONFIG_CAN=y` is set (on the STM32G4, `CAN_STM32_FDCAN` has no prompt and must not be assigned).

4. **`CONFIG_REBOOT=y`**: `platform/zephyr/zephyr_port.c` calls `sys_reboot()` for ECU reset handling. STM32 SoC defconfigs auto-select this; NXP MCX and some other families do not. If you see `undefined reference to 'sys_reboot'` at link time, add `CONFIG_REBOOT=y` to your board `.conf`.

No changes to the EDS stack source files are required for new board support. The CAN abstraction layer (`platform/zephyr/zephyr_can.c`) uses only the stable Zephyr CAN API.

---

## 7. SOVD CDA — EDS Capability Description

> **Deprecated.** Use `--description` (§7b): it carries what `sovd_cda.json` does, plus the typed encodings, the DTC
> records and the timing. `--sovd` and `sovd_cda.json` stay, with unchanged output, until nothing reads them.

**SOVD and EDS:** An EDS ECU is a UDS (ISO 14229-1) component that a SOVD server's classic diagnostic adapter maps as ISO 17978-3 clause 8 describes; shown with the Eclipse OpenSOVD CDA.

Added in **v1.7.0**. The `--sovd` flag generates a `sovd_cda.json` file alongside the
standard C output. The CDA (Capability Description and Advertisement) is a flat JSON
document that describes your ECU's full diagnostic profile — DIDs, DTCs, routines,
services, and transport — using SOVD-inspired field names. No Jinja2 template is
required; the output is built directly from the loaded YAML.

**This is not a conformant ASAM SOVD / ISO 17978-3 capability description.** In ISO 17978-3
(clause 6.3) a capability description is an OpenAPI description of a SOVD server's API:
online (per entity or resource) or offline (one static document for a whole vehicle or
server). It is not an inventory of one ECU's diagnostics, which is what this file is. Where
concepts do overlap (e.g. SOVD's `Fault` resource vs. this document's `dtcs`), the
field-level vocabulary still diverges (SOVD: `fault_name` + an integer severity, lower =
more severe, for a classic ECU the ODX level; this document: `description` + EDS's own
UDS-derived severity enum). Treat `sovd_cda.json` as a useful, human/tool-readable
diagnostic inventory — not as a SOVD REST API implementation or a claim of standard
conformance.

### 7.1 Generate the CDA

```bash
python3 eds/tools/codegen.py \
    --config  your_ecu/diagnostics_config.yaml \
    --out     your_ecu/generated/ \
    --safety-wrappers --asil-level B \
    --sovd
```

This produces `your_ecu/generated/sovd_cda.json` alongside the standard C/H files.
The flag is opt-in — omitting it leaves all existing behaviour unchanged.

### 7.2 CDA structure

```json
{
  "edsCdaSchemaVersion": "1.0.0",
  "generatedBy": "Xaloqi EDS codegen v1.39.0",
  "generatedAt": "2026-05-20T10:00:00Z",
  "ecuIdentification": {
    "name": "BasicECU",
    "version": "0.1.0"
  },
  "transportInfo": {
    "protocol": "ISO-TP"
  },
  "dataIdentifiers": [
    {
      "id": "0xF190",
      "name": "Vehicle Identification Number",
      "dataLengthBytes": 17,
      "access": ["read"],
      "minSession": "default",
      "readSecurityLevel": 0,
      "writeSecurityLevel": null
    }
  ],
  "dtcs": [ ... ],
  "routines": [ ... ],
  "diagnosticServices": [ ... ]
}
```

Key design choices:
- **Semantic session names** (`"default"`, `"extended"`, `"programming"`) — not C constants. SOVD clients can use these directly.
- **`writeSecurityLevel: null`** for read-only DIDs — explicit rather than omitted.
- **DoIP ECUs** include `ecuIdentification.logicalAddress`, `ecuIdentification.sourceAddress`, and `transportInfo.port`.
- **`diagnosticServices`**: static list of all 15 implemented EDS services with SID and name.
- **Idempotent**: two runs with the same YAML produce identical content (only `generatedAt` differs).

### 7.3 DoIP CDA

For a DoIP ECU (`ecu.transport: doip`), the CDA includes the transport addresses:

```json
{
  "transportInfo": {
    "protocol": "DoIP",
    "port": 13400
  },
  "ecuIdentification": {
    "name": "BasicECU_DoIP",
    "version": "1.6.0",
    "logicalAddress": "0xE400",
    "sourceAddress": "0x0E00"
  }
}
```

### 7.4 Use with other tooling

`sovd_cda.json` is a self-contained, generic JSON document — no EDS toolchain required
on the consuming side. It can be read by any tool that wants a quick diagnostic
inventory (DIDs, DTCs, routines, transport) for test-plan generation or a digital
twin. It is **not** a SOVD REST API server or client, and does not claim ASAM SOVD /
ISO 17978-3 compatibility — see §7 above.

### 7.5 Validation

Phase J of the robustness campaign (`test_robustness_J_sovd_cda.py`, 43 tests) validates
every field of the CDA against the source YAML on every CI run. Run it directly:

```bash
cd examples/basic_ecu/generated/tests
pytest test_robustness_J_sovd_cda.py -v
```

---

## 7b. Machine-readable description

The `--description` flag writes `eds_description.json` next to the C output: one JSON file that says what your ECU
serves and what its bytes mean. A host tool (a bridge, a test tool, a data logger) reads it instead of re-typing your
YAML. It is described by [`schema/eds_description.schema.json`](../schema/eds_description.schema.json), a JSON Schema
(2020-12) with a `description` on every field.

```bash
python3 eds/tools/codegen.py \
    --config  your_ecu/diagnostics_config.yaml \
    --out     your_ecu/generated/ \
    --description
```

It is not ODX and not an ASAM SOVD capability description. It is EDS's own format, built from the YAML alone (no
template), with no timestamp: two runs over one config and one codegen version are byte-identical, so CI can diff it.

### 7b.1 What is in it

| Key | Holds |
|---|---|
| `description_version` | Semver of the format: `1.0.0` to start, `1.1.0` adds `services` and the stack's own DIDs, `1.2.0` each DID's `category`, `1.3.0` each aging DTC's `aging_threshold`. A minor version adds optional keys, a major version removes or re-types one. Readers of a 1.x file ignore keys they do not know. It is not the EDS version |
| `generator`, `ecu` | Codegen version; `metadata` of the YAML |
| `transport` | `kind` (`can`, `doip`, `both`); `can`: request, response, functional and periodic IDs, 29-bit flags (always false: codegen refuses a 29-bit ID, §1.2), CAN FD; `doip`: logical and source address, port, discovery |
| `timing` | P2, P2\*, S3 in ms |
| `sessions`, `security_levels`, `authentication` | The sessions on offer; the 0x27 levels the config uses, with their seed and key sub-functions; the SID 0x29 roles |
| `dids` | Id, name, length, access, session, security levels, `category` (since 1.2.0), `io_control`, `write_range`, and `encoding` when the YAML has one. Since 1.1.0 also the DIDs the stack serves itself, marked `served_by: "stack"` (§7b.4) |
| `dtcs` | Code, `text`, description, severity name and byte, the `snapshots` and `extended_data` the DTC stores, by record number, and `aging_threshold` for a DTC that ages (since 1.3.0, [Operation cycles and aging](#operation-cycles-and-aging)) |
| `routines` | Id, name, session, level, sub-functions, typed `parameters` and `results` |
| `services` | Since 1.1.0: each service the ECU serves, with its sessions and level (§7b.4) |

Lists whose order has no meaning (DIDs, DTCs, routines, levels) are sorted. Lists whose order is the byte layout (`fields`,
the DIDs of a snapshot) keep the YAML order.

### 7b.2 Reading an encoding

An encoding is a typed value with its width and every default filled in, so a reader needs no knowledge of the YAML:

```json
{"type": "uint8", "length": 1, "byte_order": "big", "scale": 1, "offset": -40, "unit": "degC"}
```

- **Numbers** (`uint8`..`int32`, `float32`): `physical = raw * scale + offset`, with the raw value read in `byte_order`
  and signed for `int*`. The example above turns raw `65` into `25` degC.
- **`enum`**: `values` is a list of `{value, name}`. A raw value that is not listed has no name.
- **`bitfield`**: `bits` is a list of `{bit, name}`; bit 0 is the least significant bit of the unsigned value.
- **`ascii`**, **`bytes`**: text, and opaque bytes.
- **`fields`**: a record. Each field has its `byte_offset` and `length`; the fields are packed with no padding.
- A DID with no `encoding` is `length` opaque bytes. The YAML says nothing, so the description does not guess.

### 7b.3 DTC records

`snapshots` and `extended_data` say what `0x19 0x04` and `0x19 0x06` answer for the DTC. A snapshot is on the wire its record
number, the DID count, then each DID's identifier and data in the order of `dids`; an extended-data record is its number
and `length` bytes. Since 1.3.0, `stored_data` (only for a DTC that has any, EDS#734) says what `0x19 0x05` answers: per
record, its number, the DTC and its status, the DID count, then each DID's identifier and data. `scripts/e2e_description_layout.py` checks this against the running `bms_ecu` on native_sim in CI.

### 7b.4 Services and the stack's own DIDs (1.1.0)

`services` lists each service with the `sessions` it is allowed in and the `security_level` it needs, as the stack's
default access table (`core/uds_access_table.c`) has them. Two keys say more:

- `item_access`: `did` or `routine` when the service also applies the item's own gate. 0x22 is allowed in every session,
  but each DID's `min_session` and `read_security_level` still apply; 0x31's row is open, and each routine carries its
  own.
- `kconfig`: the option a service is compiled under. 0x29 is listed with `CONFIG_EDS_AUTH` when your YAML enables
  `authentication:`; the build decides (`auth.conf`), and a build without it answers NRC 0x11.

The DIDs the stack serves itself are in `dids` with `served_by: "stack"`: 0xF186 (the active session, an `enum`),
0xFF00 (UDS version, 4 bytes) and, with `programming.fingerprint`, 0xF184. They are read only, in every session, with
no SecurityAccess. Their `category` (1.2.0) is fixed: 0xF186 `currentData` (the session changes), 0xFF00 and 0xF184
`identData`.

Both lists come from `tools/uds_services.yaml`, which codegen reads; the firmware does not. `tests/test_uds_services_data.py`
parses the access table, the service registration table and `core/uds_core_dids.h`, and fails when the file differs.
A project that passes its own table to the stack (`uds_server_cfg_t.access_table`) is not described by `services`.

### 7b.5 Licence

The schema file is Apache-2.0 (see its `$comment`, and [COMMERCIAL_NOTICE.md](../COMMERCIAL_NOTICE.md)), not GPL v2 like
the runtime, so a host tool can vendor it. The JSON you generate is the output of your own configuration.

## 7c. ODX-D export

The `--odx` flag writes `<ecu>.pdx` next to the C output: an ODX-D 2.2.0 export generated with
[odxtools](https://github.com/mercedes-benz/odxtools) (MIT) from the description of §7b. It is built from the
description, not from the YAML, so the two cannot disagree. odxtools is optional and only `--odx` imports it:

```bash
pip install -r eds/tools/requirements-odx.txt     # Python 3.10 or newer; odxtools 11.x
python3 eds/tools/codegen.py \
    --config  your_ecu/diagnostics_config.yaml \
    --out     your_ecu/generated/ \
    --odx
```

odxtools brings python-can (LGPL-3.0) with it. Both are host tools; nothing reaches the firmware.

### 7c.1 What is in the PDX

| ODX | From the description |
|---|---|
| One `BASE-VARIANT` named after `metadata.ecu_name` | `ecu` |
| `STATE-CHART`s `Session` and `SecurityAccess` | `sessions` (with the transitions `core/uds_session.c` allows) and `security_levels` |
| `DIAG-SERVICE`s 0x10 per session, 0x11 (01/02/03), 0x3E, 0x27 per level, 0x14, 0x19 02/04/06 | fixed by the stack. 0x14 `ClearDiagnosticInformation` takes `GroupOfDTC` as a value: 0xFFFFFF clears every DTC, a DTC's code that one |
| 0x28 `<controlType>_Control` (00–03, normal communication messages) and 0x85 `DTC_Setting_Mode_On` / `_Off`, with the `FUNCT-CLASS` `CommCtrl` and `DtcSetting` | when `services` has the SID (every EDS ECU does) |
| 0x2F per `io_control` DID: `<DID>_ReturnControlToECU`, `_ResetToDefault`, `_FreezeCurrentState`, `_ShortTermAdjustment` (with the DID's value); the controlStatusRecord as raw bytes | `dids` with `io_control`, its session and level |
| `FUNCT-CLASS` `FaultMem`, on the 0x14 and 0x19 services | fixed by the stack |
| `FUNCT-CLASS` `IdentData`, `CurrentData`, `StoredData` or `SysInfo` on each DID's 0x22 / 0x2E services | each DID's `category` (§7c.4) |
| 0x22 / 0x2E per DID, 0x31 per routine and sub-function | `dids` (the stack's own included), `routines` |
| `PRE-CONDITION-STATE-REF`s on each service except 0x10 | `services` sessions and levels, narrowed by the DID's or routine's `min_session` and level. The 0x10 services carry `STATE-TRANSITION-REF`s only: they say which sessions a change can be made from, and a CDA that sees both reads the transition sources as allowed security states as well (EDS#787) |
| `DATA-OBJECT-PROP`s | each `encoding`: `LINEAR` (scale, offset, unit) for numbers, `TEXTTABLE` for `enum`, raw for `bitfield`, `ascii`, `bytes`; `fields` become a `STRUCTURE` |
| `DTC-DOP` with each DTC's `TEXT` and `LEVEL` | `dtcs` (`text`, else the description); the level from `severity`: `check_immediately` 1, `check_at_next_halt` 2, `maintenance_only` 3, `none` 4 (lower is more severe, as ISO 17978-3 reads the ODX level of a classic ECU) |
| `ENV-DATA` per DTC in 0x19 04 and 06 | the snapshot and extended-data records: what the ECU answers to record number 0xFF |
| `COMPARAM-SUBSET`s, `COMPARAM-SPEC`, `PROTOCOL` `UDS_CAN` and/or `UDS_Ethernet_DoIP` | `transport` and `timing`: `CP_CanPhysReqId`, `CP_CanRespUSDTId`, `CP_CanFuncReqId`, `CP_UniqueRespIdTable`, `CP_DoIPLogicalGatewayAddress`, `CP_DoIPLogicalTesterAddress`, `CP_P2Max`, `CP_P2Star` |

Two runs over one config write the same bytes: the time odxtools stamps in is replaced by `SOURCE_DATE_EPOCH`
(or 1980-01-01).

### 7c.2 What is not in it

- ODX-F (flash), ODX-C/V (vehicle topology) and ECU variants.
- The services of `services` other than those above (0x23, 0x29, 0x2A, 0x34–0x37, 0x3D), and negative
  responses. 0x29 stays out: with a SOVD server, authentication is the server's (ISO 17978-3 8.3.3), and the
  certificates are the integrator's.
- The EDS severity names (the `LEVEL` keeps their order) and the bit names of a `bitfield`: a bitfield is its raw
  unsigned value. The description keeps both.
- A record number other than 0xFF in 0x19 04 / 06: the ENV-DATA describes every record of the DTC in a row.
- Functional classes other than `FaultMem` (on 0x14 and 0x19: the OpenSOVD CDA looks the clear-DTC service up by it, EDS#788), `CommCtrl`, `DtcSetting` and the four DID categories (§7c.4); administrative data, special data groups.

### 7c.3 What is checked

`tests/test_odx_export.py`, in CI: odxtools reads every example's PDX back; every DID, DTC and routine is there; a
raw value of every typed DID, and of every snapshot DID, decodes through odxtools to what the description's
reference decoder says (`0xA003` raw 65 is 25 degC); two exports are byte-identical. It also compares the element
kinds and comparam names with the OpenSOVD classic-diagnostic-adapter's FLXC1000 test fixture
(`tests/odx/cda_fixture_reference.json` gives the reason for each difference).

CI does not check the PDX against the ODX schema: that schema is part of ISO 22901-1 and cannot be distributed.
Xaloqi runs that check outside CI, on a machine with a licensed copy of the standard: every example's PDX is checked
against the schema, then converted to `.mdd` with the OpenSOVD `odx-converter`. The last run (2026-12-21, with the
fix for #783) found no schema errors, and every example converted. To run it yourself you need your own copy of the
schema, as `odx-converter` does to read the PDX into the OpenSOVD CDA. The schema check covers structure only; what
the CDA does with the `.mdd` is not tested here.

### 7c.4 Reading the export with the OpenSOVD CDA

The Eclipse OpenSOVD classic-diagnostic-adapter (CDA) maps an EDS ECU to SOVD resources from the `.mdd` that
`odx-converter` builds from this PDX. EDS is the UDS side of that mapping: the SOVD server and its adapter are not
part of EDS.

**Data categories.** The CDA puts a 0x22 / 0x2E service in the `/data` category its `FUNCT-CLASS` maps to, and every
service without a mapping in `x-sovd2uds-unmapped`. Its default configuration maps no class, so give it the four EDS
classes in its configuration file:

```toml
[[database.naming_convention.category_mapping]]
functional_class = "IdentData"
category = "identData"

[[database.naming_convention.category_mapping]]
functional_class = "CurrentData"
category = "currentData"

[[database.naming_convention.category_mapping]]
functional_class = "StoredData"
category = "storedData"

[[database.naming_convention.category_mapping]]
functional_class = "SysInfo"
category = "sysInfo"
```

**Clearing faults.** The CDA finds the 0x14 service by its `FaultMem` class and builds the request itself:
`DELETE /faults` sends 0xFFFFFF, `DELETE /faults/{code}` the one DTC. EDS answers both (§7c.1).

**Modes.** Next to `session` and `security`, the CDA offers `commctrl` (0x28) and `dtcsetting` (0x85) when the ECU
has services for them. A `PUT` with `{"value": "disablerxanddisabletx"}` or `{"value": "off"}` picks the service
whose short name starts with the value (the CDA strips its default prefix `DTC_Setting_Mode_` for 0x85). EDS serves
both in the programming and extended sessions only; in the default session the ECU answers NRC 0x7F.

**I/O control.** Each 0x2F service is an operation the CDA runs synchronously by its exact name, for example
`POST /operations/Axis0BrakeOutput_ShortTermAdjustment/executions` with the value as its parameter
(`robot_joint_controller_ecu`). The CDA at `5e4e2faa` does not list them under `GET /operations`, which lists the
0x31 routines only.

**Fault severity.** The CDA gives each fault the `LEVEL` of its DTC as `severity` (§7c.1), so a SOVD client can
filter EDS faults by it.

Run by Xaloqi on 2026-12-22 against `basic_ecu_cda_demo` on native_sim over virtual CAN (CDA `5e4e2faa`,
odx-converter `2034963`, the `category_mapping` block above and `[ecu.BasicECU_CDA_Demo] protocol = "UDS_CAN"`):
the DIDs came out under `identData` and `currentData`, the faults with severity 2 and 3, both deletes as 204 with
`14 C0 01 00` and `14 FF FF FF` on the bus, and `commctrl` and `dtcsetting` in both directions in the extended session
(refused by the CDA in the default session). Not in CI. The 0x2F operations were not run: that example has no
`io_control` DID.

---

## 7d. Description and ODX export

§7b and §7c say what the two files hold. This section is the workflow: from a YAML to a file another tool reads.

**1. Say what the bytes mean.** Add `encoding:` to the DIDs (and `parameters:`/`results:` to routines, `text:` to
DTCs) as in Step 2, "Optional: say what the bytes mean". A DID without one is described as opaque bytes, so type the
DIDs a host tool must decode and leave the rest. The generated C is the same with or without it.

**2. Generate.** One run writes the C, the description and, if you want it, the PDX:

```bash
python3 eds/tools/codegen.py --config your_ecu/diagnostics_config.yaml --out your_ecu/generated/ \
    --safety-wrappers --asil-level B --description --odx
```

`--description` needs nothing beyond codegen's own requirements; `--odx` needs `tools/requirements-odx.txt`
(odxtools 11.x, Python 3.10 or newer). Both are written from the YAML alone, with no timestamp, so commit them or
regenerate them in CI and compare (`git diff --exit-code your_ecu/generated/eds_description.json`). A change to the
YAML that a host tool would see shows up in that diff.

**3. Several ECUs.** One description per ECU. When ECUs share a design, generate their YAMLs from one template and
let only the identity and transport differ. `examples/robot_arm_three_joints/` does this for three joint controllers
(`make_joints.py`): their descriptions differ in `ecu` and `transport` only, and a test checks that.

**4. Who reads it.**

| Reader | Reads | Status |
|---|---|---|
| ROS 2 bridge ([Xaloqi/eds-ros2-diagnostics](https://github.com/Xaloqi/eds-ros2-diagnostics), Apache-2.0) | `eds_description.json`: publishes fault memory and allowlisted DIDs on `/diagnostics` | public; runs against native_sim in its CI |
| Your own tool | `eds_description.json` and `schema/eds_description.schema.json` (Apache-2.0, vendor it) | §7b |
| ODX tooling | `<ecu>.pdx`, the ODX-D 2.2.0 export generated with odxtools | read back by odxtools in CI; checked against the ISO 22901-1 schema outside CI (§7c.3) |
| OpenSOVD classic-diagnostic-adapter | its own `.mdd` format, which `odx-converter` builds from a PDX and the ISO 22901-1 schema | run once by Xaloqi against `basic_ecu_cda_demo` on native_sim (2026-12-21, CDA `5e4e2faa`); not in CI (§7c.4) |

**5. Licences.** The runtime that answers on the bus is GPL v2 or commercial. The description's schema and the ROS 2
bridge are Apache-2.0, so a host tool can vendor the one and link the other. The JSON codegen writes from your
configuration is the output of your own configuration (§7b.5, `COMMERCIAL_NOTICE.md`).

---

## 8. Testing Your ECU — Simulator, Harness, and Robustness Campaign

EDS ships with three complementary test layers. All three run without CAN hardware.

### 8.1 Layer 1 — Simulator pytest suite (per-ECU, generated)

Generated by `codegen.py --test-gen` into `your_ecu/generated/tests/`. Tests each DID,
DTC, session, and routine in the inline Python simulator. No xaloqi-tester required.

```bash
cd your_ecu/generated/tests
pytest . -v --can-interface=simulator
```

**What it proves:** The generated configuration is correct — DID IDs, access rules,
session gates, security levels, and routine sub-functions all match your YAML.

**Typical run time:** < 5 seconds for a 10-DID ECU.

### 8.2 Layer 2 — Harness integration tests (compiled C stack)

`build_harness.sh` compiles the full C UDS stack and runs 68 in-process integration
tests via an AF_UNIX loopback socket. These tests hit real compiled firmware — not a
Python re-implementation.

```bash
bash eds/build_harness.sh        # build only (zero-warning gate)
bash eds/build_harness.sh --run  # build + run 68 tests
```

**What it proves:** The compiled C service handlers, AES-128-CMAC key derivation,
ISO-TP multi-frame assembly, and ASIL-B-oriented safety wrappers all produce byte-exact
ISO 14229-1 compliant responses.

**Requirement:** `gcc` only — no Zephyr, no FreeRTOS, no hardware.

### 8.3 Layer 3 — Robustness campaign (phases A–L)

Covers protocol edge cases, security state machines, codegen limits, and SOVD CDA
fidelity. Runs against the `basic_ecu` inline simulator — a Python model of the
stack, not the compiled C code (see "What the protocol phases verify" in
[TESTING_STRATEGY.md](TESTING_STRATEGY.md)). To judge the generated suite by
the real stack instead, run it with `--can-interface=firmware` (Professional
tier: builds and drives the harness).

```bash
cd examples/basic_ecu/generated/tests
pytest test_robustness_A_codegen.py \
       test_robustness_B_protocol.py \
       test_robustness_C_security.py \
       test_robustness_D_customer_journey.py \
       test_robustness_E_data_integrity.py \
       test_robustness_F_codegen_limits.py \
       test_robustness_G_resilience.py \
       test_robustness_H_protocol_precision.py \
       test_robustness_I_nrc_wdbi_sa.py \
       test_robustness_J_sovd_cda.py \
       --can-interface=simulator -q
```

| Phase | Tests | Covers |
|---|---|---|
| A | 22 | Generated file presence, C safety markers, GCC syntax |
| B | 42 | Protocol behaviour across 10 of the 21 services — positive and negative responses |
| C | 21 | SecurityAccess CMAC, lockout, replay |
| D | 30 | Full customer workflow; 11 ECU example configs |
| E | 35 | DID data integrity, DTC lifecycle, session isolation |
| F | 54 | Codegen limits, GCC syntax gate for all 11 ECU examples' C files |
| G | 47 | Malformed PDUs, suppress-response bit, YAML↔simulator consistency |
| H | 41 | Timing bytes, multi-DID RDBI, DTC record format, routine lifecycle |
| I | 34 | NRC 3-byte format, WDBI check ordering, SA level isolation |
| J | 43 | SOVD CDA structure, field fidelity, DoIP fields, idempotency |

**What it proves:** Protocol compliance depth beyond the happy path — the cases that
CANoe testers and OEM lab tools exercise during supplier qualification.

### 8.4 Recommended CI integration

```yaml
# In your project's CI (GitHub Actions, GitLab CI, etc.):

- name: EDS simulator tests
  run: |
    python3 eds/tools/codegen.py \
      --config your_ecu/diagnostics_config.yaml \
      --out your_ecu/generated/ \
      --safety-wrappers --test-gen
    cd your_ecu/generated/tests
    pytest . --can-interface=simulator -q

- name: EDS harness tests
  run: |
    bash eds/build_harness.sh --run
```

Both steps require only `gcc` and `python3` — no hardware agents, no docker images,
no CAN interfaces.

---

## Quick Reference

### Build Commands

```bash
# Generate sources + tests from your config
python3 eds/tools/codegen.py \
    --config  your_ecu/diagnostics_config.yaml \
    --out     your_ecu/generated/ \
    --safety-wrappers --asil-level B --test-gen

# Also generate the EDS CDA (optional, v1.7.0+)
python3 eds/tools/codegen.py \
    --config  your_ecu/diagnostics_config.yaml \
    --out     your_ecu/generated/ \
    --safety-wrappers --asil-level B --sovd

# Build for simulation (no hardware)
west build -b native_sim your_ecu \
    -- -DDIAG_SKIP_CODEGEN=ON \
    -DDTC_OVERLAY_FILE=eds/boards/native_sim/native_sim.overlay \
    -DEXTRA_CONF_FILE=eds/boards/native_sim/native_sim.conf

# Build for Nucleo H743ZI
west build -b nucleo_h743zi your_ecu \
    -- -DDIAG_SKIP_CODEGEN=ON

# Build for FreeRTOS (ARM Cortex-M4 / QEMU)
cmake -B build_freertos \
    -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain/arm-none-eabi.cmake \
    -DEDS_PLATFORM=freertos \
    -DFREERTOS_DIR=/path/to/FreeRTOS-Kernel \
    -DBOARD=qemu_cortex_m4 \
    -GNinja \
    examples/basic_ecu_freertos
ninja -C build_freertos

# Run simulator tests (no hardware required)
cd your_ecu/generated/tests
pytest . -v --can-interface=simulator

# Run firmware-backed integration tests (no hardware required)
cd eds && bash build_harness.sh --fast
cd your_ecu/generated/tests
pytest test_firmware_services.py -v
```

### Configuration Cheat Sheet

| What you want | Where to change |
|---|---|
| Add a DID | `diagnostics_config.yaml` → `dids:` → run `codegen.py` |
| Change CAN bus speed | `boards/<board>/<board>.overlay` → `bitrate` (Zephyr; `bus-speed` was removed in 4.5) or CAN peripheral init (FreeRTOS) |
| Change CAN RX/TX IDs | `diagnostics_config.yaml` (add `can:` section) or `generated_config.h` directly |
| Inject OEM security key | `main.c`: `uds_security_algo_set_level_key(0x01U, your_key)` |
| Reduce RAM usage | `core/uds_types.h`: reduce `UDS_MAX_PAYLOAD_LEN` |
| Change max DID count | `core/uds_types.h`: `UDS_MAX_DID_COUNT` |
| Enable hardware TRNG | Zephyr: `CONFIG_ENTROPY_GENERATOR=y`; FreeRTOS: provide TRNG in `uds_security_algo_set_rng_cb()` |
| Use persistent NVM (FreeRTOS) | Provide `.nvm` ops in `eds_platform_cfg_t` — see Section 4.5 |

### Related Documentation

| Document | Location |
|---|---|
| Architecture overview | `docs/ARCHITECTURE.md` |
| MISRA C:2012 deviation log | the MISRA Deviation Log (Professional tier — xaloqi.com) |
| Safety model | `docs/Safety_Model.md` |
| Threading model for the safety chain | `docs/threading_guide.md` |
| Code generation system | `docs/CODEGEN_ARCHITECTURE.md` |
| Testing strategy | `docs/TESTING_STRATEGY.md` · Section 8 of this guide |
| SOVD CDA generation | Section 7 of this guide · `tools/codegen.py --sovd` |
| ARDEP upgrade guide | `docs/ARDEP_UPGRADE_GUIDE.md` |
| AES-CMAC security changes | `docs/PHASE1_SECURITY_CHANGES.md` |
| OEM key injection + security configuration | the Security Integration Guide (Professional tier — xaloqi.com) |
| BMS ECU example | `examples/bms_ecu/README.md` |
