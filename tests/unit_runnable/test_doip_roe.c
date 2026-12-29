// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS — Unit Tests
 * FILE: tests/unit_runnable/test_doip_roe.c
 * MODULE UNDER TEST: transport/doip/doip_server.c with EDS_ROE_ENABLED
 * PURPOSE: [EDS#828] SID 0x86 ResponseOnEvent over DoIP, on the executor:
 *   - an event routed to the DoIP source goes out as a 0x8001 diagnostic
 *     message from the ECU's logical address to the tester's, within about
 *     one DOIP_EVENT_POLL_MS slice;
 *   - the wait between frames runs in DOIP_EVENT_POLL_MS slices only while
 *     the DoIP source's event logic is started, else in DOIP_IDLE_POLL_MS;
 *   - with slices the inactivity bounds still hold in elapsed time: the 300 s
 *     general inactivity, the 2 s initial inactivity before routing
 *     activation, and the 30 min idle budget of a connection;
 *   - without routing active an event is dropped and counted;
 *   - [EDS#857] a tester that never leaves a quiet slice (each request a
 *     few ms after the last answer) still gets the event, after an answer.
 *   Single-threaded: the real server, executor and DoIP server; the platform
 *   ops play a scripted tester on a simulated clock and run the executor's
 *   passes for the time each wait covers (as its own thread would).
 * BUILT BY : build_tests.sh (EDS_ROE_ENABLED=1)
 * =============================================================================
 */

#include "unity.h"

#include "doip_server.h"
#include "uds_exec.h"
#include "uds_roe.h"
#include "uds_server.h"
#include "uds_session.h"
#include "uds_security.h"
#include "uds_comm_control.h"
#include "services.h"
#include "dtc_database.h"
#include "dtc_mirror.h"
#include "nvm_store.h"

#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#if !EDS_ROE_ENABLED
#error "test_doip_roe needs EDS_ROE_ENABLED=1 (build_tests.sh)"
#endif

#define ECU_ADDR     (0xE400U)
#define TESTER_ADDR  (0x0E00U)
#define DOIP_SRC_ID  ((uint8_t)EDS_DOIP_UDS_SRC)
#define DTC_A        (0xC00100UL)
#define TF           (0x01U)
#define CONN         ((void *)0x1)
#define NEVER        (0xFFFFFFFFUL)

/* ---- the stack ---------------------------------------------------------- */

static uds_session_ctx_t   g_sess;
static uds_security_ctx_t  g_sec;
static uds_server_ctx_t    g_srv;
static uds_exec_t          g_ex;
static doip_server_state_t g_doip;
static uint32_t            g_now;

static uint32_t now_ms(void) { return g_now; }
static void     cs_enter(void) {}
static void     cs_exit(void) {}

static const uds_exec_producer_cfg_t k_producers[1] = {
    { .src = DOIP_SRC_ID, .periodic_tx = false, .notify = NULL, .notify_arg = NULL },
};

/* The executor's thread, for the time a wait covered: enough passes for its
 * 1 ms ticks (EDS_EXEC_TICK_CAP_MS per pass) and the work they bring. */
static void run_executor(uint32_t covered_ms)
{
    uint32_t n = (covered_ms / (uint32_t)EDS_EXEC_TICK_CAP_MS) + 2U;
    uint32_t i;

    for (i = 0U; i < n; i++) {
        (void)uds_exec_run_once(&g_ex);
    }
}

static bool exec_wait(uint8_t src, uint32_t timeout_ms)
{
    (void)src;
    (void)timeout_ms;
    run_executor(1U);
    return true;
}

static uds_status_t t_seed(uint8_t l, uint8_t *b, uint8_t n, uint8_t *o)
{
    (void)l; (void)b; (void)n; (void)o;
    return UDS_STATUS_ERR_NOT_SUPPORTED;
}

static bool t_key(uint8_t l, const uint8_t *s, uint8_t sl, const uint8_t *k, uint8_t kl)
{
    (void)l; (void)s; (void)sl; (void)k; (void)kl;
    return false;
}

/* ---- the scripted tester ------------------------------------------------ */

typedef enum { STEP_DATA, STEP_IDLE, STEP_PEER_CLOSE } step_kind_t;

typedef struct {
    step_kind_t kind;
    uint8_t     data[24];
    size_t      len;
    uint32_t    idle_ms;   /* STEP_IDLE: quiet this long (NEVER: until closed) */
} step_t;

#define MAX_STEPS  (64U)
#define MAX_CONNS  (3U)

static step_t   g_steps[MAX_CONNS][MAX_STEPS];
static uint32_t g_nsteps[MAX_CONNS];
static uint32_t g_conns;           /* connections scripted */
static uint32_t g_conn;            /* the current one (index) */
static bool     g_connected;
static uint32_t g_step;
static size_t   g_off;
static uint32_t g_idle_left;
static bool     g_idle_started;
static jmp_buf  g_exit;

static uint32_t g_change_at;       /* set DTC_A failed at this time, once */
static uint32_t g_change_conn;     /* ... or this long after this connection's accept */
static uint32_t g_change_off;
static uint32_t g_accept_ms[MAX_CONNS];
static uint32_t g_close_ms[MAX_CONNS];
static uint32_t g_last_data_ms[MAX_CONNS];
static uint32_t g_server_closed;   /* connections the server closed */
static uint32_t g_waits_10;        /* recv waits of DOIP_EVENT_POLL_MS */
static uint32_t g_waits_1000;      /* recv waits of DOIP_IDLE_POLL_MS */
static uint32_t g_waits_other;
static uint32_t g_waits_conn[MAX_CONNS][2];   /* [conn][0]=slices, [1]=polls */

static uint32_t g_events;          /* 0x8001 from the ECU, starting 59 */
static uint32_t g_event_ms;
static uint8_t  g_event[16];
static size_t   g_event_len;
static uint32_t g_answers;         /* other 0x8001 from the ECU */
static uint32_t g_mock_errors;     /* a wrong address, a refused status write */
static uint8_t  g_last_answer[16];
static uint32_t g_data_gap_ms;     /* [EDS#857] the tester's time between frames */
static uint32_t g_answers_at_event;

static void script_reset(void)
{
    memset(g_steps, 0, sizeof(g_steps));
    memset(g_nsteps, 0, sizeof(g_nsteps));
    g_conns = 0U; g_conn = 0U; g_connected = false;
    g_step = 0U; g_off = 0U; g_idle_left = 0U; g_idle_started = false;
    g_change_at = NEVER;
    g_change_conn = NEVER;
    g_change_off  = 0U;
    memset(g_accept_ms, 0, sizeof(g_accept_ms));
    memset(g_close_ms, 0, sizeof(g_close_ms));
    memset(g_last_data_ms, 0, sizeof(g_last_data_ms));
    g_server_closed = 0U;
    g_waits_10 = 0U; g_waits_1000 = 0U; g_waits_other = 0U;
    memset(g_waits_conn, 0, sizeof(g_waits_conn));
    g_events = 0U; g_event_ms = 0U; g_event_len = 0U;
    g_answers = 0U;
    g_mock_errors = 0U;
    memset(g_last_answer, 0, sizeof(g_last_answer));
    g_data_gap_ms = 0U;
    g_answers_at_event = 0U;
}

static uint32_t new_conn(void)
{
    return g_conns++;
}

static void add_raw(uint32_t c, const uint8_t *d, size_t n)
{
    step_t *s = &g_steps[c][g_nsteps[c]++];
    s->kind = STEP_DATA;
    memcpy(s->data, d, n);
    s->len = n;
}

static void add_ra(uint32_t c)
{
    static const uint8_t ra[] = {
        0x02U, 0xFDU, 0x00U, 0x05U, 0x00U, 0x00U, 0x00U, 0x07U,
        (uint8_t)(TESTER_ADDR >> 8U), (uint8_t)(TESTER_ADDR & 0xFFU),
        0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
    };
    add_raw(c, ra, sizeof(ra));
}

static void add_diag(uint32_t c, const uint8_t *uds, size_t n)
{
    uint8_t f[24];

    f[0] = 0x02U; f[1] = 0xFDU; f[2] = 0x80U; f[3] = 0x01U;
    f[4] = 0x00U; f[5] = 0x00U; f[6] = 0x00U; f[7] = (uint8_t)(n + 4U);
    f[8] = (uint8_t)(TESTER_ADDR >> 8U); f[9] = (uint8_t)(TESTER_ADDR & 0xFFU);
    f[10] = (uint8_t)(ECU_ADDR >> 8U);   f[11] = (uint8_t)(ECU_ADDR & 0xFFU);
    memcpy(&f[12], uds, n);
    add_raw(c, f, n + 12U);
}

static void add_arm(uint32_t c)
{
    static const uint8_t setup[] = { 0x86U, 0x01U, 0x02U, TF, 0x19U, 0x0DU };
    static const uint8_t start[] = { 0x86U, 0x05U, 0x02U };
    add_diag(c, setup, sizeof(setup));
    add_diag(c, start, sizeof(start));
}

static void add_idle(uint32_t c, uint32_t ms)
{
    step_t *s = &g_steps[c][g_nsteps[c]++];
    s->kind    = STEP_IDLE;
    s->idle_ms = ms;
}

static void add_peer_close(uint32_t c)
{
    g_steps[c][g_nsteps[c]++].kind = STEP_PEER_CLOSE;
}

/* ---- platform ops --------------------------------------------------------- */

static int m_listen(uint16_t port, void **ctx) { (void)port; *ctx = (void *)0x2; return 0; }

static int m_accept(void *server_ctx, void **conn_ctx, uint32_t timeout_ms)
{
    (void)server_ctx;
    if (timeout_ms == 0U) {
        return -11;                      /* nobody waiting (alive check probe) */
    }
    if (g_connected || (g_conn >= g_conns)) {
        longjmp(g_exit, 1);              /* the scenario is over */
    }
    g_connected   = true;
    g_step        = 0U;
    g_off         = 0U;
    g_idle_started = false;
    g_accept_ms[g_conn] = g_now;
    if (g_conn == g_change_conn) {
        g_change_at = g_now + g_change_off;
    }
    *conn_ctx = CONN;
    return 0;
}

static void note_wait(uint32_t timeout_ms)
{
    if (timeout_ms == (uint32_t)DOIP_EVENT_POLL_MS) {
        g_waits_10++;
        g_waits_conn[g_conn][0]++;
    } else if (timeout_ms == (uint32_t)DOIP_IDLE_POLL_MS) {
        g_waits_1000++;
        g_waits_conn[g_conn][1]++;
    } else {
        g_waits_other++;
    }
}

/* The scheduled change, once its time has come. */
static void fire_change_if_due(void)
{
    if ((g_change_at != NEVER) && (g_now >= g_change_at)) {
        g_change_at = NEVER;
        if (dtc_database_set_status(DTC_A, TF) != UDS_STATUS_OK) {
            g_mock_errors++;
        }
        run_executor(1U);
    }
}

static int m_recv(void *conn_ctx, uint8_t *buf, size_t buf_len, uint32_t timeout_ms)
{
    step_t *s;
    size_t  n;
    uint32_t wait;

    (void)conn_ctx;
    if (g_step >= g_nsteps[g_conn]) {
        return 0;                        /* script ran out: the peer closed */
    }
    s = &g_steps[g_conn][g_step];
    if (s->kind == STEP_DATA) {
        n = s->len - g_off;
        if (n > buf_len) {
            n = buf_len;
        }
        memcpy(buf, &s->data[g_off], n);
        g_off += n;
        if (g_off >= s->len) {
            g_step++;
            g_off = 0U;
            g_last_data_ms[g_conn] = g_now;
            if (g_data_gap_ms > 0U) {
                /* [EDS#857] the frame took this long to come: the clock and
                 * the executor move on, and a change can fire, but no wait
                 * ever times out */
                g_now += g_data_gap_ms;
                run_executor(g_data_gap_ms);
                fire_change_if_due();
            }
        }
        return (int)n;
    }
    if (s->kind == STEP_PEER_CLOSE) {
        g_step++;                        /* the peer closed: not the server's close */
        return 0;
    }
    /* STEP_IDLE: this wait times out; the clock and the executor move on. */
    if (!g_idle_started) {
        g_idle_started = true;
        g_idle_left    = s->idle_ms;
    }
    note_wait(timeout_ms);
    wait = timeout_ms;
    if ((g_idle_left != NEVER) && (wait >= g_idle_left)) {
        wait = g_idle_left;              /* the quiet ends within this wait */
    }
    g_now += wait;
    run_executor(wait);
    fire_change_if_due();
    if (g_idle_left != NEVER) {
        g_idle_left -= wait;
        if (g_idle_left == 0U) {
            g_step++;
            g_idle_started = false;
        }
    }
    return DOIP_TCP_RECV_TIMEOUT;
}

static int m_send(void *conn_ctx, const uint8_t *d, size_t n)
{
    (void)conn_ctx;
    if ((n >= 13U) && (d[2] == 0x80U) && (d[3] == 0x01U)) {
        uint16_t sa = (uint16_t)(((uint16_t)d[8] << 8U) | d[9]);
        uint16_t ta = (uint16_t)(((uint16_t)d[10] << 8U) | d[11]);
        if ((sa != ECU_ADDR) || (ta != TESTER_ADDR)) {
            g_mock_errors++;              /* checked in tearDown() */
        }
        if (d[12] == 0x59U) {
            g_events++;
            g_event_ms  = g_now;
            g_answers_at_event = g_answers;
            g_event_len = n - 12U;
            memcpy(g_event, &d[12], (g_event_len < sizeof(g_event)) ? g_event_len : sizeof(g_event));
        } else {
            g_answers++;
            memcpy(g_last_answer, &d[12], ((n - 12U) < sizeof(g_last_answer)) ? (n - 12U) : sizeof(g_last_answer));
        }
    }
    return (int)n;
}

static void m_close(void *conn_ctx)
{
    (void)conn_ctx;
    if (g_step < g_nsteps[g_conn]) {
        g_server_closed++;               /* closed by the server, not the peer */
    }
    g_close_ms[g_conn] = g_now;
    g_connected = false;
    g_conn++;
}

static void     m_server_close(void *ctx) { (void)ctx; }
static uint32_t m_uptime(void) { return g_now; }
static void     m_sleep(uint32_t ms) { g_now += ms; run_executor(ms); }
static void     m_reset(uint8_t type) { (void)type; }

static const eds_doip_platform_ops_t k_ops = {
    .tcp_listen       = m_listen,
    .tcp_accept       = m_accept,
    .tcp_send         = m_send,
    .tcp_recv         = m_recv,
    .tcp_close        = m_close,
    .tcp_server_close = m_server_close,
    .uptime_ms        = m_uptime,
    .ecu_reset        = m_reset,
    .sleep_ms         = m_sleep,
};

static void run_server(void)
{
    if (setjmp(g_exit) == 0) {
        (void)eds_doip_server_run(&g_doip, &g_srv, 13400U);
        TEST_FAIL_MESSAGE("eds_doip_server_run() returned");
    }
}

/* ---- set-up --------------------------------------------------------------- */

void setUp(void)
{
    static const uds_security_cfg_t sc = {
        .max_attempts = 3U, .lockout_ms = 100U,
        .key_validate_cb = t_key, .seed_generate_cb = t_seed,
    };
    static const uds_server_cfg_t svc = {
        .p2_server_max_ms      = 25U,
        .p2_star_server_max_ms = 5000U,
        .session_ctx           = &g_sess,
        .security_ctx          = &g_sec,
        .service_table         = g_uds_service_table,
        .service_table_count   = (uint8_t)UDS_SERVICE_TABLE_COUNT,
    };
    uds_exec_cfg_t ec;

    g_now = 1000U;
    (void)nvm_store_init(NULL);
    uds_comm_control_test_reset();
    (void)uds_comm_control_init(NULL);
    dtc_database_test_reset();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_init());
    dtc_mirror_test_reset();
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_init());
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_register(DTC_A, 0x00U, "A"));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_mirror_load());

    memset(&g_sess, 0, sizeof(g_sess));
    memset(&g_sec, 0, sizeof(g_sec));
    memset(&g_srv, 0, sizeof(g_srv));
    uds_session_init(&g_sess, 5000U);
    uds_security_init(&g_sec, &sc);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_server_init(&g_srv, &svc));

    memset(&ec, 0, sizeof(ec));
    ec.srv            = &g_srv;
    ec.now_ms         = now_ms;
    ec.enter          = cs_enter;
    ec.exit           = cs_exit;
    ec.producers      = k_producers;
    ec.producer_count = 1U;
    memset(&g_ex, 0, sizeof(g_ex));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_exec_init(&g_ex, &ec));

    TEST_ASSERT_EQUAL(UDS_STATUS_OK, eds_doip_register_platform(&k_ops));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, eds_doip_server_init(&g_doip, ECU_ADDR));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, eds_doip_set_executor(&g_ex, exec_wait));
    eds_doip_set_discovery(NULL);
    script_reset();
}

