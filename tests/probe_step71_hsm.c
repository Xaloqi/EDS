// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/*
 * FILE: tests/probe_step71_hsm.c
 *
 * PURPOSE: [EDS#686] Run the generated uds_generated_init() of a production
 *          build that offloads key derivation (CONFIG_EDS_KEYS_HSM). No
 *          set_level_key() is called in either case. argv[1]:
 *            no-callback : must return UDS_STATUS_ERR_CONDITIONS_NOT_MET
 *            callback    : must return UDS_STATUS_OK
 *          An RNG callback is registered in both, so the only difference is
 *          the derivation callback. Built and run by build_tests.sh.
 */

#include "uds_init.h"
#include "uds_security_algo.h"

#include <stdio.h>
#include <string.h>

static uds_status_t probe_rng(uint8_t *buf, uint8_t len)
{
    memset(buf, 0x5A, len);
    return UDS_STATUS_OK;
}

static uds_status_t probe_hsm_derive(uint8_t level, const uint8_t *seed, uint8_t *key_out)
{
    (void)level;
    memcpy(key_out, seed, UDS_ALGO_KEY_LEN);
    return UDS_STATUS_OK;
}

int main(int argc, char **argv)
{
    const int with_cb = (argc > 1) && (strcmp(argv[1], "callback") == 0);
    const uds_status_t want = with_cb ? UDS_STATUS_OK : UDS_STATUS_ERR_CONDITIONS_NOT_MET;
    uds_status_t got;

    uds_security_algo_set_rng_cb(probe_rng);
    if (with_cb) {
        uds_security_algo_set_derive_cb(probe_hsm_derive);
    }
    got = uds_generated_init(NULL, 0x7E0U, 0x7E8U);

    printf("uds_generated_init() %s a derivation callback returned 0x%02X, want 0x%02X\n",
           with_cb ? "with" : "without", (unsigned)got, (unsigned)want);
    return (got == want) ? 0 : 1;
}
