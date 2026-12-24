// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/zephyr/zephyr_wcet.c
 *
 * PURPOSE: The 64-bit extended DWT count and the `[WCET]` log lines of the
 *          WCET campaign (EDS#796). See zephyr_wcet.h. Compiled only into a
 *          measurement build (cmake/eds_wcet.cmake, -DDIAG_WCET_MEASURE=1).
 *
 * SAFETY: measurement-only scaffolding, not part of any safety-relevant build.
 * =============================================================================
 */

#if !defined(DIAG_WCET_MEASURE)
#error "zephyr_wcet.c is for the DIAG_WCET_MEASURE build only (cmake/eds_wcet.cmake)"
#endif

#include "zephyr_wcet.h"

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/timing/timing.h>

LOG_MODULE_REGISTER(eds_wcet, LOG_LEVEL_INF);

/* Wraps of the 32-bit counter seen so far, and its last value. Changed only
 * with interrupts locked. */
static uint32_t s_wraps;
static uint32_t s_last;
static struct k_timer s_wrap_timer;

/* Lines wcet_sample_deferred() queued for wcet_flush(): copies, so the
 * producing thread keeps its stats to itself. Changed with interrupts locked. */
#define WCET_QUEUE_LEN (8U)

typedef struct {
    const char *name;
    uint32_t    count;
    uint64_t    cur;
    uint64_t    min;
    uint64_t    max;
    uint64_t    avg;
} wcet_line_t;

static wcet_line_t s_queue[WCET_QUEUE_LEN];
static uint32_t    s_queue_head;
static uint32_t    s_queue_len;
static uint32_t    s_queue_dropped;

uint64_t wcet_now(void)
{
    unsigned int key = irq_lock();
    uint32_t     cur = (uint32_t)timing_counter_get();
    uint64_t     now;

    if (cur < s_last) {
        s_wraps++;
    }
    s_last = cur;
    now    = ((uint64_t)s_wraps << 32) | (uint64_t)cur;
    irq_unlock(key);
    return now;
}

/* 1 s, against a wrap every 2^32 cycles (~8.9 s at 480 MHz): every wrap is
 * seen even while nothing is measured. */
static void wrap_expiry(struct k_timer *timer)
{
    ARG_UNUSED(timer);
    (void)wcet_now();
}

void wcet_init(void)
{
    timing_init();
    timing_start();
    s_last = (uint32_t)timing_counter_get();
    k_timer_init(&s_wrap_timer, wrap_expiry, NULL);
    k_timer_start(&s_wrap_timer, K_SECONDS(1), K_SECONDS(1));
    LOG_INF("[WCET] ready: dwt64 freq=%u Hz canaries=%s",
            (unsigned)timing_freq_get(),
            IS_ENABLED(CONFIG_STACK_CANARIES) ? "on" : "off");
}

bool wcet_stats_record(wcet_stats_t *s, uint64_t cycles)
{
    bool is_new_max = (cycles > s->max_cycles);

    s->count++;
    s->sum_cycles += cycles;
    if (cycles < s->min_cycles) {
        s->min_cycles = cycles;
    }
    if (is_new_max) {
        s->max_cycles = cycles;
    }
    return is_new_max;
}

void wcet_sample(wcet_stats_t *s, const char *name, uint64_t cycles, uint32_t every)
{
    bool new_max = wcet_stats_record(s, cycles);

    if (new_max || ((every != 0U) && ((s->count % every) == 0U))) {
        LOG_INF("[WCET] %s: n=%u cur=%llu min=%llu max=%llu avg=%llu cyc",
                name, (unsigned)s->count,
                (unsigned long long)cycles,
                (unsigned long long)s->min_cycles,
                (unsigned long long)s->max_cycles,
                (unsigned long long)(s->sum_cycles / s->count));
    }
}

void wcet_sample_deferred(wcet_stats_t *s, const char *name, uint64_t cycles, uint32_t every)
{
    bool new_max = wcet_stats_record(s, cycles);

    if (new_max || ((every != 0U) && ((s->count % every) == 0U))) {
        unsigned int key = irq_lock();

        if (s_queue_len < WCET_QUEUE_LEN) {
            wcet_line_t *ln = &s_queue[(s_queue_head + s_queue_len) % WCET_QUEUE_LEN];

            ln->name  = name;
            ln->count = s->count;
            ln->cur   = cycles;
            ln->min   = s->min_cycles;
            ln->max   = s->max_cycles;
            ln->avg   = s->sum_cycles / s->count;
            s_queue_len++;
        } else {
            s_queue_dropped++;
        }
        irq_unlock(key);
    }
}

void wcet_flush(void)
{
    for (;;) {
        wcet_line_t  ln;
        uint32_t     dropped;
        unsigned int key = irq_lock();

        if (s_queue_len == 0U) {
            dropped         = s_queue_dropped;
            s_queue_dropped = 0U;
            irq_unlock(key);
            if (dropped != 0U) {
                /* A dropped new-maximum line: the bench script fails the run. */
                LOG_WRN("[WCET] queue full: %u lines dropped", (unsigned)dropped);
            }
            return;
        }
        ln           = s_queue[s_queue_head];
        s_queue_head = (s_queue_head + 1U) % WCET_QUEUE_LEN;
        s_queue_len--;
        irq_unlock(key);
        LOG_INF("[WCET] %s: n=%u cur=%llu min=%llu max=%llu avg=%llu cyc",
                ln.name, (unsigned)ln.count,
                (unsigned long long)ln.cur, (unsigned long long)ln.min,
                (unsigned long long)ln.max, (unsigned long long)ln.avg);
    }
}