void tearDown(void)
{
    TEST_ASSERT_EQUAL_UINT32(0U, g_mock_errors);
    (void)eds_doip_set_executor(NULL, NULL);
}

/* ---- tests ---------------------------------------------------------------- */

/* Armed from DoIP: a change goes out as 0x8001 E400 -> 0E00 (m_send checks
 * the addresses), within a scheduler tick and a slice or two. */
void test_event_goes_out_as_0x8001_within_a_slice(void)
{
    uint32_t c = new_conn();
    uint8_t  expect[] = { 0x59U, 0x0DU, 0xFFU, 0xC0U, 0x01U, 0x00U, 0x00U };

    add_ra(c);
    add_arm(c);
    add_idle(c, 2000U);
    add_peer_close(c);
    g_change_conn = c;
    g_change_off  = 500U;
    run_server();

    TEST_ASSERT_EQUAL_UINT32(1U, g_events);
    {
        dtc_entry_t e;
        TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_get_entry(DTC_A, &e));
        expect[6] = e.status_byte;
    }
    TEST_ASSERT_EQUAL_UINT32(sizeof(expect), g_event_len);
    TEST_ASSERT_EQUAL_MEMORY(expect, g_event, sizeof(expect));
    TEST_ASSERT_TRUE(g_event_ms >= g_accept_ms[0] + 500U);
    /* within three slices of the change: not a 1000 ms idle poll */
    TEST_ASSERT_TRUE(g_event_ms <= g_accept_ms[0] + 500U + 3U * (uint32_t)DOIP_EVENT_POLL_MS);
    TEST_ASSERT_EQUAL(0U, g_doip.events_dropped);
    TEST_ASSERT_EQUAL(1U, g_doip.events_sent);
    {
        uds_exec_stats_t st;
        TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_exec_get_stats(&g_ex, &st));
        TEST_ASSERT_EQUAL_UINT32(1U, st.event_sent);
        TEST_ASSERT_EQUAL_UINT32(0U, st.event_dropped);
    }
}

