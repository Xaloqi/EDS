// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: config/dtc_data_store.h
 * PURPOSE: [EDS#388] DTC snapshot and extended-data records: the data behind
 *          ReadDTCInformation 0x03, 0x04 and 0x06 (ISO 14229-1:2026 §11.3).
 *          [EDS#734] Stored-data records, behind 0x05: their own number space
 *          (§11.3.1.5 note 1, §11.3.1.6), captured as snapshots are.
 *
 * SHAPE:
 *   Two static byte pools, sized at build time by EDS_DTC_SNAPSHOT_POOL_BYTES
 *   and EDS_DTC_EXTDATA_POOL_BYTES (default 0: no pool, no RAM, 0x19 answers
 *   as it did before this module), and a const layout table the application
 *   registers with dtc_data_store_set_layout(): per DTC, which records it
 *   has, where each sits in its pool and, for a snapshot, which DIDs in
 *   which order. [EDS#734] A third pool, EDS_DTC_STORED_DATA_POOL_BYTES
 *   (default 0), holds stored-data records, laid out as snapshots are; with
 *   it at 0 the stored-data fields of the layout are not read and 0x05 is
 *   NRC 0x12 as before. dtc_entry_t does not change. In a pool each record is one
 *   "stored" byte followed by its data; records are packed back to back in
 *   table order. A snapshot's data is its DIDs' data back to back (the DID
 *   numbers are not stored: 0x04 rebuilds {DID, data} from the layout).
 *
 * CAPTURE (in dtc_database_set_status(), at testFailed 0 -> 1):
 *   1. Under the DTC lock: is this a 0 -> 1 edge of testFailed for a DTC
 *      with records? (A status byte only, nothing is read.)
 *   2. Without the lock, in the caller's (the monitor's) thread: each
 *      snapshot DID's read_cb and the extended-data callback fill a stack
 *      buffer of EDS_DTC_CAPTURE_MAX_BYTES, then each stored-data DID's
 *      read_cb [EDS#734]. A DID is read once per capture: a stored-data DID
 *      that an earlier record of the same DTC (a snapshot, or a stored-data
 *      record before it) names is copied from that record's bytes, and if
 *      that record's read failed, the stored-data record is not updated.
 *   3. Under the DTC lock: if the edge still holds, the status is written
 *      and the buffer copied into the pools, in one critical section.
 *   So no application callback ever runs under the DTC lock.
 *
 * THREAD CONTRACT (integrators; INTEGRATION_GUIDE "Snapshot read_cb"):
 *   A DID used in a snapshot or a stored-data record [EDS#734], and the
 *   extended-data callback, are called
 *   from the thread that calls dtc_database_set_status() (the application's
 *   monitor), possibly at the same time as SID 0x22 calls the same read_cb
 *   from the UDS thread. They must be safe to call from both threads, must
 *   not block, and must not call any dtc_database_* function.
 *
 * RECORD NUMBERS (ISO 14229-1:2026 Table 318, Annex D.8 Table D.15):
 *   snapshot 0x01-0xEF and 0xF1-0xFE (0x00/0xF0 legislated, 0xFF = all);
 *   extended data 0x01-0x8F (manufacturer; EDS has no OBD/regulated ones);
 *   [EDS#734] stored data 0x01-0xFE (0x00 is the legislated record, which
 *   EDS has none of; 0xFF = all).
 *   dtc_data_store_set_layout() refuses any other number.
 *
 * SAFETY  : ASIL-B candidate. Fault data read by workshop and EOL testers.
 *           ISO 14229-1:2026 Annex D.2: testFailed is not to drive a
 *           failsafe reaction (a separate monitor status does that); the
 *           capture is diagnostic data, not a safety reaction.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#ifndef DTC_DATA_STORE_H
#define DTC_DATA_STORE_H

#include "uds_types.h"
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * Build-time sizes
 * -------------------------------------------------------------------------- */

#if !defined(EDS_DTC_SNAPSHOT_POOL_BYTES) && defined(CONFIG_EDS_DTC_SNAPSHOT_POOL_BYTES)
#define EDS_DTC_SNAPSHOT_POOL_BYTES  (CONFIG_EDS_DTC_SNAPSHOT_POOL_BYTES)
#endif
/** Snapshot pool in bytes (one "stored" byte + data per record). 0 = none. */
#ifndef EDS_DTC_SNAPSHOT_POOL_BYTES
#define EDS_DTC_SNAPSHOT_POOL_BYTES  (0U)
#endif

#if !defined(EDS_DTC_EXTDATA_POOL_BYTES) && defined(CONFIG_EDS_DTC_EXTDATA_POOL_BYTES)
#define EDS_DTC_EXTDATA_POOL_BYTES   (CONFIG_EDS_DTC_EXTDATA_POOL_BYTES)
#endif
/** Extended-data pool in bytes (one "stored" byte + data per record). 0 = none. */
#ifndef EDS_DTC_EXTDATA_POOL_BYTES
#define EDS_DTC_EXTDATA_POOL_BYTES   (0U)
#endif

#if !defined(EDS_DTC_STORED_DATA_POOL_BYTES) && defined(CONFIG_EDS_DTC_STORED_DATA_POOL_BYTES)
#define EDS_DTC_STORED_DATA_POOL_BYTES (CONFIG_EDS_DTC_STORED_DATA_POOL_BYTES)
#endif
/** [EDS#734] Stored-data pool in bytes (one "stored" byte + data per record).
 *  0 = none: the layout's stored-data fields are not read, 0x05 is NRC 0x12. */
#ifndef EDS_DTC_STORED_DATA_POOL_BYTES
#define EDS_DTC_STORED_DATA_POOL_BYTES (0U)
#endif

#if !defined(EDS_DTC_CAPTURE_MAX_BYTES) && defined(CONFIG_EDS_DTC_CAPTURE_MAX_BYTES)
#define EDS_DTC_CAPTURE_MAX_BYTES    (CONFIG_EDS_DTC_CAPTURE_MAX_BYTES)
#endif
/** Stack buffer of one capture, in the monitor's thread: the data bytes of
 *  every snapshot, application extended-data and stored-data record of one
 *  DTC (a stored-data DID copied from another record still takes its bytes
 *  here). A layout
 *  whose DTC needs more is refused. */
#ifndef EDS_DTC_CAPTURE_MAX_BYTES
#define EDS_DTC_CAPTURE_MAX_BYTES    (64U)
#endif

/** True when any pool exists. Without one, this module compiles to the
 *  inline stubs below (no code, no RAM) and 0x19 answers as before EDS#388. */
#define EDS_DTC_DATA_STORE_ENABLED \
    (((EDS_DTC_SNAPSHOT_POOL_BYTES) + (EDS_DTC_EXTDATA_POOL_BYTES) \
      + (EDS_DTC_STORED_DATA_POOL_BYTES)) > 0)

/** [EDS#734] True when the stored-data pool exists (0x05 is compiled in). */
#define EDS_DTC_STORED_DATA_ENABLED  ((EDS_DTC_STORED_DATA_POOL_BYTES) > 0)

/** Most records (snapshot + extended data + stored data) one DTC may have. */
#define DTC_DATA_STORE_MAX_RECORDS_PER_DTC  (16U)

/** NVM record overhead: magic(2) + version(1) + layout id(4) + length(2)
 *  + CRC-32(4). A persisted pool holds at most NVM_MAX_RECORD_BYTES minus this. */
#define DTC_DATA_STORE_NVM_OVERHEAD         (13U)

/** Wire format version of NVM_KEY_DTC_SNAPSHOTS / NVM_KEY_DTC_EXTDATA /
 *  NVM_KEY_DTC_STORED_DATA. */
#define DTC_DATA_STORE_FORMAT_VERSION       ((uint8_t)1U)

/* --------------------------------------------------------------------------
 * Layout table
 * -------------------------------------------------------------------------- */

/** Snapshot update rule, dtc_snapshot_layout_t.update (§11.3.1.4-6: the
 *  manufacturer's choice). */
#define DTC_SNAPSHOT_UPDATE_LATEST      ((uint8_t)0U)  /**< Every 0 -> 1 capture overwrites. */
#define DTC_SNAPSHOT_UPDATE_FIRST       ((uint8_t)1U)  /**< Keep the first capture until a clear. */

/** Extended-data content, dtc_extdata_layout_t.content. */
#define DTC_EXTDATA_OCCURRENCE_COUNTER  ((uint8_t)0U)  /**< 1 byte, testFailed 0 -> 1 since the last clear, saturating at 0xFF. */
#define DTC_EXTDATA_APP                 ((uint8_t)1U)  /**< Application bytes from the extended-data callback, at each capture. */
/** [EDS#827] 1 byte, the DTC's aging counter (operation cycles since it last
 *  failed, dtc_database.h), read live at each 0x19 request from
 *  dtc_database_get_aging(). It takes no pool bytes (offset 0, length 1),
 *  is not captured and is not kept by this store: the counter is persisted
 *  with the DTC mirror (NVM_KEY_DTC_AGING). Always present (0 for a DTC that
 *  has not aged a cycle, and after a clear). Only in a build with
 *  EDS_DTC_OPERATION_CYCLE; dtc_data_store_set_layout() refuses it otherwise. */
#define DTC_EXTDATA_AGING_COUNTER       ((uint8_t)2U)

/** One snapshot record of one DTC. */
typedef struct {
    uint32_t        dtc_code;       /**< A registered DTC. */
    uint8_t         record_number;  /**< DTCSnapshotRecordNumber. */
    uint8_t         update;         /**< DTC_SNAPSHOT_UPDATE_LATEST or _FIRST. */
    uint8_t         did_count;      /**< Number of DIDs (1..). */
    const uint16_t *dids;           /**< DIDs in record order; each readable, with a read_cb. */
    uint16_t        offset;         /**< Pool offset of the "stored" byte; data follows. */
    uint16_t        length;         /**< Data bytes: the sum of the DIDs' data_length. */
} dtc_snapshot_layout_t;

/** [EDS#734] One stored-data record of one DTC: the shape of a snapshot
 *  record. record_number is the DTCStoredDataRecordNumber, 0x01-0xFE, a
 *  number space of its own (a snapshot 0x01 and a stored-data 0x01 of one
 *  DTC are two records); update and dids as for a snapshot. */
typedef dtc_snapshot_layout_t dtc_stored_data_layout_t;

/** One extended-data record of one DTC. */
typedef struct {
    uint32_t dtc_code;       /**< A registered DTC. */
    uint8_t  record_number;  /**< DTCExtDataRecordNumber, 0x01-0x8F. */
    uint8_t  content;        /**< DTC_EXTDATA_OCCURRENCE_COUNTER, _APP or _AGING_COUNTER. */
    uint16_t offset;         /**< Pool offset of the "stored" byte; data follows (0 for an aging counter). */
    uint16_t length;         /**< Data bytes (1 for an occurrence or aging counter). */
} dtc_extdata_layout_t;

/**
 * @brief The whole layout. Records of one DTC are contiguous in each table
 *        and in ascending record-number order; offsets pack the records back
 *        to back from 0 (each takes 1 + length bytes; an aging counter takes
 *        none and has offset 0).
 *
 * [EDS#734] The stored-data fields are the last three, so a layout written
 * positionally before them ({ s, n, p, e, m, q }) still compiles and has no
 * stored data. They are read only in a build with
 * EDS_DTC_STORED_DATA_POOL_BYTES > 0.
 */
typedef struct {
    const dtc_snapshot_layout_t    *snapshots;
    uint16_t                        snapshot_count;
    bool                            snapshots_persist;   /**< NVM_KEY_DTC_SNAPSHOTS; false = RAM only. */
    const dtc_extdata_layout_t     *extdata;
    uint16_t                        extdata_count;
    bool                            extdata_persist;     /**< NVM_KEY_DTC_EXTDATA; false = RAM only. */
    const dtc_stored_data_layout_t *stored_data;         /**< [EDS#734] */
    uint16_t                        stored_data_count;
    bool                            stored_data_persist; /**< NVM_KEY_DTC_STORED_DATA; false = RAM only. */
} dtc_data_store_layout_t;

/**
 * @brief Application extended-data callback (content DTC_EXTDATA_APP).
 * Called at capture, in the monitor's thread, without any EDS lock (see the
 * THREAD CONTRACT above). Fill exactly @p len bytes.
 * @return UDS_STATUS_OK, or any error: the record is then left as it was.
 */
typedef uds_status_t (*dtc_extdata_cb_t)(uint32_t dtc_code, uint8_t record_number,
                                         uint8_t *buf, uint16_t len);

#if EDS_DTC_DATA_STORE_ENABLED

/* --------------------------------------------------------------------------
 * Set-up (before any thread calls dtc_database_set_status())
 * -------------------------------------------------------------------------- */

/**
 * @brief Register the layout and empty both pools.
 * Call after every DTC and DID is registered and before dtc_mirror_load().
 * Refused, with nothing registered, when: a DTC is not registered; a record
 * number is outside the ranges above or repeated for a DTC; a DTC's records
 * are not contiguous or not ascending; offsets do not pack from 0; a pool
 * is too small; a snapshot DID is unknown, not readable, without read_cb, or
 * its lengths do not add up; an extended-data record's length is wrong for
 * its content; an aging counter in a build without EDS_DTC_OPERATION_CYCLE
 * (EDS#827), or one whose offset is not 0; a DTC has more than DTC_DATA_STORE_MAX_RECORDS_PER_DTC records
 * or captures more than EDS_DTC_CAPTURE_MAX_BYTES; a persisted pool is over
 * NVM_MAX_RECORD_BYTES - DTC_DATA_STORE_NVM_OVERHEAD; or the largest 0x19
 * response it allows (0x03, 0x04 and 0x06 per DTC, 0x16 and 0x1A
 * across DTCs) is over UDS_MAX_PAYLOAD_LEN (no NRC 0x14 at run time,
 * ISO 14229-1:2026 Table 336). [EDS#734] With the stored-data pool, the same
 * rules for stored-data records (number 0x01-0xFE; DIDs as for a snapshot;
 * the records count towards the per-DTC limits) and the 0x05 response for
 * 0xFF (every record of every DTC stored) up to UDS_MAX_PAYLOAD_LEN.
 * @param[in] layout  The layout, or NULL to remove it. Must stay valid.
 * @return UDS_STATUS_OK, UDS_STATUS_ERR_NOT_INITIALIZED (DTC database) or
 *         UDS_STATUS_ERR_INVALID_PARAM.
 */
uds_status_t dtc_data_store_set_layout(const dtc_data_store_layout_t *layout);

/** @brief Register the extended-data callback (NULL removes it: app records
 *         are then not captured). */
void dtc_data_store_set_extdata_cb(dtc_extdata_cb_t cb);

/* --------------------------------------------------------------------------
 * Reads (SID 0x19). Layout accessors need no lock: the layout is const.
 * -------------------------------------------------------------------------- */

/** @brief Number of snapshot records in the layout (0 without one). */
uint16_t dtc_data_store_snapshot_count(void);

/** @brief Snapshot record @p index of the layout, or NULL. */
const dtc_snapshot_layout_t *dtc_data_store_snapshot_at(uint16_t index);

/** @brief Number of extended-data records in the layout (0 without one). */
uint16_t dtc_data_store_extdata_count(void);

/** @brief Extended-data record @p index of the layout, or NULL. */
const dtc_extdata_layout_t *dtc_data_store_extdata_at(uint16_t index);

/**
 * @brief Copy one snapshot record's data, under the DTC lock.
 * @param[in]  index   Layout index.
 * @param[out] out     At least the record's length bytes.
 * @param[in]  out_cap Size of @p out.
 * @param[out] stored  true if the record holds a capture (data copied).
 * @return UDS_STATUS_OK, UDS_STATUS_ERR_NULL_PTR or UDS_STATUS_ERR_INVALID_PARAM.
 */
uds_status_t dtc_data_store_read_snapshot(uint16_t index, uint8_t *out,
                                          uint16_t out_cap, bool *stored);

/** @brief As dtc_data_store_read_snapshot(), for an extended-data record. */
uds_status_t dtc_data_store_read_extdata(uint16_t index, uint8_t *out,
                                         uint16_t out_cap, bool *stored);

#if EDS_DTC_STORED_DATA_ENABLED
/** @brief [EDS#734] Number of stored-data records in the layout (0 without one). */
uint16_t dtc_data_store_stored_data_count(void);

/** @brief [EDS#734] Stored-data record @p index of the layout, or NULL. */
const dtc_stored_data_layout_t *dtc_data_store_stored_data_at(uint16_t index);

/** @brief [EDS#734] As dtc_data_store_read_snapshot(), for a stored-data record. */
uds_status_t dtc_data_store_read_stored_data(uint16_t index, uint8_t *out,
                                             uint16_t out_cap, bool *stored);
#endif /* EDS_DTC_STORED_DATA_ENABLED */

/* --------------------------------------------------------------------------
 * Persistence (config/dtc_mirror.c, with the status mirror)
 * -------------------------------------------------------------------------- */

/**
 * @brief Write each persisted, non-empty pool to its NVM key.
 * Called by dtc_mirror_flush_all(), so with #632's dirty flag and interval.
 * Does nothing (no NVM write) without a persisted pool.
 * @return UDS_STATUS_OK or the first nvm_store_write() error.
 */
uds_status_t dtc_data_store_save(void);

/**
 * @brief Restore each persisted pool from NVM. All or nothing per key.
 * No record, or one whose header names another layout or pool length (a
 * firmware update changed the layout): the pool stays empty, UDS_STATUS_OK.
 * A record that fails its magic, version, length or CRC check: nothing
 * applied, UDS_STATUS_ERR_NVM_DATA_CORRUPT.
 */
uds_status_t dtc_data_store_load(void);

/* --------------------------------------------------------------------------
 * Capture and clear: for config/dtc_database.c only
 * -------------------------------------------------------------------------- */

/** @brief One DTC's capture, filled without any lock. */
typedef struct {
    uint8_t  data[EDS_DTC_CAPTURE_MAX_BYTES];
    uint16_t ok_mask;    /**< Bit i: the DTC's i-th snapshot/app/stored-data record was read. */
} dtc_data_capture_t;

/** @brief true if @p dtc_code has any record in the layout. No lock needed. */
bool dtc_data_store_has_records(uint32_t dtc_code);

/** @brief Step 2 of CAPTURE: read the DTC's DIDs and app records (then its
 *         stored-data DIDs [EDS#734]) into @p cap.
 *         No lock taken; runs the application's callbacks. */
void dtc_data_store_capture(uint32_t dtc_code, dtc_data_capture_t *cap);

/** @brief Step 3 of CAPTURE: store @p cap per the update rules and count the
 *         occurrence. Caller holds the DTC lock. */
void dtc_data_store_commit_locked(uint32_t dtc_code, const dtc_data_capture_t *cap);

/** @brief Forget every record of @p dtc_code (0x14). Caller holds the DTC lock. */
void dtc_data_store_clear_locked(uint32_t dtc_code);

#else /* !EDS_DTC_DATA_STORE_ENABLED: no pool, nothing stored, no code. */

static inline uds_status_t dtc_data_store_set_layout(const dtc_data_store_layout_t *layout)
{
    return (layout == NULL) ? UDS_STATUS_OK : UDS_STATUS_ERR_INVALID_PARAM;
}
static inline void dtc_data_store_set_extdata_cb(dtc_extdata_cb_t cb)
{
    if (cb != NULL) {
        /* no store in this build: nothing to call it for */
    }
}
static inline uint16_t dtc_data_store_snapshot_count(void) { return 0U; }
static inline const dtc_snapshot_layout_t *dtc_data_store_snapshot_at(uint16_t index)
{
    (void)index;
    return NULL;
}
static inline uint16_t dtc_data_store_extdata_count(void) { return 0U; }
static inline const dtc_extdata_layout_t *dtc_data_store_extdata_at(uint16_t index)
{
    (void)index;
    return NULL;
}
static inline uds_status_t dtc_data_store_read_snapshot(uint16_t index, uint8_t *out,
                                                        uint16_t out_cap, bool *stored)
{
    (void)index; (void)out; (void)out_cap; (void)stored;
    return UDS_STATUS_ERR_INVALID_PARAM;
}
static inline uds_status_t dtc_data_store_read_extdata(uint16_t index, uint8_t *out,
                                                       uint16_t out_cap, bool *stored)
{
    (void)index; (void)out; (void)out_cap; (void)stored;
    return UDS_STATUS_ERR_INVALID_PARAM;
}
static inline uds_status_t dtc_data_store_save(void) { return UDS_STATUS_OK; }
static inline uds_status_t dtc_data_store_load(void) { return UDS_STATUS_OK; }
static inline bool dtc_data_store_has_records(uint32_t dtc_code)
{
    (void)dtc_code;
    return false;
}
static inline void dtc_data_store_clear_locked(uint32_t dtc_code) { (void)dtc_code; }

#endif /* EDS_DTC_DATA_STORE_ENABLED */

#if defined(UNIT_TEST) && EDS_DTC_DATA_STORE_ENABLED
/** @brief Remove the layout and callback, empty the pools. Test use only. */
void dtc_data_store_test_reset(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* DTC_DATA_STORE_H */
