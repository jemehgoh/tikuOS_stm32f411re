/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cycles.h - CPU cycle counter.
 *
 * A free-running 32-bit count of core clock cycles, for timing short spans
 * of code.  The boot starts it before the scheduler.  Ports without a
 * counter build too: there tiku_cycles_available() is 0 and every read is 0.
 *
 * The counter only advances while the core clock runs, so a span that
 * sleeps in WFI reads short.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_CYCLES_H_
#define TIKU_CYCLES_H_

#include <stdint.h>
#include <hal/tiku_cycles_hal.h>

/** @brief Wrapping counter value, in core cycles. */
typedef uint32_t tiku_cycles_t;

/** @brief tiku_cycles_init() result: the counter runs. */
#define TIKU_CYCLES_OK              0
/** @brief tiku_cycles_init() result: no counter on this port or core. */
#define TIKU_CYCLES_ERR_ABSENT      (-1)
/** @brief tiku_cycles_init() result: enabled, but it does not advance. */
#define TIKU_CYCLES_ERR_STOPPED     (-2)

/**
 * @brief Start the counter and check that it advances.
 *
 * The boot calls this before tiku_sched_init().  Calling it again is safe
 * and does not reset the count.
 *
 * @return TIKU_CYCLES_OK, TIKU_CYCLES_ERR_ABSENT or TIKU_CYCLES_ERR_STOPPED
 */
int tiku_cycles_init(void);

/**
 * @brief Whether the last tiku_cycles_init() found a running counter.
 * @return 1 when tiku_cycles_now() counts cycles, 0 otherwise
 */
int tiku_cycles_available(void);

/**
 * @brief Rate of the counter: the CPU clock in force now.
 *
 * Not for hot paths: on some ports the first call after a clock change
 * measures the rate.
 *
 * @return Hz, or 0 when the counter is unavailable
 */
uint32_t tiku_cycles_hz(void);

/**
 * @brief Read the counter.
 *
 * Does not check availability, to keep a read to a single load: check
 * tiku_cycles_available() once instead.  Without a counter it returns a
 * value that does not change.
 *
 * @return Current count
 */
static inline tiku_cycles_t tiku_cycles_now(void)
{
    return (tiku_cycles_t)tiku_cycles_arch_now();
}

/**
 * @brief Cycles from @p start to @p end, across at most one wrap.
 * @param start  Earlier tiku_cycles_now() value
 * @param end    Later tiku_cycles_now() value
 * @return end - start, modulo 2^32
 */
static inline uint32_t tiku_cycles_delta(tiku_cycles_t start,
                                         tiku_cycles_t end)
{
    return (uint32_t)(end - start);
}

#endif /* TIKU_CYCLES_H_ */
