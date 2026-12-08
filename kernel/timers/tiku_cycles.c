/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cycles.c - CPU cycle counter: start-up check and rate.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_cycles.h"

/* Loop iterations between the two reads of the advance check.  Any running
 * counter moves by at least this much. */
#define CYCLES_CHECK_SPIN   64u

static uint8_t s_ok;

int
tiku_cycles_init(void)
{
#if TIKU_CYCLES_ARCH_AVAILABLE
    tiku_cycles_t t0;
    volatile unsigned i;

    if (tiku_cycles_arch_enable() != 0) {
        s_ok = 0u;
        return TIKU_CYCLES_ERR_ABSENT;
    }
    /* Some cores keep the counter stopped unless a debugger is attached. */
    t0 = tiku_cycles_now();
    for (i = 0u; i < CYCLES_CHECK_SPIN; i++) {
    }
    s_ok = (tiku_cycles_now() != t0) ? 1u : 0u;
    return s_ok ? TIKU_CYCLES_OK : TIKU_CYCLES_ERR_STOPPED;
#else
    s_ok = 0u;
    return TIKU_CYCLES_ERR_ABSENT;
#endif
}

int
tiku_cycles_available(void)
{
    return (int)s_ok;
}

uint32_t
tiku_cycles_hz(void)
{
#if TIKU_CYCLES_ARCH_AVAILABLE
    return s_ok ? tiku_cycles_arch_hz() : 0u;
#else
    return 0u;
#endif
}
