/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: GENERATED — dtc_config.h
 *
 * ECU       : BMS_MainController
 * Version   : 1.0.0
 * Generated : 2026-12-19T14:41:01Z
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
    X((uint32_t)13697280UL, (uint8_t)0x41U, "Cell group overvoltage — at least one cell group exceeded OV threshold") \
    X((uint32_t)13697536UL, (uint8_t)0x41U, "Cell group undervoltage — at least one cell group dropped below UV threshold") \
    X((uint32_t)13697792UL, (uint8_t)0x41U, "Cell overtemperature during discharge — cell NTC exceeded OT_discharge threshold") \
    X((uint32_t)13698048UL, (uint8_t)0x41U, "Cell overtemperature during charge — cell NTC exceeded OT_charge threshold") \
    X((uint32_t)13698304UL, (uint8_t)0x41U, "Pack overcurrent — pack current exceeded continuous current limit") \
    X((uint32_t)13698560UL, (uint8_t)0x41U, "Isolation fault — pack-to-chassis isolation resistance below 100 Ohm/V") \
    X((uint32_t)13698816UL, (uint8_t)0x41U, "Contactor weld detected — contactor failed to open on command") \
    X((uint32_t)13699072UL, (uint8_t)0x41U, "Current sensor fault — sensor output out of plausibility range or open circuit") \
    X((uint32_t)12583168UL, (uint8_t)0x41U, "CAN communication loss — no frames received from VSC/BCM for > 500 ms") \
    X((uint32_t)13699328UL, (uint8_t)0x41U, "BMS internal MCU fault — watchdog reset or RAM check failure on startup")

/* [Xaloqi/EDS#769] DTC snapshot / extended-data layout, as uds_init.c
 * (Step 5.4, Xaloqi/EDS#388) registers it with dtc_data_store_set_layout();
 * harness_ecu.c does the same. build_harness.sh sizes the pools from the two
 * macros below. Keep in step with the block in uds_init.c.j2
 * (tests/test_harness_dtc_layout.py compares the two). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "dtc_data_store.h"

#define GEN_DTC_SNAPSHOT_POOL_BYTES 108U
#define GEN_DTC_EXTDATA_POOL_BYTES  24U
#define GEN_HAVE_DTC_DATA_LAYOUT    1

/* Snapshot DIDs, one array per dtc_snapshots entry, in record order. */
static const uint16_t s_dtc_snap_dids_pack[4] = { 0xDB00U, 0xDB01U, 0xDD00U, 0xDE00U };
static const uint16_t s_dtc_snap_dids_cells[4] = { 0xDC01U, 0xDC02U, 0xDC03U, 0xDC04U };

