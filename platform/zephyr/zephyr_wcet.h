// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/zephyr/zephyr_wcet.h
 *
 * PURPOSE: DWT cycle-counter instrumentation for the WCET campaign
 *          (docs/PERFORMANCE.md, #31, EDS#796). NOT part of any shipped
 *          build. Every call site is wrapped in `#if defined(DIAG_WCET_MEASURE)`,
 *          and only the measurement build defines it: `-DDIAG_WCET_MEASURE=1`
 *          on the west command line (cmake/eds_wcet.cmake), which also adds
 *          zephyr_wcet.c and platform/zephyr/wcet_measurement.conf.
 *
 * METHOD: Zephyr's timing_* API (zephyr/timing/timing.h) reads DWT_CYCCNT on
 *         Cortex-M (arch/arm/core/cortex_m/timing.c). That counter is 32
 *         bits: it wraps every ~8.9 s at 480 MHz, and timing_cycles_get()
 *         subtracts the raw values, so a sample spanning a wrap came out
 *         near UINT64_MAX (PERFORMANCE.md §3.3). wcet_now() extends it to
 *         64 bits: it counts the wraps it sees, and a 1 s timer reads it
 *         too, so no wrap is missed while nothing is measured.
 *
 * USAGE:
 *   static wcet_stats_t s_x = WCET_STATS_INIT;
 *   uint64_t t0 = wcet_now();
 *   do_the_work();
 *   wcet_sample(&s_x, "name", wcet_now() - t0, 50U);
 *
 * READOUT: a `[WCET] name: n= cur= min= max= avg= cyc` console line on every
 *          new maximum and every `every`-th sample, logged after the timed
 *          region; a sample inside another timed region, or on another
 *          thread, is queued and logged by wcet_flush() (wcet_sample_deferred()).
 *          scripts/wcet_bench.py reads the lines.
 *
 * SAFETY: measurement-only scaffolding, not part of any safety-relevant build.
 * =============================================================================
 */

#ifndef ZEPHYR_WCET_H
#define ZEPHYR_WCET_H

#if defined(DIAG_WCET_MEASURE)

#include <stdint.h>
#include <stdbool.h>

typedef struct {
    uint32_t count;
    uint64_t min_cycles;
    uint64_t max_cycles;
    uint64_t sum_cycles;
} wcet_stats_t;

#define WCET_STATS_INIT { 0U, UINT64_MAX, 0U, 0U }

/**
 * @brief Start the DWT counter and the wrap timer, and log the `[WCET] ready`
 *        line (clock, canaries). Call once, before any wcet_now().
 */
void wcet_init(void);

/** @brief The DWT cycle count, extended to 64 bits. Any thread or ISR. */
uint64_t wcet_now(void);

/**
 * @brief Record one sample. Returns true iff it is a new maximum. One
 *        wcet_stats_t is updated by one thread only.
 */
bool wcet_stats_record(wcet_stats_t *s, uint64_t cycles);

/** @brief Record one sample and log it on a new maximum or every `every`-th. */
void wcet_sample(wcet_stats_t *s, const char *name, uint64_t cycles, uint32_t every);

/**
 * @brief As wcet_sample(), but the line is queued, not logged: for a sample
 *        taken inside another timed region (exec_path inside doip_forward)
 *        or on another thread (the executor). wcet_flush() logs the queue.
 */
void wcet_sample_deferred(wcet_stats_t *s, const char *name, uint64_t cycles, uint32_t every);

/** @brief Log the queued lines. Call outside every timed region. */
void wcet_flush(void);

#endif /* DIAG_WCET_MEASURE */

#endif /* ZEPHYR_WCET_H */
