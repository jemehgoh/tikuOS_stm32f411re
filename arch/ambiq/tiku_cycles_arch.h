/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cycles_arch.h - Ambiq cycle counter: the Cortex-M4 / M55 DWT CYCCNT.
 *
 * The contract is in hal/tiku_cycles_hal.h.  On demand: the boot powers the
 * trace unit down to save current (tiku_ambiq_boot_tidy()), so the kernel
 * boot leaves the counter off, and it starts only when tiku_bench_init() or
 * tiku_prof_init() asks for it.  No exception counter and no reference
 * timer.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_AMBIQ_CYCLES_ARCH_H_
#define TIKU_AMBIQ_CYCLES_ARCH_H_

#include <stdint.h>
#include <arch/common/tiku_cycles_dwt.h>
#include <hal/tiku_cpu.h>

#define TIKU_CYCLES_ARCH_AVAILABLE 1
#define TIKU_CYCLES_ARCH_ON_DEMAND 1

/** @brief Read DWT CYCCNT. */
static inline uint32_t tiku_cycles_arch_now(void)
{
    return tiku_cycles_dwt_now();
}

/** @brief Power the trace unit and start CYCCNT; see tiku_cycles_dwt_enable(). */
static inline int tiku_cycles_arch_enable(void)
{
    return tiku_cycles_dwt_enable();
}

/** @brief CYCCNT rate: the core clock; 0 if the port does not know it. */
static inline uint32_t tiku_cycles_arch_hz(void)
{
    return (uint32_t)tiku_cpu_mclk_hz();
}

#endif /* TIKU_AMBIQ_CYCLES_ARCH_H_ */
