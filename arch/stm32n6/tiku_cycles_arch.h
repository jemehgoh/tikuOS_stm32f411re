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

/*---------------------------------------------------------------------------*/
/* EXCEPTIONS: PMU event counter 0 on EXC_TAKEN                              */
/*---------------------------------------------------------------------------*/

#define TIKU_CYCLES_ARCH_HAS_EXC 1

/** @brief Read PMU event counter 0: exceptions taken, 16-bit wrapping. */
static inline uint16_t tiku_cycles_arch_exc_now(void)
{
    return (uint16_t)TIKU_REG32(STM32N6_PMU_EVCNTR0);
}

/**
 * @brief Count EXC_TAKEN on PMU event counter 0, which the kernel owns.
 *
 * Leaves a running count as it is.
 *
 * @return 0, or -1 when the PMU has no event counter or may not count in
 *         Secure state (AUTHSTATUS.SNID)
 */
int tiku_cycles_arch_exc_enable(void);

/*---------------------------------------------------------------------------*/
/* REFERENCE: LPTIM1, which runs through WFI                                 */
/*---------------------------------------------------------------------------*/

#define TIKU_CYCLES_ARCH_HAS_REF 1

/** @brief LPTIM1 counts since boot, truncated to 32 bits (wraps in 2.4 h). */
uint32_t tiku_cycles_arch_ref_now(void);

/** @brief LPTIM1 count rate. @return TIKU_STM32N6_LPTIM_HZ */
uint32_t tiku_cycles_arch_ref_hz(void);

#endif /* TIKU_STM32N6_CYCLES_ARCH_H_ */
