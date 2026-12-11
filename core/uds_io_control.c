// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: core/uds_io_control.c
 *
 * PURPOSE: Which DIDs are under I/O control, and the hand-back when it ends.
 *          See uds_io_control.h.
 *
 * SAFETY  : ASIL-B candidate. EDS's own record is cleared whatever the
 *           callback returns; the actuator's safe state stays the
 *           application's obligation (EDS-HARA-001 assumption 5).
 * STANDARD: MISRA C:2012 alignment intended.
 * =============================================================================
 */

#include "uds_io_control.h"
#include "did_database.h"

#include <stddef.h>

/* --------------------------------------------------------------------------
 * Module state (server-owner context only, see uds_io_control.h)
 * -------------------------------------------------------------------------- */

static uint16_t                      s_ioc_dids[EDS_IO_CONTROL_MAX_DIDS];
static uint8_t                       s_ioc_count     = 0U;
static uint32_t                      s_ioc_refusals  = 0U;
static uds_io_control_end_notify_fn  s_ioc_notify    = NULL;

#define IOC_CTRL_PARAM_RETURN_CONTROL   (0x00U)

static int32_t s_ioc_find(uint16_t did_id)
{
    uint8_t i;

    for (i = 0U; i < s_ioc_count; i++) {
        if (s_ioc_dids[i] == did_id) {
            return (int32_t)i;
        }
    }
    return -1;
}

void uds_io_control_init(void)
{
    s_ioc_count    = 0U;
    s_ioc_refusals = 0U;
    /* The notify hook is the application's: it survives a server re-init. */
}

bool uds_io_control_is_controlled(uint16_t did_id)
{
    return (s_ioc_find(did_id) >= 0);
}

bool uds_io_control_has_room(uint16_t did_id)
{
    return (s_ioc_find(did_id) >= 0) || (s_ioc_count < (uint8_t)EDS_IO_CONTROL_MAX_DIDS);
}

bool uds_io_control_set(uint16_t did_id)
{
    if (s_ioc_find(did_id) >= 0) {
        return true;
    }
    if (s_ioc_count >= (uint8_t)EDS_IO_CONTROL_MAX_DIDS) {
        return false;
    }
    s_ioc_dids[s_ioc_count] = did_id;
    s_ioc_count++;
    return true;
}

void uds_io_control_clear(uint16_t did_id)
{
    int32_t idx = s_ioc_find(did_id);
    uint8_t i;

    if (idx < 0) {
        return;
    }
    for (i = (uint8_t)idx; (uint8_t)(i + 1U) < s_ioc_count; i++) {
        s_ioc_dids[i] = s_ioc_dids[i + 1U];
    }
    s_ioc_count--;
}

uint8_t uds_io_control_count(void)
{
    return s_ioc_count;
}

uint32_t uds_io_control_end_refusals(void)
{
    return s_ioc_refusals;
}

void uds_io_control_set_end_notify(uds_io_control_end_notify_fn cb)
{
    s_ioc_notify = cb;
}

static bool s_ioc_keep_unsecured(const did_entry_t                 *entry,
                                 const struct uds_io_control_check *check)
{
    (void)check;
    return (entry->write_access_level == (uint8_t)0U);
}

void uds_io_control_end(bool secured_only)
{
    uds_io_control_end_unless(secured_only ? s_ioc_keep_unsecured : NULL, NULL);
}

void uds_io_control_end_unless(uds_io_control_keep_fn           keep,
                               const struct uds_io_control_check *check)
{
    uint16_t ending[EDS_IO_CONTROL_MAX_DIDS];
    uint8_t  n_ending = 0U;
    uint8_t  i;

    /* Decide first and forget before any callback runs, so a callback that
     * reaches back into this module sees the final state. */
    for (i = 0U; i < s_ioc_count; i++) {
        const did_entry_t *entry = did_database_find(s_ioc_dids[i]);

        if ((keep != NULL) && (entry != NULL) && keep(entry, check)) {
            continue;
        }
        ending[n_ending] = s_ioc_dids[i];
        n_ending++;
    }
    for (i = 0U; i < n_ending; i++) {
        uds_io_control_clear(ending[i]);
    }

    for (i = 0U; i < n_ending; i++) {
        const did_entry_t *entry = did_database_find(ending[i]);
        uds_status_t       rc;
        uint8_t            status_buf[DID_MAX_DATA_LEN];
        uint16_t           status_len = 0U;

        if ((entry == NULL) || (entry->io_control_cb == NULL)) {
            rc = UDS_STATUS_ERR_REQUEST_OUT_OF_RANGE;   /* nothing to call */
        } else {
            rc = entry->io_control_cb((uint8_t)IOC_CTRL_PARAM_RETURN_CONTROL,
                                      NULL, (uint16_t)0U, status_buf, &status_len);
        }
        if (rc != UDS_STATUS_OK) {
            s_ioc_refusals++;
        }
        if (s_ioc_notify != NULL) {
            s_ioc_notify(ending[i], rc);
        }
    }
}
