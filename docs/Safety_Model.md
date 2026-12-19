# Safety Model

## Xaloqi EDS — ASIL-B Candidate

> **ASIL Decomposition Notice**
> The component-level hazard analysis (EDS-HARA-001) identifies two hazard events
> (HE-01 unauthorised DID write, HE-02 unauthorised firmware download) with worst-case
> system-level ASIL D. Xaloqi EDS implements the diagnostic interface safety goals at
> **ASIL-B**. The residual ASIL-C/D gap is addressed at the vehicle system level by the
> integrating OEM or Tier-1, per ISO 26262-9 §5 ASIL decomposition. This is the standard
> decomposition pattern for a diagnostic component: the component is not responsible for
> the full system ASIL. See EDS-HARA-001 Section 5 (Professional tier) for the full
> decomposition argument.


| Field | Value |
|---|---|
| Safety target | ASIL-B candidate (ISO 26262-6:2018) |
| Requirements | REQ-SAFE-001 through REQ-SAFE-007, REQ-DTC-NVM-01, REQ-DTC-NVM-02 |
| Implementation | `core/uds_safety.c`, `generated/did_safety_wrappers.c` |
| Self-test | `uds_safety_self_test()` — callable at boot (ISO 26262-6 §9.4.3) |
| Last updated | 2026-04-02 |

---

## Contents

