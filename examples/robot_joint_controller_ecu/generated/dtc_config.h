/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: GENERATED — dtc_config.h
 *
 * ECU       : RobotJointController
 * Version   : 1.0.0
 * Generated : 2026-12-30T17:57:46Z
 *
 * PURPOSE: Per-example DTC table, exposed as an X-macro list so any
 *          translation unit that already links against this example's
 *          generated/ sources (e.g. harness/harness_ecu.c) can register
 *          this example's DTCs without a per-example switch statement —
 *          the same "compile against examples/<name>/generated/" mechanism
 *          did_handlers.c and routine_handlers.c already use (issue #158).
 *
 *          Architecture:
 *            diagnostics_config.yaml (dtcs section)
 *              -> tools/codegen.py (build_dtc_config_context)
 *                -> tools/templates/dtc_config.h.j2
 *                  -> generated/dtc_config.h  (this file)
 *
 *          NOTE: codegen.py's RENDER_PLAN lives in the public EDS repo.
 *          Wiring this template into that RENDER_PLAN is tracked as a
 *          follow-up there; until then this file is kept in sync by hand
 *          from each example's own generated/uds_init.c Step 5 block (the
 *          canonical, already-codegen-produced source of truth for that
 *          example's DTCs) — same content, just re-exposed as an X-macro
 *          list so harness_ecu.c can consume it generically.
 *
 * USAGE:
 *   #define REGISTER_ONE_DTC(code, severity, desc) \
 *       (void)dtc_database_register((uint32_t)(code), (uint8_t)(severity), (desc));
 *   GEN_DTC_TABLE(REGISTER_ONE_DTC)
 *   #undef REGISTER_ONE_DTC
 *
 * WARNING: DO NOT EDIT MANUALLY once codegen.py renders this template.
 *          Until then, regenerate by hand from this example's
 *          generated/uds_init.c Step 5 block if diagnostics_config.yaml's
 *          dtcs: section changes.
 *
 * SAFETY  : DTC codes and severities govern SID 0x19 (ReadDTCInformation)
 *           and SID 0x14 (ClearDiagnosticInformation) responses.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#ifndef DTC_CONFIG_H
#define DTC_CONFIG_H

/*
 * X-macro list of this example's DTCs: (code, severity byte, description).
 * Severity byte: ISO 14229-1:2026 Annex D.3 (tools/codegen.py
 * _DTC_SEVERITY_BYTES, EDS#145): e.g. 0x41 = check_at_next_halt.
 * Invoke as GEN_DTC_TABLE(X) with X(code, severity, desc) defined by the
 * caller; #undef X immediately after use.
 */
#define GEN_DTC_TABLE(X) \
    X((uint32_t)10486017UL, (uint8_t)0x81U, "Axis 0 motor over-temperature (> 85 °C)") \
    X((uint32_t)10486273UL, (uint8_t)0x81U, "Axis 0 drive over-current (> rated peak)") \
    X((uint32_t)10486019UL, (uint8_t)0x81U, "Axis 0 encoder signal loss (no valid position update > 50 ms)") \
    X((uint32_t)10486529UL, (uint8_t)0x41U, "Axis 0 positive soft limit exceeded") \
    X((uint32_t)10486530UL, (uint8_t)0x41U, "Axis 0 negative soft limit exceeded") \
    X((uint32_t)13631744UL, (uint8_t)0x41U, "Controller restarted after a fatal software error")

/* [Xaloqi/EDS#827] dtc_settings.operation_cycle: true. build_harness.sh builds
 * with EDS_DTC_OPERATION_CYCLE=1 when it reads this; harness_ecu.c sets the
 * thresholds with dtc_database_set_aging_threshold() as uds_init.c does
 * (Step 5.3): X(code, threshold) per DTC that ages. */
#define GEN_DTC_OPERATION_CYCLE 1
#define GEN_DTC_AGING_TABLE(X) \
    X((uint32_t)0xA00101UL, (uint8_t)3U) \
    X((uint32_t)0xD00100UL, (uint8_t)3U)

/* [Xaloqi/EDS#828] uds_settings.roe: SID 0x86 ResponseOnEvent. Firmware
 * builds it with CONFIG_EDS_ROE=y and the CONFIG_ lines codegen prints (the
 * generated uds_init.c checks them); build_harness.sh builds the harness
 * with EDS_ROE_ENABLED=1 and each GEN_ROE_CFLAG_<macro> below. */
#define GEN_ROE_ENABLED 1
#define GEN_ROE_CFLAG_EDS_ROE_CLIENT_MASK 0xFF
#define GEN_ROE_CFLAG_EDS_ROE_SCHEDULER_RATE_MS 10
#define GEN_ROE_CFLAG_EDS_ROE_MAX_STRT_RESPONSE 7
#define GEN_ROE_CFLAG_EDS_ROE_FIFO_DEPTH 8
#define GEN_ROE_CFLAG_EDS_EXEC_EVENT_TTL_MS 50

/* [EDS-toolchain#335] fault_record: did_handlers.c calls core/eds_fault_record.c.
 * build_harness.sh links it when it reads this. The harness has no retained
 * area and commits nothing: the DIDs answer "no fault". */
#define GEN_FAULT_RECORD 1

/* [Xaloqi/EDS#769] DTC snapshot / extended-data layout, as uds_init.c
 * (Step 5.4, Xaloqi/EDS#388) registers it with dtc_data_store_set_layout();
 * harness_ecu.c does the same. build_harness.sh sizes the pools from the two
 * macros below. Keep in step with the block in uds_init.c.j2
 * (tests/test_harness_dtc_layout.py compares the two). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "dtc_data_store.h"

#define GEN_DTC_SNAPSHOT_POOL_BYTES 34U
#define GEN_DTC_EXTDATA_POOL_BYTES  4U
#define GEN_HAVE_DTC_DATA_LAYOUT    1
/* [Xaloqi/EDS#734] Stored-data pool (0x19 0x05); build_harness.sh reads it.
 * With a smaller pool the store ignores the stored-data records and 0x05
 * answers NRC 0x12, so stop the build, as uds_init.c does. */
#define GEN_DTC_STORED_DATA_POOL_BYTES 6U
#if (EDS_DTC_STORED_DATA_POOL_BYTES < 6)
#error "dtc_config.h: build with EDS_DTC_STORED_DATA_POOL_BYTES >= 6 (EDS#734)"
#endif

/* Snapshot DIDs, one array per dtc_snapshots entry, in record order. */
static const uint16_t s_dtc_snap_dids_joint[2] = { 0xA003U, 0xA000U };
static const uint16_t s_dtc_snap_dids_fatal[5] = { 0xFD00U, 0xFD01U, 0xFD02U, 0xFD03U, 0xFD04U };

/* { DTC, record number, update rule, DID count, DIDs, pool offset, data bytes } */
static const dtc_snapshot_layout_t s_dtc_snapshot_layout[2] = {
    { (uint32_t)0xA00101UL, (uint8_t)0x01U, DTC_SNAPSHOT_UPDATE_LATEST, (uint8_t)2U, s_dtc_snap_dids_joint, (uint16_t)0U, (uint16_t)5U },
    { (uint32_t)0xD00100UL, (uint8_t)0x20U, DTC_SNAPSHOT_UPDATE_LATEST, (uint8_t)5U, s_dtc_snap_dids_fatal, (uint16_t)6U, (uint16_t)27U },
};

/* { DTC, record number, content, pool offset, data bytes } */
static const dtc_extdata_layout_t s_dtc_extdata_layout[4] = {
    { (uint32_t)0xA00101UL, (uint8_t)0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, (uint16_t)0U, (uint16_t)1U },
    { (uint32_t)0xA00101UL, (uint8_t)0x02U, DTC_EXTDATA_AGING_COUNTER, (uint16_t)0U, (uint16_t)1U },
    { (uint32_t)0xD00100UL, (uint8_t)0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, (uint16_t)2U, (uint16_t)1U },
    { (uint32_t)0xD00100UL, (uint8_t)0x02U, DTC_EXTDATA_AGING_COUNTER, (uint16_t)0U, (uint16_t)1U },
};

/* [Xaloqi/EDS#734] Stored-data DIDs (0x19 0x05), one array per
 * dtc_stored_data entry, in record order. */
static const uint16_t s_dtc_stored_dids_01[2] = { 0xA003U, 0xA000U };

/* { DTC, record number, update rule, DID count, DIDs, pool offset, data bytes } */
static const dtc_stored_data_layout_t s_dtc_stored_data_layout[1] = {
    { (uint32_t)0xA00101UL, (uint8_t)0x01U, DTC_SNAPSHOT_UPDATE_FIRST, (uint8_t)2U, s_dtc_stored_dids_01, (uint16_t)0U, (uint16_t)5U },
};

static const dtc_data_store_layout_t s_dtc_data_layout = {
    .snapshots         = s_dtc_snapshot_layout,
    .snapshot_count    = (uint16_t)2U,
    .snapshots_persist = true,
    .extdata           = s_dtc_extdata_layout,
    .extdata_count     = (uint16_t)4U,
    .extdata_persist   = true,
    .stored_data         = s_dtc_stored_data_layout,
    .stored_data_count   = (uint16_t)1U,
    .stored_data_persist = true,
};
#endif /* DTC_CONFIG_H */
