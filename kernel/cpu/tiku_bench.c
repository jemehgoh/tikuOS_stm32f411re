/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_bench.c - portable micro-benchmark timebase.
 *
 * The kernel cycle counter (kernel/timers/tiku_cycles.h) when the port has
 * one and init sees it advance, and the htimer otherwise.  STM32N6, RP2350
 * and Ambiq have the counter; Nordic does not, because its DWT counter stops
 * without a debugger attached, so it stays on the htimer (TIMER20).
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_bench.h"
#include "tiku.h"
#include <kernel/timers/tiku_cycles.h>
#include <kernel/timers/tiku_htimer.h>

enum tiku_bench_backend {
    TIKU_BENCH_HTIMER = 0,
    TIKU_BENCH_DWT = 1,
};

static uint8_t s_backend = TIKU_BENCH_HTIMER;

void
tiku_bench_init(void)
{
    /* Also starts the counter on a port that keeps it off until used. */
    s_backend = (tiku_cycles_init() == TIKU_CYCLES_OK) ? TIKU_BENCH_DWT
                                                        : TIKU_BENCH_HTIMER;
}

tiku_bench_time_t
tiku_bench_now(void)
{
    if (s_backend == TIKU_BENCH_DWT) {
        return tiku_cycles_now();
    }
    return (tiku_bench_time_t)tiku_htimer_arch_now();
}

uint32_t
tiku_bench_delta(tiku_bench_time_t start, tiku_bench_time_t end)
{
    if (s_backend == TIKU_BENCH_DWT) {
        return tiku_cycles_delta(start, end);
    }
    return (uint32_t)(uint16_t)((uint16_t)end - (uint16_t)start);
}

const char *
tiku_bench_unit(void)
{
    return s_backend == TIKU_BENCH_DWT ? "cycles" : "ticks";
}

const char *
tiku_bench_clock(void)
{
    return s_backend == TIKU_BENCH_DWT ? "dwt" : "htimer";
}

uint32_t
tiku_bench_hz(void)
{
    if (s_backend != TIKU_BENCH_DWT) {
        return (uint32_t)TIKU_HTIMER_ARCH_SECOND;
    }
    /* TIKU_MAIN_CPU_HZ is the boot frequency, for a port that cannot report
     * its counter's rate. */
    {
        uint32_t hz = tiku_cycles_hz();
        return (hz != 0u) ? hz : (uint32_t)TIKU_MAIN_CPU_HZ;
    }
}

uint32_t
tiku_bench_resolution(void)
{
    return 1u;
}
