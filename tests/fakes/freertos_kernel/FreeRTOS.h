// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * Host fake of the FreeRTOS kernel types that platform/freertos/freertos_exec.c
 * uses (EDS#890). The functions in task.h are implemented by
 * tests/unit_runnable/test_freertos_exec_waiter.c.
 */
#ifndef FAKE_FREERTOS_H
#define FAKE_FREERTOS_H

#include <stddef.h>
#include <stdint.h>

typedef uint32_t TickType_t;
typedef long     BaseType_t;
typedef unsigned long UBaseType_t;
typedef uint32_t StackType_t;
typedef struct { uint32_t unused; } StaticTask_t;

#define portMAX_DELAY          ((TickType_t)0xFFFFFFFFUL)
#define pdMS_TO_TICKS(ms)      ((TickType_t)(ms))
#define pdTRUE                 ((BaseType_t)1)

#endif /* FAKE_FREERTOS_H */
