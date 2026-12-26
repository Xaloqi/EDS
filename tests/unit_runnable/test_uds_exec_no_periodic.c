// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * [EDS#662] test_uds_exec.c built with EDS_EXEC_PERIODIC_TX=0 (set by
 * build_tests.sh and tests/CMakeLists.txt for this module and its stack
 * archive): the executor without its periodic message buffer. The
 * periodic-routing cases compile out; TC-EXEC-NOPTX-001 compiles in.
 */
#if !defined(EDS_EXEC_PERIODIC_TX) || (EDS_EXEC_PERIODIC_TX != 0)
#error "test_uds_exec_no_periodic needs -DEDS_EXEC_PERIODIC_TX=0"
#endif
#include "test_uds_exec.c"
