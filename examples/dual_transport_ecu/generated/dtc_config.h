/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: GENERATED — dtc_config.h
 *
 * ECU       : DualTransportECU
 * Version   : 1.0.0
 * Generated : 2026-12-28T16:46:13Z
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
    X((uint32_t)12583168UL, (uint8_t)0x41U, "CAN bus communication loss") \
    X((uint32_t)12583424UL, (uint8_t)0x21U, "Diagnostic transport layer timeout")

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
#endif /* DTC_CONFIG_H */
