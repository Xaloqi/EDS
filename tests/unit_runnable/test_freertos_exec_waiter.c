// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — unit tests
 * FILE: tests/unit_runnable/test_freertos_exec_waiter.c
 *
 * MODULE UNDER TEST: platform/freertos/freertos_exec.c — the waiting task's
 *                    handle, registered per producer slot (EDS#890).
 *
 * PURPOSE: Once a wait has returned, a later completion of the same slot must
 *   not notify the former waiter: it may be doing something else with its
 *   notification value, or have been deleted. A completion between the
 *   registration and the block must still not be lost.
 *
 *   The binding is compiled into this file against the fake kernel in
 *   tests/fakes/freertos_kernel/. The test is the scheduler: the executor
 *   runs (uds_exec_run_once) from inside the fake block or critical exit.
 * =============================================================================
 */

#include <zephyr/ztest.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "freertos/freertos_exec.c"

#include "uds_session.h"
#include "uds_security.h"
#include "services.h"

#define SRC  (0U)

/* =========================================================================
 * Fake kernel
 * ========================================================================= */

struct fake_task {
    uint32_t bits;       /* pending notification value */
    uint32_t notifies;   /* xTaskNotify calls that named this task */
};

static struct fake_task g_exec_task, g_task_a;
static TickType_t       g_tick;
static int32_t          g_depth;
static void           (*g_on_block)(void);     /* runs once, inside a block      */
static void           (*g_on_cs_exit)(void);   /* runs once, after a critical exit */

static void run_once_hook(void (**hook)(void))
{
    void (*fn)(void) = *hook;

    *hook = NULL;
    if (fn != NULL) {
        fn();
    }
}

void fake_critical_enter(void) { g_depth++; }

void fake_critical_exit(void)
{
    g_depth--;
    if (g_depth == 0) {
        run_once_hook(&g_on_cs_exit);
    }
}

TaskHandle_t xTaskCreateStatic(TaskFunction_t fn, const char *name, uint32_t words,
                               void *arg, UBaseType_t prio, StackType_t *stack,
                               StaticTask_t *tcb)
{
    (void)fn; (void)name; (void)words; (void)arg; (void)prio; (void)stack; (void)tcb;
    return &g_exec_task;
}

void         vTaskDelete(TaskHandle_t task)    { (void)task; }
TaskHandle_t xTaskGetCurrentTaskHandle(void)   { return &g_task_a; }
TickType_t   xTaskGetTickCount(void)           { return g_tick; }

BaseType_t xTaskNotify(TaskHandle_t task, uint32_t value, eNotifyAction action)
{
    (void)action;
    task->bits |= value;
    task->notifies++;
    return pdTRUE;
}

BaseType_t xTaskNotifyWait(uint32_t clear_on_entry, uint32_t clear_on_exit,
                           uint32_t *value, TickType_t timeout)
{
    (void)clear_on_entry;
    if (g_task_a.bits == 0U) {
        run_once_hook(&g_on_block);
    }
    if (g_task_a.bits == 0U) {
        g_tick += timeout;   /* nothing arrived: the whole timeout passes */
    }
    if (value != NULL) {
        *value = g_task_a.bits;
    }
    g_task_a.bits &= ~clear_on_exit;
    return pdTRUE;
}

/* =========================================================================
 * Server and binding: one producer, calls only. One start per process.
 * ========================================================================= */

static uds_session_ctx_t  g_sess;
static uds_security_ctx_t g_sec;
static uds_server_ctx_t   g_srv;
static uint32_t           g_calls;

static uds_status_t t_seed(uint8_t l, uint8_t *b, uint8_t n, uint8_t *o)
{
    (void)l; (void)b; (void)n;
    *o = 0U;
    return UDS_STATUS_OK;
}
static bool t_key(uint8_t l, const uint8_t *s, uint8_t sl, const uint8_t *k, uint8_t kl)
{
    (void)l; (void)s; (void)sl; (void)k; (void)kl;
    return false;
}

static const uds_service_entry_t k_table[] = {
    { 0x10U, uds_service_0x10_handler, true },
};
static const uds_access_entry_t k_acl[] = {
    { 0x10U, UDS_ACL_SESSION_ALL, 0U, false },
};

static void start_once(void)
{
    static bool done;
    static const uds_security_cfg_t sc = {
        .max_attempts = 3U, .lockout_ms = 100U,
        .key_validate_cb = t_key, .seed_generate_cb = t_seed,
    };
    static const uds_server_cfg_t svc = {
        .p2_server_max_ms = 50U, .p2_star_server_max_ms = 5000U,
        .session_ctx = &g_sess, .security_ctx = &g_sec,
        .service_table = k_table, .service_table_count = 1U,
        .access_table = k_acl, .access_table_count = 1U,
    };
    static const uds_exec_producer_cfg_t prod[1] = { { .src = SRC } };
    static const freertos_exec_cfg_t cfg = {
        .srv = &g_srv, .producers = prod, .producer_count = 1U,
    };

    if (!done) {
        (void)uds_session_init(&g_sess, 5000U);
        (void)uds_security_init(&g_sec, &sc);
        zassert_equal(uds_server_init(&g_srv, &svc), UDS_STATUS_OK, "server");
        zassert_equal(freertos_exec_start(&cfg), UDS_STATUS_OK, "start");
        done = true;
    }
}

static void fresh(void)
{
    start_once();
    uds_exec_release(freertos_exec_get(), SRC);
    memset(&g_task_a, 0, sizeof(g_task_a));
    g_on_block = NULL;
    g_on_cs_exit = NULL;
}

static void t_call(uds_server_ctx_t *srv, void *arg)
{
    (void)srv; (void)arg;
    g_calls++;
}

static void post(void)
{
    zassert_equal(uds_exec_call(freertos_exec_get(), SRC, t_call, NULL),
                  UDS_STATUS_OK, "post");
}

static void run_executor(void)
{
    (void)uds_exec_run_once(freertos_exec_get());
}

/* The slot completes again, with nobody waiting on it. */
static void complete_again(void)
{
    uint32_t before = g_calls;

    uds_exec_release(freertos_exec_get(), SRC);
    post();
    run_executor();
    zassert_equal(g_calls, before + 1U, "the call ran");
    zassert_true(uds_exec_done(freertos_exec_get(), SRC), "slot done");
}

static void expect_no_new_notify(void)
{
    uint32_t before = g_task_a.notifies;

    complete_again();
    zassert_equal(g_task_a.notifies, before,
                  "the former waiter was notified after its wait returned");
}

/* =========================================================================
 * Tests
 * ========================================================================= */

ZTEST(freertos_exec_waiter_suite, test_wait_done_forgets_the_waiter)
{
    fresh();
    post();
    g_on_block = run_executor;
    zassert_true(freertos_exec_wait(SRC, 10U), "done");
    zassert_equal(g_task_a.notifies, 1U, "notified while waiting");
    expect_no_new_notify();
}

ZTEST(freertos_exec_waiter_suite, test_wait_timeout_forgets_the_waiter)
{
    fresh();
    post();
    zassert_false(freertos_exec_wait(SRC, 10U), "timeout");
    run_executor();   /* the late completion of the abandoned call */
    zassert_equal(g_task_a.notifies, 0U, "notified after the timeout");
    expect_no_new_notify();
}

ZTEST(freertos_exec_waiter_suite, test_wait_event_signalled_forgets_the_waiter)
{
    fresh();
    post();
    g_on_block = run_executor;
    zassert_true(freertos_exec_wait_event(SRC, 10U), "signalled");
    expect_no_new_notify();
}

ZTEST(freertos_exec_waiter_suite, test_wait_event_timeout_forgets_the_waiter)
{
    fresh();
    post();
    zassert_false(freertos_exec_wait_event(SRC, 10U), "timeout");
    run_executor();
    zassert_equal(g_task_a.notifies, 0U, "notified after the timeout");
}

ZTEST(freertos_exec_waiter_suite, test_wait_event_already_done_forgets_the_waiter)
{
    fresh();
    post();
    run_executor();
    zassert_true(freertos_exec_wait_event(SRC, 10U), "already done");
    expect_no_new_notify();
}

/* Registered before the check: a completion right after the registration
 * (here, after the first critical section of the wait) is not lost. */
ZTEST(freertos_exec_waiter_suite, test_completion_after_registration_is_not_lost)
{
    TickType_t start;

    fresh();
    post();
    start = g_tick;
    g_on_cs_exit = run_executor;
    zassert_true(freertos_exec_wait_event(SRC, 10U), "completion lost");
    zassert_equal(g_tick, start, "the wait timed out");

    fresh();
    post();
    start = g_tick;
    g_on_cs_exit = run_executor;
    zassert_true(freertos_exec_wait(SRC, 10U), "completion lost");
    zassert_equal(g_tick, start, "the wait timed out");
}

ZTEST_SUITE(freertos_exec_waiter_suite, NULL, NULL, NULL, NULL, NULL);

void setUp(void)    { }
void tearDown(void) { zassert_equal(g_depth, 0, "critical section unbalanced"); }

void run_all_tests(void)
{
    RUN_TEST(freertos_exec_waiter_suite__test_wait_done_forgets_the_waiter);
    RUN_TEST(freertos_exec_waiter_suite__test_wait_timeout_forgets_the_waiter);
    RUN_TEST(freertos_exec_waiter_suite__test_wait_event_signalled_forgets_the_waiter);
    RUN_TEST(freertos_exec_waiter_suite__test_wait_event_timeout_forgets_the_waiter);
    RUN_TEST(freertos_exec_waiter_suite__test_wait_event_already_done_forgets_the_waiter);
    RUN_TEST(freertos_exec_waiter_suite__test_completion_after_registration_is_not_lost);
}