/* Slices only while the DoIP source's logic is started. */
void test_waits_are_slices_only_while_an_event_is_started(void)
{
    static const uint8_t stop[] = { 0x86U, 0x00U, 0x02U };
    uint32_t c = new_conn();

    add_ra(c);
    add_idle(c, 3000U);                /* not armed: 1000 ms polls */
    add_arm(c);
    add_idle(c, 1000U);                /* started: 10 ms slices */
    add_diag(c, stop, sizeof(stop));
    add_idle(c, 3000U);                /* stopped: polls again */
    add_peer_close(c);
    run_server();

    TEST_ASSERT_EQUAL_UINT32(3U + 3U, g_waits_1000);
    TEST_ASSERT_EQUAL_UINT32(1000U / (uint32_t)DOIP_EVENT_POLL_MS, g_waits_10);
    TEST_ASSERT_EQUAL_UINT32(0U, g_waits_other);
}

/* T_TCP_General_Inactivity: 300 s of quiet after the last frame, counted in
 * ms, not as 300 slices of 10 ms. */
void test_general_inactivity_bound_holds_with_event_slices(void)
{
    uint32_t c = new_conn();

    add_ra(c);
    add_arm(c);
    add_idle(c, NEVER);
    run_server();

    TEST_ASSERT_EQUAL_UINT32(1U, g_server_closed);
    TEST_ASSERT_TRUE(g_waits_conn[0][0] > 1000U);      /* it did run in slices */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)DOIP_GENERAL_INACTIVITY_POLLS * (uint32_t)DOIP_IDLE_POLL_MS,
                             g_close_ms[0] - g_last_data_ms[0]);
}

