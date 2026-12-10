// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/uds_core_dids.c
 *
 * PURPOSE: Data identifiers the stack serves from its own state.
 *          See uds_core_dids.h.
 *
 * SAFETY  : ASIL-B candidate. Read-only; no state of its own.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#include "uds_core_dids.h"

#include <stddef.h>

bool uds_core_did_serves(uint16_t did_id)
{
    return (did_id == (uint16_t)UDS_CORE_DID_ACTIVE_SESSION);
}

uds_status_t uds_core_did_read(
    const uds_session_ctx_t *session_ctx,
    uint16_t                 did_id,
    uint8_t                 *buf,
    uint16_t                 buf_len,
    uint16_t                *out_len)
{
    uds_session_type_t session = UDS_SESSION_DEFAULT;
    uds_status_t       status;

    if ((session_ctx == NULL) || (buf == NULL) || (out_len == NULL)) {
        return UDS_STATUS_ERR_NULL_PTR;
    }
    if (!uds_core_did_serves(did_id)) {
        return UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    }
    if (buf_len < (uint16_t)1U) {
        return UDS_STATUS_ERR_BUFFER_OVERFLOW;
    }

    /* 0xF186: the session type, as 0x10 numbers it (0x01 default, 0x02
     * programming, 0x03 extended, 0x04 safety system). */
    status = uds_session_get_active(session_ctx, &session);
    if (status != UDS_STATUS_OK) {
        return status;
    }
    buf[0]   = (uint8_t)session;
    *out_len = (uint16_t)1U;

    return UDS_STATUS_OK;
}
