// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * [EDS#828] test_uds_exec.c built with EDS_ROE_ENABLED=1 (set by
 * build_tests.sh and tests/CMakeLists.txt for this module and its stack
 * archive): the executor's step 4b, ResponseOnEvent events. Every other
 * case still runs, with 0x86 and 0x19 in the server table.
 */
#if !EDS_ROE_ENABLED || (defined(EDS_EXEC_PERIODIC_TX) && (EDS_EXEC_PERIODIC_TX == 0))
#error "test_uds_exec_roe needs -DEDS_ROE_ENABLED=1 and periodic TX"
#endif
#include "test_uds_exec.c"
