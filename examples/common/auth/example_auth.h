// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/* examples/common/auth/example_auth.h — SID 0x29 in an example (EDS#52 A3). */
#ifndef EDS_EXAMPLE_AUTH_H
#define EDS_EXAMPLE_AUTH_H

#include "uds_types.h"

/**
 * @brief RNG from the board's entropy driver (if none is registered yet),
 *        the PSA crypto provider, and the example roles. Call after
 *        uds_security_algo_set_rng_cb() and before requests arrive.
 */
uds_status_t eds_example_auth_init(void);

#endif /* EDS_EXAMPLE_AUTH_H */
