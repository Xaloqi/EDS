// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/* Host fake for tests/unit_runnable/test_nvm_store_nvs.c only. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <sys/types.h>
#include <zephyr/device.h>

struct nvs_fs {
    const struct device *flash_device;
    off_t    offset;
    uint32_t sector_size;
    uint16_t sector_count;
    bool     ready;
};

/* Implemented by the test, with the behaviour of Zephyr's subsys nvs.c that
 * matters here: a write or delete is atomic; nvs_clear() erases sector by
 * sector and leaves the file system unmounted. */
int     nvs_mount(struct nvs_fs *fs);
int     nvs_clear(struct nvs_fs *fs);
ssize_t nvs_write(struct nvs_fs *fs, uint16_t id, const void *data, size_t len);
ssize_t nvs_read(struct nvs_fs *fs, uint16_t id, void *data, size_t len);
int     nvs_delete(struct nvs_fs *fs, uint16_t id);
