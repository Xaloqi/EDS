/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/sensor_ecu/src/main.c
 *
 * PURPOSE: SensorECU — zone controller with real sensor integration.
 *
 *          Demonstrates the complete Xaloqi EDS sensor pattern:
 *
 *            Zephyr sensor API (temp, voltage)
 *              ↓
 *            sensor_monitor thread (100 ms cycle)
 *              ↓ dtc_database_set_status()
 *            DTC database (0xD00101, 0xD00102, 0xD00201, 0xD00202)
 *              ↓
 *            UDS 0x19 ReadDTCInformation → tester reads active faults
 *            UDS 0x22 ReadDataByIdentifier → tester reads live sensor values
 *
 *          Two threads run concurrently:
 *            diag_task     — 1 ms poll loop (ISO-TP + UDS dispatch)
 *            sensor_monitor — 100 ms sensor read + DTC update
 *
 * THREAD MODEL:
 *   main()
 *     ├─ sensor_monitor_init()   → starts sensor_monitor thread
 *     ├─ uds_generated_init()    → initialises UDS stack
 *     └─ diag task created       → starts diagnostic poll loop
 *
 *   sensor_monitor thread (priority 7, 100 ms sleep):
 *     sensor_sample_fetch() → dtc_database_set_status() → k_mutex_unlock()
 *
 *   diag_task thread (priority 5, 1 ms tick):
 *     can_transport_receive() → isotp_process_rx_frame() → uds_server_process_request()
 *     DID 0xD001/0xD002/0xD003 handlers — src/diag_app.c ('source: app')
 *     calls sensor_state_get() directly [EDS#339, EDS#613].
 *     See sensor_monitor.c's header comment for the native_sim driver.
 *
 * SPDX-License-Identifier: Apache-2.0
 * =============================================================================
 */

#include "sensor_ecu.h"
#include "uds_types.h"
#include "uds_server.h"
#include "uds_periodic.h"
#include "uds_session.h"
#include "dtc_database.h"
#include "isotp.h"
#include "can_transport.h"
#include "zephyr_port.h"
#include "zephyr_mutex.h"
#include "zephyr_timer.h"
#include "zephyr_wdt.h"
#include "nvm_store.h"
#include "eds_nvm_diag_nvs.h"
#include "uds_init.h"
#include "uds_security_algo.h"
#include "generated_config.h"

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/can.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(sensor_ecu, LOG_LEVEL_INF);

/* ---------------------------------------------------------------------------
 * Configuration
 * ---------------------------------------------------------------------------*/

#define DIAG_CAN_DEV            DEVICE_DT_GET(DT_ALIAS(can0))
#define DIAG_RX_CAN_ID          ((uint32_t)GEN_CAN_RX_ID)
#define DIAG_TX_CAN_ID          ((uint32_t)GEN_CAN_TX_ID)

#ifndef CONFIG_DIAG_TASK_STACK_SIZE
#define CONFIG_DIAG_TASK_STACK_SIZE  (4096U)
#endif

#ifndef CONFIG_DIAG_TASK_PRIORITY
#define CONFIG_DIAG_TASK_PRIORITY    (5)
#endif

#define DIAG_OVERRUN_LOG_THRESHOLD   (3U)

/* ---------------------------------------------------------------------------
 * Static allocations
 * ---------------------------------------------------------------------------*/

K_THREAD_STACK_DEFINE(s_diag_stack, CONFIG_DIAG_TASK_STACK_SIZE);
static struct k_thread s_diag_thread;

static uds_msg_buf_t s_req_buf;
static uds_msg_buf_t s_resp_buf;

static diag_mutex_t s_session_lock;
static diag_mutex_t s_security_lock;
static diag_timer_t s_tick_timer;
static diag_wdt_t   s_wdt;

/* [EDS#354] Dedicated lock for config/dtc_database.c's critical sections —
 * separate from s_session_lock/s_security_lock (not the same concern,
 * and holding the DTC lock should never block the UDS dispatch path on
 * session/security state or vice versa). sensor_monitor's thread calls
 * dtc_database_set_status() independently of diag_task's UDS dispatch,
 * which calls into the same database via SID 0x19/0x14 — config/
 * dtc_database.c has no internal locking of its own (it's platform-
 * agnostic by design), so this example must supply it. See
 * dtc_database_set_lock_callbacks()'s own doc comment. */
static diag_mutex_t s_dtc_lock;

static void dtc_lock_cb(void)
{
    (void)diag_mutex_lock(&s_dtc_lock);
}

static void dtc_unlock_cb(void)
{
    (void)diag_mutex_unlock(&s_dtc_lock);
}

/* ---------------------------------------------------------------------------
 * TRNG callback (same pattern as basic_ecu)
 * ---------------------------------------------------------------------------*/

#if defined(CONFIG_ENTROPY_GENERATOR)
#include <zephyr/drivers/entropy.h>
static const struct device *s_entropy_dev = NULL;

static uds_status_t diag_trng_cb(uint8_t *buf, uint8_t len)
{
    if ((s_entropy_dev == NULL) || !device_is_ready(s_entropy_dev)) {
        return UDS_STATUS_ERR_PLATFORM;
    }
    int rc = entropy_get_entropy(s_entropy_dev, buf, (size_t)len);
    return (rc == 0) ? UDS_STATUS_OK : UDS_STATUS_ERR_PLATFORM;
}
#endif

static int diag_security_algo_init(void)
{
#if defined(CONFIG_ENTROPY_GENERATOR)
    s_entropy_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_entropy));
    if (!device_is_ready(s_entropy_dev)) {
        LOG_WRN("TRNG not ready.");
        s_entropy_dev = NULL;
    } else {
        uds_security_algo_set_rng_cb(diag_trng_cb);
        LOG_INF("TRNG: %s", s_entropy_dev->name);
    }
