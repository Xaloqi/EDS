// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/uds_services/service_0x19.c
 *
 * PURPOSE: SID 0x19 — ReadDTCInformation service handler.
 *
 * ISO 14229-1:2026 §11.3 — ReadDTCInformation
 *
 * This is the most complex UDS service — it provides the complete fault-reading
 * interface used by every OEM diagnostic tool and EOL tester.
 *
 * IMPLEMENTED SUB-FUNCTIONS:
 *
 *   0x01 — reportNumberOfDTCByStatusMask
 *     Request : [0x19, 0x01, statusMask]
 *     Response: [0x59, 0x01, availabilityMask, fmtID, countHB, countLB]
 *     Returns the count of DTCs whose (status_byte & statusMask) != 0.
 *
 *   0x02 — reportDTCByStatusMask
 *     Request : [0x19, 0x02, statusMask]
 *     Response: [0x59, 0x02, availabilityMask, {dtc3B, statusByte}...]
 *     Returns a list of all matching DTCs with their current status bytes.
 *
 *   0x03 — reportDTCSnapshotIdentification [EDS#388]
 *     Request : [0x19, 0x03]
 *     Response: [0x59, 0x03, {dtc3B, snapshotRecordNumber}...]
 *
 *   0x04 — reportDTCSnapshotRecordByDTCNumber [EDS#388]
 *     Request : [0x19, 0x04, dtcHB, dtcMB, dtcLB, snapshotRecordNumber]
 *     Response: [0x59, 0x04, dtc3B, statusByte,
 *                {recordNumber, numberOfIdentifiers, {DID, data}...}...]
 *
 *   0x05 — reportDTCStoredDataByRecordNumber [EDS#734]
 *     Request : [0x19, 0x05, DTCStoredDataRecordNumber]
 *     Response: [0x59, 0x05, {recordNumber, dtc3B, statusByte,
 *                numberOfIdentifiers, {DID, data}...}...]
 *     Stored-data records are their own number space (§11.3.1.5 note 1,
 *     §11.3.1.6), kept in the third pool of config/dtc_data_store.c.
 *     Compiled in only with EDS_DTC_STORED_DATA_POOL_BYTES > 0 and served
 *     only when the layout has stored-data records; otherwise NRC 0x12, as
 *     before.
 *
 *   0x06 — reportDTCExtDataRecordByDTCNumber [EDS#388]
 *     Request : [0x19, 0x06, dtcHB, dtcMB, dtcLB, extDataRecordNumber]
 *     Response: [0x59, 0x06, dtc3B, statusByte, {recordNumber, data}...]
 *
 *     The records come from config/dtc_data_store.c: captured at testFailed
 *     0 -> 1, cleared by 0x14, persisted with the DTC mirror. Without a
 *     layout (the default: no pool) 0x03 lists nothing and 0x04/0x06 answer
 *     record 0xFF with the DTCAndStatusRecord alone and any other number
 *     with NRC 0x31, as before.
 *
 *   0x07 — reportNumberOfDTCBySeverityMaskRecord [EDS#145]
 *     Request : [0x19, 0x07, DTCSeverityMask, DTCStatusMask]
 *     Response: [0x59, 0x07, availabilityMask, fmtID, countHB, countLB]
 *
 *   0x08 — reportDTCBySeverityMaskRecord [EDS#145]
 *     Request : [0x19, 0x08, DTCSeverityMask, DTCStatusMask]
 *     Response: [0x59, 0x08, availabilityMask,
 *                {severity, functionalUnit, dtc3B, statusByte}...]
 *
 *   0x09 — reportSeverityInformationOfDTC [EDS#145]
 *     Request : [0x19, 0x09, dtcHB, dtcMB, dtcLB]
 *     Response: [0x59, 0x09, availabilityMask,
 *                severity, functionalUnit, dtc3B, statusByte]
 *
 *   0x0A — reportSupportedDTCs
 *     Request : [0x19, 0x0A]
 *     Response: [0x59, 0x0A, availabilityMask, {dtc3B, statusByte}...]
 *     Returns all registered DTCs regardless of status.
 *
 *   0x0B/0x0C/0x0D/0x0E — reportFirstTestFailedDTC, reportFirstConfirmedDTC,
 *     reportMostRecentTestFailedDTC, reportMostRecentConfirmedDTC [EDS#145]
 *     Request : [0x19, subFn]
 *     Response: [0x59, subFn, availabilityMask, {dtc3B, statusByte}?]
 *     The record is kept by config/dtc_database.c (dtc_record_t) and
 *     persisted to NVM with the status mirror.
 *
 *   0x14 — reportDTCFaultDetectionCounter (ISO 14229-1:2026 §11.3.1.14, Table 317)
 *     Request : [0x19, 0x14]
 *     Response: [0x59, 0x14, {dtc3B, faultDetectionCounter}...]
 *     Returns pre-confirmed (testFailed==0) DTCs with counter < 0xFF.
 *     No DTCStatusAvailabilityMask byte in this response.
 *
 *   0x15 — reportDTCWithPermanentStatus (ISO 14229-1:2026 §11.3.1.15)
 *     Request : [0x19, 0x15]
 *     Response: [0x59, 0x15, availabilityMask, {dtc3B, statusByte}...]
 *     Returns DTCs marked permanent (is_permanent == true).
 *   0x16 — reportDTCExtDataRecordByRecordNumber [EDS#145]
 *     Request : [0x19, 0x16, recordNumber (0x00-0xEF)]
 *     Response: [0x59, 0x16, recordNumber, {dtc3B, statusByte, data}...]
 *
 *   0x1A — reportSupportedDTCExtDataRecord [EDS#145]
 *     Request : [0x19, 0x1A, recordNumber (0x01-0xFD)]
 *     Response: [0x59, 0x1A, availabilityMask, {recordNumber, {dtc3B, statusByte}...}?]
 *
 *     0x16 and 0x1A are served only when the store layout has extended-data
 *     records; otherwise NRC 0x12, as before.
 *
 *   0x55 — reportWWHOBDDTCWithPermanentStatus (ISO 14229-1:2026 §11.3.1.22,
 *          request Table 315, response Table 333, NRC Table 336) [EDS#602]
 *     Request : [0x19, 0x55, FunctionalGroupIdentifier]
 *     Response: [0x59, 0x55, FunctionalGroupIdentifier, availabilityMask,
 *                DTCFormatIdentifier, {dtc3B, statusByte}...]
 *     Same selection as 0x15 (is_permanent), for the one ECU-wide group set by
 *     dtc_database_set_functional_group(); any other group is NRC 0x31. With no
 *     group set the sub-function is not supported (NRC 0x12). §11.3.1.15 says
 *     0x55 replaces 0x15 in the future; 0x15 stays for existing testers.
 *
 * DTC FORMAT IN RESPONSES (ISO 14229-1 §D.2):
 *   [DTC_HB, DTC_MB, DTC_LB, statusByte] — 4 bytes per DTC
 *   DTC bytes are the 3 most-significant bytes of the 24-bit DTC code.
 *
 * STATUS AVAILABILITY MASK:
 *   Bit mask indicating which DTC status bits this ECU supports.
 *   This implementation supports all 8 bits (0xFF).
 *
 * DTC FORMAT IDENTIFIER:
 *   0x01 = ISO 14229-1 DTC format (used in reportNumberOfDTC response).
 *
 * CITATIONS FOR 0x07-0x0E [EDS#145]: written against ISO 14229-1:2013 and
 * now cited with the 2026 edition's clause and table numbers (the founder's
 * 2026 check of 2026-12-09, January scoping note §5.1 A6; DTCSeverity Annex
 * D.3, §5.1 B1: unchanged in substance).
 *
 * SESSION REQUIREMENT (ISO 14229-1:2026 §9.2.1 Table 22):
 *   Available in all diagnostic sessions.
 *
 * SAFETY  : ASIL-B candidate. Returns safety-relevant fault data.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#include "services.h"
#include "uds_types.h"
#include "uds_server.h"
#include "dtc_database.h"
#include "dtc_data_store.h"   /* [EDS#388] snapshot / extended-data records */
#include "did_database.h"     /* [EDS#388] DID lengths for 0x04 */

#include <string.h>

/* --------------------------------------------------------------------------
 * Sub-function identifiers (ISO 14229-1:2026 §11.3.2.2 Table 317)
 * -------------------------------------------------------------------------- */
#define SVC_0x19_SUBFN_REPORT_NUM_BY_STATUS_MASK     (0x01U)
#define SVC_0x19_SUBFN_REPORT_DTC_BY_STATUS_MASK     (0x02U)
#define SVC_0x19_SUBFN_REPORT_DTC_SNAPSHOT_ID        (0x03U)
#define SVC_0x19_SUBFN_REPORT_DTC_SNAPSHOT_BY_DTC    (0x04U)
#define SVC_0x19_SUBFN_REPORT_STORED_DATA_BY_REC     (0x05U)   /* [EDS#734] */
#define SVC_0x19_SUBFN_REPORT_DTC_EXT_DATA_BY_DTC    (0x06U)
#define SVC_0x19_SUBFN_REPORT_NUM_BY_SEVERITY_MASK   (0x07U)
#define SVC_0x19_SUBFN_REPORT_DTC_BY_SEVERITY_MASK   (0x08U)
#define SVC_0x19_SUBFN_REPORT_SEVERITY_INFO_OF_DTC   (0x09U)
#define SVC_0x19_SUBFN_REPORT_SUPPORTED_DTCS         (0x0AU)
#define SVC_0x19_SUBFN_REPORT_FIRST_TEST_FAILED      (0x0BU)
#define SVC_0x19_SUBFN_REPORT_FIRST_CONFIRMED        (0x0CU)
#define SVC_0x19_SUBFN_REPORT_MOST_RECENT_TEST_FAILED (0x0DU)
#define SVC_0x19_SUBFN_REPORT_MOST_RECENT_CONFIRMED  (0x0EU)
#define SVC_0x19_SUBFN_REPORT_FAULT_DETECTION_CTR    (0x14U)
#define SVC_0x19_SUBFN_REPORT_DTC_PERMANENT_STATUS   (0x15U)
#define SVC_0x19_SUBFN_REPORT_EXT_DATA_BY_REC        (0x16U)
#define SVC_0x19_SUBFN_REPORT_SUPPORTED_EXT_DATA_REC (0x1AU)
#define SVC_0x19_SUBFN_REPORT_WWHOBD_DTC_PERMANENT    (0x55U)

/** suppressPosRspMsgIndicationBit mask for sub-function byte. */
#define SVC_0x19_SUPPRESS_BIT                         (0x80U)

/** Mask for actual sub-function value (bits 6..0). */
#define SVC_0x19_SUBFN_MASK                           (0x7FU)

/**
 * @brief DTCStatusAvailabilityMask: the status bits this ECU maintains.
 *
 * [EDS#451] Configurable (CONFIG_UDS_DTC_STATUS_AVAILABILITY_MASK, or
 * -DUDS_DTC_STATUS_AVAILABILITY_MASK=...) because only the integration knows
 * which bits its monitors maintain; default 0xFF (all eight). Request masks
 * are processed using only these bits (ISO 14229-1:2026 Table 318).
 */
#if !defined(UDS_DTC_STATUS_AVAILABILITY_MASK) && defined(CONFIG_UDS_DTC_STATUS_AVAILABILITY_MASK)
#define UDS_DTC_STATUS_AVAILABILITY_MASK  (CONFIG_UDS_DTC_STATUS_AVAILABILITY_MASK)
#endif
#ifndef UDS_DTC_STATUS_AVAILABILITY_MASK
#define UDS_DTC_STATUS_AVAILABILITY_MASK  (0xFFU)
#endif
#define SVC_0x19_STATUS_AVAILABILITY_MASK ((uint8_t)UDS_DTC_STATUS_AVAILABILITY_MASK)

/**
 * @brief DTC format identifier (ISO 14229-1:2026 §11.3.3.1 Table 319).
 * 0x01 = ISO 14229-1 DTC format.
 */
#define SVC_0x19_DTC_FORMAT_ISO14229                  (0x01U)

/**
 * @brief [EDS#602] SAE_J2012-DA_DTCFormat_04 (ISO 14229-1:2026 Tables 333, 335):
 * the 3-byte format for WWH-OBD. 0x55's response allows only this or the
 * J1939-73 format, and a server supports only one DTCFormatIdentifier, so an
 * ECU that declares a functional group reports this one everywhere.
 */
#define SVC_0x19_DTC_FORMAT_J2012_DA_04               (0x04U)

/** Bytes per DTC record in response: [dtcHB, dtcMB, dtcLB, statusByte]. */
#define SVC_0x19_BYTES_PER_DTC                        (4U)

/** [EDS#451] reportDTCFaultDetectionCounter reports DTCs whose signed counter
 *  is 1..126 (0x01..0x7E): ISO 14229-1:2026 Table 317 (0x14); +127 means
 *  "failed" and is not reported. */
#define SVC_0x19_FDC_MAX_PREFAILED                    (126)

/** [EDS#145] DTCFunctionalUnit: "implementation specific" (ISO 14229-1, the
 *  DTCAndSeverityRecord of the 0x08/0x09 response, 2026 Table 325). EDS has no per-DTC field for it yet, so
 *  every DTC reports 0x00. */
#define SVC_0x19_DTC_FUNCTIONAL_UNIT                  (0x00U)

/** [EDS#145] Bytes per DTCAndSeverityRecord: severity, FU, dtc3B, status. */
#define SVC_0x19_BYTES_PER_SEVERITY_RECORD            (6U)

/** [EDS#451] "All records" DTCSnapshot / DTCExtendedData record numbers. */
#define SVC_0x19_RECORD_ALL                           (0xFFU)

/** [EDS#145] Request ranges of 0x16 (0x00-0xEF) and 0x1A (0x01-0xFD),
 *  ISO 14229-1:2026, January scoping note §5.1 A2. */
#define SVC_0x19_0x16_RECORD_MAX                      (0xEFU)
#define SVC_0x19_0x1A_RECORD_MIN                      (0x01U)
#define SVC_0x19_0x1A_RECORD_MAX                      (0xFDU)

/* [EDS#451] Every implemented sub-function has a fixed request length
 * (ISO 14229-1:2026 Tables 302-308); a longer or shorter one is NRC 0x13.
 * uds_service_validate_length() is a minimum check only. */
static uds_status_t s_exact_len(const uds_msg_buf_t *req, uint16_t len)
{
    if (req == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    return (req->length == len) ? UDS_STATUS_OK : UDS_STATUS_ERR_INVALID_PARAM;
}

/* [EDS#602] The ECU's one DTCFormatIdentifier (Table 335): J2012-DA format 04
 * once a WWH-OBD functional group is declared, ISO 14229-1 format otherwise. */
static uint8_t s_dtc_format_id(void)
{
    uint8_t group;

    return (dtc_database_get_functional_group(&group) == UDS_STATUS_OK)
        ? (uint8_t)SVC_0x19_DTC_FORMAT_J2012_DA_04
        : (uint8_t)SVC_0x19_DTC_FORMAT_ISO14229;
}

/* --------------------------------------------------------------------------
 * Internal helpers
 * -------------------------------------------------------------------------- */

/**
 * @brief Append one DTC record to the response buffer.
 *
 * Writes [dtcHB, dtcMB, dtcLB, statusByte] at resp->data[resp->length]
 * and increments resp->length by 4.
 *
 * @return UDS_STATUS_OK on success.
 * @return UDS_STATUS_ERR_BUFFER_OVERFLOW if buffer capacity exceeded.
 */
static uds_status_t append_dtc_record(
    uds_msg_buf_t *resp,
    uint32_t       dtc_code,
    uint8_t        status_byte)
{
    if (((uint32_t)resp->length + (uint32_t)SVC_0x19_BYTES_PER_DTC)
            > (uint32_t)UDS_MAX_PAYLOAD_LEN) {
        return UDS_STATUS_ERR_BUFFER_OVERFLOW;
    }

    resp->data[resp->length]      = (uint8_t)((dtc_code >> 16U) & 0xFFU);
    resp->data[resp->length + 1U] = (uint8_t)((dtc_code >>  8U) & 0xFFU);
    resp->data[resp->length + 2U] = (uint8_t)( dtc_code         & 0xFFU);
    resp->data[resp->length + 3U] = status_byte;
    resp->length += (uint16_t)SVC_0x19_BYTES_PER_DTC;

    return UDS_STATUS_OK;
}

/* --------------------------------------------------------------------------
 * Sub-function handlers
 * -------------------------------------------------------------------------- */

/**
 * 0x01 — reportNumberOfDTCByStatusMask
 *
 * Request : [0x19, 0x01, statusMask]
 * Response: [0x59, 0x01, availabilityMask, formatID, countHB, countLB]
 */
static uds_status_t handle_report_num_by_status_mask(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t status;
    uint8_t      status_mask;
    uint16_t     count;

    /* [SID, subFn, statusMask] = 3 bytes minimum */
    status = s_exact_len(req, (uint16_t)3U);
    if (status != UDS_STATUS_OK) {
        return status;
    }

    status_mask = req->data[2];

    /* Only the bits this ECU supports are processed (Table 318). */
    status = dtc_database_count_by_status(
        (uint8_t)(status_mask & SVC_0x19_STATUS_AVAILABILITY_MASK), &count);
    if (status != UDS_STATUS_OK) {
        return UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    }

    /* Build response header */
    status = uds_service_write_pos_sid((uint8_t)UDS_SID_READ_DTC_INFO, resp);
    if (status != UDS_STATUS_OK) { return status; }

    resp->data[1] = (uint8_t)SVC_0x19_SUBFN_REPORT_NUM_BY_STATUS_MASK;
    resp->data[2] = (uint8_t)SVC_0x19_STATUS_AVAILABILITY_MASK;
    resp->data[3] = s_dtc_format_id();
    resp->data[4] = (uint8_t)((count >> 8U) & 0xFFU);
    resp->data[5] = (uint8_t)( count        & 0xFFU);
    resp->length  = (uint16_t)6U;

    return UDS_STATUS_OK;
}

/**
 * 0x02 — reportDTCByStatusMask
 *
 * Request : [0x19, 0x02, statusMask]
 * Response: [0x59, 0x02, availabilityMask, {dtc3B, statusByte}...]
 */
static uds_status_t handle_report_dtc_by_status_mask(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t status;
    uint8_t      status_mask;
    uint16_t     total;
    uint16_t     i;
    uint32_t     dtc_code;
    uint8_t      dtc_status;

    status = s_exact_len(req, (uint16_t)3U);
    if (status != UDS_STATUS_OK) { return status; }

    status_mask = req->data[2];

    status = uds_service_write_pos_sid((uint8_t)UDS_SID_READ_DTC_INFO, resp);
    if (status != UDS_STATUS_OK) { return status; }

    resp->data[1] = (uint8_t)SVC_0x19_SUBFN_REPORT_DTC_BY_STATUS_MASK;
    resp->data[2] = (uint8_t)SVC_0x19_STATUS_AVAILABILITY_MASK;
    resp->length  = (uint16_t)3U;

    /* Append all DTCs that match the status mask */
    (void)dtc_database_get_count(&total);

    for (i = (uint16_t)0U; i < total; i++) {
        status = dtc_database_get_by_index(i, &dtc_code, &dtc_status);
        if (status != UDS_STATUS_OK) {
            break;
        }

        /* [EDS#451] Match = (statusOfDTC & DTCStatusMask) != 0, using only the
         * supported bits (§11.3.1.3, Table 318). A mask of 0x00 matches
         * nothing; it used to return every DTC. */
        if ((dtc_status & status_mask & SVC_0x19_STATUS_AVAILABILITY_MASK) != (uint8_t)0U) {
            status = append_dtc_record(resp, dtc_code, dtc_status);
            if (status != UDS_STATUS_OK) {
                return status; /* Buffer overflow — response too large */
            }
        }
    }

    return UDS_STATUS_OK;
}

/* [EDS#388] Append bytes, or fail if they do not fit. The layout check
 * (dtc_data_store_set_layout()) already bounds every response to
 * UDS_MAX_PAYLOAD_LEN, so this never fails with a registered layout. */
static uds_status_t append_bytes(uds_msg_buf_t *resp, const uint8_t *src, uint16_t len)
{
    if (((uint32_t)resp->length + (uint32_t)len) > (uint32_t)UDS_MAX_PAYLOAD_LEN) {
        return UDS_STATUS_ERR_BUFFER_OVERFLOW;
    }
    (void)memcpy(&resp->data[resp->length], src, len);
    resp->length = (uint16_t)(resp->length + len);
    return UDS_STATUS_OK;
}

static uds_status_t append_dtc3(uds_msg_buf_t *resp, uint32_t dtc_code)
{
    uint8_t b[3];

    b[0] = (uint8_t)((dtc_code >> 16U) & 0xFFU);
    b[1] = (uint8_t)((dtc_code >>  8U) & 0xFFU);
    b[2] = (uint8_t)( dtc_code         & 0xFFU);
    return append_bytes(resp, b, 3U);
}

/* [EDS#388] Shared start of 0x04 and 0x06: exact length, DTC, and the
 * positive header [59 sf DTC(3) status]. The status is one locked copy
 * (EDS#637). An unknown DTC is NRC 0x31 (Table 336). */
static uds_status_t begin_by_dtc(const uds_msg_buf_t *req, uds_msg_buf_t *resp,
                                 uint8_t sub_function, uint32_t *out_dtc)
{
    uds_status_t status;
    dtc_entry_t  entry;

    status = s_exact_len(req, (uint16_t)6U);
    if (status != UDS_STATUS_OK) { return status; }

    *out_dtc = ((uint32_t)req->data[2] << 16U)
             | ((uint32_t)req->data[3] <<  8U)
             |  (uint32_t)req->data[4];
    if (dtc_database_get_entry(*out_dtc, &entry) != UDS_STATUS_OK) {
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }

    status = uds_service_write_pos_sid((uint8_t)UDS_SID_READ_DTC_INFO, resp);
    if (status != UDS_STATUS_OK) { return status; }

    resp->data[1] = sub_function;
    resp->data[2] = (uint8_t)((*out_dtc >> 16U) & 0xFFU);
    resp->data[3] = (uint8_t)((*out_dtc >>  8U) & 0xFFU);
    resp->data[4] = (uint8_t)( *out_dtc         & 0xFFU);
    resp->data[5] = entry.status_byte;
    resp->length  = (uint16_t)6U;
    return UDS_STATUS_OK;
}

/**
 * 0x03 — reportDTCSnapshotIdentification
 *
 * Request : [0x19, 0x03]                                 (ISO 14229-1:2026 Table 303)
 * Response: [0x59, 0x03, {dtcHB, dtcMB, dtcLB, snapshotRecordNumber}...]
 *                                                        (Table 321)
 *
 * [EDS#388] One entry per stored snapshot record (§11.3.1.4): a DTC with
 * several records appears once per record. Nothing stored (or no layout):
 * the positive response alone.
 */
static uds_status_t handle_report_dtc_snapshot_id(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t status;
    uint16_t     i;
    uint16_t     count;
    uint8_t      data[EDS_DTC_CAPTURE_MAX_BYTES];

    status = s_exact_len(req, (uint16_t)2U);
    if (status != UDS_STATUS_OK) { return status; }

    status = uds_service_write_pos_sid((uint8_t)UDS_SID_READ_DTC_INFO, resp);
    if (status != UDS_STATUS_OK) { return status; }

    resp->data[1] = (uint8_t)SVC_0x19_SUBFN_REPORT_DTC_SNAPSHOT_ID;
    resp->length  = (uint16_t)2U;

    count = dtc_data_store_snapshot_count();
    for (i = 0U; i < count; i++) {
        const dtc_snapshot_layout_t *l = dtc_data_store_snapshot_at(i);
        bool stored = false;

        if ((l == NULL)
                || (dtc_data_store_read_snapshot(i, data, (uint16_t)sizeof(data), &stored)
                    != UDS_STATUS_OK)
                || !stored) {
            continue;
        }
        status = append_dtc3(resp, l->dtc_code);
        if (status == UDS_STATUS_OK) {
            status = append_bytes(resp, &l->record_number, 1U);
        }
        if (status != UDS_STATUS_OK) { return status; }
    }

    return UDS_STATUS_OK;
}

/* [EDS#388] Append a stored snapshot's identifiers:
 * [numberOfIdentifiers, {DID(2), data}...] (Table 322). */
static uds_status_t append_snapshot_ids(uds_msg_buf_t *resp,
                                        const dtc_snapshot_layout_t *l,
                                        const uint8_t *data)
{
    uds_status_t status;
    uint16_t     pos = 0U;
    uint8_t      d;

    status = append_bytes(resp, &l->did_count, 1U);
    for (d = 0U; (d < l->did_count) && (status == UDS_STATUS_OK); d++) {
        const did_entry_t *e = did_database_find(l->dids[d]);
        uint8_t did[2];

        if (e == NULL) {
            return UDS_STATUS_ERR_CONDITIONS_NOT_MET;   /* checked at set_layout */
        }
        did[0] = (uint8_t)((l->dids[d] >> 8U) & 0xFFU);
        did[1] = (uint8_t)( l->dids[d]        & 0xFFU);
        status = append_bytes(resp, did, 2U);
        if (status == UDS_STATUS_OK) {
            status = append_bytes(resp, &data[pos], e->data_length);
        }
        pos = (uint16_t)(pos + e->data_length);
    }
    return status;
}

/* [EDS#388] One stored snapshot record of 0x04: [recordNumber, ids...]. */
static uds_status_t append_snapshot_record(uds_msg_buf_t *resp,
                                           const dtc_snapshot_layout_t *l,
                                           const uint8_t *data)
{
    uds_status_t status = append_bytes(resp, &l->record_number, 1U);

    return (status == UDS_STATUS_OK) ? append_snapshot_ids(resp, l, data) : status;
}

/**
 * 0x04 — reportDTCSnapshotRecordByDTCNumber
 *
 * Request : [0x19, 0x04, dtcHB, dtcMB, dtcLB, snapshotRecordNumber] (Table 304)
 * Response: [0x59, 0x04, dtcHB, dtcMB, dtcLB, statusByte,
 *            {recordNumber, numberOfIdentifiers, {DID, data}...}...] (Table 322)
 *
 * [EDS#388] ISO 14229-1:2026 §11.3.1.5. The record numbers a DTC supports are
 * the ones its layout gives it; 0xFF means all of them. A supported record
 * with nothing stored yet answers the DTCAndStatusRecord alone; a record
 * number the DTC does not support, or an unknown DTC, is NRC 0x31 (Table
 * 336). A DTC without snapshot records answers 0xFF as before EDS#388.
 */
static uds_status_t handle_report_dtc_snapshot_by_dtc(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t status;
    uint32_t     dtc_code = 0U;
    uint8_t      rec;
    uint16_t     i;
    uint16_t     count;
    bool         supported;
    uint8_t      data[EDS_DTC_CAPTURE_MAX_BYTES];

    status = begin_by_dtc(req, resp, (uint8_t)SVC_0x19_SUBFN_REPORT_DTC_SNAPSHOT_BY_DTC,
                          &dtc_code);
    if (status != UDS_STATUS_OK) { return status; }

    rec       = req->data[5];
    supported = (rec == (uint8_t)SVC_0x19_RECORD_ALL);
    count     = dtc_data_store_snapshot_count();
    for (i = 0U; i < count; i++) {
        const dtc_snapshot_layout_t *l = dtc_data_store_snapshot_at(i);
        bool stored = false;

        if ((l == NULL) || (l->dtc_code != dtc_code)
                || ((rec != (uint8_t)SVC_0x19_RECORD_ALL) && (l->record_number != rec))) {
            continue;
        }
        supported = true;
        if ((dtc_data_store_read_snapshot(i, data, (uint16_t)sizeof(data), &stored)
                == UDS_STATUS_OK) && stored) {
            status = append_snapshot_record(resp, l, data);
            if (status != UDS_STATUS_OK) { return status; }
        }
    }

    if (!supported) {
        resp->length = 0U;
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }
    return UDS_STATUS_OK;
}

#if EDS_DTC_STORED_DATA_ENABLED
/**
 * 0x05 — reportDTCStoredDataByRecordNumber [EDS#734]
 *
 * Request : [0x19, 0x05, DTCStoredDataRecordNumber]
 * Response: [0x59, 0x05, {recordNumber, dtcHB, dtcMB, dtcLB, statusByte,
 *            numberOfIdentifiers, {DID, data}...}...]
 *
 * ISO 14229-1:2026 §11.3.1.5-7. Every stored record with that number, of
 * every DTC, in layout order; 0xFF = every stored record. A supported number
 * (one the layout has, or 0xFF) with nothing stored answers the echoed
 * record number alone. A number no DTC has, 0x00 (the legislated record,
 * which EDS has none of) included, is NRC 0x31. No stored-data records in
 * the layout: NRC 0x12, as without EDS#734. dtc_data_store_set_layout()
 * bounds the 0xFF response, so there is no NRC 0x14 (Table 336).
 */
static uds_status_t handle_report_stored_data_by_record(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t status;
    uint8_t      rec;
    uint16_t     count;
    uint16_t     i;
    bool         supported;
    uint8_t      data[EDS_DTC_CAPTURE_MAX_BYTES];

    count = dtc_data_store_stored_data_count();
    if (count == 0U) {
        return UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP;
    }
    status = s_exact_len(req, (uint16_t)3U);
    if (status != UDS_STATUS_OK) { return status; }
    rec = req->data[2];

    status = uds_service_write_pos_sid((uint8_t)UDS_SID_READ_DTC_INFO, resp);
    if (status != UDS_STATUS_OK) { return status; }
    resp->data[1] = (uint8_t)SVC_0x19_SUBFN_REPORT_STORED_DATA_BY_REC;
    resp->length  = (uint16_t)2U;

    supported = (rec == (uint8_t)SVC_0x19_RECORD_ALL);
    for (i = 0U; i < count; i++) {
        const dtc_stored_data_layout_t *l = dtc_data_store_stored_data_at(i);
        dtc_entry_t entry;
        bool        stored = false;

        if ((l == NULL)
                || ((rec != (uint8_t)SVC_0x19_RECORD_ALL) && (l->record_number != rec))) {
            continue;
        }
        supported = true;
        if ((dtc_data_store_read_stored_data(i, data, (uint16_t)sizeof(data), &stored)
                != UDS_STATUS_OK) || !stored
                || (dtc_database_get_entry(l->dtc_code, &entry) != UDS_STATUS_OK)) {
            continue;
        }
        status = append_bytes(resp, &l->record_number, 1U);
        if (status == UDS_STATUS_OK) { status = append_dtc3(resp, l->dtc_code); }
        if (status == UDS_STATUS_OK) { status = append_bytes(resp, &entry.status_byte, 1U); }
        if (status == UDS_STATUS_OK) { status = append_snapshot_ids(resp, l, data); }
        if (status != UDS_STATUS_OK) { return status; }
    }

    if (!supported) {
        resp->length = 0U;
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }
    if (resp->length == 2U) {
        resp->data[2] = rec;   /* §11.3.1.5: nothing stored, the number alone */
        resp->length  = (uint16_t)3U;
    }
    return UDS_STATUS_OK;
}
#endif /* EDS_DTC_STORED_DATA_ENABLED */

/**
 * 0x06 — reportDTCExtDataRecordByDTCNumber
 *
 * Request : [0x19, 0x06, dtcHB, dtcMB, dtcLB, extDataRecordNumber] (Table 304)
 * Response: [0x59, 0x06, dtcHB, dtcMB, dtcLB, statusByte,
 *            {recordNumber, data}...]                              (Table 324)
 *
 * [EDS#388] ISO 14229-1:2026 §11.3.1.7. As 0x04: 0xFF = every record the
 * DTC supports, a supported record not stored yet answers the
 * DTCAndStatusRecord alone, an unsupported one is NRC 0x31. 0xFE (all OBD
 * records) is always NRC 0x31: EDS has no OBD extended data (Annex D.8).
 */
static uds_status_t handle_report_dtc_ext_data_by_dtc(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t status;
    uint32_t     dtc_code = 0U;
    uint8_t      rec;
    uint16_t     i;
    uint16_t     count;
    bool         supported;
    uint8_t      data[EDS_DTC_CAPTURE_MAX_BYTES];

    status = begin_by_dtc(req, resp, (uint8_t)SVC_0x19_SUBFN_REPORT_DTC_EXT_DATA_BY_DTC,
                          &dtc_code);
    if (status != UDS_STATUS_OK) { return status; }

    rec       = req->data[5];
    supported = (rec == (uint8_t)SVC_0x19_RECORD_ALL);
    count     = dtc_data_store_extdata_count();
    for (i = 0U; i < count; i++) {
        const dtc_extdata_layout_t *l = dtc_data_store_extdata_at(i);
        bool stored = false;

        if ((l == NULL) || (l->dtc_code != dtc_code)
                || ((rec != (uint8_t)SVC_0x19_RECORD_ALL) && (l->record_number != rec))) {
            continue;
        }
        supported = true;
        if ((dtc_data_store_read_extdata(i, data, (uint16_t)sizeof(data), &stored)
                == UDS_STATUS_OK) && stored) {
            status = append_bytes(resp, &l->record_number, 1U);
            if (status == UDS_STATUS_OK) {
                status = append_bytes(resp, data, l->length);
            }
            if (status != UDS_STATUS_OK) { return status; }
        }
    }

    if (!supported) {
        resp->length = 0U;
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }
    return UDS_STATUS_OK;
}

/**
 * 0x16 — reportDTCExtDataRecordByRecordNumber [EDS#145]
 *
 * Request : [0x19, 0x16, recordNumber 0x00-0xEF]           (Table 309)
 * Response: [0x59, 0x16, recordNumber, {dtc3B, statusByte, data}...] (Table 327)
 *
 * Every DTC that has extended-data record `recordNumber`
 * stored, in layout order. A number no DTC has, or one above 0xEF, is NRC
 * 0x31; a supported number with nothing stored answers the record number
 * alone. No extended-data records in the layout: NRC 0x12, as before.
 */
static uds_status_t handle_report_ext_data_by_record(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t status;
    uint8_t      rec;
    uint16_t     count;
    uint16_t     i;
    bool         supported = false;
    uint8_t      data[EDS_DTC_CAPTURE_MAX_BYTES];

    count = dtc_data_store_extdata_count();
    if (count == 0U) {
        return UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP;
    }
    status = s_exact_len(req, (uint16_t)3U);
    if (status != UDS_STATUS_OK) { return status; }
    rec = req->data[2];
    if (rec > (uint8_t)SVC_0x19_0x16_RECORD_MAX) {
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }

    status = uds_service_write_pos_sid((uint8_t)UDS_SID_READ_DTC_INFO, resp);
    if (status != UDS_STATUS_OK) { return status; }
    resp->data[1] = (uint8_t)SVC_0x19_SUBFN_REPORT_EXT_DATA_BY_REC;
    resp->data[2] = rec;
    resp->length  = (uint16_t)3U;

    for (i = 0U; i < count; i++) {
        const dtc_extdata_layout_t *l = dtc_data_store_extdata_at(i);
        dtc_entry_t entry;
        bool        stored = false;

        if ((l == NULL) || (l->record_number != rec)) {
            continue;
        }
        supported = true;
        if ((dtc_data_store_read_extdata(i, data, (uint16_t)sizeof(data), &stored)
                != UDS_STATUS_OK) || !stored
                || (dtc_database_get_entry(l->dtc_code, &entry) != UDS_STATUS_OK)) {
            continue;
        }
        status = append_dtc3(resp, l->dtc_code);
        if (status == UDS_STATUS_OK) { status = append_bytes(resp, &entry.status_byte, 1U); }
        if (status == UDS_STATUS_OK) { status = append_bytes(resp, data, l->length); }
        if (status != UDS_STATUS_OK) { return status; }
    }

    if (!supported) {
        resp->length = 0U;
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }
    return UDS_STATUS_OK;
}

/**
 * 0x1A — reportSupportedDTCExtDataRecord [EDS#145]
 *
 * Request : [0x19, 0x1A, recordNumber 0x01-0xFD]                    (Table 313)
 * Response: [0x59, 0x1A, availabilityMask, {recordNumber, {dtc3B, statusByte}...}?]
 *                                                                   (Table 331)
 *
 * Every DTC whose layout has extended-data record
 * `recordNumber`, stored or not, with its status. The record number is in
 * the response only if at least one DTC supports it; otherwise the answer is
 * the availability mask alone. 0x00, 0xFE and 0xFF are outside the request
 * range: NRC 0x31. No extended-data records in the layout: NRC 0x12.
 */
static uds_status_t handle_report_supported_ext_data_record(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t status;
    uint8_t      rec;
    uint16_t     count;
    uint16_t     i;

    count = dtc_data_store_extdata_count();
    if (count == 0U) {
        return UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP;
    }
    status = s_exact_len(req, (uint16_t)3U);
    if (status != UDS_STATUS_OK) { return status; }
    rec = req->data[2];
    if ((rec < (uint8_t)SVC_0x19_0x1A_RECORD_MIN) || (rec > (uint8_t)SVC_0x19_0x1A_RECORD_MAX)) {
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }

    status = uds_service_write_pos_sid((uint8_t)UDS_SID_READ_DTC_INFO, resp);
    if (status != UDS_STATUS_OK) { return status; }
    resp->data[1] = (uint8_t)SVC_0x19_SUBFN_REPORT_SUPPORTED_EXT_DATA_REC;
    resp->data[2] = (uint8_t)SVC_0x19_STATUS_AVAILABILITY_MASK;
    resp->length  = (uint16_t)3U;

    for (i = 0U; i < count; i++) {
        const dtc_extdata_layout_t *l = dtc_data_store_extdata_at(i);
        dtc_entry_t entry;

        if ((l == NULL) || (l->record_number != rec)
                || (dtc_database_get_entry(l->dtc_code, &entry) != UDS_STATUS_OK)) {
            continue;
        }
        if (resp->length == 3U) {
            status = append_bytes(resp, &rec, 1U);
            if (status != UDS_STATUS_OK) { return status; }
        }
        status = append_dtc_record(resp, l->dtc_code, entry.status_byte);
        if (status != UDS_STATUS_OK) { return status; }
    }
    return UDS_STATUS_OK;
}

/**
 * 0x07 — reportNumberOfDTCBySeverityMaskRecord [EDS#145]
 * 0x08 — reportDTCBySeverityMaskRecord          [EDS#145]
 *
 * Request : [0x19, subFn, DTCSeverityMask, DTCStatusMask]   (Table 306)
 * Response 0x07: [0x59, 0x07, availabilityMask, formatID, countHB, countLB]
 *                (Table 319)
 * Response 0x08: [0x59, 0x08, availabilityMask,
 *                 {severity, functionalUnit, dtc3B, statusByte}...]  (Table 325)
 *
 * ISO 14229-1:2026 §11.3.1.8 (0x07) and §11.3.1.9 (0x08): a DTC matches if
 * ((statusOfDTC & DTCStatusMask) != 0) && ((DTCSeverity & DTCSeverityMask)
 * != 0), using only the status bits the server supports. No match: count 0
 * (0x07) or no records after the availability mask (0x08).
 */
static uds_status_t handle_report_by_severity_mask(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp,
    uint8_t              sub_function)
{
    uds_status_t  status;
    uint8_t       severity_mask;
    uint8_t       status_mask;
    uint16_t      total;
    uint16_t      i;
    uint16_t      count;
    uint32_t      dtc_code;
    uint8_t       dtc_status;
    dtc_entry_t  *entry;

    status = s_exact_len(req, (uint16_t)4U);
    if (status != UDS_STATUS_OK) { return status; }

    severity_mask = req->data[2];
    status_mask   = (uint8_t)(req->data[3] & SVC_0x19_STATUS_AVAILABILITY_MASK);

    status = uds_service_write_pos_sid((uint8_t)UDS_SID_READ_DTC_INFO, resp);
    if (status != UDS_STATUS_OK) { return status; }

    resp->data[1] = sub_function;
    resp->data[2] = (uint8_t)SVC_0x19_STATUS_AVAILABILITY_MASK;
    resp->length  = (uint16_t)3U;

    count = (uint16_t)0U;
    (void)dtc_database_get_count(&total);

    for (i = (uint16_t)0U; i < total; i++) {
        status = dtc_database_get_by_index(i, &dtc_code, &dtc_status);
        if (status != UDS_STATUS_OK) {
            break;
        }
        entry = dtc_database_find(dtc_code);
        if (entry == NULL) {
            continue;
        }
        if (((dtc_status & status_mask) == (uint8_t)0U)
                || ((entry->severity & severity_mask) == (uint8_t)0U)) {
            continue;
        }

        if (sub_function == (uint8_t)SVC_0x19_SUBFN_REPORT_NUM_BY_SEVERITY_MASK) {
            count++;
        } else {
            if (((uint32_t)resp->length + (uint32_t)SVC_0x19_BYTES_PER_SEVERITY_RECORD)
                    > (uint32_t)UDS_MAX_PAYLOAD_LEN) {
                return UDS_STATUS_ERR_BUFFER_OVERFLOW;
            }
            resp->data[resp->length] = entry->severity;
            resp->data[resp->length + 1U] = (uint8_t)SVC_0x19_DTC_FUNCTIONAL_UNIT;
            resp->length += (uint16_t)2U;
            status = append_dtc_record(resp, dtc_code, dtc_status);
            if (status != UDS_STATUS_OK) {
                return status;
            }
        }
    }

    if (sub_function == (uint8_t)SVC_0x19_SUBFN_REPORT_NUM_BY_SEVERITY_MASK) {
        resp->data[3] = s_dtc_format_id();
        resp->data[4] = (uint8_t)((count >> 8U) & 0xFFU);
        resp->data[5] = (uint8_t)( count        & 0xFFU);
        resp->length  = (uint16_t)6U;
    }

    return UDS_STATUS_OK;
}

/**
 * 0x09 — reportSeverityInformationOfDTC [EDS#145]
 *
 * Request : [0x19, 0x09, dtcHB, dtcMB, dtcLB]                   (Table 307)
 * Response: [0x59, 0x09, availabilityMask,
 *            severity, functionalUnit, dtcHB, dtcMB, dtcLB, statusByte]
 *                                                               (Table 325)
 *
 * ISO 14229-1:2026 §11.3.1.10: exact match on the DTC number. A DTC the
 * server does not support is NRC 0x31 (Table 336), as 0x04 and 0x06 already
 * answer.
 */
static uds_status_t handle_report_severity_info_of_dtc(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t  status;
    uint32_t      dtc_code;
    dtc_entry_t  *entry;

    status = s_exact_len(req, (uint16_t)5U);
    if (status != UDS_STATUS_OK) { return status; }

    dtc_code = ((uint32_t)req->data[2] << 16U)
             | ((uint32_t)req->data[3] <<  8U)
             |  (uint32_t)req->data[4];

    entry = dtc_database_find(dtc_code);
    if (entry == NULL) {
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }

    status = uds_service_write_pos_sid((uint8_t)UDS_SID_READ_DTC_INFO, resp);
    if (status != UDS_STATUS_OK) { return status; }

    resp->data[1] = (uint8_t)SVC_0x19_SUBFN_REPORT_SEVERITY_INFO_OF_DTC;
    resp->data[2] = (uint8_t)SVC_0x19_STATUS_AVAILABILITY_MASK;
    resp->data[3] = entry->severity;
    resp->data[4] = (uint8_t)SVC_0x19_DTC_FUNCTIONAL_UNIT;
    resp->length  = (uint16_t)5U;

    return append_dtc_record(resp, dtc_code, entry->status_byte);
}

/**
 * 0x0B — reportFirstTestFailedDTC        [EDS#145]
 * 0x0C — reportFirstConfirmedDTC
 * 0x0D — reportMostRecentTestFailedDTC
 * 0x0E — reportMostRecentConfirmedDTC
 *
 * Request : [0x19, subFn]                                       (Table 308)
 * Response: [0x59, subFn, availabilityMask, {dtc3B, statusByte}?] (Table 320)
 *
 * ISO 14229-1:2026 §11.3.1.12 (0x0B/0x0D) and §11.3.1.13 (0x0C/0x0E): the
 * recorded DTC with its current status; nothing after the availability mask
 * if no DTC has failed / been confirmed since the last clear. The record is
 * independent of aging, so it is reported whatever the DTC's status now is.
 */
static uds_status_t handle_report_first_or_recent(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp,
    uint8_t              sub_function,
    dtc_record_t         which)
{
    uds_status_t  status;
    uint32_t      dtc_code;
    dtc_entry_t  *entry;

    status = s_exact_len(req, (uint16_t)2U);
    if (status != UDS_STATUS_OK) { return status; }

    dtc_code = 0U;
    status = dtc_database_get_record(which, &dtc_code);
    if (status != UDS_STATUS_OK) {
        return UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    }

    status = uds_service_write_pos_sid((uint8_t)UDS_SID_READ_DTC_INFO, resp);
    if (status != UDS_STATUS_OK) { return status; }

    resp->data[1] = sub_function;
    resp->data[2] = (uint8_t)SVC_0x19_STATUS_AVAILABILITY_MASK;
    resp->length  = (uint16_t)3U;

    entry = (dtc_code == 0U) ? NULL : dtc_database_find(dtc_code);
    if (entry == NULL) {
        return UDS_STATUS_OK;
    }
    return append_dtc_record(resp, dtc_code, entry->status_byte);
}

/**
 * 0x0A — reportSupportedDTCs
 *
 * Request : [0x19, 0x0A]
 * Response: [0x59, 0x0A, availabilityMask, {dtc3B, statusByte}...]
 *
 * Returns every registered DTC and its current status, regardless of
 * whether any fault bits are set. This is the "read DTC catalogue" function.
 */
static uds_status_t handle_report_supported_dtcs(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t status;
    uint16_t     total;
    uint16_t     i;
    uint32_t     dtc_code;
    uint8_t      dtc_status;

    status = s_exact_len(req, (uint16_t)2U);
    if (status != UDS_STATUS_OK) { return status; }

    status = uds_service_write_pos_sid((uint8_t)UDS_SID_READ_DTC_INFO, resp);
    if (status != UDS_STATUS_OK) { return status; }

    resp->data[1] = (uint8_t)SVC_0x19_SUBFN_REPORT_SUPPORTED_DTCS;
    resp->data[2] = (uint8_t)SVC_0x19_STATUS_AVAILABILITY_MASK;
    resp->length  = (uint16_t)3U;

    (void)dtc_database_get_count(&total);

    for (i = (uint16_t)0U; i < total; i++) {
        status = dtc_database_get_by_index(i, &dtc_code, &dtc_status);
        if (status != UDS_STATUS_OK) {
            break;
        }

        status = append_dtc_record(resp, dtc_code, dtc_status);
        if (status != UDS_STATUS_OK) {
            return status; /* Response too large for buffer */
        }
    }

    return UDS_STATUS_OK;
}

/**
 * 0x14 — reportDTCFaultDetectionCounter
 *
 * Request : [0x19, 0x14]
 * Response: [0x59, 0x14, {dtcHB, dtcMB, dtcLB, faultDetectionCounter}...]
 *
 * ISO 14229-1:2026 §11.3.1.14, Table 317.
 *
 * Returns a 4-byte record for each DTC whose signed fault-detection counter
 * is 1..126 (Table 317) [EDS#451].
 *
 * NOTE: No DTCStatusAvailabilityMask byte in this response — ISO 14229-1
 *       §11.3.20 response format differs from 0x01/0x02/0x0A.
 */
static uds_status_t handle_report_fault_detection_counter(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t  status;
    uint16_t      total;
    uint16_t      i;
    uint32_t      dtc_code;
    uint8_t       dtc_status;
    dtc_entry_t   snapshot;

    status = s_exact_len(req, (uint16_t)2U);
    if (status != UDS_STATUS_OK) { return status; }

    status = uds_service_write_pos_sid((uint8_t)UDS_SID_READ_DTC_INFO, resp);
    if (status != UDS_STATUS_OK) { return status; }

    resp->data[1] = (uint8_t)SVC_0x19_SUBFN_REPORT_FAULT_DETECTION_CTR;
    resp->length  = (uint16_t)2U;

    (void)dtc_database_get_count(&total);

    for (i = (uint16_t)0U; i < total; i++) {
        status = dtc_database_get_by_index(i, &dtc_code, &dtc_status);
        if (status != UDS_STATUS_OK) {
            break;
        }

        (void)dtc_status;
        /* [EDS#637] One copy taken under the DTC lock: a monitor thread may
         * change the counter, and the value filtered on must be the value
         * reported. */
        if (dtc_database_get_entry(dtc_code, &snapshot) != UDS_STATUS_OK) {
            continue;
        }

        /* [EDS#451] Table 317 (0x14): report a DTC iff its signed counter is
         * 1..126, "whether or not it has been detected as pending or
         * confirmed". It used to skip every testFailed DTC and exclude only
         * 0xFF, so it reported 0x00, +127 (failed) and negative counters. */
        {
            int8_t fdc = (int8_t)snapshot.fault_detection_counter;
            if ((fdc < (int8_t)1) || (fdc > (int8_t)SVC_0x19_FDC_MAX_PREFAILED)) {
                continue;
            }
        }

        /* Reuse append_dtc_record: 4th byte is faultDetectionCounter, not status */
        status = append_dtc_record(resp, dtc_code, snapshot.fault_detection_counter);
        if (status != UDS_STATUS_OK) {
            return status;
        }
    }

    return UDS_STATUS_OK;
}

/**
 * 0x15 — reportDTCWithPermanentStatus
 *
 * Request : [0x19, 0x15]
 * Response: [0x59, 0x15, availabilityMask, {dtcHB, dtcMB, dtcLB, statusByte}...]
 *
 * ISO 14229-1:2026 §11.3.1.15.
 *
 * Returns all DTCs marked permanent (is_permanent == true). These DTCs
 * are not clearable by SID 0x14 — only by application-driven drive-cycle
 * healing via dtc_database_set_permanent(dtc_code, false).
 */
static uds_status_t handle_report_dtc_permanent_status(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t  status;
    uint16_t      total;
    uint16_t      i;
    uint32_t      dtc_code;
    uint8_t       dtc_status;
    dtc_entry_t  *entry;

    status = s_exact_len(req, (uint16_t)2U);
    if (status != UDS_STATUS_OK) { return status; }

    status = uds_service_write_pos_sid((uint8_t)UDS_SID_READ_DTC_INFO, resp);
    if (status != UDS_STATUS_OK) { return status; }

    resp->data[1] = (uint8_t)SVC_0x19_SUBFN_REPORT_DTC_PERMANENT_STATUS;
    resp->data[2] = (uint8_t)SVC_0x19_STATUS_AVAILABILITY_MASK;
    resp->length  = (uint16_t)3U;

    (void)dtc_database_get_count(&total);

    for (i = (uint16_t)0U; i < total; i++) {
        status = dtc_database_get_by_index(i, &dtc_code, &dtc_status);
        if (status != UDS_STATUS_OK) {
            break;
        }

        entry = dtc_database_find(dtc_code);
        if (entry == NULL) {
            continue;
        }

        if (!entry->is_permanent) {
            continue;
        }

        status = append_dtc_record(resp, dtc_code, dtc_status);
        if (status != UDS_STATUS_OK) {
            return status;
        }
    }

    return UDS_STATUS_OK;
}

/**
 * 0x55 — reportWWHOBDDTCWithPermanentStatus [EDS#602]
 *
 * Request : [0x19, 0x55, FunctionalGroupIdentifier]                 (Table 315)
 * Response: [0x59, 0x55, FunctionalGroupIdentifier, availabilityMask,
 *            DTCFormatIdentifier, {dtcHB, dtcMB, dtcLB, statusByte}...] (Table 333)
 *
 * ISO 14229-1:2026 §11.3.1.22. The DTCs are the ones 0x15 reports
 * (is_permanent == true); the group is ECU-wide, so the request's group either
 * is the ECU's (all its permanent DTCs) or is not recognised (NRC 0x31,
 * Table 336). No group declared: the ECU does no WWH-OBD and the
 * sub-function is not supported (NRC 0x12).
 */
static uds_status_t handle_report_wwhobd_dtc_permanent_status(
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t  status;
    uint16_t      total;
    uint16_t      i;
    uint32_t      dtc_code;
    uint8_t       dtc_status;
    uint8_t       group;
    dtc_entry_t  *entry;

    if (dtc_database_get_functional_group(&group) != UDS_STATUS_OK) {
        return UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP;
    }

    status = s_exact_len(req, (uint16_t)3U);
    if (status != UDS_STATUS_OK) { return status; }

    if (req->data[2] != group) {
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }

    status = uds_service_write_pos_sid((uint8_t)UDS_SID_READ_DTC_INFO, resp);
    if (status != UDS_STATUS_OK) { return status; }

    resp->data[1] = (uint8_t)SVC_0x19_SUBFN_REPORT_WWHOBD_DTC_PERMANENT;
    resp->data[2] = group;
    resp->data[3] = (uint8_t)SVC_0x19_STATUS_AVAILABILITY_MASK;
    resp->data[4] = (uint8_t)SVC_0x19_DTC_FORMAT_J2012_DA_04;
    resp->length  = (uint16_t)5U;

    (void)dtc_database_get_count(&total);

    for (i = (uint16_t)0U; i < total; i++) {
        status = dtc_database_get_by_index(i, &dtc_code, &dtc_status);
        if (status != UDS_STATUS_OK) {
            break;
        }

        entry = dtc_database_find(dtc_code);
        if ((entry == NULL) || !entry->is_permanent) {
            continue;
        }

        status = append_dtc_record(resp, dtc_code, dtc_status);
        if (status != UDS_STATUS_OK) {
            return status;
        }
    }

    return UDS_STATUS_OK;
}

/* --------------------------------------------------------------------------
 * SID 0x19 dispatcher
 * -------------------------------------------------------------------------- */

/**
 * Top-level 0x19 request router.
 *
 * Validates minimum length, strips suppressPosRspMsgIndicationBit from
 * the sub-function byte, then dispatches to the appropriate sub-function
 * handler.
 *
 * NOTE: 0x19 is listed in services.h with suppress_pos_response_supported=true
 *       because ReadDTCInformation uses a SubFunction parameter and so the
 *       suppress bit (ISO 14229-1:2026 §7.7.3, §11.3.2.2).
 */
uds_status_t uds_service_0x19_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t status;
    uint8_t      sub_function;

    (void)ctx; /* server context not needed for routing or access control */

    /* Minimum: [SID, subFunction] = 2 bytes */
    status = uds_service_validate_length(req, (uint16_t)2U);
    if (status != UDS_STATUS_OK) {
        return status;
    }

    /* Strip suppressPosRspMsgIndicationBit — server dispatcher handles suppress */
    sub_function = (uint8_t)(req->data[1] & (uint8_t)SVC_0x19_SUBFN_MASK);

    switch (sub_function) {
        case SVC_0x19_SUBFN_REPORT_NUM_BY_STATUS_MASK:
            return handle_report_num_by_status_mask(req, resp);

        case SVC_0x19_SUBFN_REPORT_DTC_BY_STATUS_MASK:
            return handle_report_dtc_by_status_mask(req, resp);

        case SVC_0x19_SUBFN_REPORT_DTC_SNAPSHOT_ID:
            return handle_report_dtc_snapshot_id(req, resp);

        case SVC_0x19_SUBFN_REPORT_DTC_SNAPSHOT_BY_DTC:
            return handle_report_dtc_snapshot_by_dtc(req, resp);

#if EDS_DTC_STORED_DATA_ENABLED
        case SVC_0x19_SUBFN_REPORT_STORED_DATA_BY_REC:   /* [EDS#734] */
            return handle_report_stored_data_by_record(req, resp);
#endif

        case SVC_0x19_SUBFN_REPORT_DTC_EXT_DATA_BY_DTC:
            return handle_report_dtc_ext_data_by_dtc(req, resp);

        case SVC_0x19_SUBFN_REPORT_NUM_BY_SEVERITY_MASK:
        case SVC_0x19_SUBFN_REPORT_DTC_BY_SEVERITY_MASK:
            return handle_report_by_severity_mask(req, resp, sub_function);

        case SVC_0x19_SUBFN_REPORT_SEVERITY_INFO_OF_DTC:
            return handle_report_severity_info_of_dtc(req, resp);

        case SVC_0x19_SUBFN_REPORT_SUPPORTED_DTCS:
            return handle_report_supported_dtcs(req, resp);

        case SVC_0x19_SUBFN_REPORT_FIRST_TEST_FAILED:
            return handle_report_first_or_recent(req, resp, sub_function,
                                                 DTC_RECORD_FIRST_TEST_FAILED);

        case SVC_0x19_SUBFN_REPORT_FIRST_CONFIRMED:
            return handle_report_first_or_recent(req, resp, sub_function,
                                                 DTC_RECORD_FIRST_CONFIRMED);

        case SVC_0x19_SUBFN_REPORT_MOST_RECENT_TEST_FAILED:
            return handle_report_first_or_recent(req, resp, sub_function,
                                                 DTC_RECORD_MOST_RECENT_TEST_FAILED);

        case SVC_0x19_SUBFN_REPORT_MOST_RECENT_CONFIRMED:
            return handle_report_first_or_recent(req, resp, sub_function,
                                                 DTC_RECORD_MOST_RECENT_CONFIRMED);

        case SVC_0x19_SUBFN_REPORT_FAULT_DETECTION_CTR:
            return handle_report_fault_detection_counter(req, resp);

        case SVC_0x19_SUBFN_REPORT_DTC_PERMANENT_STATUS:
            return handle_report_dtc_permanent_status(req, resp);

        case SVC_0x19_SUBFN_REPORT_WWHOBD_DTC_PERMANENT:
            return handle_report_wwhobd_dtc_permanent_status(req, resp);

        case SVC_0x19_SUBFN_REPORT_EXT_DATA_BY_REC:
            return handle_report_ext_data_by_record(req, resp);

        case SVC_0x19_SUBFN_REPORT_SUPPORTED_EXT_DATA_REC:
            return handle_report_supported_ext_data_record(req, resp);

        default:
            return UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP;
    }
}
