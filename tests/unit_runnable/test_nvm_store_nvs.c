// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — Unit Tests
 * FILE: tests/unit_runnable/test_nvm_store_nvs.c
 *
 * MODULE UNDER TEST: platform/zephyr/nvm_store.c, the built-in Zephyr NVS
 * path, against a host fake of the NVS API (tests/fakes/nvs/). Built without
 * NVM_STORE_HOST_MOCK, linked directly like test_nvm_store_zephyr_ops.
 *
 * Coverage:
 *   TC-001  erase_all() clears the diagnostic records, keeps the security
 *           record and leaves the store usable
 *   TC-002  power lost at every flash operation of erase_all(): the security
 *           record reads back unchanged
 *   TC-003  after a schema migration the store is usable in the same boot
 *   TC-004  a failed remount after the migration fails the init
 *
 * FRAMEWORK: Zephyr Ztest (via ztest_shim.h for host compilation)
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <zephyr/fs/nvs.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "nvm_store.h"

/* --------------------------------------------------------------------------
 * Fake NVS
 * -------------------------------------------------------------------------- */

#define FAKE_IDS       (16U)
#define FAKE_SECTORS   (3U)

typedef struct {
    bool    used;
    uint8_t data[8];
    size_t  len;
} fake_record_t;

static fake_record_t s_flash[FAKE_IDS];
static uint32_t      s_ops_left;
static uint32_t      s_mounts;
static uint32_t      s_failing_mount;     /* 1-based; 0 = none */
static bool         *s_ready;             /* of the mounted file system */

static bool fake_has_power(void)
{
    if (s_ops_left == 0U) {
        return false;
    }
    if (s_ops_left != UINT32_MAX) {
        s_ops_left--;
    }
    return true;
}

int nvs_mount(struct nvs_fs *fs)
{
    s_mounts++;
    if (s_mounts == s_failing_mount) {
        return -EIO;
    }
    fs->ready = true;
    s_ready = &fs->ready;
    return 0;
}

int nvs_clear(struct nvs_fs *fs)
{
    uint32_t sector;
    uint32_t id;

    if (!fs->ready) {
        return -EACCES;
    }
    for (sector = 0U; sector < FAKE_SECTORS; sector++) {
        if (!fake_has_power()) {
            return -EIO;
        }
        for (id = sector; id < FAKE_IDS; id += FAKE_SECTORS) {
            s_flash[id].used = false;
        }
    }
    fs->ready = false;
    return 0;
}

ssize_t nvs_write(struct nvs_fs *fs, uint16_t id, const void *data, size_t len)
{
    if (!fs->ready) {
        return -EACCES;
    }
    if ((id >= FAKE_IDS) || (len > sizeof(s_flash[0].data))) {
        return -EINVAL;
    }
    if (!fake_has_power()) {
        return -EIO;
    }
    s_flash[id].used = true;
    s_flash[id].len  = len;
    (void)memcpy(s_flash[id].data, data, len);
    return (ssize_t)len;
}

ssize_t nvs_read(struct nvs_fs *fs, uint16_t id, void *data, size_t len)
{
    size_t n;

    if (!fs->ready) {
        return -EACCES;
    }
    if ((id >= FAKE_IDS) || !s_flash[id].used) {
        return -ENOENT;
    }
    n = (s_flash[id].len < len) ? s_flash[id].len : len;
    (void)memcpy(data, s_flash[id].data, n);
    return (ssize_t)s_flash[id].len;
}

int nvs_delete(struct nvs_fs *fs, uint16_t id)
{
    if (!fs->ready) {
        return -EACCES;
    }
    if ((id >= FAKE_IDS) || !s_flash[id].used) {
        return 0;
    }
    if (!fake_has_power()) {
        return -EIO;
    }
    s_flash[id].used = false;
    return 0;
}

/* --------------------------------------------------------------------------
 * Helpers
 * -------------------------------------------------------------------------- */

#define SEC_VALUE       ((uint8_t)3U)
#define MAX_CUT_POINTS  (12U)

static const struct device s_dev;

static const nvm_store_cfg_t s_cfg = {
    .flash_dev    = &s_dev,
    .flash_offset = 0U,
    .sector_size  = 4096U,
    .sector_count = FAKE_SECTORS,
};

static const uint16_t s_diag_keys[] = {
    NVM_KEY_DTC_MIRROR, NVM_KEY_SESSION_STATS, NVM_KEY_LIFECYCLE_CNT, NVM_KEY_DTC_RECORDS,
    NVM_KEY_DTC_SNAPSHOTS, NVM_KEY_DTC_EXTDATA,  /* [EDS#388] */
    NVM_KEY_DTC_AGING,                           /* [EDS#827] */
    NVM_KEY_DTC_STORED_DATA                      /* [EDS#734] */
};

