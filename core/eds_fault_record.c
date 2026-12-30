// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/eds_fault_record.c
 *
 * PURPOSE: [EDS#870] Fault record: format, store rules, commit at boot. See
 *          eds_fault_record.h.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#include "eds_fault_record.h"
#include "did_database.h"
#include "dtc_database.h"
#include "dtc_data_store.h"
#include "dtc_mirror.h"

#include <string.h>

/* Byte offsets in the area (see the header). */
#define FR_OFF_PREFIX   (0U)
#define FR_OFF_VERSION  (2U)
#define FR_OFF_STATE    (3U)
#define FR_OFF_PC       (4U)
#define FR_OFF_LR       (8U)
#define FR_OFF_UPTIME   (12U)
#define FR_OFF_LATER    (16U)
#define FR_OFF_REASON   (18U)
#define FR_OFF_THREAD   (20U)
#define FR_OFF_CRC      (62U)

/* What a failed test sets (ISO 14229-1:2026 Annex D.2), and what a completed
 * test clears. */
#define FR_STATUS_FAILED  ((uint8_t)(DTC_STATUS_TEST_FAILED | \
                                     DTC_STATUS_TEST_FAILED_THIS_OPERATION_CYCLE | \
                                     DTC_STATUS_PENDING_DTC | \
                                     DTC_STATUS_CONFIRMED_DTC | \
                                     DTC_STATUS_TEST_FAILED_SINCE_LAST_CLEAR))
#define FR_STATUS_NOT_COMPLETED \
    ((uint8_t)(DTC_STATUS_TEST_NOT_COMPLETED_SINCE_LAST_CLEAR | \
               DTC_STATUS_TEST_NOT_COMPLETED_THIS_OP_CYCLE))

/* The DIDs' data. Written by the commit only, before the UDS loop runs. */
typedef struct {
    uint8_t cls[EDS_FAULT_RECORD_DID_CLASS_LEN];
    uint8_t pc[EDS_FAULT_RECORD_DID_PC_LEN];
    uint8_t thread[EDS_FAULT_RECORD_DID_THREAD_LEN];
    uint8_t count[EDS_FAULT_RECORD_DID_COUNT_LEN];
    uint8_t cause[EDS_FAULT_RECORD_DID_CAUSE_LEN];
} fr_values_t;

static fr_values_t s_values = { .cls = { EDS_FAULT_RECORD_CLASS_NONE } };

/* The commit's work buffer: the area's image, or a stored snapshot. Static,
 * because the capture and the NVM write run below the commit on the same,
 * often small, main stack (EDS#860). The handler, which can interrupt a
 * commit, does not use it. */
#if (EDS_DTC_SNAPSHOT_POOL_BYTES > 0) && (EDS_DTC_CAPTURE_MAX_BYTES > 64)
static uint8_t     s_work[EDS_DTC_CAPTURE_MAX_BYTES];
#else
static uint8_t     s_work[EDS_FAULT_RECORD_AREA_BYTES];
#endif

static bool        s_unreadable;   /* The DIDs refuse a read: no snapshot is taken. */

/* --------------------------------------------------------------------------
 * Format
 * -------------------------------------------------------------------------- */

static uint32_t fr_get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U)
         | ((uint32_t)p[3] << 24U);
}

static void fr_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8U) & 0xFFU);
    p[2] = (uint8_t)((v >> 16U) & 0xFFU);
    p[3] = (uint8_t)((v >> 24U) & 0xFFU);
}

