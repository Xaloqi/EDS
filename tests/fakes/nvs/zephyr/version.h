// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/* Host fake for tests/unit_runnable/test_nvm_store_nvs.c only. */
#pragma once
#define ZEPHYR_VERSION(a, b, c) (((a) << 16) | ((b) << 8) | (c))
#define ZEPHYR_VERSION_CODE     ZEPHYR_VERSION(3, 7, 0)
