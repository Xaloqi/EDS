// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/* Host fake for tests/unit_runnable/test_nvm_store_nvs.c only. */
#pragma once
#define LOG_MODULE_REGISTER(name, level) static const int eds_fake_log_module = 0
static inline void eds_fake_log(const char *fmt, ...) { (void)fmt; }
#define LOG_ERR(...) eds_fake_log(__VA_ARGS__)
#define LOG_WRN(...) eds_fake_log(__VA_ARGS__)
#define LOG_INF(...) eds_fake_log(__VA_ARGS__)
