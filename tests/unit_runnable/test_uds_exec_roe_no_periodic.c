// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * [EDS#828] test_uds_exec.c built with EDS_ROE_ENABLED=1 and
 * EDS_EXEC_PERIODIC_TX=0 (set by build_tests.sh and tests/CMakeLists.txt
 * for this module and its stack archive): events without periodic TX. The
 * executor holds its push buffer again, for events (TC-EXEC-NOPTX-001).
 */
#if !EDS_ROE_ENABLED || !defined(EDS_EXEC_PERIODIC_TX) || (EDS_EXEC_PERIODIC_TX != 0)
#error "test_uds_exec_roe_no_periodic needs -DEDS_ROE_ENABLED=1 -DEDS_EXEC_PERIODIC_TX=0"
#endif
#include "test_uds_exec.c"