#endif
    LOG_WRN("Placeholder AES keys active — inject OEM keys before production.");
    return 0;
}

/* ---------------------------------------------------------------------------
 * ISO-TP RX completion callback
 * ---------------------------------------------------------------------------*/

static void on_isotp_rx_complete(const uint8_t *data, uint32_t length, void *arg)
{
    uds_server_ctx_t *srv = (uds_server_ctx_t *)arg;
    isotp_ctx_t      *tp  = uds_generated_get_isotp();
    uds_status_t      status;
    uint16_t          i;

    if ((data == NULL) || (srv == NULL) || (tp == NULL)) {
        return;
    }
    if ((length == 0U) || (length > (uint32_t)UDS_MAX_PAYLOAD_LEN)) {
        return;
    }

    for (i = 0U; i < (uint16_t)length; i++) {
        s_req_buf.data[i] = data[i];
    }
    s_req_buf.length  = (uint16_t)length;
    s_resp_buf.length = 0U;

    (void)diag_mutex_lock(&s_session_lock);
    (void)diag_mutex_lock(&s_security_lock);
    /* [EDS-toolchain#165] A functional request (ISO 15765-4) must not draw
     * the NRCs ISO 14229-1 Table 4 says to suppress. */
    uds_addressing_t addressing = UDS_ADDRESSING_PHYSICAL;
    (void)isotp_get_rx_addressing(tp, &addressing);
    status = uds_server_process_request_ex(srv, &s_req_buf, &s_resp_buf, addressing);
    (void)diag_mutex_unlock(&s_security_lock);
    (void)diag_mutex_unlock(&s_session_lock);

    if (s_resp_buf.length > 0U) {
        (void)isotp_transmit(tp, s_resp_buf.data, s_resp_buf.length);
    } else if (status != UDS_STATUS_OK) {
        LOG_ERR("UDS error 0x%02X, no response.", (unsigned)status);
    }

    /* [P2-0x11-01] Deferred reset: response is on the wire, now reset. */
    if (srv->pending_reset_type != (uint8_t)0U) {
        uint8_t reset_type = srv->pending_reset_type;
        srv->pending_reset_type = (uint8_t)0U;
        (void)zephyr_port_nvm_flush();
        k_msleep(50);  /* Allow ISO-TP TX to reach the wire before reset (As timer). */
        (void)zephyr_port_ecu_reset(reset_type);
        /* Does not return. */
    }
}

/* ---------------------------------------------------------------------------
 * 1 ms tick
 * ---------------------------------------------------------------------------*/

typedef struct { uds_server_ctx_t *srv; isotp_ctx_t *tp; } tick_ctx_t;

static void on_tick(void *arg)
{
    tick_ctx_t *ctx = (tick_ctx_t *)arg;
    if ((ctx == NULL) || (ctx->tp == NULL) || (ctx->srv == NULL)) { return; }
    (void)isotp_tick_1ms(ctx->tp);
    (void)diag_mutex_lock(&s_session_lock);
    (void)diag_mutex_lock(&s_security_lock);
    (void)uds_server_tick_1ms(ctx->srv);
    (void)uds_periodic_tick_1ms();
    (void)diag_mutex_unlock(&s_security_lock);
    (void)diag_mutex_unlock(&s_session_lock);
}

