// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/uds_services/services.h
 *
 * PURPOSE: Service handler registration table and shared service utilities.
 *          Provides the canonical service entry table used to initialize
 *          the UDS server, and declares shared helpers used across
 *          individual service implementation files.
 *
 * SAFETY  : Safety-relevant — service table gates all diagnostic access.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#ifndef UDS_SERVICES_H
#define UDS_SERVICES_H

#include "uds_types.h"
#include "uds_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * Service handler declarations
 *
 * Each service_0xXX.c file implements one of these functions.
 * All functions conform to the uds_service_handler_fn prototype.
 * -------------------------------------------------------------------------- */

/**
 * @brief Handler for SID 0x10 — DiagnosticSessionControl.
 *
 * Validates and executes session transitions.
 * SAFETY: Session transitions can expose higher-privilege services.
 */
uds_status_t uds_service_0x10_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x11 — ECUReset.
 *
 * Triggers controlled ECU reset after preparing NVM and peripherals.
 * SAFETY: Must coordinate with safety monitor before asserting reset.
 */
uds_status_t uds_service_0x11_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x22 — ReadDataByIdentifier.
 *
 * Returns data associated with one or more DIDs from the DID database.
 * SAFETY: DID read access must be gated by session and security level.
 */
uds_status_t uds_service_0x22_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x2A — ReadDataByPeriodicIdentifier.
 *
 * Registers or removes periodic subscriptions for 0xF2xx DID push.
 * Periodic frames are transmitted asynchronously by the main poll loop.
 * SESSION: Non-default session required (Extended or Programming).
 */
uds_status_t uds_service_0x2A_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x27 — SecurityAccess.
 *
 * Orchestrates seed/key exchange for security level unlocking.
 * SAFETY: Safety-critical. Incorrect implementation may grant unauthorized access.
 */
uds_status_t uds_service_0x27_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief [EDS#52 A3] Handler for SID 0x29 — Authentication (APCE
 *        unidirectional). Compiled and registered only when
 *        EDS_AUTH_ENABLED (CONFIG_EDS_AUTH); see core/eds_auth.h.
 */
