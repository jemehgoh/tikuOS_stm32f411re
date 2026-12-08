/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cycles_hal.h - per-port CPU cycle counter contract.
 *
 * Includes the active platform's tiku_cycles_arch.h when the port has one.
 * A port without one gets a counter that always reads 0, and
 * tiku_cycles_available() reports 0.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_CYCLES_HAL_H_
#define TIKU_CYCLES_HAL_H_

#include <stdint.h>

#if defined(PLATFORM_STM32N6)
#include "arch/stm32n6/tiku_cycles_arch.h"
#endif

/*---------------------------------------------------------------------------*/
/* REQUIRED PLATFORM FUNCTIONS                                               */
/*---------------------------------------------------------------------------*/

/*
 * A port with a cycle counter provides, in arch/<port>/tiku_cycles_arch.h:
 *
 *   #define TIKU_CYCLES_ARCH_AVAILABLE 1
 *   static inline uint32_t tiku_cycles_arch_now(void);
 *       Read the free-running 32-bit counter.  Inline, so that a read costs
 *       only the load: profiling measures with it.
 *   int tiku_cycles_arch_enable(void);
 *       Start the counter; 0 on success, nonzero when the core has none.
 *       It may run more than once, from more than one caller, and must
 *       never reset or stop a running counter.
 *   uint32_t tiku_cycles_arch_hz(void);
 *       Rate of the counter in Hz, for the clock in force now.
 */

#ifndef TIKU_CYCLES_ARCH_AVAILABLE
#define TIKU_CYCLES_ARCH_AVAILABLE 0

/** @brief No counter on this port: every read is 0. */
static inline uint32_t tiku_cycles_arch_now(void) { return 0u; }
#endif

#endif /* TIKU_CYCLES_HAL_H_ */
