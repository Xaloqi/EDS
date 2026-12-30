// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * EDS#870: the fault record on native_sim, end to end below UDS. Each stage is
 * one boot of the same process; the stage number is in a retained area of its
 * own. The faults are real (k_oops(), k_panic()), and so are the handler, the
 * reboot (EDS#869) and the mapped area.
 *
 *   0  no record             commit: none; k_oops() in thread "victim"
 *   1  record waiting        Zephyr's retention_is_valid() accepts it;
 *                            k_panic() before the commit
 *   2  first fault kept      commit: DTC + snapshot (oops, "victim", count 2);
 *                            the area is empty; k_panic()
 *   3  fault in the commit   a snapshot DID's read_cb panics
 *   4  commit not retried    commit: DTC without a snapshot; the area is empty
 *                            and the DID's read_cb was not called; k_panic()
 *   5  corrupt record        one bit flipped: ignored, the area is empty
 *
 * Not ztest: ztest supplies its own k_sys_fatal_error_handler(). The last line
 * is "FAULT RECORD SELFTEST: PASS"; anything else is a failure.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/retention/retention.h>
#include <zephyr/sys/printk.h>
#include <string.h>

#include "posix_board_if.h"

#include "did_database.h"
#include "dtc_data_store.h"
#include "dtc_database.h"
#include "dtc_mirror.h"
#include "nvm_store.h"
#include "zephyr_fault_record.h"

#define FAULT_DTC   (0xD00100UL)
#define FAULT_REC   (0x20U)
#define APP_DID     (0x1234U)

static const struct device *const s_record = DEVICE_DT_GET(DT_NODELABEL(eds_fault_record));
static const struct device *const s_stage  = DEVICE_DT_GET(DT_NODELABEL(test_stage));

static uint8_t  s_now;           /* this boot's stage */
static unsigned s_app_did_reads;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            printk("FAULT RECORD SELFTEST: FAIL stage %u line %d: %s\n",         \
                   s_now, __LINE__, #cond);                                      \
            posix_exit(1);                                                       \
        }                                                                        \
    } while (0)

#if !defined(FAULT_RECORD_NO_HANDLER)
void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
    eds_fault_record_handler(reason, esf);
}
#endif

static uds_status_t read_app(uint8_t *buf, uint16_t buf_len, uint16_t *out_len)
{
    ARG_UNUSED(buf_len);
    s_app_did_reads++;
    if (s_now == 3U) {
        k_panic();
    }
    buf[0]   = 0xA5U;
    *out_len = 1U;
    return UDS_STATUS_OK;
}

static const eds_fault_record_cfg_t s_cfg = {
    .dtc_code        = FAULT_DTC,
    .snapshot_record = FAULT_REC,
    .did_class       = 0xFD00U,
    .did_pc          = 0xFD01U,
    .did_thread      = 0xFD02U,
    .did_count       = 0xFD03U,
    .did_cause       = 0xFD04U,
};

static const uint16_t s_dids[] = { 0xFD00U, 0xFD01U, 0xFD02U, 0xFD03U, 0xFD04U, APP_DID };
static const dtc_snapshot_layout_t s_snap[] = {
    { FAULT_DTC, FAULT_REC, DTC_SNAPSHOT_UPDATE_LATEST, ARRAY_SIZE(s_dids), s_dids, 0U, 28U },
};
static const dtc_data_store_layout_t s_layout = {
    .snapshots = s_snap, .snapshot_count = 1U, .snapshots_persist = true,
};

static void add_did(uint16_t id, uint16_t len, did_read_cb_fn cb)
{
    const did_entry_t e = {
        .did_id = id, .access_flags = DID_ACCESS_READ, .min_session = 1U,
        .data_length = len, .read_cb = cb,
    };
    CHECK(did_database_register(&e) == UDS_STATUS_OK);
}

/* What uds_generated_init() does for an application with a fault record. */
static void stack_init(void)
{
    CHECK(nvm_store_init(NULL) == UDS_STATUS_OK);
    CHECK(dtc_mirror_init() == UDS_STATUS_OK);
    CHECK(did_database_init() == UDS_STATUS_OK);
    CHECK(dtc_database_init() == UDS_STATUS_OK);
    add_did(0xFD00U, EDS_FAULT_RECORD_DID_CLASS_LEN, eds_fault_record_read_class);
    add_did(0xFD01U, EDS_FAULT_RECORD_DID_PC_LEN, eds_fault_record_read_pc);
    add_did(0xFD02U, EDS_FAULT_RECORD_DID_THREAD_LEN, eds_fault_record_read_thread);
    add_did(0xFD03U, EDS_FAULT_RECORD_DID_COUNT_LEN, eds_fault_record_read_count);
    add_did(0xFD04U, EDS_FAULT_RECORD_DID_CAUSE_LEN, eds_fault_record_read_cause);
    add_did(APP_DID, 1U, read_app);
    CHECK(dtc_database_register(FAULT_DTC, 0U, "fatal error") == UDS_STATUS_OK);
    CHECK(dtc_data_store_set_layout(&s_layout) == UDS_STATUS_OK);
    CHECK(dtc_mirror_load() == UDS_STATUS_OK);
    CHECK(dtc_database_operation_cycle_start() == UDS_STATUS_OK);
}