uds_status_t uds_service_0x29_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief [EDS#828] Handler for SID 0x86 — ResponseOnEvent, onDTCStatusChange
 *        only. Compiled and registered only when EDS_ROE_ENABLED
 *        (CONFIG_EDS_ROE); see core/uds_roe.h.
 */
uds_status_t uds_service_0x86_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x3E — TesterPresent.
 *
 * Resets the S3server session timeout timer.
 */
uds_status_t uds_service_0x3E_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x2E — WriteDataByIdentifier.
 *
 * Writes a data record to a 16-bit DID, enforcing session and security
 * gating via the ASIL-B did_safe_write_*() wrappers.
 *
 * SAFETY: Write operations can modify calibration and configuration data.
 *         Security-level check is mandatory before any write callback.
 */
uds_status_t uds_service_0x2E_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x2F — InputOutputControlByIdentifier.
 *
 * Controls ECU actuators and I/O for EOL production test, bench
 * verification, and field diagnostics. inputOutputControlParameter
 * selects returnControlToECU (0x00), resetToDefault (0x01),
 * freezeCurrentState (0x02), or shortTermAdjustment (0x03).
 *
 * SAFETY: IO control modifies physical actuator state. returnControlToECU
 *         (0x00) must always restore ECU autonomous operation regardless of
 *         prior commands. Security-level check mandatory before callback.
 */
uds_status_t uds_service_0x2F_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x14 — ClearDiagnosticInformation.
 *
 * Clears all DTC status bytes for the requested group-of-DTC and persists
 * the cleared state to NVM via dtc_mirror_clear_all().
 *
 * Available in all sessions.
 */
uds_status_t uds_service_0x14_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x19 — ReadDTCInformation.
 *
 * Provides the complete fault-reading interface. Supports sub-functions:
 *   0x01 reportNumberOfDTCByStatusMask
 *   0x02 reportDTCByStatusMask
 *   0x03 reportDTCSnapshotIdentification (empty list)
 *   0x04 reportDTCSnapshotRecordByDTCNumber (no freeze-frame data)
 *   0x06 reportDTCExtDataRecordByDTCNumber (no extended data)
 *   0x0A reportSupportedDTCs
 *
 * Available in all sessions.
 */
uds_status_t uds_service_0x19_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x28 — CommunicationControl.
 *
 * Controls enabling/disabling of ECU communication messages.
 * Requires Extended or Programming session.
 *
 * SAFETY: Disabling communication affects network management.
 */
uds_status_t uds_service_0x28_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x31 — RoutineControl.
 *
 * Executes ECU-defined routines (self-test, flash erase, calibration reset,
 * actuator activation). Sub-functions: 0x01 startRoutine, 0x02 stopRoutine,
 * 0x03 requestRoutineResults.
 *
 * SAFETY: Routines can modify ECU state. Session and security level
 *         are validated before any callback is invoked.
 */
uds_status_t uds_service_0x31_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x85 — ControlDTCSetting.
 *
 * Enables or disables DTC fault detection.
 * Requires Extended or Programming session.
 *
 * SAFETY: Suppresses safety fault recording when DTC setting is OFF.
 */
uds_status_t uds_service_0x85_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x23 — ReadMemoryByAddress.
 *
 * Reads from an arbitrary ECU memory address validated against the readable
 * flash memory map.  No DFU transfer state machine — single-request read.
 *
 * SESSION:  Programming session required.
 * SECURITY: Level 1 unlock required (enforced by ACL table).
 *
 * SAFETY: REQ-FLASH-003: readable memory map enforcement is the ASIL-B gate.
 */
uds_status_t uds_service_0x23_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x3D — WriteMemoryByAddress.
 *
 * Writes to an arbitrary ECU memory address validated against the writable
 * flash memory map.  No DFU transfer state machine — single-request write.
 *
 * SESSION:  Programming session required.
 * SECURITY: Level 1 unlock required (enforced by ACL table).
 *
 * SAFETY: REQ-FLASH-002: writable memory map enforcement is the ASIL-B gate.
 *         Without it this service is a raw memory write backdoor.
 */
uds_status_t uds_service_0x3D_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x34 — RequestDownload.
 *
 * Opens a firmware download transfer session.  Validates dataFormatIdentifier,
 * parses addressAndLengthFormatIdentifier, validates the target memory range
 * against the registered flash memory map, erases the target region, and
 * initialises the transfer state machine.
 *
 * SESSION:  Programming session required.
 * SECURITY: Level 1 unlock required (enforced by ACL table).
 *
 * SAFETY: The first step of the DFU sequence (0x34 → 0x36 → 0x37).
 *         Incorrect implementation may allow firmware injection.
 */
uds_status_t uds_service_0x34_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief [#312] Drive a chunked erase forward by one increment, if one is
 *        pending.
 *
 * Call once per poll-loop iteration (the application's 1 ms tick), the same
 * way uds_periodic_pop_due() is drained — see
 * examples/safeboot_ecu/src/main.c. No-op (returns false, out_frame
 * untouched) when no erase is pending, e.g. on every platform whose
 * uds_flash_ops_t leaves erase_step_cb NULL.
 *
 * When an erase IS pending, this call erases one bounded increment (a
 * single ops->erase_step_cb() call, which may itself block for that
 * platform's own worst-case per-increment time) and always populates
 * out_frame with something to transmit: NRC 0x78
 * (requestCorrectlyReceived-ResponsePending) if more remains, the final
 * [0x74] RequestDownload positive response once the whole region is
 * erased, or a negative response if erase_step_cb fails.
 *
 * @param[out] out_frame  Populated with the frame to transmit when this
 *                        function returns true. Untouched when it returns
 *                        false.
 *
 * @return true if out_frame was populated and must be transmitted.
 * @return false if no erase is pending (nothing to do this tick).
 *
 * @note [EDS#435] Restarts the S3server timer each time it returns true (every
 *       0x78 and the final response), so a long erase can't run the session
 *       out. Call it under the same lock as uds_server_process_request().
 *
 * @deprecated [EDS#282] Use uds_server_poll() and uds_server_frame_sent(),
 *       which drive every response-pending job, keep an unsent frame for
 *       you, and enforce the keepalive and the cap. This shim keeps its
 *       one-frame-per-call behaviour for one release; do not call both.
 */
bool uds_service_0x34_pending_tick(uds_msg_buf_t *out_frame);

/**
 * @brief [EDS#442] Abort any transfer (download, upload, or pending chunked
 *        erase) and return the transfer state machine to IDLE.
 *
 * Called on every session transition (DiagnosticSessionControl, S3 timeout,
 * DoIP disconnect): ISO 14229-1:2026 §9.2.1 re-initialises the session, and
 * a download belongs to it. Without this, refusing a 0x34 during a download
 * (Table 444, NRC 0x22) would let a transfer abandoned by a lost tester block
 * every later download until ECUReset. Notifies the image policy if a
 * transfer was in progress. Safe to call when idle.
 */
void uds_service_0x34_abort_transfer(void);

/**
 * @brief Handler for SID 0x35 — RequestUpload.
 *
 * Opens an upload transfer session for ECU-to-tester data readback.
 * Validates dataFormatIdentifier, parses addressAndLengthFormatIdentifier,
 * validates the target memory range, checks that read_cb is registered, and
 * initialises the transfer state machine in upload direction.
 * Does NOT call erase_cb — upload is read-only.
 *
 * SESSION:  Programming session required.
 * SECURITY: Level 1 unlock required (enforced by ACL table).
 *           Upload exposes raw ECU memory — same access risk as download.
 */
uds_status_t uds_service_0x35_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/**
 * @brief Handler for SID 0x36 — TransferData.
 *
 * Receives firmware image blocks from the tester.  Validates the block
 * sequence counter (wraps 0x01–0xFF), accumulates data in the write buffer,
 * flushes full chunks via flash_write_cb, and updates the running CRC-32.
 *
 * SESSION:  Programming session required (enforced by ACL table).
 * SECURITY: Active transfer (initiated by 0x34) required.
 *
 * SAFETY: Block counter sequence strictly enforced; rolls over 0xFF→0x00 (ISO 14229-1).
 */
uds_status_t uds_service_0x36_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

struct uds_transfer_ctx;
struct uds_flash_ops;

/**
 * @brief Write the accumulated download bytes to flash and read them back.
 *
 * Shared by 0x36 (full chunks) and 0x37 (the last, partial chunk) so both
 * flushes take the same path [EDS#543]. Calls write_cb for write_buf; when
 * the flash ops register verify_step_cb, reads the same range back and
 * refuses it if the running CRC-32 of the readback no longer matches the
 * running CRC-32 of the flushed bytes. Does nothing when write_buf is empty.
 *
 * @return UDS_STATUS_OK on success.
 * @return UDS_STATUS_ERR_PLATFORM on a write or readback failure, or a
 *         readback mismatch (NRC 0x72 at the caller).
 */
uds_status_t uds_service_0x36_flush(struct uds_transfer_ctx    *tctx,
                                    const struct uds_flash_ops *ops);

/**
 * @brief Handler for SID 0x37 — RequestTransferExit.
 *
 * Terminates an active firmware download.  Flushes remaining write buffer,
 * optionally validates a CRC-32 record, checks the read-back CRC-32 (per
 * block during 0x36, or flash_verify_cb here), and resets
 * the transfer state machine to IDLE.
 *
 * SESSION:  Programming session required (enforced by ACL table).
 * SECURITY: Active transfer (initiated by 0x34) required.
 *
 * SAFETY: bytes_remaining must equal 0 (incomplete transfer rejected NRC 0x31).
 */
uds_status_t uds_service_0x37_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp
);

/* --------------------------------------------------------------------------
 * Canonical service registration table
 *
 * This table is passed to uds_server_init() via uds_server_cfg_t.
 * It must remain in scope for the lifetime of the server instance.
 * -------------------------------------------------------------------------- */

/**
 * @brief Number of services registered in g_uds_service_table[].
 */
#if EDS_AUTH_ENABLED && EDS_ROE_ENABLED
#define UDS_SERVICE_TABLE_COUNT (21U)   /* + SID 0x29 and SID 0x86 */
#elif EDS_AUTH_ENABLED
#define UDS_SERVICE_TABLE_COUNT (20U)   /* [EDS#52 A3] + SID 0x29 */
#elif EDS_ROE_ENABLED
#define UDS_SERVICE_TABLE_COUNT (20U)   /* [EDS#828] + SID 0x86 */
#else
#define UDS_SERVICE_TABLE_COUNT (19U)
#endif

/**
 * @brief Canonical UDS service registration table.
 *
 * Defined in services.c (or directly in service_0x10.c for single-TU builds).
 * Extern declaration only — do not define here.
 */
extern const uds_service_entry_t g_uds_service_table[UDS_SERVICE_TABLE_COUNT];

/* --------------------------------------------------------------------------
 * Shared service utility API
 * -------------------------------------------------------------------------- */

/**
 * @brief Validate minimum request length for a given service.
 *
 * @param[in] req         Request buffer to check.
 * @param[in] min_length  Minimum required length in bytes (including SID).
 *
 * @return UDS_STATUS_OK if req->length >= min_length.
 * @return UDS_STATUS_ERR_INVALID_PARAM if request is too short.
 * @return UDS_STATUS_ERR_NULL_PTR if req is NULL.
 */
uds_status_t uds_service_validate_length(
    const uds_msg_buf_t *req,
    uint16_t             min_length
);

/**
 * @brief Write a positive response SID byte to the response buffer.
 *
 * Sets resp->data[0] = service_id + UDS_SID_POSITIVE_RESPONSE_OFFSET.
 *
 * @param[in]  service_id  Original request SID.
 * @param[out] resp        Response buffer to populate.
 *
 * @return UDS_STATUS_OK on success.
 * @return UDS_STATUS_ERR_NULL_PTR if resp is NULL.
 */
uds_status_t uds_service_write_pos_sid(
    uint8_t        service_id,
    uds_msg_buf_t *resp
);

#ifdef __cplusplus
}
#endif

#endif /* UDS_SERVICES_H */
