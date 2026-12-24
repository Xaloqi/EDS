/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: GENERATED — dtc_config.h
 *
 * ECU       : BasicECU_DoIP_Max
 * Version   : 1.6.0
 * Generated : 2026-12-24T09:08:21Z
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
    X((uint32_t)12583424UL, (uint8_t)0x21U, "Diagnostic transport layer timeout") \
    X((uint32_t)12648448UL, (uint8_t)0x21U, "Filler DTC C10000 for the table-ceiling WCET build") \
    X((uint32_t)12648449UL, (uint8_t)0x21U, "Filler DTC C10001 for the table-ceiling WCET build") \
    X((uint32_t)12648450UL, (uint8_t)0x21U, "Filler DTC C10002 for the table-ceiling WCET build") \
    X((uint32_t)12648451UL, (uint8_t)0x21U, "Filler DTC C10003 for the table-ceiling WCET build") \
    X((uint32_t)12648452UL, (uint8_t)0x21U, "Filler DTC C10004 for the table-ceiling WCET build") \
    X((uint32_t)12648453UL, (uint8_t)0x21U, "Filler DTC C10005 for the table-ceiling WCET build") \
    X((uint32_t)12648454UL, (uint8_t)0x21U, "Filler DTC C10006 for the table-ceiling WCET build") \
    X((uint32_t)12648455UL, (uint8_t)0x21U, "Filler DTC C10007 for the table-ceiling WCET build") \
    X((uint32_t)12648456UL, (uint8_t)0x21U, "Filler DTC C10008 for the table-ceiling WCET build") \
    X((uint32_t)12648457UL, (uint8_t)0x21U, "Filler DTC C10009 for the table-ceiling WCET build") \
    X((uint32_t)12648458UL, (uint8_t)0x21U, "Filler DTC C1000A for the table-ceiling WCET build") \
    X((uint32_t)12648459UL, (uint8_t)0x21U, "Filler DTC C1000B for the table-ceiling WCET build") \
    X((uint32_t)12648460UL, (uint8_t)0x21U, "Filler DTC C1000C for the table-ceiling WCET build") \
    X((uint32_t)12648461UL, (uint8_t)0x21U, "Filler DTC C1000D for the table-ceiling WCET build") \
    X((uint32_t)12648462UL, (uint8_t)0x21U, "Filler DTC C1000E for the table-ceiling WCET build") \
    X((uint32_t)12648463UL, (uint8_t)0x21U, "Filler DTC C1000F for the table-ceiling WCET build") \
    X((uint32_t)12648464UL, (uint8_t)0x21U, "Filler DTC C10010 for the table-ceiling WCET build") \
    X((uint32_t)12648465UL, (uint8_t)0x21U, "Filler DTC C10011 for the table-ceiling WCET build") \
    X((uint32_t)12648466UL, (uint8_t)0x21U, "Filler DTC C10012 for the table-ceiling WCET build") \
    X((uint32_t)12648467UL, (uint8_t)0x21U, "Filler DTC C10013 for the table-ceiling WCET build") \
    X((uint32_t)12648468UL, (uint8_t)0x21U, "Filler DTC C10014 for the table-ceiling WCET build") \
    X((uint32_t)12648469UL, (uint8_t)0x21U, "Filler DTC C10015 for the table-ceiling WCET build") \
    X((uint32_t)12648470UL, (uint8_t)0x21U, "Filler DTC C10016 for the table-ceiling WCET build") \
    X((uint32_t)12648471UL, (uint8_t)0x21U, "Filler DTC C10017 for the table-ceiling WCET build") \
    X((uint32_t)12648472UL, (uint8_t)0x21U, "Filler DTC C10018 for the table-ceiling WCET build") \
    X((uint32_t)12648473UL, (uint8_t)0x21U, "Filler DTC C10019 for the table-ceiling WCET build") \
    X((uint32_t)12648474UL, (uint8_t)0x21U, "Filler DTC C1001A for the table-ceiling WCET build") \
    X((uint32_t)12648475UL, (uint8_t)0x21U, "Filler DTC C1001B for the table-ceiling WCET build") \
    X((uint32_t)12648476UL, (uint8_t)0x21U, "Filler DTC C1001C for the table-ceiling WCET build") \
    X((uint32_t)12648477UL, (uint8_t)0x21U, "Filler DTC C1001D for the table-ceiling WCET build") \
    X((uint32_t)12648478UL, (uint8_t)0x21U, "Filler DTC C1001E for the table-ceiling WCET build") \
    X((uint32_t)12648479UL, (uint8_t)0x21U, "Filler DTC C1001F for the table-ceiling WCET build") \
    X((uint32_t)12648480UL, (uint8_t)0x21U, "Filler DTC C10020 for the table-ceiling WCET build") \
    X((uint32_t)12648481UL, (uint8_t)0x21U, "Filler DTC C10021 for the table-ceiling WCET build") \
    X((uint32_t)12648482UL, (uint8_t)0x21U, "Filler DTC C10022 for the table-ceiling WCET build") \
    X((uint32_t)12648483UL, (uint8_t)0x21U, "Filler DTC C10023 for the table-ceiling WCET build") \
    X((uint32_t)12648484UL, (uint8_t)0x21U, "Filler DTC C10024 for the table-ceiling WCET build") \
    X((uint32_t)12648485UL, (uint8_t)0x21U, "Filler DTC C10025 for the table-ceiling WCET build") \
    X((uint32_t)12648486UL, (uint8_t)0x21U, "Filler DTC C10026 for the table-ceiling WCET build") \
    X((uint32_t)12648487UL, (uint8_t)0x21U, "Filler DTC C10027 for the table-ceiling WCET build") \
    X((uint32_t)12648488UL, (uint8_t)0x21U, "Filler DTC C10028 for the table-ceiling WCET build") \
    X((uint32_t)12648489UL, (uint8_t)0x21U, "Filler DTC C10029 for the table-ceiling WCET build") \
    X((uint32_t)12648490UL, (uint8_t)0x21U, "Filler DTC C1002A for the table-ceiling WCET build") \
    X((uint32_t)12648491UL, (uint8_t)0x21U, "Filler DTC C1002B for the table-ceiling WCET build") \
    X((uint32_t)12648492UL, (uint8_t)0x21U, "Filler DTC C1002C for the table-ceiling WCET build") \
    X((uint32_t)12648493UL, (uint8_t)0x21U, "Filler DTC C1002D for the table-ceiling WCET build") \
    X((uint32_t)12648494UL, (uint8_t)0x21U, "Filler DTC C1002E for the table-ceiling WCET build") \
    X((uint32_t)12648495UL, (uint8_t)0x21U, "Filler DTC C1002F for the table-ceiling WCET build") \
    X((uint32_t)12648496UL, (uint8_t)0x21U, "Filler DTC C10030 for the table-ceiling WCET build") \
    X((uint32_t)12648497UL, (uint8_t)0x21U, "Filler DTC C10031 for the table-ceiling WCET build") \
    X((uint32_t)12648498UL, (uint8_t)0x21U, "Filler DTC C10032 for the table-ceiling WCET build") \
    X((uint32_t)12648499UL, (uint8_t)0x21U, "Filler DTC C10033 for the table-ceiling WCET build") \
    X((uint32_t)12648500UL, (uint8_t)0x21U, "Filler DTC C10034 for the table-ceiling WCET build") \
    X((uint32_t)12648501UL, (uint8_t)0x21U, "Filler DTC C10035 for the table-ceiling WCET build") \
    X((uint32_t)12648502UL, (uint8_t)0x21U, "Filler DTC C10036 for the table-ceiling WCET build") \
    X((uint32_t)12648503UL, (uint8_t)0x21U, "Filler DTC C10037 for the table-ceiling WCET build") \
    X((uint32_t)12648504UL, (uint8_t)0x21U, "Filler DTC C10038 for the table-ceiling WCET build") \
    X((uint32_t)12648505UL, (uint8_t)0x21U, "Filler DTC C10039 for the table-ceiling WCET build") \
    X((uint32_t)12648506UL, (uint8_t)0x21U, "Filler DTC C1003A for the table-ceiling WCET build") \
    X((uint32_t)12648507UL, (uint8_t)0x21U, "Filler DTC C1003B for the table-ceiling WCET build") \
    X((uint32_t)12648508UL, (uint8_t)0x21U, "Filler DTC C1003C for the table-ceiling WCET build") \
    X((uint32_t)12648509UL, (uint8_t)0x21U, "Filler DTC C1003D for the table-ceiling WCET build") \
    X((uint32_t)12648510UL, (uint8_t)0x21U, "Filler DTC C1003E for the table-ceiling WCET build") \
    X((uint32_t)12648511UL, (uint8_t)0x21U, "Filler DTC C1003F for the table-ceiling WCET build") \
    X((uint32_t)12648512UL, (uint8_t)0x21U, "Filler DTC C10040 for the table-ceiling WCET build") \
    X((uint32_t)12648513UL, (uint8_t)0x21U, "Filler DTC C10041 for the table-ceiling WCET build") \
    X((uint32_t)12648514UL, (uint8_t)0x21U, "Filler DTC C10042 for the table-ceiling WCET build") \
    X((uint32_t)12648515UL, (uint8_t)0x21U, "Filler DTC C10043 for the table-ceiling WCET build") \
    X((uint32_t)12648516UL, (uint8_t)0x21U, "Filler DTC C10044 for the table-ceiling WCET build") \
    X((uint32_t)12648517UL, (uint8_t)0x21U, "Filler DTC C10045 for the table-ceiling WCET build") \
    X((uint32_t)12648518UL, (uint8_t)0x21U, "Filler DTC C10046 for the table-ceiling WCET build") \
    X((uint32_t)12648519UL, (uint8_t)0x21U, "Filler DTC C10047 for the table-ceiling WCET build") \
    X((uint32_t)12648520UL, (uint8_t)0x21U, "Filler DTC C10048 for the table-ceiling WCET build") \
    X((uint32_t)12648521UL, (uint8_t)0x21U, "Filler DTC C10049 for the table-ceiling WCET build") \
    X((uint32_t)12648522UL, (uint8_t)0x21U, "Filler DTC C1004A for the table-ceiling WCET build") \
    X((uint32_t)12648523UL, (uint8_t)0x21U, "Filler DTC C1004B for the table-ceiling WCET build") \
    X((uint32_t)12648524UL, (uint8_t)0x21U, "Filler DTC C1004C for the table-ceiling WCET build") \
    X((uint32_t)12648525UL, (uint8_t)0x21U, "Filler DTC C1004D for the table-ceiling WCET build") \
    X((uint32_t)12648526UL, (uint8_t)0x21U, "Filler DTC C1004E for the table-ceiling WCET build") \
    X((uint32_t)12648527UL, (uint8_t)0x21U, "Filler DTC C1004F for the table-ceiling WCET build") \
    X((uint32_t)12648528UL, (uint8_t)0x21U, "Filler DTC C10050 for the table-ceiling WCET build") \
    X((uint32_t)12648529UL, (uint8_t)0x21U, "Filler DTC C10051 for the table-ceiling WCET build") \
    X((uint32_t)12648530UL, (uint8_t)0x21U, "Filler DTC C10052 for the table-ceiling WCET build") \
    X((uint32_t)12648531UL, (uint8_t)0x21U, "Filler DTC C10053 for the table-ceiling WCET build") \
    X((uint32_t)12648532UL, (uint8_t)0x21U, "Filler DTC C10054 for the table-ceiling WCET build") \
    X((uint32_t)12648533UL, (uint8_t)0x21U, "Filler DTC C10055 for the table-ceiling WCET build") \
    X((uint32_t)12648534UL, (uint8_t)0x21U, "Filler DTC C10056 for the table-ceiling WCET build") \
    X((uint32_t)12648535UL, (uint8_t)0x21U, "Filler DTC C10057 for the table-ceiling WCET build") \
    X((uint32_t)12648536UL, (uint8_t)0x21U, "Filler DTC C10058 for the table-ceiling WCET build") \
    X((uint32_t)12648537UL, (uint8_t)0x21U, "Filler DTC C10059 for the table-ceiling WCET build") \
    X((uint32_t)12648538UL, (uint8_t)0x21U, "Filler DTC C1005A for the table-ceiling WCET build") \
    X((uint32_t)12648539UL, (uint8_t)0x21U, "Filler DTC C1005B for the table-ceiling WCET build") \
    X((uint32_t)12648540UL, (uint8_t)0x21U, "Filler DTC C1005C for the table-ceiling WCET build") \
    X((uint32_t)12648541UL, (uint8_t)0x21U, "Filler DTC C1005D for the table-ceiling WCET build") \
    X((uint32_t)12648542UL, (uint8_t)0x21U, "Filler DTC C1005E for the table-ceiling WCET build") \
    X((uint32_t)12648543UL, (uint8_t)0x21U, "Filler DTC C1005F for the table-ceiling WCET build") \
    X((uint32_t)12648544UL, (uint8_t)0x21U, "Filler DTC C10060 for the table-ceiling WCET build") \
    X((uint32_t)12648545UL, (uint8_t)0x21U, "Filler DTC C10061 for the table-ceiling WCET build") \
    X((uint32_t)12648546UL, (uint8_t)0x21U, "Filler DTC C10062 for the table-ceiling WCET build") \
    X((uint32_t)12648547UL, (uint8_t)0x21U, "Filler DTC C10063 for the table-ceiling WCET build") \
    X((uint32_t)12648548UL, (uint8_t)0x21U, "Filler DTC C10064 for the table-ceiling WCET build") \
    X((uint32_t)12648549UL, (uint8_t)0x21U, "Filler DTC C10065 for the table-ceiling WCET build") \
    X((uint32_t)12648550UL, (uint8_t)0x21U, "Filler DTC C10066 for the table-ceiling WCET build") \
    X((uint32_t)12648551UL, (uint8_t)0x21U, "Filler DTC C10067 for the table-ceiling WCET build") \
    X((uint32_t)12648552UL, (uint8_t)0x21U, "Filler DTC C10068 for the table-ceiling WCET build") \
    X((uint32_t)12648553UL, (uint8_t)0x21U, "Filler DTC C10069 for the table-ceiling WCET build") \
    X((uint32_t)12648554UL, (uint8_t)0x21U, "Filler DTC C1006A for the table-ceiling WCET build") \
    X((uint32_t)12648555UL, (uint8_t)0x21U, "Filler DTC C1006B for the table-ceiling WCET build") \
    X((uint32_t)12648556UL, (uint8_t)0x21U, "Filler DTC C1006C for the table-ceiling WCET build") \
    X((uint32_t)12648557UL, (uint8_t)0x21U, "Filler DTC C1006D for the table-ceiling WCET build") \
    X((uint32_t)12648558UL, (uint8_t)0x21U, "Filler DTC C1006E for the table-ceiling WCET build") \
    X((uint32_t)12648559UL, (uint8_t)0x21U, "Filler DTC C1006F for the table-ceiling WCET build") \
    X((uint32_t)12648560UL, (uint8_t)0x21U, "Filler DTC C10070 for the table-ceiling WCET build") \
    X((uint32_t)12648561UL, (uint8_t)0x21U, "Filler DTC C10071 for the table-ceiling WCET build") \
    X((uint32_t)12648562UL, (uint8_t)0x21U, "Filler DTC C10072 for the table-ceiling WCET build") \
    X((uint32_t)12648563UL, (uint8_t)0x21U, "Filler DTC C10073 for the table-ceiling WCET build") \
    X((uint32_t)12648564UL, (uint8_t)0x21U, "Filler DTC C10074 for the table-ceiling WCET build") \
    X((uint32_t)12648565UL, (uint8_t)0x21U, "Filler DTC C10075 for the table-ceiling WCET build") \
    X((uint32_t)12648566UL, (uint8_t)0x21U, "Filler DTC C10076 for the table-ceiling WCET build") \
    X((uint32_t)12648567UL, (uint8_t)0x21U, "Filler DTC C10077 for the table-ceiling WCET build") \
    X((uint32_t)12648568UL, (uint8_t)0x21U, "Filler DTC C10078 for the table-ceiling WCET build") \
    X((uint32_t)12648569UL, (uint8_t)0x21U, "Filler DTC C10079 for the table-ceiling WCET build") \
    X((uint32_t)12648570UL, (uint8_t)0x21U, "Filler DTC C1007A for the table-ceiling WCET build") \
    X((uint32_t)12648571UL, (uint8_t)0x21U, "Filler DTC C1007B for the table-ceiling WCET build") \
    X((uint32_t)12648572UL, (uint8_t)0x21U, "Filler DTC C1007C for the table-ceiling WCET build") \
    X((uint32_t)12648573UL, (uint8_t)0x21U, "Filler DTC C1007D for the table-ceiling WCET build")
#endif /* DTC_CONFIG_H */
