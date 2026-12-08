/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cycles_arch.h - STM32N6 cycle counter: the Cortex-M55 DWT CYCCNT.
 *
 * The contract is in hal/tiku_cycles_hal.h.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_STM32N6_CYCLES_ARCH_H_
#define TIKU_STM32N6_CYCLES_ARCH_H_

#include <stdint.h>
#include <arch/stm32n6/tiku_stm32n6_regs.h>

#define TIKU_CYCLES_ARCH_AVAILABLE 1

/** @brief Read DWT CYCCNT. */
static inline uint32_t tiku_cycles_arch_now(void)
{
    return TIKU_REG32(STM32N6_DWT_CYCCNT);
}

/**
 * @brief Unlock the DWT, power the trace block and start CYCCNT.
 *
 * Leaves a running counter as it is.
 *
 * @return 0, or -1 when DWT_CTRL.NOCYCCNT says the core has no counter
 */
int tiku_cycles_arch_enable(void);

/**
 * @brief CYCCNT rate: the CPU clock, measured against LPTIM1.
 * @return Hz; see tiku_cpu_stm32n6_clock_get_hz()
 */
uint32_t tiku_cycles_arch_hz(void);

#endif /* TIKU_STM32N6_CYCLES_ARCH_H_ */