static void fr_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24U) & 0xFFU);
    p[1] = (uint8_t)((v >> 16U) & 0xFFU);
    p[2] = (uint8_t)((v >> 8U) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

/* CRC-16/XMODEM (polynomial 0x1021, start 0) over what the retention
 * subsystem's checksum covers: everything between the prefix and the CRC. */
static uint16_t fr_crc(const uint8_t *img)
{
    uint32_t crc = 0U;
    uint32_t i;
    uint32_t b;

    for (i = FR_OFF_VERSION; i < FR_OFF_CRC; i++) {
        crc ^= ((uint32_t)img[i] << 8U);
        for (b = 0U; b < 8U; b++) {
            crc = ((crc & 0x8000U) != 0U) ? ((crc << 1U) ^ 0x1021U) : (crc << 1U);
        }
        crc &= 0xFFFFU;
    }
    return (uint16_t)crc;
}

/* Copy the area out and check it. false: no area, or no valid record. */
static bool fr_load(uint8_t *img)
{
    const volatile uint32_t *area = eds_fault_record_port_area();
    uint32_t i;
    uint16_t crc;

    if (area == NULL) {
        return false;
    }
    for (i = 0U; i < EDS_FAULT_RECORD_AREA_WORDS; i++) {
        fr_put_le32(&img[i * 4U], area[i]);
    }
    if ((img[FR_OFF_PREFIX] != EDS_FAULT_RECORD_PREFIX_0)
            || (img[FR_OFF_PREFIX + 1U] != EDS_FAULT_RECORD_PREFIX_1)
            || (img[FR_OFF_VERSION] != EDS_FAULT_RECORD_VERSION)
            || ((img[FR_OFF_STATE] != EDS_FAULT_RECORD_STATE_NEW)
                && (img[FR_OFF_STATE] != EDS_FAULT_RECORD_STATE_COMMITTING))) {
        return false;
    }
    crc = fr_crc(img);
    return (img[FR_OFF_CRC] == (uint8_t)(crc & 0xFFU))
        && (img[FR_OFF_CRC + 1U] == (uint8_t)(crc >> 8U));
}

/* Whole 32-bit words only: a RAM with ECC then never has to merge a partial
 * word, which a reset could catch halfway. */
static void fr_write_words(const uint8_t *img)
{
    volatile uint32_t *area = eds_fault_record_port_area();
    uint32_t i;

    if (area != NULL) {
        for (i = 0U; i < EDS_FAULT_RECORD_AREA_WORDS; i++) {
            area[i] = fr_get_le32(&img[i * 4U]);
        }
        eds_fault_record_port_sync();
    }
}

static void fr_seal_and_write(uint8_t *img)
{
    uint16_t crc = fr_crc(img);

    img[FR_OFF_CRC]      = (uint8_t)(crc & 0xFFU);
    img[FR_OFF_CRC + 1U] = (uint8_t)(crc >> 8U);
    fr_write_words(img);
}

static void fr_clear_area(void)
{
    uint8_t img[EDS_FAULT_RECORD_AREA_BYTES];

    (void)memset(img, 0, sizeof(img));
    fr_write_words(img);
}

static void fr_decode(const uint8_t *img, eds_fault_record_t *rec)
{
    rec->reason       = img[FR_OFF_REASON];
    rec->state        = img[FR_OFF_STATE];
    rec->later_faults = (uint16_t)((uint32_t)img[FR_OFF_LATER]
                                   | ((uint32_t)img[FR_OFF_LATER + 1U] << 8U));
    rec->pc           = fr_get_le32(&img[FR_OFF_PC]);
    rec->lr           = fr_get_le32(&img[FR_OFF_LR]);
    rec->uptime_ms    = fr_get_le32(&img[FR_OFF_UPTIME]);
    (void)memcpy(rec->thread, &img[FR_OFF_THREAD], EDS_FAULT_RECORD_THREAD_LEN);
}

/* --------------------------------------------------------------------------
 * Store (fatal-error handler)
 * -------------------------------------------------------------------------- */

bool eds_fault_record_store(const eds_fault_record_t *rec)
{
    uint8_t img[EDS_FAULT_RECORD_AREA_BYTES];

    if ((rec == NULL) || (eds_fault_record_port_area() == NULL)) {
        return false;
    }

    if (fr_load(img)) {
        /* Waiting, or being committed: the first fault and its state stay. */
        uint32_t later = (uint32_t)img[FR_OFF_LATER]
                       | ((uint32_t)img[FR_OFF_LATER + 1U] << 8U);
        if (later < 0xFFFFU) {
            later++;
        }
        img[FR_OFF_LATER]      = (uint8_t)(later & 0xFFU);
        img[FR_OFF_LATER + 1U] = (uint8_t)(later >> 8U);
        fr_seal_and_write(img);
        return false;
    }

    (void)memset(img, 0, sizeof(img));
    img[FR_OFF_PREFIX]      = (uint8_t)EDS_FAULT_RECORD_PREFIX_0;
    img[FR_OFF_PREFIX + 1U] = (uint8_t)EDS_FAULT_RECORD_PREFIX_1;
    img[FR_OFF_VERSION]     = (uint8_t)EDS_FAULT_RECORD_VERSION;
    img[FR_OFF_STATE]       = (uint8_t)EDS_FAULT_RECORD_STATE_NEW;
    img[FR_OFF_REASON]      = rec->reason;
    fr_put_le32(&img[FR_OFF_PC], rec->pc);
    fr_put_le32(&img[FR_OFF_LR], rec->lr);
    fr_put_le32(&img[FR_OFF_UPTIME], EDS_FAULT_RECORD_UPTIME_UNKNOWN);
    (void)memcpy(&img[FR_OFF_THREAD], rec->thread, EDS_FAULT_RECORD_THREAD_LEN);
    fr_seal_and_write(img);
    return true;
}

void eds_fault_record_store_uptime(uint32_t uptime_ms)
{
    uint8_t img[EDS_FAULT_RECORD_AREA_BYTES];

    if (fr_load(img)) {
        fr_put_le32(&img[FR_OFF_UPTIME], uptime_ms);
        fr_seal_and_write(img);
    }
}

/* --------------------------------------------------------------------------
 * Commit (boot)
 * -------------------------------------------------------------------------- */

static void fr_values_none(void)
{
    (void)memset(&s_values, 0, sizeof(s_values));
    s_values.cls[0] = (uint8_t)EDS_FAULT_RECORD_CLASS_NONE;
}

static void fr_values_from_record(const eds_fault_record_t *rec, uint32_t cause)
{
    uint32_t count = (uint32_t)rec->later_faults + 1U;

    if (count > 0xFFFFU) {
        count = 0xFFFFU;
    }
    s_values.cls[0]   = rec->reason;
    fr_put_be32(&s_values.pc[0], rec->pc);
    fr_put_be32(&s_values.pc[4], rec->lr);
    (void)memcpy(s_values.thread, rec->thread, sizeof(s_values.thread));
    s_values.count[0] = (uint8_t)(count >> 8U);
    s_values.count[1] = (uint8_t)(count & 0xFFU);
    fr_put_be32(s_values.cause, cause);
}

#if EDS_DTC_SNAPSHOT_POOL_BYTES > 0
/* Where a DID's data goes, or NULL for a DID that is not ours. */
static uint8_t *fr_value_of(const eds_fault_record_cfg_t *cfg, uint16_t did, uint16_t *len)
{
    uint8_t *dst = NULL;

    *len = 0U;
    if (did == cfg->did_class) {
        dst  = s_values.cls;
        *len = (uint16_t)sizeof(s_values.cls);
    } else if (did == cfg->did_pc) {
        dst  = s_values.pc;
        *len = (uint16_t)sizeof(s_values.pc);
    } else if (did == cfg->did_thread) {
        dst  = s_values.thread;
        *len = (uint16_t)sizeof(s_values.thread);
    } else if (did == cfg->did_count) {
        dst  = s_values.count;
        *len = (uint16_t)sizeof(s_values.count);
    } else if (did == cfg->did_cause) {
        dst  = s_values.cause;
        *len = (uint16_t)sizeof(s_values.cause);
    } else {
        /* The application's own DID in the same snapshot record. */
    }
    return dst;
}

/* Take our DIDs' data out of one stored snapshot record. */
static void fr_values_unpack(const eds_fault_record_cfg_t *cfg,
                             const dtc_snapshot_layout_t *l, const uint8_t *data)
{
    uint32_t pos = 0U;
    uint8_t  d;

    for (d = 0U; d < l->did_count; d++) {
        const did_entry_t *e = did_database_find(l->dids[d]);
        uint16_t len = 0U;
        uint8_t *dst = fr_value_of(cfg, l->dids[d], &len);

        /* set_layout() has checked that every DID exists and the lengths add up. */
        if ((e != NULL) && ((pos + (uint32_t)e->data_length) <= (uint32_t)l->length)) {
            if ((dst != NULL) && (e->data_length == len)) {
                (void)memcpy(dst, &data[pos], len);
            }
            pos += (uint32_t)e->data_length;
        }
    }
}

/* The last committed fault, from its snapshot record in the pool. */
static void fr_values_from_snapshot(const eds_fault_record_cfg_t *cfg)
{
    uint16_t i;

    for (i = 0U; i < dtc_data_store_snapshot_count(); i++) {
        const dtc_snapshot_layout_t *l = dtc_data_store_snapshot_at(i);
        bool stored = false;

        if ((l != NULL) && (l->dtc_code == cfg->dtc_code)
                && (l->record_number == cfg->snapshot_record)
                && (dtc_data_store_read_snapshot(i, s_work, (uint16_t)sizeof(s_work), &stored)
                    == UDS_STATUS_OK)
                && stored) {
            fr_values_unpack(cfg, l, s_work);
        }
    }
}
#endif /* EDS_DTC_SNAPSHOT_POOL_BYTES > 0 */

/* This boot's test of "did the last run end in a fatal error" passed. */
static uds_status_t fr_report_passed(const eds_fault_record_cfg_t *cfg, uint8_t status)
{
    return dtc_database_set_status(cfg->dtc_code,
        (uint8_t)(status & (uint8_t)(~((uint8_t)DTC_STATUS_TEST_FAILED
                                       | FR_STATUS_NOT_COMPLETED))));
}

/* The test failed. The mirror may have restored testFailed = 1 from an earlier
 * fault; without a 0 -> 1 edge there is no capture, so make one. */
static uds_status_t fr_report_failed(const eds_fault_record_cfg_t *cfg, uint8_t status)
{
    uds_status_t rc = UDS_STATUS_OK;

    if ((status & (uint8_t)DTC_STATUS_TEST_FAILED) != 0U) {
        rc = fr_report_passed(cfg, status);
    }
    if (rc == UDS_STATUS_OK) {
        rc = dtc_database_set_status(cfg->dtc_code,
            (uint8_t)((status & (uint8_t)(~FR_STATUS_NOT_COMPLETED)) | FR_STATUS_FAILED));
    }
    return rc;
}

uds_status_t eds_fault_record_commit(const eds_fault_record_cfg_t *cfg,
                                     eds_fault_record_result_t    *result,
                                     eds_fault_record_t           *rec)
{
    eds_fault_record_t        r;
    eds_fault_record_result_t res = EDS_FAULT_RECORD_NONE;
    dtc_entry_t               entry;
    uds_status_t              rc;

    if (result != NULL) {
        *result = EDS_FAULT_RECORD_NONE;
    }
    if (cfg == NULL) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    rc = dtc_database_get_entry(cfg->dtc_code, &entry);
    if (rc != UDS_STATUS_OK) {
        return rc;
    }

    if (!fr_load(s_work)) {
        fr_clear_area();   /* power-up content, or a torn record */
        fr_values_none();
#if EDS_DTC_SNAPSHOT_POOL_BYTES > 0
        fr_values_from_snapshot(cfg);
#endif
        return fr_report_passed(cfg, entry.status_byte);
    }

    fr_decode(s_work, &r);
    if (r.state == EDS_FAULT_RECORD_STATE_NEW) {
        res = EDS_FAULT_RECORD_COMMITTED;
        s_work[FR_OFF_STATE] = (uint8_t)EDS_FAULT_RECORD_STATE_COMMITTING;
        fr_seal_and_write(s_work);
        fr_values_from_record(&r, eds_fault_record_port_reset_cause());
        rc = fr_report_failed(cfg, entry.status_byte);
    } else {
        /* The last commit did not get to its end. Clear first, so that this
         * record cannot stop another boot. */
        res = EDS_FAULT_RECORD_NO_SNAPSHOT;
        fr_clear_area();
        fr_values_none();
        s_unreadable = true;
        rc = fr_report_failed(cfg, entry.status_byte);
        s_unreadable = false;
    }

    if (rc == UDS_STATUS_OK) {
        /* Now, not at the next mirror tick: the area is about to be cleared. */
        rc = dtc_mirror_flush_all();
    }
    if (res == EDS_FAULT_RECORD_COMMITTED) {
        fr_clear_area();
    }
    if (result != NULL) {
        *result = res;
    }
    if (rec != NULL) {
        *rec = r;
    }
    return rc;
}

/* --------------------------------------------------------------------------
 * DID read callbacks
 * -------------------------------------------------------------------------- */

static uds_status_t fr_read(const uint8_t *src, uint16_t len,
                            uint8_t *buf, uint16_t buf_len, uint16_t *out_len)
{
    if ((buf == NULL) || (out_len == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    if (s_unreadable || (buf_len < len)) {
        return UDS_STATUS_ERR_DID_READ_FAILED;
    }
    (void)memcpy(buf, src, len);
    *out_len = len;
    return UDS_STATUS_OK;
}

uds_status_t eds_fault_record_read_class(uint8_t *buf, uint16_t buf_len, uint16_t *out_len)
{
    return fr_read(s_values.cls, (uint16_t)sizeof(s_values.cls), buf, buf_len, out_len);
}

uds_status_t eds_fault_record_read_pc(uint8_t *buf, uint16_t buf_len, uint16_t *out_len)
{
    return fr_read(s_values.pc, (uint16_t)sizeof(s_values.pc), buf, buf_len, out_len);
}

uds_status_t eds_fault_record_read_thread(uint8_t *buf, uint16_t buf_len, uint16_t *out_len)
{
    return fr_read(s_values.thread, (uint16_t)sizeof(s_values.thread), buf, buf_len, out_len);
}

uds_status_t eds_fault_record_read_count(uint8_t *buf, uint16_t buf_len, uint16_t *out_len)
{
    return fr_read(s_values.count, (uint16_t)sizeof(s_values.count), buf, buf_len, out_len);
}

uds_status_t eds_fault_record_read_cause(uint8_t *buf, uint16_t buf_len, uint16_t *out_len)
{
    return fr_read(s_values.cause, (uint16_t)sizeof(s_values.cause), buf, buf_len, out_len);
}
