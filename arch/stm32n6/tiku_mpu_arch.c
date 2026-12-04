/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_mpu_arch.c - STM32N6 memory protection.
 *
 * The generic segment API is a stub: get_ctl and the violation flags read 0,
 * the segment access mask lives in a variable, and the other calls do
 * nothing.  The tiku_stm32n6_mpu_*() calls program PMSAv8 regions for memory
 * attributes.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_mpu_arch.h"
#include "tiku_stm32n6_regs.h"

/* MAIR0, one byte per TIKU_MPU_ATTR_* index:
 *   0 0xFF  Normal, outer and inner write-back non-transient, R/W allocate
 *   1 0xAA  Normal, outer and inner write-through non-transient, R allocate
 *   2 0x00  Device-nGnRnE
 *   3 0x44  Normal, outer and inner non-cacheable */
#define MPU_MAIR0_VALUE     (0x4400AAFFUL)

static void mpu_barrier(void) {
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
}

uint32_t tiku_stm32n6_mpu_regions(void) {
    return (TIKU_REG32(STM32N6_MPU_TYPE) & STM32N6_MPU_TYPE_DREGION_MSK) >>
           STM32N6_MPU_TYPE_DREGION_POS;
}

int tiku_stm32n6_mpu_region_set(uint8_t region, uint32_t base, uint32_t limit,
                                uint8_t attr, int xn) {
    if (region >= tiku_stm32n6_mpu_regions() || attr > TIKU_MPU_ATTR_NC ||
        (base & ~STM32N6_MPU_RBAR_BASE_MSK) != 0UL || limit < base) {
        return -1;
    }
    mpu_barrier();
    TIKU_REG32(STM32N6_MPU_MAIR0) = MPU_MAIR0_VALUE;
    TIKU_REG32(STM32N6_MPU_RNR)   = region;
    /* Disable first, so the region is never live with half its fields. */
    TIKU_REG32(STM32N6_MPU_RLAR)  = 0UL;
    TIKU_REG32(STM32N6_MPU_RBAR)  = base | (xn ? STM32N6_MPU_RBAR_XN : 0UL);
    TIKU_REG32(STM32N6_MPU_RLAR)  =
        (limit & STM32N6_MPU_RLAR_LIMIT_MSK) |
        ((uint32_t)attr << STM32N6_MPU_RLAR_ATTR_POS) | STM32N6_MPU_RLAR_EN;
    mpu_barrier();
    return 0;
}

int tiku_stm32n6_mpu_region_get(uint8_t region, uint32_t *rbar,
                                uint32_t *rlar) {
    if (region >= tiku_stm32n6_mpu_regions()) {
        return -1;
    }
    TIKU_REG32(STM32N6_MPU_RNR) = region;
    if (rbar != 0) {
        *rbar = TIKU_REG32(STM32N6_MPU_RBAR);
    }
    if (rlar != 0) {
        *rlar = TIKU_REG32(STM32N6_MPU_RLAR);
    }
    return 0;
}

int tiku_stm32n6_mpu_region_clear(uint8_t region) {
    if (region >= tiku_stm32n6_mpu_regions()) {
        return -1;
    }
    mpu_barrier();
    TIKU_REG32(STM32N6_MPU_RNR)  = region;
    TIKU_REG32(STM32N6_MPU_RLAR) = 0UL;
    mpu_barrier();
    return 0;
}

void tiku_stm32n6_mpu_enable(void) {
    mpu_barrier();
    TIKU_REG32(STM32N6_MPU_CTRL) = STM32N6_MPU_CTRL_ENABLE |
                                   STM32N6_MPU_CTRL_PRIVDEFENA;
    mpu_barrier();
}

/* Segment access mask for get_sam and set_sam; no MPU register holds it. */
static uint16_t mpu_sam = TIKU_MPU_DEFAULT_SAM;

uint16_t tiku_mpu_arch_get_sam(void) {
    return mpu_sam;
}

void tiku_mpu_arch_set_sam(uint16_t sam) {
    mpu_sam = sam;
}

uint16_t tiku_mpu_arch_get_ctl(void) {
    /* 0: the MPU is disabled. */
    return 0U;
}

void tiku_mpu_arch_disable_irq(void) {
}

void tiku_mpu_arch_enable_irq(void) {
}

void tiku_mpu_arch_init_segments(void) {
}

void tiku_mpu_arch_set_default_protection(void) {
}

void tiku_mpu_arch_set_seg_perm(uint8_t seg, uint8_t perm) {
    (void)seg;
    (void)perm;
}

uint16_t tiku_mpu_arch_unlock_nvm(void) {
    /* Durable data is SRAM here and always writable. */
    return mpu_sam;
}

void tiku_mpu_arch_lock_nvm(uint16_t saved_state) {
    (void)saved_state;
}

uint16_t tiku_mpu_arch_get_violation_flags(void) {
    return 0U;
}

void tiku_mpu_arch_clear_violation_flags(void) {
}

void tiku_mpu_arch_enable_violation_nmi(void) {
}