/* T_TCP_Initial_Inactivity: a new connection with no routing activation is
 * closed 2 s after accept, while the DoIP source's logic (started on the
 * previous connection) makes the wait run in slices. */
void test_initial_inactivity_bound_holds_with_event_slices(void)
{
    uint32_t c1 = new_conn();
    uint32_t c2 = new_conn();

    add_ra(c1);
    add_arm(c1);
    add_peer_close(c1);
    add_idle(c2, NEVER);
    run_server();

    TEST_ASSERT_TRUE(uds_roe_is_started(DOIP_SRC_ID));
    TEST_ASSERT_EQUAL_UINT32(1U, g_server_closed);
    TEST_ASSERT_TRUE(g_waits_conn[1][0] > 100U);       /* slices on the second */
    TEST_ASSERT_EQUAL_UINT32(0U, g_waits_conn[1][1]);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)DOIP_INITIAL_INACTIVITY_POLLS * (uint32_t)DOIP_IDLE_POLL_MS,
                             g_close_ms[1] - g_accept_ms[1]);
}

/* DOIP_MAX_CONNECTION_IDLE_POLLS: the idle time of one connection, summed
 * over its waits, in ms. Quiet 299 s, a TesterPresent, again: closed when
 * the sum reaches 1800 s. At the defaults DOIP_MAX_CONNECTION_LIFETIME_MS is
 * the same 1800 s and closes it at the same moment, so the sum across waits
 * is pinned by the next test instead. */