1. [Safety Objectives](#1-safety-objectives)
2. [Safety Philosophy](#2-safety-philosophy)
3. [Safety Requirements](#3-safety-requirements)
4. [Access Control Model](#4-access-control-model)
5. [ASIL-B 5-Step Validation Chain](#5-asil-b-5-step-validation-chain)
6. [Negative Response Codes](#6-negative-response-codes)
7. [Security Access (SID 0x27)](#7-security-access-sid-0x27)
8. [DTC Fault Persistence (REQ-DTC-NVM-01 / REQ-DTC-NVM-02)](#8-dtc-fault-persistence-req-dtc-nvm-01--req-dtc-nvm-02)
9. [Generated Safety Code](#9-generated-safety-code)
10. [Safety Boundaries and Assumptions](#10-safety-boundaries-and-assumptions)
11. [MISRA C:2012 Alignment](#11-misra-c2012-alignment)
12. [ISO 26262 Work Products](#12-iso-26262-work-products)
13. [Safety Testing](#13-safety-testing)

---

## 1. Safety Objectives

The EDS safety model is designed to prevent four classes of diagnostic safety incident:

| Incident | Prevention mechanism |
|---|---|
| Unauthorised diagnostic access | Session + security level gating on every DID and routine |
| Unsafe modification of ECU state | Write operations require security unlock; ASIL-B wrapper enforced |
| Incorrect diagnostic data exposure | DID existence + data-length validation on every read |
| Misuse of diagnostics in restricted sessions | Session validation before any handler invocation |

No diagnostic data access occurs without passing the mandatory validation chain. This is enforced at code-generation time: the YAML-to-C pipeline cannot produce a DID without a corresponding safety wrapper.

---

## 2. Safety Philosophy

### Fail-Safe Behaviour

Invalid or unauthorised diagnostic requests must never produce undefined behaviour. Every failure path returns a deterministic UDS negative response (NRC). The ECU never enters an unhandled state due to a malformed diagnostic request.

### Centralised Validation

All DID and DTC data access is routed through the generated safety wrappers in `generated/did_safety_wrappers.c`. Service handlers do not call DID callbacks directly. This creates a single, auditable enforcement point for all access control rules.

### Explicit Access Control

Every DID declares its access contract in `diagnostics_config.yaml`:

- Which session is required (`min_session`)
- Which security level is required for writes (`write_security_level`)
- Whether it is read-only, write-only, or read/write (`access`)

The code generator encodes these contracts into the wrapper at generation time. Runtime enforcement requires no configuration lookup — the rules are compiled in.

### Deterministic Execution

Safety validation executes in bounded, deterministic time. No dynamic allocation, no recursion, no blocking operations anywhere in the validation path.

---

## 3. Safety Requirements

Eight ASIL-B requirements govern the diagnostics safety architecture, plus one ASIL-B DTC persistence requirement:

| ID | ASIL | Statement | Implementation |
|---|---|---|---|
| REQ-SAFE-001 | ASIL-B | All DID accesses shall be bounds-checked before execution | `uds_safety_check_did_data_length()` in every wrapper |
| REQ-SAFE-002 | ASIL-B | Session state shall be validated prior to service dispatch | `uds_safety_validate_session()` in every wrapper |
| REQ-SAFE-003 | ASIL-B | Security level shall be checked before DID write operations | `uds_safety_validate_did_access()` in every write wrapper |
| REQ-SAFE-004 | ASIL-B | NULL pointer dereferences shall be prevented at all entry points | `uds_safety_check_null_ptr()` at start of every wrapper |
| REQ-SAFE-005 | ASIL-B | All initialisation shall be deterministic and sequenced | `uds_generated_init()` Steps 1–7 in fixed order |
| REQ-SAFE-006 | ASIL-B | Diagnostic data_length fields shall match DID database records | Length comparison in every read/write wrapper |
| REQ-SAFE-007 | ASIL-B | Stack-local buffers shall never exceed compile-time bounds | `UDS_MAX_PAYLOAD_LEN` enforced in ISO-TP and server layers |
| REQ-SAFE-008 | ASIL-B | A written value outside a DID's declared `write_range` shall be refused (NRC 0x31) before the write callback runs | `uds_safety_check_write_range()` in step 4 of `s_did_safe_write()` and every write wrapper (EDS-toolchain#257) |
| REQ-DTC-NVM-01 | ASIL-B | DTC NVM mirror shall be initialised and loaded at every ECU boot | `dtc_mirror_init()` at Step 3.5, `dtc_mirror_load()` at Step 5.5 |

These requirements are traceable to test cases in the Requirements Traceability Matrix (`docs/EDS_Requirements_Traceability_Matrix.csv`).

Compile-time assertions in `generated/safety_config.h` prevent any of REQ-SAFE-001..007 from being silently disabled:

```c
_Static_assert(UDS_SAFETY_ENABLE_BOUNDS_CHECK    == 1, "REQ-SAFE-001");
_Static_assert(UDS_SAFETY_ENABLE_SESSION_CHECK   == 1, "REQ-SAFE-002");
_Static_assert(UDS_SAFETY_ENABLE_SECURITY_CHECK  == 1, "REQ-SAFE-003");
_Static_assert(UDS_SAFETY_ENABLE_NULL_CHECK      == 1, "REQ-SAFE-004");
```

---

## 4. Access Control Model

### Diagnostic Sessions

Four sessions are defined, with ascending privilege:

| Session | Value | Purpose |
|---|---|---|
| Default | 0x01 | Normal ECU operation; minimal diagnostic access |
| Programming | 0x02 | Firmware download (0x34/0x36/0x37); requires security Level 1 |
| Extended | 0x03 | Advanced diagnostics; read/write most DIDs |
| SafetySystem | 0x04 | Safety-system diagnostics (OEM-specific). **Opt-in per ECU** (`ecu.sessions.safety_system: true`); otherwise NRC 0x12 (EDS#494) |

Every DID and routine declares its minimum required session via `min_session` in YAML. Requests in a lower-privilege session are rejected with NRC 0x7F.

### Security Levels

SID 0x27 (SecurityAccess) implements a seed/key challenge-response protocol:

| Level | Sub-functions | Use case |
|---|---|---|
| Level 1 | 0x01 (requestSeed) / 0x02 (sendKey) | Supplier-level write access; DFU |
| Level 2 | 0x03 (requestSeed) / 0x04 (sendKey) | OEM-level access; safety-critical calibration |

AES-128-CMAC key derivation (RFC 4493) is used. Seed entropy is provided by the platform TRNG callback registered via `uds_security_algo_set_rng_cb()`. AES keys are injected via `uds_security_algo_set_level_key()` before production deployment — see the Security Integration Guide (Professional tier — xaloqi.com).

### Access Permissions

Each DID declares its access direction in YAML:

```yaml
access: [read]          # read-only
access: [write]         # write-only
access: [read, write]   # bidirectional
```

Attempting a write to a read-only DID returns NRC 0x31 (requestOutOfRange).

---

## 5. ASIL-B 5-Step Validation Chain

Every DID access, read or write, passes five ordered steps. The application
callback is step 5 and runs only if steps 1 to 4 pass.

The checks live in `core/uds_safety.c`. Two callers run them, in the same
order (see "Two points of order" below):

- the service handlers (`s_did_safe_read()` in `core/uds_services/service_0x22.c`,
  `s_did_safe_write()` in `service_0x2E.c`), which look the DID up in the DID
  database, so they need no change when the YAML changes; and
- the generated `did_safe_read_<name>()` / `did_safe_write_<name>()` wrappers in
  `generated/did_safety_wrappers.c`, one per DID, for application code that
  reads or writes a DID directly.

```
  ReadDataByIdentifier (0x22) / WriteDataByIdentifier (0x2E)
            │
            ├─── Step 1: NULL pointer guards ────────────── REQ-SAFE-004
            │    uds_safety_check_null_ptr()
            │    Failure → UDS_STATUS_ERR_NULL_PTR
            │
            ├─── Step 2: DID supported in the active session ── REQ-SAFE-001 / REQ-SAFE-002
            │    uds_safety_find_did(); the DID's access flags (read / write);
            │    uds_safety_validate_session(session_ctx, entry->min_session)
            │    Failure → NRC 0x31 (unknown DID, wrong access direction,
            │              or min_session not met)
            │
            ├─── Step 3: Security level ─────────────────── REQ-SAFE-003
            │    uds_safety_validate_did_access()
            │    Failure → UDS_STATUS_ERR_SEC_NOT_UNLOCKED → NRC 0x33
            │
            ├─── Step 4: Length, and on write the value ─── REQ-SAFE-006 / REQ-SAFE-008
            │    read:  uds_safety_check_did_data_length()   (buffer holds the DID)
            │    write: uds_safety_check_write_data_length() (data equals the DID length)
            │           Failure → NRC 0x13
            │    write: uds_safety_check_write_range()       (value inside write_range,
            │           if the DID declares one)
            │           Failure → NRC 0x31
            │
            └─── Step 5: Application callback invoked
```

Two points of order, both from ISO 14229-1:2026:

- **Write:** the length check (step 4) runs before the security check (step 3),
  as Figure 27 orders them, so a locked tester sending a wrong length gets 0x13.
  The order is one: NULL, DID and session, length, security, value, callback.
  The service handler `s_did_safe_write()` and the generated
  `did_safe_write_<name>()` wrappers run it alike (EDS#763), so a caller of a
  wrapper sees `UDS_STATUS_ERR_INVALID_PARAM` and a `bounds_check_violations`
  count for that request, as the tester sees 0x13.
- **Read of several DIDs in one request:** a DID that fails step 2 is skipped and
  the others are answered; NRC 0x31 is sent only if none is supported (Figure 21).

The value check (EDS-toolchain#257) is part of step 4 rather than a sixth step:
like the length check it compares the write's dataRecord with the DID's record in
the database, and it keeps step 5 as the only place the callback runs. It is the
last check before the callback on both paths, so a locked tester gets 0x33 for an
out-of-range value, and neither a generated handler nor a `source: app` handler
is reached with a value outside `write_range`. A DID without `write_range` passes
it unchanged. The range is read as an unsigned big-endian integer over
`data_length` bytes, so `write_range` needs `data_length` 1 to 4; codegen refuses
anything else, and `did_database_register()` refuses such an entry at boot.

Before the chain, the service access table (`core/uds_access_table.c`) refuses a
service that the active session or security level does not allow at all. That is
where NRC 0x7F comes from, and where a write while locked is answered 0x33
whatever the DID.

Failure at any step stops execution immediately and the application callback is
not called.

---

## 6. Negative Response Codes

What a tester sees, in the format `7F <SID> <NRC>`. Measured on the compiled
stack with the `bms_ecu` harness (2026-11-13):

| Request | NRC | ISO name |
|---|---|---|
| Read a DID that does not exist | `0x31` | requestOutOfRange |
| Read a DID whose `min_session` is not active | `0x31` | requestOutOfRange |
| Write in the default session | `0x7F` | serviceNotSupportedInActiveSession (service access table) |
| Write while the security level is locked | `0x33` | securityAccessDenied |
| Write a read-only DID (session and security satisfied) | `0x31` | requestOutOfRange |
| Write with the wrong data length | `0x13` | incorrectMessageLengthOrInvalidFormat |
| Write a value outside the DID's `write_range` (session and security satisfied) | `0x31` | requestOutOfRange |
| A DID callback reports a failed condition | `0x22` | conditionsNotCorrect (from `service_0x22.c`; not exercised in that run) |

Example: `7F 2E 33` = WriteDataByIdentifier rejected, securityAccessDenied.

---

## 7. Security Access (SID 0x27)

The security algorithm uses AES-128-CMAC (RFC 4493 / NIST SP 800-38B):

```
seed = TRNG_8_bytes ‖ sequence_counter_2_bytes
key  = OEM_AES_128_key[level]
response = CMAC(key, seed)[0:4]   # 4-byte truncated MAC
```

A captured seed/key exchange cannot be replayed, but the mechanism is **not**
the sequence counter — an earlier version of this paragraph attributed it to the
counter, which does not survive a power cycle ([EDS#328](https://github.com/Xaloqi/EDS/issues/328)).
Replay resistance rests on three properties of the seed/key state machine in
`core/uds_security.c`:

1. **A fresh 48-bit TRNG nonce** occupies seed bytes 0..5 on every seed request,
   so no two seeds are related.
2. **The seed never comes from the wire.** ISO 14229 SendKey (0x27) carries only
   the key; `uds_security_send_key()` validates it against `ctx->seed`, the seed
   this ECU itself issued. A captured pair is therefore accepted only if the ECU
   independently regenerates the identical seed, i.e. on a 48-bit nonce
   collision.
3. **One seed accepts at most one key.** `ctx->seed_pending` is cleared on every
   key attempt, on unlock, and on reset.

The 16-bit sequence counter embedded in seed bytes 6..7 is a secondary
consistency check on a seed the algorithm module issued itself. It is
per-power-cycle: it lives in RAM and `uds_security_algo_reset()` zeroes it. No
safety or security requirement may depend on it being monotonic or persistent
across resets.

> **Development builds are replayable across a power cycle.** Property 1 above
> holds only where a real entropy source is present. In a build permitting the
> LFSR fallback (`ALGO_ENTROPY_FAIL_CLOSED = 0` — development and CI only),
> `uds_security_algo_reset()` restores the LFSR to a fixed constant and zeroes
> the counter, so the whole seed stream regenerates identically from power-up
> and a captured pair unlocks again. This is measured and pinned by TC-RPL-017
> in `tests/unit_runnable/test_phase5_replay_protection.c`. It **cannot** occur
> in production firmware, where `EDS_BUILD_IS_PRODUCTION` (SEC-BUILD-MODE-01)
> makes the seed request fail closed instead of using the LFSR. Do not run a
> development-mode build on a vehicle network.

(REQ-SAFE — see the Security Integration Guide (Professional
tier — xaloqi.com) §3 for full replay protection design).

The AES implementation (`core/uds_aes_cmac.c`) is table-free and cache-timing-attack resistant — appropriate for an ECU security subsystem where shared-cache timing attacks are a realistic concern.

**Before production deployment**, placeholder keys in `core/uds_security_algo.c` must be replaced with OEM-provisioned key material via `uds_security_algo_set_level_key()`. The placeholder values are clearly marked and will be flagged by any security audit.

Lockout behaviour:

- After `UDS_SECURITY_MAX_ATTEMPTS` failed `sendKey` requests, the security module enters lockout
- Lockout duration is configurable; attempt counter is NVM-backed and survives ECU reset
- Lockout state is cleared only by expiry (not by ECU reset)

---

## 8. DTC Fault Persistence (REQ-DTC-NVM-01 / REQ-DTC-NVM-02)

DTC status bytes must survive ECU reset so that fault history is not lost when the ECU power-cycles. This is an ASIL-B requirement (REQ-DTC-NVM-01) because silently clearing fault history could mask a safety-relevant fault.

Implementation in `generated/uds_init.c`:

```c
/* Step 3.5 — DTC NVM mirror init (REQ-DTC-NVM-01) */
status = dtc_mirror_init();
/* ... soft-degrade: non-fatal if NVM not ready at first boot ... */

/* Step 5.5 — Restore DTC status bytes from NVM (REQ-DTC-NVM-01) */
uds_status_t mirror_rc = dtc_mirror_load();
```

The NVM mirror (`config/dtc_mirror.c`) serialises all registered DTC status bytes into a single Zephyr NVS record. On boot, `dtc_mirror_load()` restores those bytes into the live DTC database before any diagnostic communication begins. `dtc_mirror_flush_all()` is called from `zephyr_port_nvm_flush()` before every ECU reset (SID 0x11). [EDS#632] Between resets, a change of ConfirmedDTC or TestFailedSinceLastClear made by a monitor (`dtc_database_set_status()`) is written by `uds_server_tick_1ms()` within `DTC_MIRROR_FLUSH_INTERVAL_MS` (default 1000 ms), so a power loss, watchdog reset or reset pin loses at most the changes of that window. `config/dtc_mirror.h` ("WHAT IS GUARANTEED") states the exact terms.

[EDS#388] Snapshot and extended-data records (`config/dtc_data_store.c`) are written by the same flush, before the
status mirror, so they survive exactly as far as the status does, and a power loss between the two keys never shows
a cleared status with old records. They are diagnostic data: the capture runs in the application monitor's thread
after the monitor has decided, reads the snapshot DIDs without the DTC lock, and stores nothing for a DID whose
`read_cb` fails. testFailed (and so a snapshot) must not drive a failsafe reaction (ISO 14229-1:2026 Annex D.2); the
application keeps its failsafe on its own monitor status.

### Boot-time soft-degrade (first boot / flash erase)

If NVM is not ready at boot (e.g. first boot after flash erase), `dtc_mirror_load()` returns `UDS_STATUS_ERR_NOT_INITIALIZED`. This is treated as non-fatal — the ECU starts with all DTC status bytes cleared, which is the correct and expected behaviour after a full flash cycle. No safety-relevant fault history existed before the flash; none is lost.

### Mid-operation NVM failure (REQ-DTC-NVM-02)

If the NVM subsystem becomes permanently unavailable after a successful boot — for example, due to flash wear-out, a hardware fault, or NVS sector exhaustion — the following behaviour applies:

| Operation | NVM unavailable behaviour | Safety consequence |
|---|---|---|
| `dtc_mirror_save_one()` (status change) | Returns `UDS_STATUS_ERR_PLATFORM`; RAM status byte already updated | DTC status is current in RAM; NVM copy may be stale after next reset |
| `dtc_mirror_flush_all()` (before reset) | Returns `UDS_STATUS_ERR_PLATFORM`; ECU reset proceeds | DTC history since last successful flush is lost after reset |
| `dtc_mirror_load()` (next boot) | Loads last successfully written mirror; stale entries may be present | RAM reflects last persisted state, not state at time of NVM failure |
| Diagnostic communication (SID 0x19, 0x14) | RAM-based DTC table remains fully operational | No impact on diagnostic protocol behaviour |

**The ECU never enters an unsafe state due to NVM failure.** Diagnostic communication continues using the RAM-based DTC table. The safety consequence is limited to potential loss of DTC status history accumulated since the last successful NVM flush — which is bounded by the interval between `dtc_mirror_flush_all()` calls (i.e. between ECU resets or SID 0x14 invocations).

**Integration assumption:** The platform NVM implementation shall set `nvm_store_is_ready()` to false when the NVM subsystem is permanently degraded, so that the DTC mirror degrades gracefully rather than attempting writes to a faulty device. This assumption is documented in Section 10 (Safety Boundaries and Assumptions).

**Residual risk:** If NVM becomes unavailable without `nvm_store_is_ready()` returning false (i.e. the platform NVM driver silently discards writes), the DTC mirror will silently fail to persist status updates. This residual risk shall be mitigated by the integrator through NVM driver qualification and write verification at the platform layer.


## 9. Generated Safety Code

The safety wrapper files are produced entirely by the code generator and must not be edited manually:

| File | Content |
|---|---|
| `generated/did_safety_wrappers.c` | 5-step wrapper implementations for all DIDs |
| `generated/did_safety_wrappers.h` | Wrapper function prototypes |
| `generated/safety_config.h` | ASIL-B `_Static_assert` guards + version |

The generator guarantees:

- Every DID in the YAML has exactly one read wrapper and, if writable, one write wrapper
- The security level encoded in each write wrapper matches `write_security_level` in the YAML exactly
- `GEN_SAFETY_DID_COUNT` equals `GEN_DID_COUNT` — verified by CI at build time

`uds_safety_self_test()` in `core/uds_safety.c` exercises all seven REQ-SAFE-* check categories with known-good and known-bad inputs. It is designed to be called once at ECU startup (ISO 26262-6 §9.4.3 pre-start check guidance). If any category fails self-test, the ECU must not enter a diagnostic session.

---

## 10. Safety Boundaries and Assumptions

The EDS safety model makes the following assumptions about the integration environment. The ASIL-B properties of the stack hold only when these assumptions are satisfied:

| Assumption | Consequence of violation |
|---|---|
| Application DID/routine callbacks do not bypass the safety wrapper | Wrapper enforcement is circumvented; safety chain broken |
| The CAN transport layer correctly delivers frames in order | ISO-TP reassembly may produce corrupted PDUs |
| The platform TRNG provides adequate entropy | Seed predictability; replay attack surface opens |
| AES keys are provisioned with genuine OEM key material | Security access can be brute-forced with placeholder keys |
| `uds_generated_init()` is called before any UDS traffic is processed | Uninitialised state; undefined behaviour |
| `io_control_cb` puts a safety-relevant output back into a state the application keeps safe when called with `returnControlToECU` (0x00): EDS calls it itself, without a request, for every DID under tester control when the session returns to default (`10 01`, S3Server timeout, disconnect) or on ECUReset, and, for a DID whose 0x2F access needs a security level, on a change between two non-default sessions (EDS#654), and for a DID that a new session or a newly unlocked security level no longer allows 0x2F on (EDS#731); EDS clears its own record whatever the callback returns, and a refusal is only counted and notified. While the application holds an output in a safe state it may still refuse a tester's 0x00 to 0x03 requests with `UDS_STATUS_ERR_CONDITIONS_NOT_MET` (NRC 0x22) | A tester takes the output out of the safe state with a request the callback should have refused, or the output stays out of its safe state after the session ended because the callback refused and EDS no longer tracks the control |
| NVM is not externally modified after `dtc_mirror_load()` | DTC status bytes become inconsistent |
| The platform NVM driver sets `nvm_store_is_ready()` to false when NVM is permanently degraded | DTC mirror silently discards writes; fault history lost without detection (residual risk — mitigate via NVM driver qualification) |

These assumptions are documented in the Safety Manual (EDS-SM-001; the revision delivered is listed in the package's `CUSTOMER_NOTICE.md`), available to Professional tier licensees at **https://xaloqi.com**.

### DFU Firmware Authenticity and Anti-Rollback Boundary ([#232](https://github.com/Xaloqi/EDS/issues/232))

EDS's `0x34`/`0x36`/`0x37` DFU transport provides a CRC-32 (all platforms)
and, in the two MCUboot examples (Zephyr `safeboot_ecu`, FreeRTOS
`safeboot_freertos_ecu` on `nucleo_h743zi`), a SHA-256 digest check
(`platform/uds_mcuboot_image_policy.c`, #277, #319) between the streamed
image and its own embedded digest TLV. **This is a transport-integrity check,
not a firmware-authenticity check** — it proves the received bytes are
self-consistent, not that they came from a trusted source or were not
maliciously crafted.

| Guarantee | Zephyr (`safeboot_ecu`) | FreeRTOS (`safeboot_freertos_ecu`) |
|---|---|---|
| Transfer integrity (corruption/truncation) | CRC-32 + SHA-256 digest match | `nucleo_h743zi`: CRC-32 + SHA-256 digest match (same policy); `qemu_cortex_m4`: CRC-32 readback only |
| Cryptographic authenticity | Delegated to MCUboot's RSA-2048-PSS signature check — **only if** the integrator built MCUboot with `CONFIG_BOOT_SIGNATURE_TYPE_RSA=y` and a real key (`examples/safeboot_ecu/README.md` step 1) | `nucleo_h743zi`: the same, MCUboot built from the pinned workspace (`examples/safeboot_freertos_ecu/README.md`, #319); `qemu_cortex_m4`: not provided, no bootloader |
| Anti-rollback / downgrade protection | `CONFIG_MCUBOOT_DOWNGRADE_PREVENTION` (SW-based, enabled by default in step 1) — MCUboot refuses to swap in an image whose version does not exceed the running one. Verified on NUCLEO-H753ZI hardware: a downgrade attempt was refused (primary slot unchanged) and a genuine upgrade still swapped correctly. Residual: version-number based, not a tamper-proof counter; a hardware monotonic counter (`CONFIG_MCUBOOT_HW_DOWNGRADE_PREVENTION`) is available in MCUboot but needs a counter backend this SoC doesn't have wired up | `nucleo_h743zi`: the same MCUboot option and the same residual limits; built and signed in CI, not yet run on hardware (#319 bench). `qemu_cortex_m4`: not provided |

Nothing in EDS fails closed if the Zephyr integrator's MCUboot build omits
the signature flag or uses a test key — the DFU sequence completes exactly
as it would with real signing configured, with no runtime indication that
authenticity is unenforced. This is a deliberate integration boundary, not a
roadmap item to close by EDS becoming a bootloader itself: cryptographic
trust decisions belong to the platform bootloader (MCUboot in both
examples; any other bootloader is the integrator's own choice), and EDS's own checks are limited to
proving the transferred image is internally consistent. See
`examples/safeboot_ecu/README.md`'s "Security boundary" section for the
integrator-facing detail.

---

## 11. MISRA C:2012 Alignment

The production codebase (`core/`, `transport/`, `config/`, `generated/`) is analysed against MISRA C:2012 in CI via `misra_analysis.py` with cppcheck. The CI static-analysis job (pinned to cppcheck 2.19.0; it fails on any other version) enforces zero open violations (cppcheck 2.19.0 MISRA C:2012 addon) — any new finding requires a documented deviation entry in the MISRA Deviation Log (Professional tier — xaloqi.com) before CI will pass.

Key design choices that eliminate common MISRA violations:

- No dynamic memory allocation (`malloc`/`free` never called)
- No recursion (all state machines use explicit state variables)
- All functions return `uds_status_t`; no `void` functions on safety paths
- All inputs validated before use
- No unreachable code except deliberate `break` after `sys_reboot()` (documented as DEV-MULT-01)

---

## 12. ISO 26262 Work Products

Current status of ISO 26262-6:2018 Part 6 work products:

| Work product | Status | Location |
|---|---|---|
| Software safety requirements (ASIL-B) | Present | `EDS_Requirements_Traceability_Matrix.csv` — included in Professional tier safety package |
| Software architectural design | Present | `docs/ARCHITECTURE.md`, this document |
| MISRA C:2012 deviation log | Complete | the MISRA Deviation Log (Professional tier — xaloqi.com) (every deviation justified, 0 open violations (cppcheck 2.19.0 MISRA C:2012 addon) — counts in the log itself) |
| Unit testing (ISO 26262-6 Table 10) | Present | every module under `tests/unit_runnable/`, run by `build_tests.sh` |
| Integration testing | Present | Firmware harness (68 tests) + generated pytest suite |
| Safety manual | Complete | EDS-SM-001 — delivered to Professional tier licensees via xaloqi.com (revision in `CUSTOMER_NOTICE.md`) |
| Requirements traceability matrix | Present | `EDS_Requirements_Traceability_Matrix.csv` (Professional tier); the CSV is the only home for its counts and coverage; revision history in §12.1 |

**Present (Professional tier):**

- HARA (EDS-HARA-001) — component-level hazard analysis, 6 hazard events, ASIL decomposition per ISO 26262-9
- Tool Qualification Argument (EDS-TQA-001) — codegen.py classified TCL1 per ISO 26262-8 §11; the Zephyr cross-compiler classified TCL2 (§2.3)
- Safety Manual (EDS-SM-001) — peer reviewed
- Requirements Traceability Matrix — every requirement with its ASIL, implementation, tests and coverage status (COVERED or PARTIAL); the CSV is the source of truth for its counts

**Remaining gaps before formal ASIL-B claim:**

- Independent third-party safety assessment (not required for customer evaluation)

**Closed:**

- ~~WCET analysis on cross-compiled Cortex-M7 binary at -Os~~ — done on real
  NUCLEO-H753ZI hardware (issue #31), not the simulator: `docs/PERFORMANCE.md`.
  Every measured path (UDS server dispatch, ISO-TP multi-frame reassembly,
  DoIP diagnostic message forwarding) stays inside the reference
  configuration's P2 timing budget by at least ~20x; the report is explicit
  that this is an empirically observed maximum over large trial counts plus
  a structural (provably-O(N), no recursion, no dynamic allocation) argument
  for extrapolating to a larger DID/DTC table, not a formally proven bound —
  see `docs/PERFORMANCE.md` §7 for exactly what is and is not claimed.

### 12.1 Revision history of the Requirements Traceability Matrix (EDS-RTM-001)

The matrix is a CSV with no room for a revision record, so its history is kept
here. Revisions before 2026-10-15 are recorded only in version control. This file
is the single home of the safety model; the copy that used to live in the
Professional safety repository was retired (EDS-Safety#34).

| Date | Change |
|---|---|
| 2026-10-15 | All 30 rows checked against the shipped code. 8 corrected (REQ-DL-001, REQ-FLASH-003, REQ-TP-001, REQ-SESS-001, REQ-TIMING-001/002, REQ-WDT-001, stale paths). REQ-TIMING-001 set to PARTIAL. |
| 2026-10-15 | Standard citations verified against the licensed ISO 14229-1:2026 and ISO 15765-2:2024 texts and corrected (the TP rows previously cited the 2016 edition; several clause numbers pointed at other services). REQ-DL-002 restated to ISO's NRC 0x24 and set to OPEN until the implementation follows. REQ-SESS-002 reattributes the 5000 ms S3server value to ISO 14229-2. REQ-TP-002 widened beyond Classic CAN. Six requirements already used in the source added: REQ-IMGPOL-001..004, REQ-DL-SEQ, REQ-TP-PAD-001. ISO 14229-2 and ISO 26262-6 references are not reviewed against licensed text and say so where relevant. |
| 2026-10-15 | REQ-DL-002 OPEN → COVERED: EDS now answers NRC 0x24 for an incomplete transfer (EDS PR #460), verified by test and on hardware. REQ-DL-003 extended: every session transition aborts any transfer, the counterpart of refusing a RequestDownload during a download (ISO 14229-1:2026 Table 444). |
| 2026-10-30 | REQ-FLASH-003 restated: the readback may happen per block during TransferData (flash ops `verify_step_cb`), with a mismatching block refused there and the read-back region's CRC-32 compared at RequestTransferExit; otherwise `flash_verify_cb` at RequestTransferExit as before (EDS#543). Test references extended. |

---

## 13. Safety Testing

### Unit Tests

The following test modules specifically target safety-critical paths:

| Test file | Covers |
|---|---|
| `test_uds_safety.c` | All 7 REQ-SAFE-* categories; `uds_safety_self_test()` [TC-SAFE-LIFE-001] [REQ-SAFE-005] |
| `test_did_safety_wrappers.c` | Full 5-step chain; all NRC paths for each step |
| `test_uds_security.c` | Seed/key state machine; lockout counter; replay protection |
| `test_uds_session.c` | Session state machine; S3server timeout |
| `test_phase5_replay_protection.c` | Sequence counter; replay detection |
| `test_dtc_mirror.c` | NVM init/load/save/flush; TC-MIRROR-021/022/023 power-cycle integration |
| `test_service_0x27.c` | SecurityAccess protocol; defence-in-depth double-check |
| `test_service_0x34/36/37.c` | DFU session gate; block counter wrap; CRC-32 verify |
| `test_service_0x36_block_verify.c` | Per-block readback: a corrupted flash write refused at its 0x36; read-back region CRC-32 at 0x37 (REQ-FLASH-003) |

### Integration and Firmware Tests

- **68 harness integration tests** (Professional tier — requires `harness/` sources, absent by design from a Developer-tier checkout, which reports BLOCKED per ADR-005 rather than a pass) validate the compiled C stack including AES-CMAC key derivation, session state machine, DID safety enforcement, and RoutineControl dispatch
- **Generated simulator tests** cover every YAML-configured DID and routine with session and security gate NRCs
- **CI gate**: any open MISRA violation or failing safety test blocks merge
