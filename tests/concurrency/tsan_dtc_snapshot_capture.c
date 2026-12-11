// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — host concurrency test (ThreadSanitizer)
 * FILE: tests/concurrency/tsan_dtc_snapshot_capture.c
 * MODULE UNDER TEST: config/dtc_data_store.c capture (EDS#388), served by
 *                    core/uds_services/service_0x19.c and cleared by 0x14
 * TSAN_CFLAGS: -DEDS_DTC_SNAPSHOT_POOL_BYTES=64 -DEDS_DTC_EXTDATA_POOL_BYTES=16
 *
 * PURPOSE: The founder's condition on ⬥3 (January scoping note): capture
 *   runs in the monitor's thread. Two real threads, as in examples/sensor_ecu:
 *   - a monitor thread raises and drops a DTC's testFailed through
 *     dtc_database_set_status(), so every rise captures a snapshot (three
 *     bytes, all equal to the monitor's current sample) and counts an
 *     occurrence, under the DTC lock callbacks;
 *   - the dispatch thread sends 19 04 <DTC> 01, 19 06 <DTC> FF, 19 03 and,
 *     every 16th request, 14 FF FF FF.
 *   ThreadSanitizer reports a data race if a pool is read or written outside
 *   the DTC lock. The test also fails if a 0x04 answer carries a torn record
 *   (bytes of two different captures), or if a read_cb ran while the DTC lock
 *   was held (the capture must read its DIDs before taking it). Built by
 *   run_tsan.sh with the pools above.
 * =============================================================================
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "dtc_database.h"
#include "dtc_data_store.h"
#include "did_database.h"
#include "services.h"
#include "uds_server.h"
#include "uds_session.h"
#include "uds_security.h"
#include "uds_security_algo.h"
#include "uds_comm_control.h"

#define DTC_UNDER_TEST  (0xC00100UL)
#define DID_SAMPLE      (0x0100U)   /* 3 bytes, all equal to the sample */
#define REQUESTS        (20000U)

static pthread_mutex_t s_dtc_lock = PTHREAD_MUTEX_INITIALIZER;
static uds_session_ctx_t  g_sess;
static uds_security_ctx_t g_sec;
static uds_server_ctx_t   g_srv;
static int      s_stop;          /* __atomic builtins only */
static unsigned long s_lock_owner; /* __atomic: pthread_self() of the holder, 0 if free */
static int      s_cb_under_lock; /* __atomic */
static uint8_t  s_sample;        /* __atomic */

static void dtc_lock(void)
{
    (void)pthread_mutex_lock(&s_dtc_lock);
    __atomic_store_n(&s_lock_owner, (unsigned long)pthread_self(), __ATOMIC_RELEASE);
}

static void dtc_unlock(void)
{
    __atomic_store_n(&s_lock_owner, 0UL, __ATOMIC_RELEASE);
    (void)pthread_mutex_unlock(&s_dtc_lock);
}

/* The DID's read_cb: runs in the monitor's thread at capture, and must not
 * run while that thread holds the DTC lock. */
static uds_status_t rd_sample(uint8_t *b, uint16_t n, uint16_t *o)
{
    uint8_t v = __atomic_load_n(&s_sample, __ATOMIC_ACQUIRE);

    (void)n;
    if (__atomic_load_n(&s_lock_owner, __ATOMIC_ACQUIRE) == (unsigned long)pthread_self()) {
        __atomic_store_n(&s_cb_under_lock, 1, __ATOMIC_RELEASE);
    }
    b[0] = v; b[1] = v; b[2] = v;
    *o = 3U;
    return UDS_STATUS_OK;
}

static void *monitor_thread(void *arg)
{
    uint8_t v = 0U;

    (void)arg;
    while (!__atomic_load_n(&s_stop, __ATOMIC_ACQUIRE)) {
        v++;
        __atomic_store_n(&s_sample, v, __ATOMIC_RELEASE);
        (void)dtc_database_set_status(DTC_UNDER_TEST, 0x09U);   /* rise: capture */
        (void)dtc_database_set_status(DTC_UNDER_TEST, 0x08U);
    }
    return NULL;
}

static uds_status_t t_seed(uint8_t l, uint8_t *b, uint8_t n, uint8_t *o)
{
    return uds_security_algo_generate_seed(l, b, n, o);
}

static bool t_key(uint8_t l, const uint8_t *s, uint8_t sl, const uint8_t *k, uint8_t kl)
{
    return uds_security_algo_validate_key(l, s, sl, k, kl);
}

static const uint16_t k_dids[] = { DID_SAMPLE };
static const dtc_snapshot_layout_t k_snaps[] = {
    { DTC_UNDER_TEST, 0x01U, DTC_SNAPSHOT_UPDATE_LATEST, 1U, k_dids, 0U, 3U },
};
static const dtc_extdata_layout_t k_ext[] = {
    { DTC_UNDER_TEST, 0x01U, DTC_EXTDATA_OCCURRENCE_COUNTER, 0U, 1U },
};
static const dtc_data_store_layout_t k_layout = { k_snaps, 1U, false, k_ext, 1U, false };

int main(void)
{
    static const uds_security_cfg_t sc = {
        .max_attempts = 3U, .lockout_ms = 100U,
        .key_validate_cb = t_key, .seed_generate_cb = t_seed,
    };
    static const uds_server_cfg_t svc = {
        .p2_server_max_ms = 50U, .p2_star_server_max_ms = 5000U,
        .session_ctx = &g_sess, .security_ctx = &g_sec,
        .service_table = g_uds_service_table,
        .service_table_count = (uint8_t)UDS_SERVICE_TABLE_COUNT,
    };
    static const uint8_t reqs[3][6] = {
        { 0x19U, 0x04U, 0xC0U, 0x01U, 0x00U, 0x01U },
        { 0x19U, 0x06U, 0xC0U, 0x01U, 0x00U, 0xFFU },
        { 0x19U, 0x03U },
    };
    static const uint16_t lens[3] = { 6U, 6U, 2U };
    did_entry_t e;
    pthread_t m;
    uint32_t i;
    uint32_t records = 0U;
    uint32_t torn = 0U;
    uint32_t clears = 0U;

    uds_security_algo_reset();
    (void)uds_session_init(&g_sess, 5000U);
    (void)uds_security_init(&g_sec, &sc);
    (void)uds_comm_control_init(NULL);
    (void)uds_server_init(&g_srv, &svc);
    (void)did_database_init();
    (void)memset(&e, 0, sizeof(e));
    e.did_id = DID_SAMPLE; e.access_flags = (uint8_t)DID_ACCESS_READ;
    e.data_length = 3U;    e.read_cb = rd_sample; e.description = "sample";
    (void)did_database_register(&e);
    (void)dtc_database_init();
    (void)dtc_database_register(DTC_UNDER_TEST, 0x00U, "DTC under test");
    if (dtc_data_store_set_layout(&k_layout) != UDS_STATUS_OK) {
        printf("tsan_dtc_snapshot_capture: layout refused\n");
        return 1;
    }
    dtc_database_set_lock_callbacks(dtc_lock, dtc_unlock);

    (void)pthread_create(&m, NULL, monitor_thread, NULL);
    for (i = 0U; i < REQUESTS; i++) {
        uds_msg_buf_t req  = { 0 };
        uds_msg_buf_t resp = { 0 };
        uint32_t k = i % 3U;

        if ((i % 16U) == 15U) {
            req.data[0] = 0x14U; req.data[1] = 0xFFU; req.data[2] = 0xFFU; req.data[3] = 0xFFU;
            req.length = 4U;
            (void)uds_server_process_request(&g_srv, &req, &resp);
            clears += (resp.data[0] == 0x54U) ? 1U : 0U;
            continue;
        }
        (void)memcpy(req.data, reqs[k], lens[k]);
        req.length = lens[k];
        (void)uds_server_process_request(&g_srv, &req, &resp);
        /* 59 04 DTC(3) st | 01 01 | 01 00 | v v v  = 13 bytes */
        if ((k == 0U) && (resp.data[0] == 0x59U) && (resp.length == 13U)) {
            records++;
            if ((resp.data[10] != resp.data[11]) || (resp.data[11] != resp.data[12])) {
                torn++;
            }
        }
    }
    __atomic_store_n(&s_stop, 1, __ATOMIC_RELEASE);
    (void)pthread_join(m, NULL);

    printf("tsan_dtc_snapshot_capture: %u requests, %u snapshot records, %u torn, "
           "%u clears, read_cb under the DTC lock: %s\n",
           (unsigned)REQUESTS, (unsigned)records, (unsigned)torn, (unsigned)clears,
           __atomic_load_n(&s_cb_under_lock, __ATOMIC_ACQUIRE) ? "yes" : "no");
    return ((torn == 0U) && (records > 0U) && (clears > 0U)
            && !__atomic_load_n(&s_cb_under_lock, __ATOMIC_ACQUIRE)) ? 0 : 1;
}
