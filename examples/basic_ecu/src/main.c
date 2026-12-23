// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: examples/basic_ecu/src/main.c
 *
 * PURPOSE: BasicECU Zephyr application entry point.
 *
 *          The simplest possible EDS integration — 5 DIDs, 2 DTCs, 3 routines.
 *          Use this as a starting point for a new Zephyr ECU.
 *
 * TARGET:  native_sim (CI) and nucleo_h743zi (hardware).
 *          Portable to any Zephyr-supported board with CAN peripheral.
 *
 * THREAD MODEL:
 *   main()       — platform init → UDS init → launch diag_task → return 0
 *   diag_task    — 1 ms poll loop: CAN RX → ISO-TP → UDS dispatch → CAN TX
 *
 * DID HANDLERS:
 *   Live in generated/did_handlers.c, registered by did_handlers_register_all()
 *   via uds_generated_init() below. Each returns a deterministic stub value
 *   (see generated/did_handlers.c's own TODO markers) until replaced with real
 *   sensor/NVM access. [EDS#340]: this file used to also declare CamelCase
 *   did_read_* / did_write_* functions of its own — they were never registered
 *   with anything and were unreachable dead code; removed rather than left to
 *   mislead the next integrator copying this file as a starting point.
 *
 * BUILDING:
 *   west build -b native_sim examples/basic_ecu
 *   west build -b nucleo_h743zi examples/basic_ecu
 *
 * SAFETY   : ASIL-B candidate.
 * STANDARD : MISRA C:2012 alignment intended.
 * LICENSE  : Apache-2.0
 * =============================================================================
 */

/* --------------------------------------------------------------------------
 * Diagnostics stack headers
 * -------------------------------------------------------------------------- */
#include "uds_types.h"
#include "uds_server.h"
#include "uds_security_algo.h"
#include "uds_periodic.h"
#include "uds_session.h"
#include "isotp.h"
#include "can_transport.h"
#include "zephyr_port.h"
#include "zephyr_mutex.h"
#include "zephyr_timer.h"
#include "zephyr_wdt.h"
#include "nvm_store.h"
#if defined(DIAG_NVM_BACKEND_APPEND)
#include "nvm_store_append.h"
#endif

/* --------------------------------------------------------------------------
 * Generated headers (from diagnostics_config.yaml via codegen.py)
 * -------------------------------------------------------------------------- */
#include "uds_init.h"
#if defined(CONFIG_EDS_AUTH_CRYPTO_PSA)
#include "zephyr_auth_crypto.h"   /* [EDS#52 A1] */
#endif
#include "generated_config.h"
#include "did_handlers.h"
#if defined(DIAG_BENCH_SLOW_ROUTINE)
#include "bench_slow_routine.h"
#endif

/* --------------------------------------------------------------------------
 * Zephyr headers
 * -------------------------------------------------------------------------- */
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/can.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/flash_map.h>
#include "platform_api.h"       /* [EDS#57] eds_platform_get_device_uid() */
#include "eds_partition.h"      /* EDS_PARTITION_* : FIXED_PARTITION_* before Zephyr 4.4, PARTITION_* after (#516) */

LOG_MODULE_REGISTER(basic_ecu, LOG_LEVEL_INF);

/* =============================================================================
 * Configuration
 * ============================================================================= */

#define DIAG_CAN_DEV         DEVICE_DT_GET(DT_ALIAS(can0))
#define DIAG_RX_CAN_ID       ((uint32_t)GEN_CAN_RX_ID)   /* physical request, 0x7E0 in the YAML */
#define DIAG_TX_CAN_ID       ((uint32_t)GEN_CAN_TX_ID)   /* 0x7E8 */

#ifndef CONFIG_DIAG_TASK_STACK_SIZE
#define CONFIG_DIAG_TASK_STACK_SIZE   (4096U)
#endif

#ifndef CONFIG_DIAG_TASK_PRIORITY
#define CONFIG_DIAG_TASK_PRIORITY     (5)
#endif

/* =============================================================================
 * Static allocations
 * ============================================================================= */

K_THREAD_STACK_DEFINE(s_diag_stack, CONFIG_DIAG_TASK_STACK_SIZE);
static struct k_thread s_diag_thread;

static diag_mutex_t s_session_lock;
static diag_mutex_t s_security_lock;
static diag_timer_t s_tick_timer;
static diag_wdt_t   s_wdt;

/* =============================================================================
 * ISO-TP RX completion callback
 *
 * Called by isotp_process_rx_frame() when a complete UDS PDU is reassembled.
 * Holds the session lock for the duration of dispatch + response transmission.
 * ============================================================================= */

static void on_isotp_rx_complete(
    const uint8_t *data,
    uint32_t       length,
    void          *arg)
{
    uds_server_ctx_t *srv = (uds_server_ctx_t *)arg;
    isotp_ctx_t      *tp  = uds_generated_get_isotp();

    /* Static buffers — no stack allocation of uds_msg_buf_t. */
    static uds_msg_buf_t s_req;
    static uds_msg_buf_t s_resp;

    uint16_t i;

    if ((data == NULL) || (srv == NULL) || (tp == NULL)) { return; }
    if ((length == 0U) || (length > (uint32_t)UDS_MAX_PAYLOAD_LEN)) { return; }

    (void)diag_mutex_lock(&s_session_lock);

    for (i = 0U; i < (uint16_t)length; i++) {
        s_req.data[i] = data[i];
    }
    s_req.length  = (uint16_t)length;
    s_resp.length = 0U;

    /* [EDS#793] A functional request (ISO 15765-4, GEN_CAN_FUNCTIONAL_RX_ID) must not
     * draw a negative response for what this ECU does not support: take the
     * addressing from the ISO-TP layer, which knows which ID the request came in on. */
    uds_addressing_t addressing = UDS_ADDRESSING_PHYSICAL;
    (void)isotp_get_rx_addressing(tp, &addressing);
    (void)uds_server_process_request_ex(srv, &s_req, &s_resp, addressing);

    if (s_resp.length > 0U) {
        (void)isotp_transmit(tp, s_resp.data, s_resp.length);
    }

    (void)diag_mutex_unlock(&s_session_lock);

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

/* =============================================================================
 * 1 ms tick callback — drives ISO-TP and UDS session timers
 * ============================================================================= */

typedef struct { uds_server_ctx_t *srv; isotp_ctx_t *tp; } tick_ctx_t;

static void on_tick(void *arg)
{
    tick_ctx_t *ctx = (tick_ctx_t *)arg;
    if (ctx == NULL) { return; }
    (void)isotp_tick_1ms(ctx->tp);
    (void)uds_server_tick_1ms(ctx->srv);
    (void)uds_periodic_tick_1ms();
}

/* =============================================================================
 * Diagnostics task
 * ============================================================================= */

static void diag_task_entry(void *p1, void *p2, void *p3)
{
    uds_server_ctx_t *srv = (uds_server_ctx_t *)p1;
    can_transport_t  *can = (can_transport_t  *)p2;
    isotp_ctx_t      *tp  = (isotp_ctx_t      *)p3;

    uds_status_t    status;
    uds_can_frame_t rx_frame;
    bool            frame_ready;
    tick_ctx_t      tick_ctx = { .srv = srv, .tp = tp };

    LOG_INF("BasicECU diag task started");

    if (diag_timer_start(&s_tick_timer) != UDS_STATUS_OK) {
        LOG_ERR("Timer start failed."); return;
    }

    while (true) {
        (void)diag_timer_wait_tick(&s_tick_timer, 2U);

        /* [EDS#558] Drain every queued frame, at most the queue depth. The Flow
         * Control BlockSize keeps a burst within the RX queue only if each
         * iteration empties it; one frame per tick loses CFs of long requests. */
        frame_ready = true;
        for (uint32_t rx_n = 0U;
             frame_ready && (rx_n < (uint32_t)EDS_CAN_RX_QUEUE_DEPTH); rx_n++) {
            frame_ready = false;
            status = can_transport_receive(can, &rx_frame, &frame_ready);
            if ((status == UDS_STATUS_OK) && frame_ready) {
                (void)isotp_process_rx_frame(tp, &rx_frame,
                                              on_isotp_rx_complete, srv);
            }
        }

        on_tick(&tick_ctx);

        /* [EDS#282] Response-pending job (a deferred 0x31 routine or 0x34
         * erase): one bounded step per tick; 0x78 keepalives and the final
         * response come back here. On ISO-TP busy the server returns the
         * same frame next tick. Same lock as the dispatch above. */
        {
            static uds_msg_buf_t s_pending_frame;

            (void)diag_mutex_lock(&s_session_lock);
            if (uds_server_poll(srv, &s_pending_frame) == UDS_POLL_FRAME) {
                if (isotp_transmit(tp, s_pending_frame.data,
                                   (uint32_t)s_pending_frame.length) == UDS_STATUS_OK) {
                    uds_server_frame_sent(srv);
                }
            }
            (void)diag_mutex_unlock(&s_session_lock);
        }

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
    }
}

/* =============================================================================
 * Session change callback — cancels periodic subscriptions on Default session
 * ============================================================================= */

static void s_on_session_change(uds_session_type_t old_sess,
                                uds_session_type_t new_sess)
{
    (void)old_sess;
    if (new_sess == UDS_SESSION_DEFAULT) {
        (void)uds_periodic_cancel_all();
    }
}

/* =============================================================================
 * main()
 * ============================================================================= */

static int example_start(void)
{
    uds_status_t      status;
    can_transport_t  *can = NULL;
    uds_server_ctx_t *srv = NULL;
    isotp_ctx_t      *tp  = NULL;

    LOG_INF("Xaloqi EDS BasicECU starting");

#if defined(CONFIG_EDS_HW_DEVICE_UID)
    /* [EDS#57] Bench check: compare this line with the debug probe's UID read
     * (see boards/frdm_mcxn947/frdm_mcxn947.overlay, DEVICE UID). */
    {
        uint8_t uid[16];
        if (eds_platform_get_device_uid(uid, sizeof(uid)) == UDS_STATUS_OK) {
            LOG_HEXDUMP_INF(uid, sizeof(uid), "device UID");
        } else {
            LOG_WRN("device UID not readable on this board");
        }
    }
#endif

    if (diag_mutex_init(&s_session_lock)  != UDS_STATUS_OK) { return -1; }
    if (diag_mutex_init(&s_security_lock) != UDS_STATUS_OK) { return -1; }

    (void)diag_wdt_init(&s_wdt);

    status = diag_timer_init(&s_tick_timer, on_tick, NULL);
    if (status != UDS_STATUS_OK) { LOG_ERR("Timer init failed."); return -1; }

    {
        const zephyr_port_cfg_t port_cfg = {
            .can_dev = DIAG_CAN_DEV,
            /* ISO 15765-4 physical addressing alongside the functional
             * 0x7DF filter -- a real SOVD/UDS tester (e.g. the Eclipse
             * OpenSOVD CDA) probes with a physical request and will not
             * treat a functional-only ECU as discoverable. The ID comes
             * from the YAML (can.rx_can_id), so the --odx export carries
             * the same one (EDS#789). */
            .physical_rx_id = DIAG_RX_CAN_ID,
        };
        status = zephyr_port_init(&port_cfg, &can);
        if (status != UDS_STATUS_OK) {
            LOG_ERR("Platform init failed: 0x%02X", (unsigned)status);
            return -1;
        }
    }

#if defined(DIAG_NVM_BACKEND_APPEND)
    /* [EDS#504] The append-only backend erases one 128 KB bank during
     * compaction (up to 4 s on STM32H7); it feeds the watchdog across that
     * call. Must run before nvm_store_init() below. */
    nvm_store_append_set_wdt(&s_wdt);
#endif

    /*
     * [EDS#200] Must run before uds_generated_init() (dtc_mirror_init() at
     * Step 3.5 sits on top of nvm_store and silently no-ops until this
     * succeeds).
     *
     * Unlike every other example in this repo, basic_ecu is cross-compiled
     * by CI against FOUR different board targets (see .github/workflows/
     * ci.yml jobs "zephyr-native" and 5a/5b/5c): native_sim, nucleo_h743zi,
     * frdm_mcxn947, and mr_canhubk3 — each supplying its own overlay/conf
     * from the top-level boards/<name>/ directory rather than
     * examples/basic_ecu/boards/. All four real-board overlays define a
     * "diag_nvs" fixed partition, but with three DIFFERENT flash page
     * (erase-sector) sizes (128 KB / 128 KB / 8 KB respectively — see each
     * boards/<name>/<name>.overlay's own comment block). A single hardcoded
     * sector_size, as used in safeboot_ecu/src/main.c for its one specific
     * board, would be wrong for at least two of these three. Query the
     * real page size at runtime via flash_get_page_info_by_offs() instead
     * — the portable, board-agnostic way to populate nvm_store_cfg_t.
     *
     * On native_sim, platform/zephyr/nvm_store_mock.c (RAM-backed) is
     * linked instead of the real NVS backend (see this file's CMakeLists.txt
     * "NVM store: platform-conditional source selection") — its
     * nvm_store_init() ignores cfg entirely, so NULL is correct there (see
     * nvm_store.h: "may be NULL on host") and there is no "diag_nvs"
     * partition to resolve.
     *
     * EDS_PARTITION_DEVICE/OFFSET/SIZE below (platform/zephyr/eds_partition.h: Zephyr's FIXED_PARTITION_* up to 4.3, PARTITION_* from 4.4, #516) take the DTS *node label*
     * (eds_nvs_slot), not the partition's string "label" property
     * ("diag_nvs") — passing "diag_nvs" fails to compile with
     * "'__device_dts_ord_DT_N_NODELABEL_diag_nvs...' undeclared" (caught
     * in this PR's own CI on all three real boards). All four overlays
     * name the partition node eds_nvs_slot even though its "label" string
     * is "diag_nvs" — see e.g. boards/nucleo_h743zi/nucleo_h743zi.overlay.
     *
     * mr_canhubk3 (NXP S32K344) is a further, deliberate exception: with
     * the node-label fix above it still fails to *link* --
     * "'__device_dts_ord_199' undeclared" in FIXED_PARTITION_DEVICE's
     * expansion (also caught in this PR's own CI) -- meaning &flash0 on
     * this SoC has a devicetree node but no instantiated struct device
     * behind it in this Zephyr version (v3.7.0), unlike STM32H743/MCXN947
     * where the same pattern links cleanly. Root-causing an NXP S32K3
     * flash driver gap needs real hardware or S32K3 HAL knowledge this
     * repo doesn't have -- same category of risk as ardep_ecu below, so
     * left as a documented gap here rather than guessed at a third time.
     * Root cause: Zephyr v3.7.0 has no driver for the S32K3 internal flash.
     * Zephyr v4.4.0 adds one (CONFIG_SOC_FLASH_MCUX_C40), and with it the
     * real NVS backend below links on this board too.
     */
#if defined(CONFIG_BOARD_NATIVE_SIM) || \
    (defined(CONFIG_BOARD_MR_CANHUBK3) && !defined(CONFIG_SOC_FLASH_MCUX_C40))
    status = nvm_store_init(NULL);
#else
    {
        const struct device    *nvs_dev = EDS_PARTITION_DEVICE(eds_nvs_slot);
        const off_t              nvs_off = EDS_PARTITION_OFFSET(eds_nvs_slot);
        const size_t              nvs_sz = EDS_PARTITION_SIZE(eds_nvs_slot);
        struct flash_pages_info  page_info;
        int rc = flash_get_page_info_by_offs(nvs_dev, nvs_off, &page_info);

        if (rc != 0) {
            LOG_ERR("NVM store: flash_get_page_info_by_offs failed: %d", rc);
            status = UDS_STATUS_ERR_PLATFORM;
        } else {
            const nvm_store_cfg_t nvm_cfg = {
                .flash_dev    = (const void *)nvs_dev,
                .flash_offset = (uint32_t)nvs_off,
#if defined(DIAG_NVM_BACKEND_APPEND)
                /* Append backend: two banks, each half of diag_nvs, erased
                 * whole. Half of 2 x 128 KB (STM32H7) is one page; half of
                 * 256 KB on the MCX N947 is sixteen 8 KB pages (EDS#640). */
                .sector_size  = (uint32_t)(nvs_sz / 2U),
                .sector_count = (uint8_t)2U,
#else
                .sector_size  = (uint32_t)page_info.size,
                /* diag_nvs is sized as an exact multiple of the page size
                 * on every board this targets; NVS requires >= 2 sectors
                 * for wear levelling (see nvm_store.c). */
                .sector_count = (uint8_t)(nvs_sz / page_info.size),
#endif
            };

            status = nvm_store_init(&nvm_cfg);
        }
    }
#endif
    if (status != UDS_STATUS_OK) {
        LOG_ERR("NVM store init failed: 0x%02X — DTC mirror will not "
                "survive reset this run.", (unsigned)status);
    }

    /*
     * Security algorithm init — no TRNG on basic_ecu (CI / development build).
     * For production: call uds_security_algo_set_rng_cb() with a real TRNG
     * callback and uds_security_algo_set_level_key() with OEM keys from OTP.
     * See docs/SECURITY_NOTICE.md.
     */
    LOG_WRN("[SEC] Using placeholder AES keys — inject OEM keys before production.");
    (void)uds_security_algo_set_rng_cb(NULL);

#if defined(CONFIG_EDS_AUTH_CRYPTO_PSA)
    /* [EDS#52 A1] SID 0x29 crypto provider. Logs that challenges will be
     * refused: basic_ecu registers no RNG callback. */
    if (eds_auth_crypto_zephyr_init() != UDS_STATUS_OK) {
        LOG_ERR("SID 0x29 crypto provider init failed");
    }
#endif

    status = uds_generated_init(can, DIAG_RX_CAN_ID, DIAG_TX_CAN_ID);
    if (status != UDS_STATUS_OK) {
        LOG_ERR("UDS stack init failed: 0x%02X", (unsigned)status);
        return -1;
    }

    srv = uds_generated_get_server();
    tp  = uds_generated_get_isotp();
    if ((srv == NULL) || (tp == NULL)) {
        LOG_ERR("Stack context NULL after init."); return -1;
    }

#if defined(DIAG_BENCH_SLOW_ROUTINE)
    /* [EDS#282] Bench only: RID 0xF0F0 answers 0x78 (bench_slow_routine.h). */
    LOG_WRN("[BENCH] Slow routine 0xF0F0 registered (response-pending bench).");
    if (bench_slow_routine_register() != UDS_STATUS_OK) {
        LOG_ERR("Bench slow routine registration failed."); return -1;
    }
#endif

    (void)uds_periodic_init();
    (void)uds_session_register_change_cb(srv->cfg.session_ctx,
                                          s_on_session_change);

    LOG_INF("UDS stack ready: %u DIDs  %u DTCs  RX=0x%03X TX=0x%03X",
            (unsigned)GEN_DID_COUNT, (unsigned)GEN_DTC_COUNT,
            (unsigned)DIAG_RX_CAN_ID, (unsigned)DIAG_TX_CAN_ID);

    (void)k_thread_create(
        &s_diag_thread, s_diag_stack,
        K_THREAD_STACK_SIZEOF(s_diag_stack),
        diag_task_entry,
        (void *)srv, (void *)can, (void *)tp,
        CONFIG_DIAG_TASK_PRIORITY, 0U, K_NO_WAIT
    );
    k_thread_name_set(&s_diag_thread, "diag_task");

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
