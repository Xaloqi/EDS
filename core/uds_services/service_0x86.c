// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/uds_services/service_0x86.c
 *
 * PURPOSE: [EDS#828] SID 0x86 ResponseOnEvent service handler,
 *          onDTCStatusChange only (ISO 14229-1:2026 §9.9). The event logic,
 *          its trigger and the event frames are core/uds_roe.c. Compiled in
 *          only with EDS_ROE_ENABLED (CONFIG_EDS_ROE).
 *
 *   Request                       Positive response
 *   86 01 <EWT> <mask> <STRT>     C6 01 00 <EWT> <mask> <STRT>   setup
 *   86 05 <EWT>                   C6 05 00 <EWT>                 start
 *   86 00 <EWT>                   C6 00 00 <EWT>                 stop
 *   86 06 <EWT>                   C6 06 00 <EWT>                 clear
 *   86 04 <EWT>                   C6 04 <n> [01 02 <mask> <STRT>] report
 *
 *   EWT is eventWindowTime; byte 2 of setup, start, stop and clear is
 *   numberOfIdentifiedEvents, 0 in these initial responses (Tables 145-147).
 *
 * NRC order (Table 148 and §9.9.1; no decision figure, so the generic order
 * for a service with a sub-function):
 *   0x11  the request's source is not a client with ROE (§9.9.1)
 *   0x13  shorter than 2 bytes
 *   0x12  eventType (bits 0-5) other than 00, 01, 04, 05, 06: 0x03, 0x07,
 *         0x08, 0x09 are not built; 0x02, 0x0A-0x3F are reserved
 *   0x13  length: setup at least 6 bytes; start, stop, clear, report 3
 *   0x31  storeEvent (bit 6) on any eventType: storage is not supported
 *         (§9.9.2.2.1, Table 138)
 *   0x31  setup or start with eventWindowTime other than 02 (infinite only)
 *   0x31  setup: an STRT that is not 0x19 or 0x22 (Table 136), is 19 02,
 *         has its suppress bit set (rule h), or is longer than the 6 bytes
 *         stored (Table 148)
 * The suppressPosRspMsgIndicationBit (bit 7) follows the generic rule
 * (service_registration.c). The STRT is otherwise run, and checked, only
 * when the event occurs (§9.9.1).
 *
 * SAFETY  : Changes only the event logic of the client that sent the request.
 *           Event traffic is bounded by core/uds_roe.c.
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#include "services.h"
#include "uds_types.h"
#include "uds_server.h"
#include "uds_roe.h"

#if EDS_ROE_ENABLED

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

/* --------------------------------------------------------------------------
 * Constants
 * -------------------------------------------------------------------------- */


#define SVC_0x86_SHORT_LEN           (3U)   /* 86 <type> <EWT>              */
#define SVC_0x86_SETUP_MIN_LEN       (6U)   /* 86 01 <EWT> <mask> <STRT 2+> */
#define SVC_0x86_STRT_OFFSET         (4U)
#define SVC_0x86_STRT_SUBFN_SUPPRESS (0x80U)
#define SVC_0x86_SUBFN_REPORT_BY_MASK (0x02U)  /* 19 02: not an STRT here (§8) */

/* --------------------------------------------------------------------------
 * Internal helpers
 * -------------------------------------------------------------------------- */

/* Table 148: the STRT may be stored and run. */
static bool s_strt_allowed(const uint8_t *strt, uint16_t len)
{
    bool ok = false;

    if ((len >= 2U) && (len <= (uint16_t)EDS_ROE_STRT_MAX_LEN)) {
        if (strt[0] == (uint8_t)UDS_SID_READ_DATA_BY_ID) {
            ok = true;                               /* no sub-function */
        } else if (strt[0] == (uint8_t)UDS_SID_READ_DTC_INFO) {
            ok = ((strt[1] & (uint8_t)SVC_0x86_STRT_SUBFN_SUPPRESS) == 0U) &&
                 (strt[1] != (uint8_t)SVC_0x86_SUBFN_REPORT_BY_MASK);
        } else {
            ok = false;                              /* not in Table 136 */
        }
    }
    return ok;
}

/* C6 <type> 00 <EWT>, the initial response of start, stop and clear. */
static void s_short_response(uint8_t event_type, uint8_t ewt, uds_msg_buf_t *resp)
{
    resp->data[0] = (uint8_t)((uint8_t)UDS_SID_RESPONSE_ON_EVENT + (uint8_t)UDS_SID_POSITIVE_RESPONSE_OFFSET);
    resp->data[1] = event_type;
    resp->data[2] = (uint8_t)0U;
    resp->data[3] = ewt;
    resp->length  = (uint16_t)4U;
}

static uds_status_t s_setup(uint8_t src, const uds_msg_buf_t *req, uds_msg_buf_t *resp)
{
    uds_status_t status = UDS_STATUS_OK;
    uint16_t     strt_len = (uint16_t)(req->length - (uint16_t)SVC_0x86_STRT_OFFSET);

    if ((req->data[2] != (uint8_t)UDS_ROE_WINDOW_INFINITE) ||
        !s_strt_allowed(&req->data[SVC_0x86_STRT_OFFSET], strt_len)) {
        status = UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;
    } else {
        status = uds_roe_setup(src, req->data[3], &req->data[SVC_0x86_STRT_OFFSET],
                               (uint8_t)strt_len);
    }
    if (status == UDS_STATUS_OK) {
        resp->data[0] = (uint8_t)((uint8_t)UDS_SID_RESPONSE_ON_EVENT + (uint8_t)UDS_SID_POSITIVE_RESPONSE_OFFSET);
        resp->data[1] = (uint8_t)UDS_ROE_EVENT_ON_DTC_CHANGE;
        resp->data[2] = (uint8_t)0U;
        resp->data[3] = req->data[2];
        resp->data[4] = req->data[3];
        (void)memcpy(&resp->data[5], &req->data[SVC_0x86_STRT_OFFSET], (size_t)strt_len);
        resp->length  = (uint16_t)(5U + strt_len);
    }
    return status;
}

static void s_report(uint8_t src, uds_msg_buf_t *resp)
{
    uint8_t mask = (uint8_t)0U;
    uint8_t len  = (uint8_t)0U;
    uint8_t strt[EDS_ROE_STRT_MAX_LEN];

    resp->data[0] = (uint8_t)((uint8_t)UDS_SID_RESPONSE_ON_EVENT + (uint8_t)UDS_SID_POSITIVE_RESPONSE_OFFSET);
    resp->data[1] = (uint8_t)UDS_ROE_EVENT_REPORT_ACTIVATED;
    if (uds_roe_get_activated(src, &mask, strt, &len)) {
        resp->data[2] = (uint8_t)1U;
        resp->data[3] = (uint8_t)UDS_ROE_EVENT_ON_DTC_CHANGE;
        resp->data[4] = (uint8_t)UDS_ROE_WINDOW_INFINITE;   /* time remaining: infinite */
        resp->data[5] = mask;
        (void)memcpy(&resp->data[6], strt, (size_t)len);
        resp->length  = (uint16_t)(6U + (uint16_t)len);
    } else {
        resp->data[2] = (uint8_t)0U;
        resp->length  = (uint16_t)3U;
    }
}

/* Length, storage and window checks; UDS_STATUS_OK if the request may run. */
static uds_status_t s_check(const uds_msg_buf_t *req, uint8_t event_type)
{
    uds_status_t status = UDS_STATUS_OK;

    if (event_type == (uint8_t)UDS_ROE_EVENT_ON_DTC_CHANGE) {
        if (req->length < (uint16_t)SVC_0x86_SETUP_MIN_LEN) {
            status = UDS_STATUS_ERR_INVALID_PARAM;
        }
    } else if (req->length != (uint16_t)SVC_0x86_SHORT_LEN) {
        status = UDS_STATUS_ERR_INVALID_PARAM;
    } else {
        /* start, stop, clear, report: 3 bytes */
    }
    if ((status == UDS_STATUS_OK) &&
        ((req->data[1] & (uint8_t)UDS_ROE_STORE_EVENT_BIT) != 0U)) {
        status = UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;   /* storeEvent: not supported */
    }
    if ((status == UDS_STATUS_OK) && (event_type == (uint8_t)UDS_ROE_EVENT_START) &&
        (req->data[2] != (uint8_t)UDS_ROE_WINDOW_INFINITE)) {
        status = UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;   /* evaluated on start (Table 144) */
    }
    return status;
}

static bool s_event_type_supported(uint8_t event_type)
{
    return (event_type == (uint8_t)UDS_ROE_EVENT_STOP) ||
           (event_type == (uint8_t)UDS_ROE_EVENT_ON_DTC_CHANGE) ||
           (event_type == (uint8_t)UDS_ROE_EVENT_REPORT_ACTIVATED) ||
           (event_type == (uint8_t)UDS_ROE_EVENT_START) ||
           (event_type == (uint8_t)UDS_ROE_EVENT_CLEAR);
}

/* --------------------------------------------------------------------------
 * SID 0x86 handler
 * -------------------------------------------------------------------------- */

uds_status_t uds_service_0x86_handler(
    uds_server_ctx_t    *ctx,
    const uds_msg_buf_t *req,
    uds_msg_buf_t       *resp)
{
    uds_status_t status;
    uint8_t      src;
    uint8_t      event_type = (uint8_t)0U;

    if ((ctx == NULL) || (req == NULL) || (resp == NULL)) {
        status = UDS_STATUS_ERR_NULL_PTR;
    } else {
        src = uds_server_request_src(ctx);
        if (!uds_roe_client_supported(src)) {
            status = UDS_STATUS_ERR_SERVICE_NOT_SUPPORTED;
        } else if (req->length < (uint16_t)2U) {
            status = UDS_STATUS_ERR_INVALID_PARAM;
        } else {
            event_type = (uint8_t)(req->data[1] & (uint8_t)UDS_ROE_EVENT_TYPE_MASK);
            status = s_event_type_supported(event_type) ? UDS_STATUS_OK
                                                        : UDS_STATUS_ERR_SUBFUNCTION_NOT_SUP;
        }
        if (status == UDS_STATUS_OK) {
            status = s_check(req, event_type);
        }
        if (status == UDS_STATUS_OK) {
            switch (event_type) {
                case UDS_ROE_EVENT_ON_DTC_CHANGE:
                    status = s_setup(src, req, resp);
                    break;
                case UDS_ROE_EVENT_START:
                    uds_roe_start(src);
                    s_short_response(event_type, req->data[2], resp);
                    break;
                case UDS_ROE_EVENT_STOP:
                    uds_roe_stop(src);
                    s_short_response(event_type, req->data[2], resp);
                    break;
                case UDS_ROE_EVENT_CLEAR:
                    uds_roe_clear(src);
                    s_short_response(event_type, req->data[2], resp);
                    break;
                default:   /* UDS_ROE_EVENT_REPORT_ACTIVATED */
                    s_report(src, resp);
                    break;
            }
        }
    }
    return status;
}

#endif /* EDS_ROE_ENABLED */
