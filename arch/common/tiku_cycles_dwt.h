/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cycles_dwt.h - the Armv7-M / Armv8-M DWT cycle counter, shared.
 *
 * A port's tiku_cycles_arch.h builds its counter from these when the core
 * has a DWT at the architectural addresses (Cortex-M4, M33, M55).  The
 * contract is in hal/tiku_cycles_hal.h.  Exception counting and a reference
 * timer are per port, not here.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_CYCLES_DWT_H_
#define TIKU_CYCLES_DWT_H_

#include <stdint.h>

#define TIKU_DWT_DEMCR          (*(volatile uint32_t *)0xE000EDFCUL)
#define TIKU_DWT_CTRL           (*(volatile uint32_t *)0xE0001000UL)
#define TIKU_DWT_CYCCNT         (*(volatile uint32_t *)0xE0001004UL)
#define TIKU_DWT_DEMCR_TRCENA   (1UL << 24)
#define TIKU_DWT_CTRL_CYCCNTENA (1UL << 0)
#define TIKU_DWT_CTRL_NOCYCCNT  (1UL << 25)

/** @brief Read DWT CYCCNT. */
static inline uint32_t tiku_cycles_dwt_now(void)
{
    return TIKU_DWT_CYCCNT;
}

/**
 * @brief Power the trace block and start CYCCNT.
 *
 * Never resets or stops a running counter.  A core whose counter halts
 * without a debugger passes here; tiku_cycles_init()'s advance check
 * catches it.
 *
 * @return 0, or -1 when DWT_CTRL.NOCYCCNT says the core has no counter
 */
static inline int tiku_cycles_dwt_enable(void)
{
    TIKU_DWT_DEMCR |= TIKU_DWT_DEMCR_TRCENA;
    if ((TIKU_DWT_CTRL & TIKU_DWT_CTRL_NOCYCCNT) != 0UL) {
        return -1;
    }
    TIKU_DWT_CTRL |= TIKU_DWT_CTRL_CYCCNTENA;
    return 0;
}

#endif /* TIKU_CYCLES_DWT_H_ */