/* ---------------------------------------------------------------------------
 * Diagnostics task
 * ---------------------------------------------------------------------------*/

static void diag_task_entry(void *p1, void *p2, void *p3)
{
    uds_server_ctx_t *srv = (uds_server_ctx_t *)p1;
    can_transport_t  *can = (can_transport_t  *)p2;
    isotp_ctx_t      *tp  = (isotp_ctx_t      *)p3;

    uds_status_t    status;
    uds_can_frame_t rx_frame;
    bool            frame_ready;
    uint32_t        overrun_count;
    uint32_t        prev_overrun = 0U;

    tick_ctx_t tick_ctx = { .srv = srv, .tp = tp };

    LOG_INF("Diagnostics task started.");

    if (diag_timer_start(&s_tick_timer) != UDS_STATUS_OK) {
        LOG_ERR("Timer start failed.");
        return;
    }

    while (true) {
        status = diag_timer_wait_tick(&s_tick_timer, 2U);
        if (status == UDS_STATUS_ERR_TIMEOUT) {
            LOG_WRN("1 ms tick timeout.");
        }

        /* [EDS#558] Drain every queued frame, at most the queue depth. The Flow
         * Control BlockSize keeps a burst within the RX queue only if each
         * iteration empties it; one frame per tick loses CFs of long requests. */
        frame_ready = true;
        for (uint32_t rx_n = 0U;
             frame_ready && (rx_n < (uint32_t)EDS_CAN_RX_QUEUE_DEPTH); rx_n++) {
            frame_ready = false;
            status = can_transport_receive(can, &rx_frame, &frame_ready);

            if (status == UDS_STATUS_ERR_CAN_BUS_OFF) {
                LOG_ERR("CAN bus-off.");
            } else if ((status == UDS_STATUS_OK) && frame_ready) {
                (void)isotp_process_rx_frame(tp, &rx_frame,
                                              on_isotp_rx_complete, (void *)srv);
            }
        }

        on_tick(&tick_ctx);

        {
            static uds_msg_buf_t s_periodic_frame;
            while (uds_periodic_pop_due(&s_periodic_frame) == UDS_STATUS_OK) {
                /* [EDS#546] A periodic message is a UUDT frame on its own CAN ID
                 * (ISO 14229-3 §8.5): it bypasses the ISO-TP channel, so it can
                 * go out while a multi-frame response is being sent.
                 * [EDS#194] Re-queue if the CAN driver refuses it instead of
                 * silently dropping this period; retry on the next 1ms tick and
                 * stop draining this tick. */
                if (isotp_transmit_uudt(tp, s_periodic_frame.data,
                                   (uint32_t)s_periodic_frame.length) != UDS_STATUS_OK) {
                    (void)uds_periodic_requeue_last();
                    break;
                }
            }
        }

        (void)diag_wdt_feed(&s_wdt);

        (void)diag_timer_pending_ticks(&s_tick_timer, &overrun_count);
        if ((overrun_count - prev_overrun) >= DIAG_OVERRUN_LOG_THRESHOLD) {
            LOG_WRN("Poll loop overrun: %u ticks missed.",
                    (unsigned)(overrun_count - prev_overrun));
            prev_overrun = overrun_count;
        }
    }
}

static void s_on_session_change(uds_session_type_t old_sess,
                                uds_session_type_t new_sess)
{
    (void)old_sess;
    if (new_sess == UDS_SESSION_DEFAULT) {
        (void)uds_periodic_cancel_all();
    }
}

/* ---------------------------------------------------------------------------
 * main()
 * ---------------------------------------------------------------------------*/

