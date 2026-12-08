/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cycles_arch.c - STM32N6 cycle counter: the Cortex-M55 DWT CYCCNT.
 *
 * The one place that starts CYCCNT.  The boot clock measurement calls
 * tiku_cycles_arch_enable() too, possibly before tiku_cycles_init(), which
 * is why enabling never resets the count.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_cycles_arch.h"
#include "tiku_cpu_freq_boot_arch.h"

int tiku_cycles_arch_enable(void) {
    /* The LAR unlock is harmless where LAR reads as zero and ignores writes. */
    TIKU_REG32(STM32N6_DWT_LAR)    = STM32N6_DWT_LAR_KEY;
    TIKU_REG32(STM32N6_SCB_DEMCR) |= STM32N6_SCB_DEMCR_TRCENA;
    if ((TIKU_REG32(STM32N6_DWT_CTRL) & STM32N6_DWT_CTRL_NOCYCCNT) != 0UL) {
        return -1;
    }
    TIKU_REG32(STM32N6_DWT_CTRL)  |= STM32N6_DWT_CTRL_CYCCNTENA;
    return 0;
}

uint32_t tiku_cycles_arch_hz(void) {
    return (uint32_t)tiku_cpu_stm32n6_clock_get_hz();
}