void test_connection_idle_budget_holds_with_event_slices(void)
{
    static const uint8_t tp[] = { 0x3EU, 0x00U };
    uint32_t c = new_conn();
    uint32_t i;
    const uint32_t gap    = ((uint32_t)DOIP_GENERAL_INACTIVITY_POLLS - 1U) * (uint32_t)DOIP_IDLE_POLL_MS;
    const uint32_t budget = (uint32_t)DOIP_MAX_CONNECTION_IDLE_POLLS * (uint32_t)DOIP_IDLE_POLL_MS;
    uint32_t idle_sum = 0U;

    add_ra(c);
    add_arm(c);
    for (i = 0U; i < 8U; i++) {
        add_idle(c, gap);
        add_diag(c, tp, sizeof(tp));
    }
    add_idle(c, NEVER);
    run_server();

    TEST_ASSERT_EQUAL_UINT32(1U, g_server_closed);
    /* Every gap but the last that the budget cut short is whole. */
    idle_sum = (budget / gap) * gap;
    TEST_ASSERT_EQUAL_UINT32(budget - idle_sum, g_close_ms[0] - g_last_data_ms[0]);
}

/* The initial inactivity bound sums the idle time of every wait since
 * accept: 1.5 s quiet, an alive check response (no routing activation),
 * then quiet: closed 0.5 s into the second wait, 2 s of idle in all. */
