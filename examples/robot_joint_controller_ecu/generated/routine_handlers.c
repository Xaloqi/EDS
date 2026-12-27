// File: generated/routine_handlers.c
// GENERATED — do NOT edit manually.
// ECU: RobotJointController  v1.0.0  Generated: 2026-12-27T14:58:39Z

#include "routine_handlers.h"
#include "routine_database.h"
#include "uds_types.h"

/* =============================================================
 * Routine callback stubs
 * Replace each stub body with your ECU application logic.
 * ============================================================= */

/* Defined by the application (source: app), not here:
 *   RID 0xFF10 — StartOperationCycle: routine_start_startoperationcycle()
 */

/* RID 0xFF00 — HomeAxis0 : startRoutine stub */
uds_status_t routine_start_homeaxis0(
    const uint8_t *opt_buf, uint8_t opt_len,
    uint8_t *result_buf, uint8_t result_buf_len, uint8_t *result_len)
{
    (void)opt_buf; (void)opt_len; (void)result_buf;
    (void)result_buf_len;
    *result_len = 0U;
    /* TODO: implement routine logic */
    return UDS_STATUS_OK;
}

/* RID 0xFF00 — HomeAxis0 : requestRoutineResults stub */
uds_status_t routine_results_homeaxis0(
    uint8_t *result_buf, uint8_t result_buf_len, uint8_t *result_len)
{
    (void)result_buf; (void)result_buf_len;
    *result_len = 0U;
    /* TODO: return routine results */
    return UDS_STATUS_OK;
}

/* RID 0xFF01 — ApplyCalibration : startRoutine stub */
uds_status_t routine_start_applycalibration(
    const uint8_t *opt_buf, uint8_t opt_len,
    uint8_t *result_buf, uint8_t result_buf_len, uint8_t *result_len)
{
    (void)opt_buf; (void)opt_len; (void)result_buf;
    (void)result_buf_len;
    *result_len = 0U;
    /* TODO: implement routine logic */
    return UDS_STATUS_OK;
}

/* RID 0xFF01 — ApplyCalibration : requestRoutineResults stub */
uds_status_t routine_results_applycalibration(
    uint8_t *result_buf, uint8_t result_buf_len, uint8_t *result_len)
{
    (void)result_buf; (void)result_buf_len;
    *result_len = 0U;
    /* TODO: return routine results */
    return UDS_STATUS_OK;
}

/* RID 0xFF02 — ClearFaultHistory : startRoutine stub */
uds_status_t routine_start_clearfaulthistory(
    const uint8_t *opt_buf, uint8_t opt_len,
    uint8_t *result_buf, uint8_t result_buf_len, uint8_t *result_len)
{
    (void)opt_buf; (void)opt_len; (void)result_buf;
    (void)result_buf_len;
    *result_len = 0U;
    /* TODO: implement routine logic */
    return UDS_STATUS_OK;
}

/* Register all routines with routine_database */
uds_status_t routine_handlers_register_all(void)
{
    uds_status_t status;
    routine_entry_t entry;

    /* RID 0xFF00 — HomeAxis0 */
    entry.rid            = (uint16_t)65280U;
    entry.support_flags  = (uint8_t)(ROUTINE_SUPPORT_START | ROUTINE_SUPPORT_RESULTS);
    entry.min_session    = (uint8_t)UDS_SESSION_EXTENDED;
    entry.security_level = (uint8_t)1U;
    entry.start_cb       = routine_start_homeaxis0;
    entry.stop_cb        = NULL;
    entry.results_cb     = routine_results_homeaxis0;
    entry.description    = "HomeAxis0";
    status = routine_database_register(&entry);
    if (status != UDS_STATUS_OK) { return status; }

    /* RID 0xFF01 — ApplyCalibration */
    entry.rid            = (uint16_t)65281U;
    entry.support_flags  = (uint8_t)(ROUTINE_SUPPORT_START | ROUTINE_SUPPORT_RESULTS);
    entry.min_session    = (uint8_t)UDS_SESSION_EXTENDED;
    entry.security_level = (uint8_t)1U;
    entry.start_cb       = routine_start_applycalibration;
    entry.stop_cb        = NULL;
    entry.results_cb     = routine_results_applycalibration;
    entry.description    = "ApplyCalibration";
    status = routine_database_register(&entry);
    if (status != UDS_STATUS_OK) { return status; }

    /* RID 0xFF02 — ClearFaultHistory */
    entry.rid            = (uint16_t)65282U;
    entry.support_flags  = (uint8_t)(ROUTINE_SUPPORT_START);
    entry.min_session    = (uint8_t)UDS_SESSION_EXTENDED;
    entry.security_level = (uint8_t)1U;
    entry.start_cb       = routine_start_clearfaulthistory;
    entry.stop_cb        = NULL;
    entry.results_cb     = NULL;
    entry.description    = "ClearFaultHistory";
    status = routine_database_register(&entry);
    if (status != UDS_STATUS_OK) { return status; }

    /* RID 0xFF10 — StartOperationCycle */
    entry.rid            = (uint16_t)65296U;
    entry.support_flags  = (uint8_t)(ROUTINE_SUPPORT_START);
    entry.min_session    = (uint8_t)UDS_SESSION_EXTENDED;
    entry.security_level = (uint8_t)0U;
    entry.start_cb       = routine_start_startoperationcycle;
    entry.stop_cb        = NULL;
    entry.results_cb     = NULL;
    entry.description    = "StartOperationCycle";
    status = routine_database_register(&entry);
    if (status != UDS_STATUS_OK) { return status; }

    return UDS_STATUS_OK;
}