static uint8_t status(void)
{
    dtc_entry_t e;

    CHECK(dtc_database_get_entry(FAULT_DTC, &e) == UDS_STATUS_OK);
    return e.status_byte;
}

static bool snapshot(uint8_t *out)
{
    bool stored = false;

    CHECK(dtc_data_store_read_snapshot(0U, out, 28U, &stored) == UDS_STATUS_OK);
    return stored;
}

static void next_stage(void)
{
    uint8_t n = (uint8_t)(s_now + 1U);

    CHECK(retention_write(s_stage, 0, &n, 1U) == 0);
}

K_THREAD_STACK_DEFINE(s_victim_stack, 2048);
static struct k_thread s_victim;

static void victim(void *a, void *b, void *c)
{
    k_msleep(50);   /* a non-zero uptime */
    k_oops();
}

int main(void)
{
    eds_fault_record_result_t res;
    eds_fault_record_t        rec;
    uint8_t                   snap[28];
    uint8_t                   raw[60];

    if (retention_is_valid(s_stage) == 1) {
        CHECK(retention_read(s_stage, 0, &s_now, 1U) == 0);
    }
    printk("stage %u\n", s_now);
    stack_init();

    switch (s_now) {
    case 0U:
        CHECK(retention_is_valid(s_record) == 0);
        CHECK(eds_fault_record_commit(&s_cfg, &res, &rec) == UDS_STATUS_OK);
        CHECK(res == EDS_FAULT_RECORD_NONE);
        CHECK(status() == 0x00U);
        CHECK(!snapshot(snap));
        next_stage();
        k_thread_create(&s_victim, s_victim_stack, K_THREAD_STACK_SIZEOF(s_victim_stack),
                        victim, NULL, NULL, NULL, 1, 0, K_FOREVER);
        k_thread_name_set(&s_victim, "victim");
        k_thread_start(&s_victim);
        k_sleep(K_FOREVER);
        break;

    case 1U:
        CHECK(retention_is_valid(s_record) == 1);
        next_stage();
        k_panic();
        break;

    case 2U:
        CHECK(retention_is_valid(s_record) == 1);
        CHECK(eds_fault_record_commit(&s_cfg, &res, &rec) == UDS_STATUS_OK);
        CHECK(res == EDS_FAULT_RECORD_COMMITTED);
        CHECK(rec.reason == K_ERR_KERNEL_OOPS);
        CHECK(rec.later_faults == 1U);
        CHECK((rec.uptime_ms >= 50U) && (rec.uptime_ms < 5000U));
        CHECK(status() == 0x2FU);
        CHECK(snapshot(snap));
        CHECK(snap[0] == K_ERR_KERNEL_OOPS);
        CHECK(memcmp(&snap[9], "victim\0\0\0\0\0", 12) == 0);
        CHECK((snap[21] == 0U) && (snap[22] == 2U));
        CHECK(snap[27] == 0xA5U);
        CHECK(retention_is_valid(s_record) == 0);
        next_stage();
        k_panic();
        break;

    case 3U:
        next_stage();
        (void)eds_fault_record_commit(&s_cfg, &res, &rec);   /* read_app() panics */
        CHECK(false);
        break;

    case 4U:
        CHECK(retention_is_valid(s_record) == 1);
        CHECK(eds_fault_record_commit(&s_cfg, &res, &rec) == UDS_STATUS_OK);
        CHECK(res == EDS_FAULT_RECORD_NO_SNAPSHOT);
        CHECK(rec.reason == K_ERR_KERNEL_PANIC);
        CHECK(status() == 0x2FU);
        CHECK(!snapshot(snap));
        CHECK(s_app_did_reads == 0U);
        CHECK(retention_is_valid(s_record) == 0);
        next_stage();
        k_panic();
        break;

    case 5U:
        CHECK(retention_is_valid(s_record) == 1);
        *(volatile uint8_t *)(DT_REG_ADDR(DT_NODELABEL(eds_fault_record_ram)) + 20U) ^= 1U;
        CHECK(retention_is_valid(s_record) == 0);
        CHECK(eds_fault_record_commit(&s_cfg, &res, &rec) == UDS_STATUS_OK);
        CHECK(res == EDS_FAULT_RECORD_NONE);
        CHECK(status() == 0x00U);
        CHECK(!snapshot(snap));
        CHECK(retention_read(s_record, 0, raw, sizeof(raw)) == 0);
        for (size_t i = 0U; i < sizeof(raw); i++) {
            CHECK(raw[i] == 0U);
        }
        printk("FAULT RECORD SELFTEST: PASS\n");
        posix_exit(0);
        break;

    default:
        CHECK(false);
        break;
    }
    return 0;
}