void test_initial_inactivity_counts_idle_across_frames(void)
{
    static const uint8_t alive_resp[] = {
        0x02U, 0xFDU, 0x00U, 0x08U, 0x00U, 0x00U, 0x00U, 0x02U,
        (uint8_t)(TESTER_ADDR >> 8U), (uint8_t)(TESTER_ADDR & 0xFFU),
    };
    uint32_t c1 = new_conn();
    uint32_t c2 = new_conn();

    add_ra(c1);
    add_arm(c1);                       /* started: the next waits are slices */
    add_peer_close(c1);
    add_idle(c2, 1500U);
    add_raw(c2, alive_resp, sizeof(alive_resp));
    add_idle(c2, NEVER);
    run_server();

    TEST_ASSERT_EQUAL_UINT32(1U, g_server_closed);
    TEST_ASSERT_EQUAL_UINT32(1500U, g_last_data_ms[1] - g_accept_ms[1]);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)DOIP_INITIAL_INACTIVITY_POLLS * (uint32_t)DOIP_IDLE_POLL_MS,
                             g_close_ms[1] - g_accept_ms[1]);
}

/* No routing active on the connection: the event is taken and dropped,
 * counted by the DoIP server and the executor; nothing is sent. The logic
 * was started on the previous connection, and the change comes 500 ms into
 * the next one, before any routing activation. */
void test_event_without_routing_active_is_dropped_and_counted(void)
{
    uint32_t         c1 = new_conn();
    uint32_t         c2 = new_conn();
    uds_exec_stats_t st;

    add_ra(c1);
    add_arm(c1);
    add_peer_close(c1);
    add_idle(c2, NEVER);
    g_change_conn = c2;
    g_change_off  = 500U;
    run_server();

    TEST_ASSERT_EQUAL_UINT32(0U, g_events);
    TEST_ASSERT_EQUAL_UINT32(1U, g_doip.events_dropped);
    TEST_ASSERT_EQUAL_UINT32(0U, g_doip.events_sent);
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_exec_get_stats(&g_ex, &st));
    TEST_ASSERT_EQUAL_UINT32(1U, st.event_dropped);
    TEST_ASSERT_EQUAL_UINT32(0U, st.event_sent);
}

