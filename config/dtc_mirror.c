// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: config/dtc_mirror.c
 *
 * PURPOSE: DTC NVM mirror implementation.
 *
 * SAFETY  : ASIL-B candidate. Persists ConfirmedDTC status bits.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#include "dtc_mirror.h"
#include "dtc_database.h"
#include "dtc_data_store.h"   /* [EDS#388] snapshot / extended-data keys */
#include "nvm_store.h"
#include "uds_types.h"
#include "uds_transfer_ctx.h" /* uds_transfer_crc32_update/finalise — shared CRC-32
                                * engine also used by the transfer/flashing path
                                * (core/uds_transfer_ctx.c). Reused here rather than
                                * reimplemented: config/ is downstream of core/ in the
                                * declared build-layer order (see CMakeLists.txt —
                                * "application -> core -> transport -> config ->
                                * platform"), core/ is already a global include dir
                                * for the app target, and core/ has no dependency back
                                * on config/, so this does not create a layering
                                * inversion. */

#include <string.h>
#include <stdint.h>

/* --------------------------------------------------------------------------
 * Build-time sizing guarantee (issue #123)
 * -------------------------------------------------------------------------- */

/*
 * DTC_MIRROR_MAX_BYTES (computed FROM DTC_MIRROR_MAX_PERSISTED_DTCS, see
 * dtc_mirror.h) must never exceed the platform's per-record NVM cap. This
 * is what makes DTC_MIRROR_MAX_PERSISTED_DTCS a real guarantee rather than
 * a comment: if a future change to any of the wire-format sizing constants
 * (header bytes, entry bytes, the persisted-DTC cap) breaks the inequality,
 * the BUILD fails here instead of nvm_store_write() silently rejecting the
 * mirror write at runtime — the original issue #123 failure mode.
 *
 * MISRA_ANALYSIS guard: cppcheck's MISRA addon reports _Static_assert as
 * "Rule N/A" (not covered by any MISRA rule), which would inflate the
 * open-violation count. misra_analysis.py defines MISRA_ANALYSIS=1 during
 * static analysis passes to exclude this assertion from that pass only;
 * GCC and Clang always see it. Same pattern as core/uds_types.h.
 */
#if defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L) && !defined(MISRA_ANALYSIS)
_Static_assert(
    DTC_MIRROR_MAX_BYTES <= NVM_MAX_RECORD_BYTES,
    "DTC_MIRROR_MAX_BYTES exceeds NVM_MAX_RECORD_BYTES — the DTC mirror "
    "would silently fail to persist at worst-case fault load (issue #123). "
    "Lower DTC_MIRROR_MAX_PERSISTED_DTCS in dtc_mirror.h, or raise "
    "NVM_MAX_RECORD_BYTES in platform/nvm_store.h after checking every "
    "other NVM_KEY_* consumer of that shared cap."
);
#endif

#if EDS_DTC_OPERATION_CYCLE && defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L) \
    && !defined(MISRA_ANALYSIS)
/* [EDS#827] The aging record is serialized into s_mirror_buf. */
_Static_assert(
    (DTC_MIRROR_HEADER_BYTES + (DTC_AGING_MAX_DTCS * DTC_MIRROR_ENTRY_BYTES)
     + DTC_MIRROR_CRC_BYTES) <= DTC_MIRROR_MAX_BYTES,
    "NVM_KEY_DTC_AGING does not fit the mirror buffer (EDS#827)"
);
#endif

/* --------------------------------------------------------------------------
 * Internal state
 * -------------------------------------------------------------------------- */

static bool s_initialized = false;

/* [EDS#632] ms since the last mirror write (saturates at the interval). */
static uint32_t s_since_write_ms = 0U;

/* Serialization buffer — sized for max DTC mirror payload. */
static uint8_t s_mirror_buf[DTC_MIRROR_MAX_BYTES];

/* --------------------------------------------------------------------------
 * Internal CRC helper
 * -------------------------------------------------------------------------- */

/**
 * @brief Compute the CRC-32 used to protect a serialized mirror record.
 *
 * Thin wrapper around the shared transfer-service CRC-32 engine, using the
 * same init/finalise convention as its other callers (the flash_ops drivers
 * under platform/zephyr and platform/freertos).
 */
static uint32_t mirror_crc32(const uint8_t *data, size_t len)
{
    uint32_t crc = uds_transfer_crc32_update((uint32_t)0xFFFFFFFFUL, data, (uint32_t)len);

    return uds_transfer_crc32_finalise(crc);
}

/* --------------------------------------------------------------------------
 * Internal serialization helpers
 * -------------------------------------------------------------------------- */

/**
 * @brief Serialize the live DTC table into s_mirror_buf, with the new v1
 *        integrity header (magic + version + count) and CRC-32 trailer.
 *
 * Format: [magic:2][version:1][count:2][code_b2][code_b1][code_b0][status] × n [crc32:4]
 *
 * Writes every status byte as the live database holds it. There is no
 * "write 0x50 for all" mode: a clear changes RAM first and then persists RAM,
 * so NVM never disagrees with RAM [EDS#534].
 *
 * @param[out] out_len  Number of bytes written into s_mirror_buf.
 */
static uds_status_t mirror_serialize(size_t *out_len)
{
    size_t   pos;
    uint16_t count;
    uint32_t crc;

    pos = (size_t)0U;

    s_mirror_buf[pos++] = DTC_MIRROR_MAGIC_0;
    s_mirror_buf[pos++] = DTC_MIRROR_MAGIC_1;
    s_mirror_buf[pos++] = DTC_MIRROR_FORMAT_VERSION;

    /* Reserve 2 bytes for count — filled in after the entry loop. */
    s_mirror_buf[pos++] = (uint8_t)0U;
    s_mirror_buf[pos++] = (uint8_t)0U;

    count = (uint16_t)0U;

    /* Iterate using the dtc_database export accessor. Bounded by
     * DTC_MIRROR_MAX_PERSISTED_DTCS (issue #123), not UDS_MAX_DTC_COUNT:
     * dtc_database may hold more entries than the mirror can persist within
     * NVM_MAX_RECORD_BYTES. Entries at index >= the cap are simply not
     * written — the buffer-full break below is a redundant safety net,
     * not the primary mechanism now that this loop bound already matches
     * DTC_MIRROR_MAX_BYTES's derivation. */
    {
        uint16_t max_dtcs = (uint16_t)DTC_MIRROR_MAX_PERSISTED_DTCS;
        uint16_t idx;

        for (idx = (uint16_t)0U; idx < max_dtcs; idx++) {
            uint32_t dtc_code;
            uint8_t  status_byte;
            uds_status_t rc;

            rc = dtc_database_get_by_index(idx, &dtc_code, &status_byte);
            if (rc == UDS_STATUS_ERR_DID_NOT_FOUND) {
                break; /* Past end of registered table */
            }
            if (rc != UDS_STATUS_OK) {
                continue;
            }

            /* Leave room for this entry AND the trailing CRC. */
            if ((pos + (size_t)DTC_MIRROR_ENTRY_BYTES + (size_t)DTC_MIRROR_CRC_BYTES)
                > (size_t)DTC_MIRROR_MAX_BYTES) {
                break; /* Buffer full — should never happen with correct sizing */
            }

            /* 3-byte DTC code big-endian + 1-byte status. */
            s_mirror_buf[pos++] = (uint8_t)((dtc_code >> 16U) & 0xFFU);
            s_mirror_buf[pos++] = (uint8_t)((dtc_code >>  8U) & 0xFFU);
            s_mirror_buf[pos++] = (uint8_t)((dtc_code       ) & 0xFFU);
            s_mirror_buf[pos++] = status_byte;
            count++;
        }
    }

    /* Back-fill count in header. */
    s_mirror_buf[3] = (uint8_t)((count >> 8U) & 0xFFU);
    s_mirror_buf[4] = (uint8_t)( count         & 0xFFU);

    /* CRC-32 over [version..last entry byte], i.e. everything written so
     * far except the 2 magic bytes. */
    crc = mirror_crc32(&s_mirror_buf[2], pos - (size_t)2U);

    s_mirror_buf[pos++] = (uint8_t)((crc >> 24U) & 0xFFU);
    s_mirror_buf[pos++] = (uint8_t)((crc >> 16U) & 0xFFU);
    s_mirror_buf[pos++] = (uint8_t)((crc >>  8U) & 0xFFU);
    s_mirror_buf[pos++] = (uint8_t)( crc         & 0xFFU);

    *out_len = pos;
    return UDS_STATUS_OK;
}

/* [EDS#145] Wire order of the records (no cast to enum: MISRA 10.5). */
static const dtc_record_t k_record_order[DTC_RECORD_COUNT] = {
    DTC_RECORD_FIRST_TEST_FAILED,
    DTC_RECORD_FIRST_CONFIRMED,
    DTC_RECORD_MOST_RECENT_TEST_FAILED,
    DTC_RECORD_MOST_RECENT_CONFIRMED
};

/* [EDS#145] Write the first/most recent records to NVM_KEY_DTC_RECORDS. */
static uds_status_t records_write(void)
{
    uint8_t      buf[DTC_RECORDS_BYTES];
    size_t       pos = (size_t)0U;
    uint32_t     r;
    uint32_t     crc;
    uint32_t     code;

    buf[pos++] = DTC_RECORDS_MAGIC_0;
    buf[pos++] = DTC_RECORDS_MAGIC_1;
    buf[pos++] = DTC_RECORDS_FORMAT_VERSION;
    for (r = 0U; r < (uint32_t)DTC_RECORD_COUNT; r++) {
        code = 0U;
        (void)dtc_database_get_record(k_record_order[r], &code);
        buf[pos++] = (uint8_t)((code >> 16U) & 0xFFU);
        buf[pos++] = (uint8_t)((code >>  8U) & 0xFFU);
        buf[pos++] = (uint8_t)( code         & 0xFFU);
    }
    crc = mirror_crc32(&buf[2], pos - (size_t)2U);
    buf[pos++] = (uint8_t)((crc >> 24U) & 0xFFU);
    buf[pos++] = (uint8_t)((crc >> 16U) & 0xFFU);
    buf[pos++] = (uint8_t)((crc >>  8U) & 0xFFU);
    buf[pos++] = (uint8_t)( crc         & 0xFFU);

    return nvm_store_write((uint16_t)NVM_KEY_DTC_RECORDS, buf, pos);
}

/* [EDS#145] Restore the first/most recent records, all or nothing. */
static uds_status_t records_load(void)
{
    uint8_t      buf[DTC_RECORDS_BYTES + 1U];   /* +1: detect an overlong record */
    size_t       bytes_read = (size_t)0U;
    uint32_t     r;
    uint32_t     crc_stored;
    uds_status_t rc;

    rc = nvm_store_read((uint16_t)NVM_KEY_DTC_RECORDS, buf, sizeof(buf), &bytes_read);
    if (rc == UDS_STATUS_ERR_DID_NOT_FOUND) {
        return UDS_STATUS_OK;   /* None yet: written by the first flush. */
    }
    if (rc != UDS_STATUS_OK) {
        return UDS_STATUS_ERR_PLATFORM;
    }
    if ((bytes_read == (size_t)NVM_STORE_DELETE_SENTINEL_LEN)
            && (buf[0] == (uint8_t)NVM_STORE_DELETE_SENTINEL_BYTE)) {
        return UDS_STATUS_OK;   /* Cleared by erase_all() on this backend. */
    }
    if ((bytes_read != (size_t)DTC_RECORDS_BYTES)
            || (buf[0] != DTC_RECORDS_MAGIC_0) || (buf[1] != DTC_RECORDS_MAGIC_1)
            || (buf[2] != DTC_RECORDS_FORMAT_VERSION)) {
        return UDS_STATUS_ERR_NVM_DATA_CORRUPT;
    }
    crc_stored = ((uint32_t)buf[15] << 24U) | ((uint32_t)buf[16] << 16U)
               | ((uint32_t)buf[17] <<  8U) |  (uint32_t)buf[18];
    if (mirror_crc32(&buf[2], (size_t)13U) != crc_stored) {
        return UDS_STATUS_ERR_NVM_DATA_CORRUPT;
    }

    for (r = 0U; r < (uint32_t)DTC_RECORD_COUNT; r++) {
        size_t   pos  = (size_t)3U + ((size_t)r * (size_t)3U);
        uint32_t code = ((uint32_t)buf[pos] << 16U)
                      | ((uint32_t)buf[pos + 1U] << 8U)
                      |  (uint32_t)buf[pos + 2U];
        /* A DTC removed by a firmware update leaves its record empty. */
        (void)dtc_database_restore_record(k_record_order[r], code);
    }
    return UDS_STATUS_OK;
}

#if EDS_DTC_OPERATION_CYCLE
/* [EDS#827] Write the aging counters of the DTCs with a threshold to
 * NVM_KEY_DTC_AGING. Serialized into s_mirror_buf, after the mirror record
 * has been written from it (one flush at a time: the tick thread or 0x14). */
static uds_status_t aging_write(void)
{
    size_t   pos = (size_t)DTC_MIRROR_HEADER_BYTES;
    uint16_t count = (uint16_t)0U;
    uint16_t idx;
    uint32_t crc;

    s_mirror_buf[0] = DTC_AGING_MAGIC_0;
    s_mirror_buf[1] = DTC_AGING_MAGIC_1;
    s_mirror_buf[2] = DTC_AGING_FORMAT_VERSION;

    for (idx = (uint16_t)0U; idx < (uint16_t)UDS_MAX_DTC_COUNT; idx++) {
        uint32_t code;
        uint8_t  counter;
        uint8_t  threshold;

        if (dtc_database_get_aging_by_index(idx, &code, &counter, &threshold)
                != UDS_STATUS_OK) {
            break;   /* past the last DTC */
        }
        if ((threshold == 0U) || (count >= (uint16_t)DTC_AGING_MAX_DTCS)) {
            continue;   /* does not age; the cap is enforced at set time */
        }
        s_mirror_buf[pos++] = (uint8_t)((code >> 16U) & 0xFFU);
        s_mirror_buf[pos++] = (uint8_t)((code >>  8U) & 0xFFU);
        s_mirror_buf[pos++] = (uint8_t)( code         & 0xFFU);
        s_mirror_buf[pos++] = counter;
        count++;
    }
    s_mirror_buf[3] = (uint8_t)((count >> 8U) & 0xFFU);
    s_mirror_buf[4] = (uint8_t)( count        & 0xFFU);

    crc = mirror_crc32(&s_mirror_buf[2], pos - (size_t)2U);
    s_mirror_buf[pos++] = (uint8_t)((crc >> 24U) & 0xFFU);
    s_mirror_buf[pos++] = (uint8_t)((crc >> 16U) & 0xFFU);
    s_mirror_buf[pos++] = (uint8_t)((crc >>  8U) & 0xFFU);
    s_mirror_buf[pos++] = (uint8_t)( crc         & 0xFFU);

    return nvm_store_write((uint16_t)NVM_KEY_DTC_AGING, s_mirror_buf, pos);
}

/* [EDS#827] Restore the aging counters, all or nothing. Reads into
 * s_mirror_buf: boot only, before the first flush. */
static uds_status_t aging_load(void)
{
    size_t       bytes_read = (size_t)0U;
    size_t       pos;
    uint16_t     count;
    uint16_t     i;
    uint32_t     crc_stored;
    uds_status_t rc;

    rc = nvm_store_read((uint16_t)NVM_KEY_DTC_AGING, s_mirror_buf,
                        sizeof(s_mirror_buf), &bytes_read);
    if (rc == UDS_STATUS_ERR_DID_NOT_FOUND) {
        return UDS_STATUS_OK;   /* None yet: counters 0. */
    }
    if (rc != UDS_STATUS_OK) {
        return UDS_STATUS_ERR_PLATFORM;
    }
    if ((bytes_read == (size_t)NVM_STORE_DELETE_SENTINEL_LEN)
            && (s_mirror_buf[0] == (uint8_t)NVM_STORE_DELETE_SENTINEL_BYTE)) {
        return UDS_STATUS_OK;   /* Cleared by erase_all() on this backend. */
    }
    if ((bytes_read < ((size_t)DTC_MIRROR_HEADER_BYTES + (size_t)DTC_MIRROR_CRC_BYTES))
            || (s_mirror_buf[0] != DTC_AGING_MAGIC_0) || (s_mirror_buf[1] != DTC_AGING_MAGIC_1)
            || (s_mirror_buf[2] != DTC_AGING_FORMAT_VERSION)) {
        return UDS_STATUS_ERR_NVM_DATA_CORRUPT;
    }
    count  = (uint16_t)((uint16_t)s_mirror_buf[3] << 8U);
    count |= (uint16_t)s_mirror_buf[4];
    if ((count > (uint16_t)DTC_AGING_MAX_DTCS)
            || (bytes_read != ((size_t)DTC_MIRROR_HEADER_BYTES
                               + ((size_t)count * (size_t)DTC_MIRROR_ENTRY_BYTES)
                               + (size_t)DTC_MIRROR_CRC_BYTES))) {
        return UDS_STATUS_ERR_NVM_DATA_CORRUPT;
    }
    crc_stored = ((uint32_t)s_mirror_buf[bytes_read - 4U] << 24U)
               | ((uint32_t)s_mirror_buf[bytes_read - 3U] << 16U)
               | ((uint32_t)s_mirror_buf[bytes_read - 2U] <<  8U)
               |  (uint32_t)s_mirror_buf[bytes_read - 1U];
    if (mirror_crc32(&s_mirror_buf[2], bytes_read - (size_t)6U) != crc_stored) {
        return UDS_STATUS_ERR_NVM_DATA_CORRUPT;
    }

    pos = (size_t)DTC_MIRROR_HEADER_BYTES;
    for (i = (uint16_t)0U; i < count; i++) {
        uint32_t code = ((uint32_t)s_mirror_buf[pos] << 16U)
                      | ((uint32_t)s_mirror_buf[pos + 1U] << 8U)
                      |  (uint32_t)s_mirror_buf[pos + 2U];
        /* A DTC removed by a firmware update, or one without a threshold
         * now, is skipped. */
        (void)dtc_database_restore_aging(code, s_mirror_buf[pos + 3U]);
        pos += (size_t)DTC_MIRROR_ENTRY_BYTES;
    }
    return UDS_STATUS_OK;
}
#endif /* EDS_DTC_OPERATION_CYCLE */

/* --------------------------------------------------------------------------
 * Public API implementations
 * -------------------------------------------------------------------------- */

uds_status_t dtc_mirror_init(void)
{
    if (s_initialized) {
        return UDS_STATUS_ERR_ALREADY_INITIALIZED;
    }

    (void)memset(s_mirror_buf, 0, sizeof(s_mirror_buf));
    s_initialized = true;
    return UDS_STATUS_OK;
}

uds_status_t dtc_mirror_load(void)
{
    /* [EDS#860] The record is read into s_mirror_buf, not a stack buffer:
     * 509 B on the stack stayed live under records_load(),
     * dtc_data_store_load() and aging_load(), and overflowed the 1 KB main
     * thread on the NUCLEO-H753ZI at the first boot with a stored DTC. The
     * load runs at boot, before the first flush (dtc_mirror_tick_1ms() runs
     * from the diagnostics task, started after it), as aging_load() below
     * already assumes; each later step reads its own key. */
    uint8_t *const buf = s_mirror_buf;
    size_t   bytes_read;
    uint16_t count;
    size_t   entries_bytes;
    size_t   expected_total;
    size_t   pos;
    uint16_t i;
    uint32_t crc_computed;
    uint32_t crc_stored;
    uds_status_t rc;

    if (!s_initialized) {
        return UDS_STATUS_ERR_NOT_INITIALIZED;
    }

#if EDS_DTC_OPERATION_CYCLE
    /* [EDS#827] The restore runs now, whatever it finds (no record, no NVM,
     * a bad record: the counters stay 0). This runs in uds_stack_init(),
     * before the application can start a cycle, so no cycle start can step
     * the counters before they are restored below. */
    dtc_database_note_mirror_loaded();
#endif

    if (!nvm_store_is_ready()) {
        return UDS_STATUS_ERR_NOT_INITIALIZED;
    }

    rc = nvm_store_read((uint16_t)NVM_KEY_DTC_MIRROR, buf, sizeof(s_mirror_buf), &bytes_read);
    if (rc == UDS_STATUS_ERR_DID_NOT_FOUND) {
        /* First boot — no mirror yet. This is normal. */
        return UDS_STATUS_OK;
    }
    if (rc != UDS_STATUS_OK) {
        return UDS_STATUS_ERR_PLATFORM;
    }

    /*
     * MIGRATION (issue #114, deliberate decision — see dtc_mirror.h): a
     * record too short to hold a v1 header, or whose leading bytes do not
     * match the v1 magic, is treated as "no valid v1 mirror present" and
     * discarded exactly like the first-boot case above (OK, nothing
     * applied). This bucket also covers a legacy pre-header record written
     * by firmware built before this fix — it cannot be safely told apart
     * from unrelated short/garbage data by shape alone, so it is not
     * specially parsed. Losing legacy DTC history once, on first boot
     * after upgrading to this fix, is an accepted, documented trade-off.
     * A record that DOES carry the v1 magic is fully validated below —
     * any failure from here on is reported distinctly as
     * UDS_STATUS_ERR_NVM_DATA_CORRUPT rather than folded into this bucket.
     */
    if (bytes_read < (size_t)DTC_MIRROR_HEADER_BYTES) {
        return UDS_STATUS_OK;
    }
    if ((buf[0] != DTC_MIRROR_MAGIC_0) || (buf[1] != DTC_MIRROR_MAGIC_1)) {
        return UDS_STATUS_OK;
    }

    if (buf[2] != DTC_MIRROR_FORMAT_VERSION) {
        /* Known magic, unsupported/foreign version — cannot safely
         * reinterpret the layout. Distinct corrupt condition. */
        return UDS_STATUS_ERR_NVM_DATA_CORRUPT;
    }

    count  = (uint16_t)((uint16_t)buf[3] << 8U);
    count |= (uint16_t)  buf[4];

    if (count > (uint16_t)DTC_MIRROR_MAX_PERSISTED_DTCS) {
        /* Declared count exceeds the largest count this build could ever
         * have WRITTEN (issue #123: the mirror now caps what it persists
         * at DTC_MIRROR_MAX_PERSISTED_DTCS, not UDS_MAX_DTC_COUNT) —
         * cannot be a genuine record from this format. */
        return UDS_STATUS_ERR_NVM_DATA_CORRUPT;
    }

    entries_bytes  = (size_t)count * (size_t)DTC_MIRROR_ENTRY_BYTES;
    expected_total = (size_t)DTC_MIRROR_HEADER_BYTES + entries_bytes
                    + (size_t)DTC_MIRROR_CRC_BYTES;

    if (bytes_read != expected_total) {
        /* Truncated (or overlong) relative to what the header declares. */
        return UDS_STATUS_ERR_NVM_DATA_CORRUPT;
    }

    /*
     * Validate the CRC-32 over the whole record (version+count+entries)
     * BEFORE applying anything. This is what makes a corrupt record
     * all-or-nothing instead of the original partial-apply bug: no
     * dtc_database_restore_status() call happens until every check above and
     * this CRC check have passed.
     */
    crc_computed = mirror_crc32(&buf[2], (size_t)3U + entries_bytes);
    crc_stored   = ((uint32_t)buf[expected_total - 4U] << 24U)
                 | ((uint32_t)buf[expected_total - 3U] << 16U)
                 | ((uint32_t)buf[expected_total - 2U] <<  8U)
                 | ((uint32_t)buf[expected_total - 1U]       );

    if (crc_computed != crc_stored) {
        return UDS_STATUS_ERR_NVM_DATA_CORRUPT;
    }

    /* Record fully validated — apply every entry. */
    pos = (size_t)DTC_MIRROR_HEADER_BYTES;

    for (i = (uint16_t)0U; i < count; i++) {
        uint32_t dtc_code;
        uint8_t  status_byte;

        dtc_code   = ((uint32_t)buf[pos + 0U] << 16U)
                   | ((uint32_t)buf[pos + 1U] <<  8U)
                   | ((uint32_t)buf[pos + 2U]       );
        status_byte = buf[pos + 3U];
        pos += (size_t)DTC_MIRROR_ENTRY_BYTES;

        /*
         * Restore status byte — ignores DTCs not registered in the current
         * database (handles firmware updates that add/remove DTC codes).
         */
        (void)dtc_database_restore_status(dtc_code, status_byte);   /* [EDS#448] ungated restore */
    }

    rc = records_load();   /* [EDS#145] */
    {
        /* [EDS#388] Restored even if the first/most recent record is
         * corrupt: they are separate keys. The first error is returned. */
        uds_status_t rc_data = dtc_data_store_load();
        if (rc == UDS_STATUS_OK) {
            rc = rc_data;
        }
    }
#if EDS_DTC_OPERATION_CYCLE
    {
        /* [EDS#827] A separate key as well; the first error is returned. */
        uds_status_t rc_aging = aging_load();
        if (rc == UDS_STATUS_OK) {
            rc = rc_aging;
        }
    }
#endif
    return rc;
}

uds_status_t dtc_mirror_flush_all(void)
{
    size_t       serial_len;
    uds_status_t rc;

    if (!s_initialized) {
        return UDS_STATUS_ERR_NOT_INITIALIZED;
    }

    if (!nvm_store_is_ready()) {
        return UDS_STATUS_ERR_NOT_INITIALIZED;
    }

    /* [EDS#632] Take the flag before serializing: a change made while this
     * write runs sets it again and is written next time. */
    (void)dtc_database_take_unsaved();
    s_since_write_ms = 0U;

    /* [EDS#388] Snapshot and extended-data records first, then the status.
     * A power loss between the two keys then leaves, after a capture, a
     * record whose DTC status is the previous one, and, after a 0x14 (which
     * has not answered yet), records cleared under a status that was not:
     * never a cleared status with the old records still shown. */
    rc = dtc_data_store_save();
    if (rc == UDS_STATUS_OK) {
        rc = mirror_serialize(&serial_len);
    }
    if (rc == UDS_STATUS_OK) {
        rc = nvm_store_write((uint16_t)NVM_KEY_DTC_MIRROR, s_mirror_buf, serial_len);
    }
#if EDS_DTC_OPERATION_CYCLE
    if (rc == UDS_STATUS_OK) {
        rc = aging_write();     /* [EDS#827] after the status it counts for */
    }
#endif
    if (rc == UDS_STATUS_OK) {
        rc = records_write();   /* [EDS#145] */
    }
    if (rc != UDS_STATUS_OK) {
        dtc_database_mark_unsaved();   /* retried by dtc_mirror_tick_1ms() */
    }
    return rc;
}

void dtc_mirror_tick_1ms(void)
{
    if (!s_initialized) {
        return;
    }
    if (s_since_write_ms < (uint32_t)DTC_MIRROR_FLUSH_INTERVAL_MS) {
        s_since_write_ms++;
        return;
    }
    if (dtc_database_has_unsaved()) {
        (void)dtc_mirror_flush_all();
    }
}

uds_status_t dtc_mirror_save_one(uint32_t dtc_code, uint8_t status_byte)
{
    (void)dtc_code;
    (void)status_byte;

    /*
     * NVS does not support partial record update — each write replaces
     * the entire record. A 0x14 clear is written at once; monitor-path
     * changes go through dtc_mirror_tick_1ms() instead [EDS#632].
     */
    return dtc_mirror_flush_all();
}

uds_status_t dtc_mirror_clear_all(void)
{
    /* [EDS#534] Persist the live table and the records, exactly as a flush
     * does: the caller has already cleared RAM
     * (dtc_database_clear_non_permanent(): non-permanent DTCs to 0x50
     * [EDS#448], all four records emptied [EDS#145], permanent DTCs
     * untouched). This used to force 0x50 for every entry, so a permanent
     * DTC was written as cleared and the next boot restored that. */
    return dtc_mirror_flush_all();
}

bool dtc_mirror_is_ready(void)
{
    return s_initialized;
}

/* Test-only reset function.
 *
 * [MISRA 8.7] Guarded by UNIT_TEST so the symbol only exists in test builds.
 * The prototype in dtc_mirror.h is likewise guarded by UNIT_TEST.
 */
#ifdef UNIT_TEST
void dtc_mirror_test_reset(void)
{
    s_initialized    = false;
    s_since_write_ms = 0U;
}
#endif /* UNIT_TEST */

