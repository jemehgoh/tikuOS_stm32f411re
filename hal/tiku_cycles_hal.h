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
#elif defined(PLATFORM_RP2350)
#include "arch/arm-rp2350/tiku_cycles_arch.h"
#elif defined(PLATFORM_AMBIQ)
#include "arch/ambiq/tiku_cycles_arch.h"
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
 *
 * A port whose counter costs power to keep running may add
 *
 *   #define TIKU_CYCLES_ARCH_ON_DEMAND 1
 *
 * so the kernel boot leaves it off; it then starts when a user of it, such
 * as tiku_bench_init() or tiku_prof_init(), calls tiku_cycles_init().
 *
 * Optionally, an exception counter:
 *
 *   #define TIKU_CYCLES_ARCH_HAS_EXC 1
 *   static inline uint16_t tiku_cycles_arch_exc_now(void);
 *       Exceptions taken, wrapping at 16 bits.
 *   int tiku_cycles_arch_exc_enable(void);
 *       Start counting; 0 on success.  Same rules as the enable above.
 *
 * Optionally, a reference timer that keeps counting while the core sleeps,
 * to cross-check spans the cycle counter may have missed in WFI:
 *
 *   #define TIKU_CYCLES_ARCH_HAS_REF 1
 *   uint32_t tiku_cycles_arch_ref_now(void);
 *       Free-running count, wrapping at 32 bits; valid once the kernel clock
 *       runs (tiku_cycles_init() is called after tiku_clock_init()).
 *   uint32_t tiku_cycles_arch_ref_hz(void);
 *       Its rate in Hz.
 */

#ifndef TIKU_CYCLES_ARCH_AVAILABLE
#define TIKU_CYCLES_ARCH_AVAILABLE 0

/** @brief No counter on this port: every read is 0. */
static inline uint32_t tiku_cycles_arch_now(void) { return 0u; }
#endif

#ifndef TIKU_CYCLES_ARCH_HAS_EXC
#define TIKU_CYCLES_ARCH_HAS_EXC 0

/** @brief No exception counter on this port: every read is 0. */
static inline uint16_t tiku_cycles_arch_exc_now(void) { return 0u; }
#endif

#ifndef TIKU_CYCLES_ARCH_HAS_REF
#define TIKU_CYCLES_ARCH_HAS_REF 0
#endif

#ifndef TIKU_CYCLES_ARCH_ON_DEMAND
#define TIKU_CYCLES_ARCH_ON_DEMAND 0
#endif

#endif /* TIKU_CYCLES_HAL_H_ */