/* No DoIP connection at all: no producer takes the event, the executor drops
 * it at EDS_EXEC_EVENT_TTL_MS and counts it. */
void test_event_with_no_connection_expires_at_the_ttl(void)
{
    uint32_t         c1 = new_conn();
    uds_exec_stats_t st;

    add_ra(c1);
    add_arm(c1);
    add_peer_close(c1);
    run_server();                      /* back in accept: the scenario ends */
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, dtc_database_set_status(DTC_A, TF));
    g_now += (uint32_t)EDS_ROE_SCHEDULER_RATE_MS;
    run_executor((uint32_t)EDS_ROE_SCHEDULER_RATE_MS);
    TEST_ASSERT_TRUE(uds_exec_push_is_event(&g_ex, DOIP_SRC_ID));
    g_now += (uint32_t)EDS_EXEC_EVENT_TTL_MS;
    run_executor((uint32_t)EDS_EXEC_EVENT_TTL_MS);
    TEST_ASSERT_FALSE(uds_exec_push_is_event(&g_ex, DOIP_SRC_ID));
    TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_exec_get_stats(&g_ex, &st));
    TEST_ASSERT_EQUAL_UINT32(1U, st.event_dropped);
    TEST_ASSERT_EQUAL_UINT32(0U, g_doip.events_dropped);
}

/* [EDS#857] A tester that sends each request 2 ms after the last answer
 * never leaves a DOIP_EVENT_POLL_MS slice quiet. The event still goes out,
 * between two of its exchanges (after an answer, before the next request is
 * read), well inside EDS_EXEC_EVENT_TTL_MS; before the fix it was sent only
 * from a quiet slice and dropped at the TTL. */
void test_event_reaches_a_tester_that_never_idles(void)
{
    static const uint8_t tp[] = { 0x3EU, 0x00U };
    uint32_t c = new_conn();
    uint32_t i;

    add_ra(c);
    add_arm(c);
    for (i = 0U; i < 40U; i++) {
        add_diag(c, tp, sizeof(tp));
    }
    add_peer_close(c);
    g_data_gap_ms = 2U;
    g_change_conn = c;
    g_change_off  = 20U;               /* while the requests flow */
    run_server();

    TEST_ASSERT_EQUAL_UINT32(0U, g_waits_10 + g_waits_1000 + g_waits_other);   /* never quiet */
    TEST_ASSERT_EQUAL_UINT32(2U + 40U, g_answers);
    TEST_ASSERT_EQUAL_UINT32(1U, g_events);
    TEST_ASSERT_TRUE(g_answers_at_event > 2U);          /* after the change ... */
    TEST_ASSERT_TRUE(g_answers_at_event < 2U + 40U);    /* ... in the stream */
    TEST_ASSERT_TRUE(g_event_ms < g_accept_ms[0] + 20U + (uint32_t)EDS_EXEC_EVENT_TTL_MS);
    TEST_ASSERT_EQUAL(1U, g_doip.events_sent);
    TEST_ASSERT_EQUAL(0U, g_doip.events_dropped);
    {
        uds_exec_stats_t st;
        TEST_ASSERT_EQUAL(UDS_STATUS_OK, uds_exec_get_stats(&g_ex, &st));
        TEST_ASSERT_EQUAL_UINT32(1U, st.event_sent);
        TEST_ASSERT_EQUAL_UINT32(0U, st.event_dropped);
    }
}

void run_all_tests(void)
{
    RUN_TEST(test_event_goes_out_as_0x8001_within_a_slice);
    RUN_TEST(test_waits_are_slices_only_while_an_event_is_started);
    RUN_TEST(test_general_inactivity_bound_holds_with_event_slices);
    RUN_TEST(test_initial_inactivity_bound_holds_with_event_slices);
    RUN_TEST(test_connection_idle_budget_holds_with_event_slices);
    RUN_TEST(test_initial_inactivity_counts_idle_across_frames);
    RUN_TEST(test_event_without_routing_active_is_dropped_and_counted);
    RUN_TEST(test_event_with_no_connection_expires_at_the_ttl);
    RUN_TEST(test_event_reaches_a_tester_that_never_idles);
}
