// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: config/dtc_data_store.c
 * PURPOSE: [EDS#388] DTC snapshot and extended-data store; [EDS#734]
 *          stored-data records (0x19 0x05) in a third pool. See
 *          dtc_data_store.h for the shape, the capture sequence and the
 *          thread contract.
 *
 * LOCKING: the pools are read and written only under the DTC database's
 *          lock callbacks (dtc_database_lock()/unlock()), so a 0x19 read
 *          never sees half a capture. The layout is const and registered
 *          before any thread starts, so reading it needs no lock.
 * SAFETY  : ASIL-B candidate. No dynamic memory; pools bounded at build time.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#include "dtc_data_store.h"

#if EDS_DTC_DATA_STORE_ENABLED

#include "dtc_database.h"
#include "did_database.h"
#include "nvm_store.h"
#include "uds_transfer_ctx.h"   /* shared CRC-32, as config/dtc_mirror.c */

#include <string.h>
#include <stddef.h>

/* --------------------------------------------------------------------------
 * Constants
 * -------------------------------------------------------------------------- */

#define DDS_MAGIC_0           ((uint8_t)0x44U)  /* 'D' */
#define DDS_MAGIC_SNAPSHOT    ((uint8_t)0x53U)  /* 'S' */
#define DDS_MAGIC_EXTDATA     ((uint8_t)0x45U)  /* 'E' */
#define DDS_MAGIC_STORED_DATA ((uint8_t)0x52U)  /* 'R' [EDS#734] */
#define DDS_HEADER_BYTES      (9U)              /* magic 2, version 1, layout id 4, length 2 */
#define DDS_CRC_BYTES         (4U)
#define DDS_PERSIST_MAX_POOL  ((uint16_t)(NVM_MAX_RECORD_BYTES - DTC_DATA_STORE_NVM_OVERHEAD))

#define DDS_STORED            ((uint8_t)0x01U)
#define DDS_CRC_INIT          (0xFFFFFFFFU)

/* Record numbers (ISO 14229-1:2026 Table 318; Annex D.8 Table D.15). */
#define DDS_SNAPSHOT_LEGISLATED_0   ((uint8_t)0x00U)
#define DDS_SNAPSHOT_LEGISLATED_F0  ((uint8_t)0xF0U)
#define DDS_RECORD_ALL              ((uint8_t)0xFFU)
#define DDS_EXTDATA_MIN             ((uint8_t)0x01U)
#define DDS_EXTDATA_MAX             ((uint8_t)0x8FU)
#define DDS_STORED_DATA_LEGISLATED  ((uint8_t)0x00U)   /* [EDS#734] Table 318 */

/* Largest 0x19 responses, for the build-time size check (A3: no NRC 0x14).
 * 0x03: 59 03 {DTC(3) rec}*            -> 2 + 4 per snapshot record
 * 0x04: 59 04 DTC(3) st {rec n {DID(2) data}*}* -> 6 + per record 2 + 2n + len
 * 0x06: 59 06 DTC(3) st {rec data}*    -> 6 + per record 1 + len
 * 0x05: 59 05 {rec DTC(3) st n {DID(2) data}*}* -> 2 + per record 6 + 2n + len
 *       [EDS#734], bounded for 0xFF with every record stored */
#define DDS_RSP_0x03_HEADER   (2U)
#define DDS_RSP_0x03_PER_REC  (4U)
#define DDS_RSP_BY_DTC_HEADER (6U)
#define DDS_RSP_0x05_HEADER   (2U)
#define DDS_RSP_0x05_PER_REC  (6U)

#if (EDS_DTC_SNAPSHOT_POOL_BYTES > 0)
static uint8_t s_snapshot_pool[EDS_DTC_SNAPSHOT_POOL_BYTES];
#define DDS_SNAPSHOT_POOL      (s_snapshot_pool)
#else
#define DDS_SNAPSHOT_POOL      ((uint8_t *)NULL)
#endif
#if (EDS_DTC_EXTDATA_POOL_BYTES > 0)
static uint8_t s_extdata_pool[EDS_DTC_EXTDATA_POOL_BYTES];
#define DDS_EXTDATA_POOL       (s_extdata_pool)
#else
#define DDS_EXTDATA_POOL       ((uint8_t *)NULL)
#endif
#if EDS_DTC_STORED_DATA_ENABLED
static uint8_t s_stored_data_pool[EDS_DTC_STORED_DATA_POOL_BYTES];   /* [EDS#734] */
#endif

/* --------------------------------------------------------------------------
 * State
 * -------------------------------------------------------------------------- */

static const dtc_data_store_layout_t *s_layout = NULL;
static dtc_extdata_cb_t               s_extdata_cb = NULL;
static uint32_t                       s_snapshot_layout_id = 0U;
static uint32_t                       s_extdata_layout_id = 0U;
static uint16_t                       s_snapshot_used = 0U;   /* bytes the layout uses */
static uint16_t                       s_extdata_used = 0U;
#if EDS_DTC_STORED_DATA_ENABLED
static uint32_t                       s_stored_data_layout_id = 0U;   /* [EDS#734] */
static uint16_t                       s_stored_data_used = 0U;
#endif

/* NVM serialization buffer: one key at a time, in the thread that ticks the
 * server (dtc_mirror_flush_all()), as config/dtc_mirror.c's s_mirror_buf.
 * Sized for the larger pool plus framing, never above one NVM record: a
 * persisted pool is at most DDS_PERSIST_MAX_POOL (set_layout() refuses more),
 * so RAM stays what the pools ask for. */
#if ((EDS_DTC_SNAPSHOT_POOL_BYTES) > (EDS_DTC_EXTDATA_POOL_BYTES))
#define DDS_LARGER_POOL_2  (EDS_DTC_SNAPSHOT_POOL_BYTES)
#else
#define DDS_LARGER_POOL_2  (EDS_DTC_EXTDATA_POOL_BYTES)
#endif
#if ((EDS_DTC_STORED_DATA_POOL_BYTES) > (DDS_LARGER_POOL_2))
#define DDS_LARGER_POOL  (EDS_DTC_STORED_DATA_POOL_BYTES)   /* [EDS#734] */
#else
#define DDS_LARGER_POOL  (DDS_LARGER_POOL_2)
#endif
#if ((DDS_LARGER_POOL + DTC_DATA_STORE_NVM_OVERHEAD) < NVM_MAX_RECORD_BYTES)
#define DDS_NVM_BUF_BYTES  ((uint32_t)(DDS_LARGER_POOL) + (uint32_t)(DTC_DATA_STORE_NVM_OVERHEAD))
#else
#define DDS_NVM_BUF_BYTES  (NVM_MAX_RECORD_BYTES)
#endif
static uint8_t s_nvm_buf[DDS_NVM_BUF_BYTES];

/* --------------------------------------------------------------------------
 * Helpers
 * -------------------------------------------------------------------------- */

static uint32_t dds_crc32_update(uint32_t crc, const uint8_t *data, uint32_t len)
{
    return uds_transfer_crc32_update(crc, data, len);
}

static uint32_t dds_crc_u32(uint32_t crc, uint32_t value)
{
    uint8_t b[4];

    b[0] = (uint8_t)((value >> 24U) & 0xFFU);
    b[1] = (uint8_t)((value >> 16U) & 0xFFU);
    b[2] = (uint8_t)((value >>  8U) & 0xFFU);
    b[3] = (uint8_t)( value         & 0xFFU);
    return dds_crc32_update(crc, b, 4U);
}

static bool snapshot_number_ok(uint8_t rec)
{
    return (rec != DDS_SNAPSHOT_LEGISLATED_0) && (rec != DDS_SNAPSHOT_LEGISLATED_F0)
        && (rec != DDS_RECORD_ALL);
}

static bool extdata_number_ok(uint8_t rec)
{
    return (rec >= DDS_EXTDATA_MIN) && (rec <= DDS_EXTDATA_MAX);
}

/* One record of either table, for the checks they share. */
typedef struct {
    uint32_t dtc_code;
    uint8_t  record_number;
    uint16_t offset;
    uint16_t length;
} dds_rec_view_t;

static dds_rec_view_t rec_view(const dtc_data_store_layout_t *layout, bool snapshot,
                               uint16_t i)
{
    dds_rec_view_t v;

    if (snapshot) {
        const dtc_snapshot_layout_t *l = &layout->snapshots[i];
        v.dtc_code = l->dtc_code; v.record_number = l->record_number;
        v.offset = l->offset;     v.length = l->length;
    } else {
        const dtc_extdata_layout_t *l = &layout->extdata[i];
        v.dtc_code = l->dtc_code; v.record_number = l->record_number;
        v.offset = l->offset;     v.length = l->length;
    }
    return v;
}

/* Checks both tables share: a DTC's records are contiguous and ascending
 * (so never repeated), offsets pack from 0, the DTC is registered, the record
 * number is in range, the pool holds the table, and a persisted table fits
 * one NVM record. Returns the bytes used, or UINT32_MAX if invalid. */
static uint32_t check_table(const dtc_data_store_layout_t *layout, bool snapshot,
                            uint16_t count, uint32_t pool_bytes, bool persist)
{
    uint32_t next_offset = 0U;
    uint16_t i;
    uint16_t j;

    for (i = 0U; i < count; i++) {
        dds_rec_view_t v = rec_view(layout, snapshot, i);

        if (i > 0U) {
            dds_rec_view_t p = rec_view(layout, snapshot, (uint16_t)(i - 1U));
            if ((p.dtc_code == v.dtc_code) && (p.record_number >= v.record_number)) {
                return UINT32_MAX;
            }
            if (p.dtc_code != v.dtc_code) {
                for (j = 0U; j < i; j++) {
                    if (rec_view(layout, snapshot, j).dtc_code == v.dtc_code) {
                        return UINT32_MAX;
                    }
                }
            }
        }
        if (!snapshot && (layout->extdata[i].content == DTC_EXTDATA_AGING_COUNTER)) {
            /* [EDS#827] Read live from the DTC database: no pool bytes. */
            if (v.offset != 0U) {
                return UINT32_MAX;
            }
        } else if ((v.length == 0U) || ((uint32_t)v.offset != next_offset)) {
            return UINT32_MAX;
        } else {
            next_offset += 1U + (uint32_t)v.length;
        }
        if (dtc_database_find(v.dtc_code) == NULL) {
            return UINT32_MAX;
        }
        if (snapshot ? !snapshot_number_ok(v.record_number)
                     : !extdata_number_ok(v.record_number)) {
            return UINT32_MAX;
        }
    }
    if (next_offset > pool_bytes) {
        return UINT32_MAX;
    }
    if (persist && (next_offset > (uint32_t)DDS_PERSIST_MAX_POOL)) {
        return UINT32_MAX;
    }
    return next_offset;
}

static bool check_snapshot_dids(const dtc_snapshot_layout_t *l)
{
    uint32_t sum = 0U;
    uint8_t  d;

    if ((l->dids == NULL) || (l->did_count == 0U)) {
        return false;
    }
    for (d = 0U; d < l->did_count; d++) {
        const did_entry_t *e = did_database_find(l->dids[d]);
        if ((e == NULL) || (e->read_cb == NULL)
                || ((e->access_flags & (uint8_t)DID_ACCESS_READ) == 0U)) {
            return false;
        }
        sum += (uint32_t)e->data_length;
    }
    return sum == (uint32_t)l->length;
}

/* Per DTC: record count, capture bytes, and the 0x04/0x06 0xFF sizes. */
static bool check_per_dtc(const dtc_data_store_layout_t *layout, uint32_t dtc_code)
{
    uint32_t records = 0U;
    uint32_t capture = 0U;
    uint32_t rsp_04 = DDS_RSP_BY_DTC_HEADER;
    uint32_t rsp_06 = DDS_RSP_BY_DTC_HEADER;
    uint16_t i;

    for (i = 0U; i < layout->snapshot_count; i++) {
        const dtc_snapshot_layout_t *l = &layout->snapshots[i];
        if (l->dtc_code == dtc_code) {
            records++;
            capture += l->length;
            rsp_04  += 2U + (2U * (uint32_t)l->did_count) + (uint32_t)l->length;
        }
    }
    for (i = 0U; i < layout->extdata_count; i++) {
        const dtc_extdata_layout_t *l = &layout->extdata[i];
        if (l->dtc_code == dtc_code) {
            records++;
            if (l->content == DTC_EXTDATA_APP) {
                capture += l->length;
            }
            rsp_06 += 1U + (uint32_t)l->length;
        }
    }
#if EDS_DTC_STORED_DATA_ENABLED
    for (i = 0U; i < layout->stored_data_count; i++) {   /* [EDS#734] */
        const dtc_stored_data_layout_t *l = &layout->stored_data[i];
        if (l->dtc_code == dtc_code) {
            records++;
            capture += l->length;
        }
    }
#endif
    return (records <= DTC_DATA_STORE_MAX_RECORDS_PER_DTC)
        && (capture <= (uint32_t)EDS_DTC_CAPTURE_MAX_BYTES)
        && (rsp_04 <= (uint32_t)UDS_MAX_PAYLOAD_LEN)
        && (rsp_06 <= (uint32_t)UDS_MAX_PAYLOAD_LEN);
}

/* [EDS#145] Responses across DTCs, bounded by every record of the table:
 * 0x16:      59 16 rec {DTC(3) st data}*               -> 3 + per record 4 + len
 * 0x1A:      59 1A mask rec {DTC(3) st}*               -> 4 + 4 per record */
static bool check_across_dtcs(const dtc_data_store_layout_t *layout)
{
    uint32_t rsp_16 = 3U;
    uint32_t rsp_1a = 4U;
    uint16_t i;

    for (i = 0U; i < layout->extdata_count; i++) {
        rsp_16 += 4U + (uint32_t)layout->extdata[i].length;
        rsp_1a += 4U;
    }
    return (rsp_16 <= (uint32_t)UDS_MAX_PAYLOAD_LEN)
        && (rsp_1a <= (uint32_t)UDS_MAX_PAYLOAD_LEN);
}

static uint32_t layout_id_snapshots(const dtc_data_store_layout_t *layout)
{
    uint32_t crc = DDS_CRC_INIT;
    uint16_t i;
    uint8_t  d;

    for (i = 0U; i < layout->snapshot_count; i++) {
        const dtc_snapshot_layout_t *l = &layout->snapshots[i];
        crc = dds_crc_u32(crc, l->dtc_code);
        crc = dds_crc_u32(crc, ((uint32_t)l->record_number << 24U)
                             | ((uint32_t)l->update << 16U) | (uint32_t)l->length);
        for (d = 0U; d < l->did_count; d++) {
            crc = dds_crc_u32(crc, (uint32_t)l->dids[d]);
        }
    }
    return uds_transfer_crc32_finalise(crc);
}

static uint32_t layout_id_extdata(const dtc_data_store_layout_t *layout)
{
    uint32_t crc = DDS_CRC_INIT;
    uint16_t i;

    for (i = 0U; i < layout->extdata_count; i++) {
        const dtc_extdata_layout_t *l = &layout->extdata[i];
        crc = dds_crc_u32(crc, l->dtc_code);
        crc = dds_crc_u32(crc, ((uint32_t)l->record_number << 24U)
                             | ((uint32_t)l->content << 16U) | (uint32_t)l->length);
    }
    return uds_transfer_crc32_finalise(crc);
}

#if EDS_DTC_STORED_DATA_ENABLED
/* [EDS#734] check_table() for the stored-data table (its records have the
 * snapshot shape, but their own number range 0x01-0xFE): contiguous and
 * ascending per DTC, offsets packed from 0, registered DTCs, the pool holds
 * the table and a persisted one fits one NVM record. Each record's DIDs and
 * update rule are checked as a snapshot's. Returns the bytes used, or
 * UINT32_MAX if invalid. */
static uint32_t check_stored_data_table(const dtc_data_store_layout_t *layout)
{
    uint32_t next_offset = 0U;
    uint16_t i;
    uint16_t j;

    for (i = 0U; i < layout->stored_data_count; i++) {
        const dtc_stored_data_layout_t *l = &layout->stored_data[i];

        if (i > 0U) {
            const dtc_stored_data_layout_t *p = &layout->stored_data[i - 1U];
            if ((p->dtc_code == l->dtc_code) && (p->record_number >= l->record_number)) {
                return UINT32_MAX;
            }
            if (p->dtc_code != l->dtc_code) {
                for (j = 0U; j < i; j++) {
                    if (layout->stored_data[j].dtc_code == l->dtc_code) {
                        return UINT32_MAX;
                    }
                }
            }
        }
        if ((l->length == 0U) || ((uint32_t)l->offset != next_offset)
                || (l->record_number == DDS_STORED_DATA_LEGISLATED)
                || (l->record_number == DDS_RECORD_ALL)
                || (dtc_database_find(l->dtc_code) == NULL)
                || ((l->update != DTC_SNAPSHOT_UPDATE_LATEST)
                    && (l->update != DTC_SNAPSHOT_UPDATE_FIRST))
                || !check_snapshot_dids(l)) {
            return UINT32_MAX;
        }
        next_offset += 1U + (uint32_t)l->length;
    }
    if (next_offset > (uint32_t)EDS_DTC_STORED_DATA_POOL_BYTES) {
        return UINT32_MAX;
    }
    if (layout->stored_data_persist && (next_offset > (uint32_t)DDS_PERSIST_MAX_POOL)) {
        return UINT32_MAX;
    }
    return next_offset;
}

/* [EDS#734] The 0x05 response for 0xFF with every record stored. */
static bool check_stored_data_response(const dtc_data_store_layout_t *layout)
{
    uint32_t rsp_05 = DDS_RSP_0x05_HEADER;
    uint16_t i;

    for (i = 0U; i < layout->stored_data_count; i++) {
        const dtc_stored_data_layout_t *l = &layout->stored_data[i];
        rsp_05 += DDS_RSP_0x05_PER_REC + (2U * (uint32_t)l->did_count) + (uint32_t)l->length;
    }
    return rsp_05 <= (uint32_t)UDS_MAX_PAYLOAD_LEN;
}

/* [EDS#734] Layout id of the stored-data table: the snapshot formula over it
 * (the NVM key and magic tell the two records apart). */
static uint32_t layout_id_stored_data(const dtc_data_store_layout_t *layout)
{
    dtc_data_store_layout_t view;

    (void)memset(&view, 0, sizeof(view));
    view.snapshots      = layout->stored_data;
    view.snapshot_count = layout->stored_data_count;
    return layout_id_snapshots(&view);
}
#endif /* EDS_DTC_STORED_DATA_ENABLED */

/* --------------------------------------------------------------------------
 * Set-up
 * -------------------------------------------------------------------------- */

uds_status_t dtc_data_store_set_layout(const dtc_data_store_layout_t *layout)
{
    uint32_t snap_used;
    uint32_t ext_used;
#if EDS_DTC_STORED_DATA_ENABLED
    uint32_t stored_used;
#endif
    uint16_t i;
    uint16_t dummy;

    if (layout == NULL) {
        dtc_database_lock();
        s_layout = NULL;
        s_snapshot_used = 0U;
        s_extdata_used = 0U;
#if EDS_DTC_STORED_DATA_ENABLED
        s_stored_data_used = 0U;
#endif
        dtc_database_unlock();
        return UDS_STATUS_OK;
    }
    if (dtc_database_get_count(&dummy) != UDS_STATUS_OK) {
        return UDS_STATUS_ERR_NOT_INITIALIZED;
    }
    if (((layout->snapshot_count > 0U) && (layout->snapshots == NULL))
            || ((layout->extdata_count > 0U) && (layout->extdata == NULL))) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }

    snap_used = check_table(layout, true, layout->snapshot_count,
                            (uint32_t)EDS_DTC_SNAPSHOT_POOL_BYTES, layout->snapshots_persist);
    ext_used  = check_table(layout, false, layout->extdata_count,
                            (uint32_t)EDS_DTC_EXTDATA_POOL_BYTES, layout->extdata_persist);
    if ((snap_used == UINT32_MAX) || (ext_used == UINT32_MAX)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    if ((DDS_RSP_0x03_HEADER + (DDS_RSP_0x03_PER_REC * (uint32_t)layout->snapshot_count))
            > (uint32_t)UDS_MAX_PAYLOAD_LEN) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    if (!check_across_dtcs(layout)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
#if EDS_DTC_STORED_DATA_ENABLED
    /* [EDS#734] */
    if ((layout->stored_data_count > 0U) && (layout->stored_data == NULL)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    stored_used = check_stored_data_table(layout);
    if ((stored_used == UINT32_MAX) || !check_stored_data_response(layout)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    for (i = 0U; i < layout->stored_data_count; i++) {
        if (!check_per_dtc(layout, layout->stored_data[i].dtc_code)) {
            return UDS_STATUS_ERR_INVALID_PARAM;
        }
    }
#endif

    for (i = 0U; i < layout->snapshot_count; i++) {
        const dtc_snapshot_layout_t *l = &layout->snapshots[i];
        if (((l->update != DTC_SNAPSHOT_UPDATE_LATEST) && (l->update != DTC_SNAPSHOT_UPDATE_FIRST))
                || !check_snapshot_dids(l)
                || !check_per_dtc(layout, l->dtc_code)) {
            return UDS_STATUS_ERR_INVALID_PARAM;
        }
    }
    for (i = 0U; i < layout->extdata_count; i++) {
        const dtc_extdata_layout_t *l = &layout->extdata[i];
        if (l->content == DTC_EXTDATA_OCCURRENCE_COUNTER) {
            if (l->length != 1U) {
                return UDS_STATUS_ERR_INVALID_PARAM;
            }
        } else if (l->content == DTC_EXTDATA_AGING_COUNTER) {
            /* [EDS#827] Needs the operation-cycle build: without it there is
             * no counter to read. */
            if ((EDS_DTC_OPERATION_CYCLE == 0) || (l->length != 1U)) {
                return UDS_STATUS_ERR_INVALID_PARAM;
            }
        } else if (l->content != DTC_EXTDATA_APP) {
            return UDS_STATUS_ERR_INVALID_PARAM;
        } else {
            /* application bytes: any length the per-DTC checks allow */
        }
        if (!check_per_dtc(layout, l->dtc_code)) {
            return UDS_STATUS_ERR_INVALID_PARAM;
        }
    }

    dtc_database_lock();
    s_layout             = layout;
    s_snapshot_used      = (uint16_t)snap_used;
    s_extdata_used       = (uint16_t)ext_used;
    s_snapshot_layout_id = layout_id_snapshots(layout);
    s_extdata_layout_id  = layout_id_extdata(layout);
#if (EDS_DTC_SNAPSHOT_POOL_BYTES > 0)
    (void)memset(s_snapshot_pool, 0, sizeof(s_snapshot_pool));
#endif
#if (EDS_DTC_EXTDATA_POOL_BYTES > 0)
    (void)memset(s_extdata_pool, 0, sizeof(s_extdata_pool));
#endif
#if EDS_DTC_STORED_DATA_ENABLED
    s_stored_data_used      = (uint16_t)stored_used;
    s_stored_data_layout_id = layout_id_stored_data(layout);
    (void)memset(s_stored_data_pool, 0, sizeof(s_stored_data_pool));
#endif
    dtc_database_unlock();

    return UDS_STATUS_OK;
}

void dtc_data_store_set_extdata_cb(dtc_extdata_cb_t cb)
{
    s_extdata_cb = cb;
}

/* --------------------------------------------------------------------------
 * Layout accessors
 * -------------------------------------------------------------------------- */

uint16_t dtc_data_store_snapshot_count(void)
{
    return (s_layout == NULL) ? 0U : s_layout->snapshot_count;
}

const dtc_snapshot_layout_t *dtc_data_store_snapshot_at(uint16_t index)
{
    if ((s_layout == NULL) || (index >= s_layout->snapshot_count)) {
        return NULL;
    }
    return &s_layout->snapshots[index];
}

uint16_t dtc_data_store_extdata_count(void)
{
    return (s_layout == NULL) ? 0U : s_layout->extdata_count;
}

const dtc_extdata_layout_t *dtc_data_store_extdata_at(uint16_t index)
{
    if ((s_layout == NULL) || (index >= s_layout->extdata_count)) {
        return NULL;
    }
    return &s_layout->extdata[index];
}

#if EDS_DTC_STORED_DATA_ENABLED
uint16_t dtc_data_store_stored_data_count(void)
{
    return (s_layout == NULL) ? 0U : s_layout->stored_data_count;
}

const dtc_stored_data_layout_t *dtc_data_store_stored_data_at(uint16_t index)
{
    if ((s_layout == NULL) || (index >= s_layout->stored_data_count)) {
        return NULL;
    }
    return &s_layout->stored_data[index];
}
#endif /* EDS_DTC_STORED_DATA_ENABLED */

bool dtc_data_store_has_records(uint32_t dtc_code)
{
    uint16_t i;

    if (s_layout == NULL) {
        return false;
    }
    for (i = 0U; i < s_layout->snapshot_count; i++) {
        if (s_layout->snapshots[i].dtc_code == dtc_code) {
            return true;
        }
    }
    for (i = 0U; i < s_layout->extdata_count; i++) {
        if (s_layout->extdata[i].dtc_code == dtc_code) {
            return true;
        }
    }
#if EDS_DTC_STORED_DATA_ENABLED
    for (i = 0U; i < s_layout->stored_data_count; i++) {   /* [EDS#734] */
        if (s_layout->stored_data[i].dtc_code == dtc_code) {
            return true;
        }
    }
#endif
    return false;
}

/* --------------------------------------------------------------------------
 * Reads
 * -------------------------------------------------------------------------- */

static uds_status_t read_record(const uint8_t *pool, uint16_t offset, uint16_t length,
                                uint8_t *out, uint16_t out_cap, bool *stored)
{
    if ((out == NULL) || (stored == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    if ((pool == NULL) || (out_cap < length)) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    dtc_database_lock();
    *stored = (pool[offset] == DDS_STORED);
    if (*stored) {
        (void)memcpy(out, &pool[offset + 1U], length);
    }
    dtc_database_unlock();
    return UDS_STATUS_OK;
}

uds_status_t dtc_data_store_read_snapshot(uint16_t index, uint8_t *out,
                                          uint16_t out_cap, bool *stored)
{
    const dtc_snapshot_layout_t *l = dtc_data_store_snapshot_at(index);

    if (l == NULL) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    return read_record(DDS_SNAPSHOT_POOL, l->offset, l->length, out, out_cap, stored);
}

#if EDS_DTC_STORED_DATA_ENABLED
uds_status_t dtc_data_store_read_stored_data(uint16_t index, uint8_t *out,
                                             uint16_t out_cap, bool *stored)
{
    const dtc_stored_data_layout_t *l = dtc_data_store_stored_data_at(index);

    if (l == NULL) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    return read_record(s_stored_data_pool, l->offset, l->length, out, out_cap, stored);
}
#endif /* EDS_DTC_STORED_DATA_ENABLED */

/* [EDS#827] The aging counter, live: dtc_database_get_aging() takes the DTC
 * lock itself. Always stored. */
static uds_status_t read_aging_counter(uint32_t dtc_code, uint8_t *out,
                                       uint16_t out_cap, bool *stored)
{
    uds_status_t rc = UDS_STATUS_ERR_INVALID_PARAM;

    if ((out == NULL) || (stored == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    *stored = false;
#if EDS_DTC_OPERATION_CYCLE
    if (out_cap >= 1U) {
        uint8_t counter   = 0U;
        uint8_t threshold = 0U;

        rc = dtc_database_get_aging(dtc_code, &counter, &threshold);
        if (rc == UDS_STATUS_OK) {
            out[0]  = counter;
            *stored = true;
        }
    }
#else
    (void)dtc_code;
    (void)out_cap;
#endif
    return rc;
}

uds_status_t dtc_data_store_read_extdata(uint16_t index, uint8_t *out,
                                         uint16_t out_cap, bool *stored)
{
    const dtc_extdata_layout_t *l = dtc_data_store_extdata_at(index);

    if (l == NULL) {
        return UDS_STATUS_ERR_INVALID_PARAM;
    }
    if (l->content == DTC_EXTDATA_AGING_COUNTER) {
        return read_aging_counter(l->dtc_code, out, out_cap, stored);
    }
    return read_record(DDS_EXTDATA_POOL, l->offset, l->length, out, out_cap, stored);
}

/* --------------------------------------------------------------------------
 * Capture
 * -------------------------------------------------------------------------- */

/* Read one snapshot's DIDs into buf. false if any read_cb fails or returns
 * a length other than its data_length: then nothing of this record is kept. */
static bool capture_snapshot(const dtc_snapshot_layout_t *l, uint8_t *buf)
{
    uint16_t pos = 0U;
    uint8_t  d;

    for (d = 0U; d < l->did_count; d++) {
        const did_entry_t *e = did_database_find(l->dids[d]);
        uint16_t got = 0U;

        if ((e == NULL) || (e->read_cb == NULL)
                || ((uint32_t)pos + (uint32_t)e->data_length > (uint32_t)l->length)) {
            return false;
        }
        if ((e->read_cb(&buf[pos], (uint16_t)(l->length - pos), &got) != UDS_STATUS_OK)
                || (got != e->data_length)) {
            return false;
        }
        pos = (uint16_t)(pos + got);
    }
    return pos == l->length;
}

#if EDS_DTC_STORED_DATA_ENABLED
/* [EDS#734] Is @p did already in this capture, in a record of @p dtc_code
 * before stored-data record @p upto (its snapshots, then its stored-data
 * records; capture order)? If so: true, *src = its first byte in cap->data,
 * *ok = that record was read. */
static bool captured_did(uint32_t dtc_code, uint16_t did, uint16_t upto,
                         const dtc_data_capture_t *cap, uint16_t *src, bool *ok)
{
    uint16_t i;
    uint16_t pos = 0U;
    uint16_t bit = 0U;
    uint8_t  d;

    for (i = 0U; i < s_layout->snapshot_count; i++) {
        const dtc_snapshot_layout_t *l = &s_layout->snapshots[i];
        uint16_t at = pos;

        if (l->dtc_code != dtc_code) {
            continue;
        }
        for (d = 0U; d < l->did_count; d++) {
            const did_entry_t *e = did_database_find(l->dids[d]);
            if (e == NULL) {
                break;      /* checked at set_layout */
            }
            if (l->dids[d] == did) {
                *src = at;
                *ok  = ((cap->ok_mask & (uint16_t)(1U << bit)) != 0U);
                return true;
            }
            at = (uint16_t)(at + e->data_length);
        }
        pos = (uint16_t)(pos + l->length);
        bit++;
    }
    for (i = 0U; i < s_layout->extdata_count; i++) {
        const dtc_extdata_layout_t *l = &s_layout->extdata[i];
        if ((l->dtc_code == dtc_code) && (l->content == DTC_EXTDATA_APP)) {
            pos = (uint16_t)(pos + l->length);
            bit++;
        }
    }
    for (i = 0U; i < upto; i++) {
        const dtc_stored_data_layout_t *l = &s_layout->stored_data[i];
        uint16_t at = pos;

        if (l->dtc_code != dtc_code) {
            continue;
        }
        for (d = 0U; d < l->did_count; d++) {
            const did_entry_t *e = did_database_find(l->dids[d]);
            if (e == NULL) {
                break;
            }
            if (l->dids[d] == did) {
                *src = at;
                *ok  = ((cap->ok_mask & (uint16_t)(1U << bit)) != 0U);
                return true;
            }
            at = (uint16_t)(at + e->data_length);
        }
        pos = (uint16_t)(pos + l->length);
        bit++;
    }
    return false;
}

/* [EDS#734] Fill stored-data record @p index of the layout into buf
 * (= &cap->data[pos]): each DID from an earlier record of this capture if one
 * names it, else from its read_cb. false if any DID is not available. */
static bool capture_stored_data(uint16_t index, dtc_data_capture_t *cap, uint16_t pos)
{
    const dtc_stored_data_layout_t *l = &s_layout->stored_data[index];
    uint16_t at = 0U;
    uint8_t  d;

    for (d = 0U; d < l->did_count; d++) {
        const did_entry_t *e = did_database_find(l->dids[d]);
        uint16_t src = 0U;
        bool     ok = false;
        uint16_t got = 0U;

        if ((e == NULL) || (e->read_cb == NULL)
                || ((uint32_t)at + (uint32_t)e->data_length > (uint32_t)l->length)) {
            return false;
        }
        if (captured_did(l->dtc_code, l->dids[d], index, cap, &src, &ok)) {
            if (!ok) {
                return false;   /* that record's read failed: no second read */
            }
            (void)memmove(&cap->data[pos + at], &cap->data[src], e->data_length);
        } else if ((e->read_cb(&cap->data[pos + at], (uint16_t)(l->length - at), &got)
                    != UDS_STATUS_OK) || (got != e->data_length)) {
            return false;
        } else {
            /* read once, here */
        }
        at = (uint16_t)(at + e->data_length);
    }
    return at == l->length;
}
#endif /* EDS_DTC_STORED_DATA_ENABLED */

void dtc_data_store_capture(uint32_t dtc_code, dtc_data_capture_t *cap)
{
    uint16_t i;
    uint16_t pos = 0U;
    uint16_t bit = 0U;

    if ((cap == NULL) || (s_layout == NULL)) {
        return;
    }
    cap->ok_mask = 0U;
    for (i = 0U; i < s_layout->snapshot_count; i++) {
        const dtc_snapshot_layout_t *l = &s_layout->snapshots[i];
        if (l->dtc_code != dtc_code) {
            continue;
        }
        if (capture_snapshot(l, &cap->data[pos])) {
            cap->ok_mask |= (uint16_t)(1U << bit);
        }
        pos = (uint16_t)(pos + l->length);
        bit++;
    }
    for (i = 0U; i < s_layout->extdata_count; i++) {
        const dtc_extdata_layout_t *l = &s_layout->extdata[i];
        if ((l->dtc_code != dtc_code) || (l->content != DTC_EXTDATA_APP)) {
            continue;
        }
        if ((s_extdata_cb != NULL)
                && (s_extdata_cb(dtc_code, l->record_number, &cap->data[pos], l->length)
                    == UDS_STATUS_OK)) {
            cap->ok_mask |= (uint16_t)(1U << bit);
        }
        pos = (uint16_t)(pos + l->length);
        bit++;
    }
#if EDS_DTC_STORED_DATA_ENABLED
    for (i = 0U; i < s_layout->stored_data_count; i++) {   /* [EDS#734] */
        if (s_layout->stored_data[i].dtc_code != dtc_code) {
            continue;
        }
        if (capture_stored_data(i, cap, pos)) {
            cap->ok_mask |= (uint16_t)(1U << bit);
        }
        pos = (uint16_t)(pos + s_layout->stored_data[i].length);
        bit++;
    }
#endif
}

void dtc_data_store_commit_locked(uint32_t dtc_code, const dtc_data_capture_t *cap)
{
    uint16_t i;
    uint16_t pos = 0U;
    uint16_t bit = 0U;

    if ((cap == NULL) || (s_layout == NULL)) {
        return;
    }
    for (i = 0U; i < s_layout->snapshot_count; i++) {
        const dtc_snapshot_layout_t *l = &s_layout->snapshots[i];
        uint8_t *rec;

        if (l->dtc_code != dtc_code) {
            continue;
        }
        rec = &DDS_SNAPSHOT_POOL[l->offset];
        if (((cap->ok_mask & (uint16_t)(1U << bit)) != 0U)
                && !((l->update == DTC_SNAPSHOT_UPDATE_FIRST) && (rec[0] == DDS_STORED))) {
            (void)memcpy(&rec[1], &cap->data[pos], l->length);
            rec[0] = DDS_STORED;
        }
        pos = (uint16_t)(pos + l->length);
        bit++;
    }
    for (i = 0U; i < s_layout->extdata_count; i++) {
        const dtc_extdata_layout_t *l = &s_layout->extdata[i];
        uint8_t *rec;

        if ((l->dtc_code != dtc_code) || (l->content == DTC_EXTDATA_AGING_COUNTER)) {
            continue;   /* [EDS#827] an aging counter is not captured */
        }
        rec = &DDS_EXTDATA_POOL[l->offset];
        if (l->content == DTC_EXTDATA_OCCURRENCE_COUNTER) {
            if (rec[0] != DDS_STORED) {
                rec[1] = 0U;
            }
            if (rec[1] < 0xFFU) {
                rec[1]++;
            }
            rec[0] = DDS_STORED;
        } else {
            if ((cap->ok_mask & (uint16_t)(1U << bit)) != 0U) {
                (void)memcpy(&rec[1], &cap->data[pos], l->length);
                rec[0] = DDS_STORED;
            }
            pos = (uint16_t)(pos + l->length);
            bit++;
        }
    }
#if EDS_DTC_STORED_DATA_ENABLED
    for (i = 0U; i < s_layout->stored_data_count; i++) {   /* [EDS#734] as a snapshot */
        const dtc_stored_data_layout_t *l = &s_layout->stored_data[i];
        uint8_t *rec;

        if (l->dtc_code != dtc_code) {
            continue;
        }
        rec = &s_stored_data_pool[l->offset];
        if (((cap->ok_mask & (uint16_t)(1U << bit)) != 0U)
                && !((l->update == DTC_SNAPSHOT_UPDATE_FIRST) && (rec[0] == DDS_STORED))) {
            (void)memcpy(&rec[1], &cap->data[pos], l->length);
            rec[0] = DDS_STORED;
        }
        pos = (uint16_t)(pos + l->length);
        bit++;
    }
#endif
}

void dtc_data_store_clear_locked(uint32_t dtc_code)
{
    uint16_t i;

    if (s_layout == NULL) {
        return;
    }
    for (i = 0U; i < s_layout->snapshot_count; i++) {
        const dtc_snapshot_layout_t *l = &s_layout->snapshots[i];
        if (l->dtc_code == dtc_code) {
            (void)memset(&DDS_SNAPSHOT_POOL[l->offset], 0, 1U + (size_t)l->length);
        }
    }
    for (i = 0U; i < s_layout->extdata_count; i++) {
        const dtc_extdata_layout_t *l = &s_layout->extdata[i];
        /* [EDS#827] An aging counter has no pool bytes; 0x14 zeroes the
         * counter in the DTC database. */
        if ((l->dtc_code == dtc_code) && (l->content != DTC_EXTDATA_AGING_COUNTER)) {
            (void)memset(&DDS_EXTDATA_POOL[l->offset], 0, 1U + (size_t)l->length);
        }
    }
#if EDS_DTC_STORED_DATA_ENABLED
    for (i = 0U; i < s_layout->stored_data_count; i++) {   /* [EDS#734] §11.2.1 */
        const dtc_stored_data_layout_t *l = &s_layout->stored_data[i];
        if (l->dtc_code == dtc_code) {
            (void)memset(&s_stored_data_pool[l->offset], 0, 1U + (size_t)l->length);
        }
    }
#endif
}

/* --------------------------------------------------------------------------
 * Persistence
 *   [magic:2 'D','S'|'D','E'|'D','R'][version:1][layout id:4][length:2][pool][crc32:4]
 *   All big-endian. CRC-32 over [version .. last pool byte].
 * -------------------------------------------------------------------------- */

static void put_u32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)((v >> 24U) & 0xFFU);
    dst[1] = (uint8_t)((v >> 16U) & 0xFFU);
    dst[2] = (uint8_t)((v >>  8U) & 0xFFU);
    dst[3] = (uint8_t)( v         & 0xFFU);
}

static uds_status_t save_pool(uint16_t key, uint8_t magic1, uint32_t layout_id,
                              const uint8_t *pool, uint16_t used)
{
    size_t   end = (size_t)DDS_HEADER_BYTES + (size_t)used;
    uint32_t crc;

    s_nvm_buf[0] = DDS_MAGIC_0;
    s_nvm_buf[1] = magic1;
    s_nvm_buf[2] = DTC_DATA_STORE_FORMAT_VERSION;
    put_u32(&s_nvm_buf[3], layout_id);
    s_nvm_buf[7] = (uint8_t)((used >> 8U) & 0xFFU);
    s_nvm_buf[8] = (uint8_t)( used        & 0xFFU);
    dtc_database_lock();
    (void)memcpy(&s_nvm_buf[DDS_HEADER_BYTES], pool, used);
    dtc_database_unlock();
    crc = uds_transfer_crc32_finalise(
              dds_crc32_update(DDS_CRC_INIT, &s_nvm_buf[2], (uint32_t)(end - 2U)));
    put_u32(&s_nvm_buf[end], crc);

    return nvm_store_write(key, s_nvm_buf, end + (size_t)DDS_CRC_BYTES);
}

static uds_status_t load_pool(uint16_t key, uint8_t magic1, uint32_t layout_id,
                              uint8_t *pool, uint16_t used)
{
    size_t       got = 0U;
    uint32_t     stored_id;
    uint32_t     crc_stored;
    uint16_t     len;
    uds_status_t rc;

    rc = nvm_store_read(key, s_nvm_buf, sizeof(s_nvm_buf), &got);
    if (rc == UDS_STATUS_ERR_DID_NOT_FOUND) {
        return UDS_STATUS_OK;   /* none yet */
    }
    if (rc != UDS_STATUS_OK) {
        return UDS_STATUS_ERR_PLATFORM;
    }
    if ((got == NVM_STORE_DELETE_SENTINEL_LEN)
            && (s_nvm_buf[0] == NVM_STORE_DELETE_SENTINEL_BYTE)) {
        return UDS_STATUS_OK;   /* erased by nvm_store_erase_all() */
    }
    if ((got < ((size_t)DDS_HEADER_BYTES + (size_t)DDS_CRC_BYTES))
            || (s_nvm_buf[0] != DDS_MAGIC_0) || (s_nvm_buf[1] != magic1)
            || (s_nvm_buf[2] != DTC_DATA_STORE_FORMAT_VERSION)) {
        return UDS_STATUS_ERR_NVM_DATA_CORRUPT;
    }
    /* A record written for another layout (a firmware update changed it) is
     * not applied: the pool starts empty. Decided from the header alone,
     * because a record for a larger layout does not fit s_nvm_buf and was
     * read truncated. */
    stored_id = ((uint32_t)s_nvm_buf[3] << 24U) | ((uint32_t)s_nvm_buf[4] << 16U)
              | ((uint32_t)s_nvm_buf[5] <<  8U) |  (uint32_t)s_nvm_buf[6];
    len = (uint16_t)(((uint16_t)s_nvm_buf[7] << 8U) | (uint16_t)s_nvm_buf[8]);
    if ((stored_id != layout_id) || (len != used)) {
        return UDS_STATUS_OK;
    }
    if (got != ((size_t)DDS_HEADER_BYTES + (size_t)len + (size_t)DDS_CRC_BYTES)) {
        return UDS_STATUS_ERR_NVM_DATA_CORRUPT;
    }
    crc_stored = ((uint32_t)s_nvm_buf[got - 4U] << 24U) | ((uint32_t)s_nvm_buf[got - 3U] << 16U)
               | ((uint32_t)s_nvm_buf[got - 2U] <<  8U) |  (uint32_t)s_nvm_buf[got - 1U];
    if (uds_transfer_crc32_finalise(
            dds_crc32_update(DDS_CRC_INIT, &s_nvm_buf[2], (uint32_t)(got - 6U))) != crc_stored) {
        return UDS_STATUS_ERR_NVM_DATA_CORRUPT;
    }
    dtc_database_lock();
    (void)memcpy(pool, &s_nvm_buf[DDS_HEADER_BYTES], used);
    dtc_database_unlock();
    return UDS_STATUS_OK;
}

uds_status_t dtc_data_store_save(void)
{
    uds_status_t rc = UDS_STATUS_OK;

    if (s_layout == NULL) {
        return UDS_STATUS_OK;
    }
    if (s_layout->snapshots_persist && (s_snapshot_used > 0U)) {
        rc = save_pool((uint16_t)NVM_KEY_DTC_SNAPSHOTS, DDS_MAGIC_SNAPSHOT,
                       s_snapshot_layout_id, DDS_SNAPSHOT_POOL, s_snapshot_used);
    }
    if ((rc == UDS_STATUS_OK) && s_layout->extdata_persist && (s_extdata_used > 0U)) {
        rc = save_pool((uint16_t)NVM_KEY_DTC_EXTDATA, DDS_MAGIC_EXTDATA,
                       s_extdata_layout_id, DDS_EXTDATA_POOL, s_extdata_used);
    }
#if EDS_DTC_STORED_DATA_ENABLED
    if ((rc == UDS_STATUS_OK) && s_layout->stored_data_persist && (s_stored_data_used > 0U)) {
        rc = save_pool((uint16_t)NVM_KEY_DTC_STORED_DATA, DDS_MAGIC_STORED_DATA,
                       s_stored_data_layout_id, s_stored_data_pool, s_stored_data_used);
    }
#endif
    return rc;
}

uds_status_t dtc_data_store_load(void)
{
    uds_status_t rc = UDS_STATUS_OK;
    uds_status_t rc2 = UDS_STATUS_OK;

    if (s_layout == NULL) {
        return UDS_STATUS_OK;
    }
    if (s_layout->snapshots_persist && (s_snapshot_used > 0U)) {
        rc = load_pool((uint16_t)NVM_KEY_DTC_SNAPSHOTS, DDS_MAGIC_SNAPSHOT,
                       s_snapshot_layout_id, DDS_SNAPSHOT_POOL, s_snapshot_used);
    }
    if (s_layout->extdata_persist && (s_extdata_used > 0U)) {
        rc2 = load_pool((uint16_t)NVM_KEY_DTC_EXTDATA, DDS_MAGIC_EXTDATA,
                        s_extdata_layout_id, DDS_EXTDATA_POOL, s_extdata_used);
    }
#if EDS_DTC_STORED_DATA_ENABLED
    if (s_layout->stored_data_persist && (s_stored_data_used > 0U)) {   /* [EDS#734] */
        uds_status_t rc3 = load_pool((uint16_t)NVM_KEY_DTC_STORED_DATA, DDS_MAGIC_STORED_DATA,
                                     s_stored_data_layout_id, s_stored_data_pool,
                                     s_stored_data_used);
        if (rc2 == UDS_STATUS_OK) {
            rc2 = rc3;
        }
    }
#endif
    return (rc != UDS_STATUS_OK) ? rc : rc2;
}

#ifdef UNIT_TEST
void dtc_data_store_test_reset(void)
{
    s_layout = NULL;
    s_extdata_cb = NULL;
    s_snapshot_used = 0U;
    s_extdata_used = 0U;
    s_snapshot_layout_id = 0U;
    s_extdata_layout_id = 0U;
#if (EDS_DTC_SNAPSHOT_POOL_BYTES > 0)
    (void)memset(s_snapshot_pool, 0, sizeof(s_snapshot_pool));
#endif
#if (EDS_DTC_EXTDATA_POOL_BYTES > 0)
    (void)memset(s_extdata_pool, 0, sizeof(s_extdata_pool));
#endif
#if EDS_DTC_STORED_DATA_ENABLED
    s_stored_data_used = 0U;
    s_stored_data_layout_id = 0U;
    (void)memset(s_stored_data_pool, 0, sizeof(s_stored_data_pool));
#endif
}
#endif /* UNIT_TEST */

#endif /* EDS_DTC_DATA_STORE_ENABLED */

// ✅ End of dtc_data_store.c
