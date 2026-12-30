// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * =============================================================================
 * Xaloqi EDS
 * FILE: platform/zephyr/zephyr_fault_record.c
 *
 * PURPOSE: [EDS#870] Zephyr part of the fault record: the fatal-error handler,
 *          the retained area from the devicetree, the reset cause.
 *
 * AREA: the node labelled eds_fault_record, a zephyr,retention area of 64
 *       bytes in a zephyr,retained-ram parent (boards/<board>/
 *       <board>_fault_record.overlay). The area has the retention subsystem's
 *       layout, but this file does not call the subsystem, and CONFIG_RETENTION
 *       can stay off: retention_write() takes a mutex with K_FOREVER, which a
 *       fatal-error handler must not do.
 *
 * Built only with CONFIG_EDS_FAULT_RECORD (cmake/eds_fault_record.cmake).
 * =============================================================================
 */

#include "zephyr_fault_record.h"

#include <zephyr/devicetree.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/init.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/util.h>

#if defined(CONFIG_CPU_CORTEX_M)
#include <cmsis_core.h>
#elif defined(CONFIG_CACHE_MANAGEMENT)
#include <zephyr/cache.h>
#endif

#define FR_NODE  DT_NODELABEL(eds_fault_record)
#define FR_MEM   DT_PARENT(DT_PARENT(FR_NODE))
#define FR_ADDR  (DT_REG_ADDR(FR_MEM) + DT_REG_ADDR(FR_NODE))

BUILD_ASSERT(DT_NODE_HAS_COMPAT(FR_NODE, zephyr_retention)
             && DT_NODE_HAS_COMPAT(DT_PARENT(FR_NODE), zephyr_retained_ram),
             "eds_fault_record must be a zephyr,retention node in a zephyr,retained-ram node");
BUILD_ASSERT(DT_REG_SIZE(FR_NODE) == EDS_FAULT_RECORD_AREA_BYTES,
             "eds_fault_record must be 64 bytes");
BUILD_ASSERT((DT_REG_ADDR(FR_NODE) + DT_REG_SIZE(FR_NODE)) <= DT_REG_SIZE(FR_MEM),
             "eds_fault_record is outside its memory node");
BUILD_ASSERT((FR_ADDR % 32U) == 0U, "eds_fault_record must be 32-byte aligned (a cache line)");
BUILD_ASSERT((DT_PROP_LEN(FR_NODE, prefix) == 2)
             && (DT_PROP_BY_IDX(FR_NODE, prefix, 0) == EDS_FAULT_RECORD_PREFIX_0)
             && (DT_PROP_BY_IDX(FR_NODE, prefix, 1) == EDS_FAULT_RECORD_PREFIX_1),
             "eds_fault_record needs prefix = [45 46]");
BUILD_ASSERT(DT_PROP(FR_NODE, checksum) == 2, "eds_fault_record needs checksum = <2>");

/* --------------------------------------------------------------------------
 * Port
 * -------------------------------------------------------------------------- */

#if defined(CONFIG_BOARD_NATIVE_SIM)
/* In the runner (native_sim/native_sim_fault_record_host.c): maps
 * ./fault_record.bin MAP_SHARED at the node's address. */
extern void eds_native_sim_fault_record_map(uintptr_t addr, size_t size);

static bool s_mapped;

static int fr_map_area(void)
{
    eds_native_sim_fault_record_map((uintptr_t)DT_REG_ADDR(FR_MEM), DT_REG_SIZE(FR_MEM));
    s_mapped = true;
    return 0;
}
SYS_INIT(fr_map_area, EARLY, 0);
#endif

volatile uint32_t *eds_fault_record_port_area(void)
{
#if defined(CONFIG_BOARD_NATIVE_SIM)
    if (!s_mapped) {
        return NULL;
    }
#endif
    return (volatile uint32_t *)(uintptr_t)FR_ADDR;
}

void eds_fault_record_port_sync(void)
{
#if defined(CONFIG_CPU_CORTEX_M)
#if defined(__DCACHE_PRESENT) && (__DCACHE_PRESENT == 1U)
    /* sys_reboot() writes the data cache back only with CONFIG_ARCH_CACHE, and
     * a watchdog reset never does. Not needed for an area in a TCM, which the
     * cache does not hold, but harmless there. */
    if ((SCB->CCR & SCB_CCR_DC_Msk) != 0U) {
        SCB_CleanDCache_by_Addr((void *)(uintptr_t)FR_ADDR,
                                (int32_t)EDS_FAULT_RECORD_AREA_BYTES);
    }
#endif
    __DSB();
#elif defined(CONFIG_CACHE_MANAGEMENT) && defined(CONFIG_DCACHE)
    (void)sys_cache_data_flush_range((void *)(uintptr_t)FR_ADDR, EDS_FAULT_RECORD_AREA_BYTES);
#elif defined(CONFIG_DCACHE)
#error "CONFIG_EDS_FAULT_RECORD: this CPU's data cache needs CONFIG_CACHE_MANAGEMENT=y, or the record is lost at the reset."
#else
    /* No data cache. */
#endif
}

uint32_t eds_fault_record_port_reset_cause(void)
{
    uint32_t cause = 0U;

    /* -ENOSYS without a driver for it (FRDM-MCXN947 at v3.7, native_sim). The
     * flags are not cleared: they are the application's to clear, and on the
     * STM32 they add up until somebody does. */
    if (hwinfo_get_reset_cause(&cause) != 0) {
        cause = 0U;
    }
    return cause;
}

/* --------------------------------------------------------------------------
 * Handler
 * -------------------------------------------------------------------------- */

FUNC_NORETURN void eds_fault_record_handler(unsigned int reason, const struct arch_esf *esf)
{
    eds_fault_record_t rec = {
        .reason = (uint8_t)MIN(reason, EDS_FAULT_RECORD_CLASS_NONE - 1U),
    };
    bool stored;

#if defined(CONFIG_ARM)
    if (esf != NULL) {
        rec.pc = esf->basic.pc;
        rec.lr = esf->basic.lr;
    }
#else
    /* native_sim: k_panic() and k_oops() pass no exception frame. */
    ARG_UNUSED(esf);
#endif

#if defined(CONFIG_THREAD_NAME)
    /* For a fault in an ISR this is the thread the ISR interrupted. */
    const char *name = k_thread_name_get(k_current_get());

    if (name != NULL) {
        for (size_t i = 0U; (i < sizeof(rec.thread)) && (name[i] != '\0'); i++) {
            rec.thread[i] = name[i];
        }
    }
#endif

    stored = eds_fault_record_store(&rec);

#if !defined(CONFIG_SMP)
    /* Only now, with the record safe: reading the uptime enters the timer
     * driver's spinlock. On one CPU that is an interrupt lock, which is held
     * already, so it cannot wait. But if the fault happened inside that lock,
     * CONFIG_SPIN_VALIDATE asserts, and the handler is entered again: that
     * call finds the record, counts itself as a later fault, and reboots. */
    if (stored) {
        eds_fault_record_store_uptime(k_uptime_get_32());
    }
#else
    ARG_UNUSED(stored);
#endif

#if defined(CONFIG_EDS_FAULT_RECORD_ON_FATAL_HALT)
    k_fatal_halt(reason);
#else
    sys_reboot(SYS_REBOOT_WARM);
#endif
    CODE_UNREACHABLE;
}