static int example_start(void)
{
    uds_status_t      status;
    can_transport_t  *can = NULL;
    uds_server_ctx_t *srv = NULL;
    isotp_ctx_t      *tp  = NULL;

    LOG_INF("=============================================================");
    LOG_INF("Xaloqi EDS  v" GEN_ECU_VERSION "  —  SensorECU");
    LOG_INF("  DIDs: %u   DTCs: %u",
            (unsigned)GEN_DID_COUNT, (unsigned)GEN_DTC_COUNT);
    LOG_INF("  RX: 0x%03X   TX: 0x%03X",
            (unsigned)DIAG_RX_CAN_ID, (unsigned)DIAG_TX_CAN_ID);
    LOG_INF("=============================================================");

    /* ── Mutex init ──────────────────────────────────────────────────────── */
    if ((diag_mutex_init(&s_session_lock)  != UDS_STATUS_OK) ||
        (diag_mutex_init(&s_security_lock) != UDS_STATUS_OK) ||
        (diag_mutex_init(&s_dtc_lock)       != UDS_STATUS_OK)) {
        LOG_ERR("Mutex init failed.");
        return -1;
    }

    /* [EDS#354] Must be registered before sensor_monitor_init() starts the
     * sensor_monitor thread below — that thread calls dtc_database_set_status()
     * as soon as its first 100 ms cycle elapses. */
    dtc_database_set_lock_callbacks(dtc_lock_cb, dtc_unlock_cb);

    /* ── Sensor monitor (starts sensor_monitor thread) ───────────────────── */
    sensor_monitor_init();
    LOG_INF("Sensor monitor initialised.");

    /* ── Watchdog ────────────────────────────────────────────────────────── */
    (void)diag_wdt_init(&s_wdt);

    /* ── Timer ───────────────────────────────────────────────────────────── */
    status = diag_timer_init(&s_tick_timer, on_tick, NULL);
    if (status != UDS_STATUS_OK) {
        LOG_ERR("Timer init failed.");
        return -1;
    }

    /* ── CAN transport ───────────────────────────────────────────────────── */
    const zephyr_port_cfg_t port_cfg = {
        .can_dev        = DIAG_CAN_DEV,
        .physical_rx_id = DIAG_RX_CAN_ID,   /* alongside the 0x7DF functional filter */
    };
    status = zephyr_port_init(&port_cfg, &can);
    if (status != UDS_STATUS_OK) {
        LOG_ERR("Platform init failed.");
        return -1;
    }

    /* ── NVM store ───────────────────────────────────────────────────────── */
    /*
     * [EDS#200] Must run before uds_generated_init() (dtc_mirror_init() at
     * Step 3.5 sits on top of nvm_store and silently no-ops until this
     * succeeds). eds_nvm_init_diag_nvs() resolves the board's diag_nvs
     * partition on hardware (append backend where NVS cannot mount, EDS#643)
     * and is nvm_store_init(NULL) on native_sim, where the RAM mock ignores cfg.
     */
    status = eds_nvm_init_diag_nvs(&s_wdt);
    if (status != UDS_STATUS_OK) {
        LOG_ERR("NVM store init failed: 0x%02X — DTC mirror will not "
                "survive reset this run.", (unsigned)status);
    }

    /* ── Security algo ───────────────────────────────────────────────────── */
    (void)diag_security_algo_init();

    /* ── UDS stack ───────────────────────────────────────────────────────── */
    status = uds_generated_init(can, DIAG_RX_CAN_ID, DIAG_TX_CAN_ID);
    if (status != UDS_STATUS_OK) {
        LOG_ERR("UDS init failed: 0x%02X", (unsigned)status);
        return -1;
    }

    srv = uds_generated_get_server();
    tp  = uds_generated_get_isotp();

    if ((srv == NULL) || (tp == NULL)) {
        LOG_ERR("NULL context after init.");
        return -1;
    }

    (void)uds_periodic_init();
    (void)uds_session_register_change_cb(srv->cfg.session_ctx,
                                          s_on_session_change);

    LOG_INF("UDS stack ready. Sensor DIDs: 0xD001 (temp), 0xD002 (voltage), 0xD003 (status)");
    LOG_INF("Active DTCs visible via UDS 0x19 subfunction 0x02.");

    /* ── Diagnostics thread ──────────────────────────────────────────────── */
    (void)k_thread_create(
        &s_diag_thread, s_diag_stack,
        K_THREAD_STACK_SIZEOF(s_diag_stack),
        diag_task_entry,
        (void *)srv, (void *)can, (void *)tp,
        CONFIG_DIAG_TASK_PRIORITY, 0U, K_NO_WAIT
    );
    k_thread_name_set(&s_diag_thread, "diag_task");

    LOG_INF("SensorECU running.");
    return 0;
}

int main(void)
{
    int rc = example_start();

    if (rc != 0) {
        /* [EDS#707] A failed start-up leaves the watchdog armed: let the log
         * say why before it resets the board. */
        diag_wdt_flush_log_before_reset(&s_wdt);
    }
    return rc;
}