/* { DTC, record number, update rule, DID count, DIDs, pool offset, data bytes } */
static const dtc_snapshot_layout_t s_dtc_snapshot_layout[12] = {
    { (uint32_t)0xD10100UL, (uint8_t)0x01U, DTC_SNAPSHOT_UPDATE_LATEST, (uint8_t)4U, s_dtc_snap_dids_pack, (uint16_t)0U, (uint16_t)8U },
    { (uint32_t)0xD10100UL, (uint8_t)0x02U, DTC_SNAPSHOT_UPDATE_FIRST, (uint8_t)4U, s_dtc_snap_dids_cells, (uint16_t)9U, (uint16_t)8U },
    { (uint32_t)0xD10200UL, (uint8_t)0x01U, DTC_SNAPSHOT_UPDATE_LATEST, (uint8_t)4U, s_dtc_snap_dids_pack, (uint16_t)18U, (uint16_t)8U },
    { (uint32_t)0xD10200UL, (uint8_t)0x02U, DTC_SNAPSHOT_UPDATE_FIRST, (uint8_t)4U, s_dtc_snap_dids_cells, (uint16_t)27U, (uint16_t)8U },
    { (uint32_t)0xD10300UL, (uint8_t)0x01U, DTC_SNAPSHOT_UPDATE_LATEST, (uint8_t)4U, s_dtc_snap_dids_pack, (uint16_t)36U, (uint16_t)8U },
    { (uint32_t)0xD10400UL, (uint8_t)0x01U, DTC_SNAPSHOT_UPDATE_LATEST, (uint8_t)4U, s_dtc_snap_dids_pack, (uint16_t)45U, (uint16_t)8U },
    { (uint32_t)0xD10500UL, (uint8_t)0x01U, DTC_SNAPSHOT_UPDATE_LATEST, (uint8_t)4U, s_dtc_snap_dids_pack, (uint16_t)54U, (uint16_t)8U },
    { (uint32_t)0xD10600UL, (uint8_t)0x01U, DTC_SNAPSHOT_UPDATE_LATEST, (uint8_t)4U, s_dtc_snap_dids_pack, (uint16_t)63U, (uint16_t)8U },
    { (uint32_t)0xD10700UL, (uint8_t)0x01U, DTC_SNAPSHOT_UPDATE_LATEST, (uint8_t)4U, s_dtc_snap_dids_pack, (uint16_t)72U, (uint16_t)8U },
    { (uint32_t)0xD10800UL, (uint8_t)0x01U, DTC_SNAPSHOT_UPDATE_LATEST, (uint8_t)4U, s_dtc_snap_dids_pack, (uint16_t)81U, (uint16_t)8U },
    { (uint32_t)0xC00100UL, (uint8_t)0x01U, DTC_SNAPSHOT_UPDATE_LATEST, (uint8_t)4U, s_dtc_snap_dids_pack, (uint16_t)90U, (uint16_t)8U },
    { (uint32_t)0xD10900UL, (uint8_t)0x01U, DTC_SNAPSHOT_UPDATE_LATEST, (uint8_t)4U, s_dtc_snap_dids_pack, (uint16_t)99U, (uint16_t)8U },
};

/* { DTC, record number, content, pool offset, data bytes } */
static const dtc_extdata_layout_t s_dtc_extdata_layout[12] = {
    { (uint32_t)0xD10100UL, (uint8_t)0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, (uint16_t)0U, (uint16_t)1U },
    { (uint32_t)0xD10100UL, (uint8_t)0x10U, DTC_EXTDATA_APP, (uint16_t)2U, (uint16_t)1U },
    { (uint32_t)0xD10200UL, (uint8_t)0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, (uint16_t)4U, (uint16_t)1U },
    { (uint32_t)0xD10200UL, (uint8_t)0x10U, DTC_EXTDATA_APP, (uint16_t)6U, (uint16_t)1U },
    { (uint32_t)0xD10300UL, (uint8_t)0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, (uint16_t)8U, (uint16_t)1U },
    { (uint32_t)0xD10400UL, (uint8_t)0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, (uint16_t)10U, (uint16_t)1U },
    { (uint32_t)0xD10500UL, (uint8_t)0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, (uint16_t)12U, (uint16_t)1U },
    { (uint32_t)0xD10600UL, (uint8_t)0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, (uint16_t)14U, (uint16_t)1U },
    { (uint32_t)0xD10700UL, (uint8_t)0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, (uint16_t)16U, (uint16_t)1U },
    { (uint32_t)0xD10800UL, (uint8_t)0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, (uint16_t)18U, (uint16_t)1U },
    { (uint32_t)0xC00100UL, (uint8_t)0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, (uint16_t)20U, (uint16_t)1U },
    { (uint32_t)0xD10900UL, (uint8_t)0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, (uint16_t)22U, (uint16_t)1U },
};

static const dtc_data_store_layout_t s_dtc_data_layout = {
    .snapshots         = s_dtc_snapshot_layout,
    .snapshot_count    = (uint16_t)12U,
    .snapshots_persist = true,
    .extdata           = s_dtc_extdata_layout,
    .extdata_count     = (uint16_t)12U,
    .extdata_persist   = true,
};
#endif /* DTC_CONFIG_H */