static void fresh_flash(void)
{
    nvm_store_test_reboot();
    (void)memset(s_flash, 0, sizeof(s_flash));
    s_ops_left      = UINT32_MAX;
    s_mounts        = 0U;
    s_failing_mount = 0U;
}

static void reboot(void)
{
    nvm_store_test_reboot();
    if (s_ready != NULL) {
        *s_ready = false;
    }
    s_ops_left = UINT32_MAX;
}

static uds_status_t write_u8(uint16_t key, uint8_t value)
{
    return nvm_store_write(key, &value, sizeof(value));
}

static uds_status_t read_u8(uint16_t key, uint8_t *value)
{
    return nvm_store_read(key, value, sizeof(*value), NULL);
}

static void prepare_store(void)
{
    uint32_t i;

    fresh_flash();
    zassert_equal(UDS_STATUS_OK, nvm_store_init(&s_cfg), "");
    zassert_equal(UDS_STATUS_OK, write_u8(NVM_KEY_SEC_STATE, SEC_VALUE), "");
    for (i = 0U; i < (sizeof(s_diag_keys) / sizeof(s_diag_keys[0])); i++) {
        zassert_equal(UDS_STATUS_OK, write_u8(s_diag_keys[i], 42U), "");
    }
}

static void assert_sec_state(const char *msg)
{
    uint8_t value = 0U;

    zassert_equal(UDS_STATUS_OK, read_u8(NVM_KEY_SEC_STATE, &value), msg);
    zassert_equal(SEC_VALUE, value, msg);
}

void setUp(void) {}
void tearDown(void) {}

ZTEST_SUITE(nvm_store_nvs, NULL, NULL, NULL, NULL, NULL);

/* TC-001 */
ZTEST(nvm_store_nvs, test_erase_all_keeps_sec_state)
{
    uint8_t  value;
    uint32_t i;

    prepare_store();
    zassert_equal(UDS_STATUS_OK, nvm_store_erase_all(), "erase_all failed");
    assert_sec_state("NVM_KEY_SEC_STATE lost by erase_all");
    for (i = 0U; i < (sizeof(s_diag_keys) / sizeof(s_diag_keys[0])); i++) {
        zassert_equal(UDS_STATUS_ERR_DID_NOT_FOUND, read_u8(s_diag_keys[i], &value), "erased");
    }
    zassert_equal(UDS_STATUS_OK, write_u8(NVM_KEY_LIFECYCLE_CNT, 7U),
                  "the store is unusable after erase_all");
}

/* TC-002 */
ZTEST(nvm_store_nvs, test_erase_all_power_loss_keeps_sec_state)
{
    uint32_t cut;
    bool     completed = false;

    for (cut = 0U; (cut < MAX_CUT_POINTS) && !completed; cut++) {
        prepare_store();
        s_ops_left = cut;
        completed = (nvm_store_erase_all() == UDS_STATUS_OK);
        reboot();
        zassert_equal(UDS_STATUS_OK, nvm_store_init(&s_cfg), "");
        assert_sec_state("NVM_KEY_SEC_STATE lost by a power cut in erase_all");
    }
    zassert_true(completed, "every cut point was tried");
}

/* TC-003 */
ZTEST(nvm_store_nvs, test_store_usable_after_schema_migration)
{
    uint16_t old = (uint16_t)(NVM_SCHEMA_VERSION_CURRENT - 1U);

    prepare_store();
    zassert_equal(UDS_STATUS_OK,
                  nvm_store_write(NVM_KEY_SCHEMA_VERSION, &old, sizeof(old)), "");
    reboot();
    zassert_equal(UDS_STATUS_OK, nvm_store_init(&s_cfg), "");
    zassert_equal(UDS_STATUS_OK, write_u8(NVM_KEY_SEC_STATE, SEC_VALUE),
                  "nothing can be persisted after a schema migration");
    assert_sec_state("");
}

/* TC-004 */
ZTEST(nvm_store_nvs, test_failed_remount_fails_init)
{
    uint16_t old = (uint16_t)(NVM_SCHEMA_VERSION_CURRENT - 1U);

    prepare_store();
    zassert_equal(UDS_STATUS_OK,
                  nvm_store_write(NVM_KEY_SCHEMA_VERSION, &old, sizeof(old)), "");
    reboot();
    s_failing_mount = s_mounts + 2U; /* init's own mount succeeds */
    zassert_equal(UDS_STATUS_ERR_PLATFORM, nvm_store_init(&s_cfg), "");
    zassert_false(nvm_store_is_ready(), "");
}

void run_all_tests(void)
{
    RUN_TEST(nvm_store_nvs__test_erase_all_keeps_sec_state);
    RUN_TEST(nvm_store_nvs__test_erase_all_power_loss_keeps_sec_state);
    RUN_TEST(nvm_store_nvs__test_store_usable_after_schema_migration);
    RUN_TEST(nvm_store_nvs__test_failed_remount_fails_init);
}
