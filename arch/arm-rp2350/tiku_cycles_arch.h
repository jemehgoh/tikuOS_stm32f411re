/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cycles_arch.h - RP2350 cycle counter: the Cortex-M33 DWT CYCCNT.
 *
 * The contract is in hal/tiku_cycles_hal.h.  No exception counter (the M33
 * has no PMU) and no reference timer.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_RP2350_CYCLES_ARCH_H_
#define TIKU_RP2350_CYCLES_ARCH_H_

#include <stdint.h>
#include <arch/common/tiku_cycles_dwt.h>
#include <hal/tiku_cpu.h>

#define TIKU_CYCLES_ARCH_AVAILABLE 1

/** @brief Read DWT CYCCNT. */
static inline uint32_t tiku_cycles_arch_now(void)
{
    return tiku_cycles_dwt_now();
}

/** @brief Start CYCCNT; see tiku_cycles_dwt_enable(). */
static inline int tiku_cycles_arch_enable(void)
{
    return tiku_cycles_dwt_enable();
}

/** @brief CYCCNT rate: the core clock; 0 if the port does not know it. */
static inline uint32_t tiku_cycles_arch_hz(void)
{
    return (uint32_t)tiku_cpu_mclk_hz();
}

#endif /* TIKU_RP2350_CYCLES_ARCH_H_ */
