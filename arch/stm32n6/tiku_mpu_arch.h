/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_mpu_arch.h - STM32N6 memory protection.
 *
 * The generic segment API below stays a stub: it reports a disabled MPU and
 * keeps the segment access mask in a variable.  The tiku_stm32n6_mpu_*()
 * calls program the Cortex-M55's PMSAv8 MPU for memory attributes, today the
 * external PSRAM window (tiku_hspi_arch).  Everything runs privileged, and
 * the MPU is enabled with PRIVDEFENA, so addresses outside a programmed
 * region keep the default memory map.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_STM32N6_MPU_ARCH_H_
#define TIKU_STM32N6_MPU_ARCH_H_

#include <stdint.h>

/* Region numbers, allocated here so drivers cannot collide. */
#define TIKU_MPU_REGION_HSPI        0U
#define TIKU_MPU_REGION_HSPI_GUARD  1U  /**< XSPI1 aperture past the PSRAM */
#define TIKU_MPU_REGION_HSPI_NPU    2U  /**< NPU working-RAM slot at the top
                                             of the PSRAM (TIKU_NPU_EXEC_PSRAM),
                                             data only, execute-never */
#define TIKU_MPU_REGION_ETH         3U  /**< ETH1 DMA descriptors and buffers in
                                             AXISRAM1, non-cacheable */

/* Memory attributes, as MAIR0 indices.  MAIR0 is a fixed table written by
 * tiku_stm32n6_mpu_region_set(). */
#define TIKU_MPU_ATTR_WB            0U  /**< Normal, write-back, R/W allocate */
#define TIKU_MPU_ATTR_WT            1U  /**< Normal, write-through, R allocate */
#define TIKU_MPU_ATTR_DEVICE        2U  /**< Device-nGnRnE: no cache, no speculation */
#define TIKU_MPU_ATTR_NC            3U  /**< Normal, non-cacheable */

/**
 * @brief Program one region: non-shareable, privileged read-write.
 *
 * Shareable Normal memory can turn caching off on some Cortex-M cores, so
 * regions are non-shareable; there is one core.  Does not enable the MPU.
 *
 * @param region  Region number, below the MPU's DREGION
 * @param base    First byte, 32-byte aligned
 * @param limit   Last byte; its low five bits are ignored (32-byte granule)
 * @param attr    TIKU_MPU_ATTR_* index
 * @param xn      Non-zero for execute-never
 * @return 0, or -1 for a region the MPU does not have or a bad argument
 */
int  tiku_stm32n6_mpu_region_set(uint8_t region, uint32_t base, uint32_t limit,
                                 uint8_t attr, int xn);

/**
 * @brief Read back a region's RBAR and RLAR.
 *
 * @return 0, or -1 for a region the MPU does not have
 */
int  tiku_stm32n6_mpu_region_get(uint8_t region, uint32_t *rbar,
                                 uint32_t *rlar);

/** @brief Disable one region. @return 0, or -1 */
int  tiku_stm32n6_mpu_region_clear(uint8_t region);

/**
 * @brief Enable the MPU with PRIVDEFENA (default map behind the regions);
 *        HFNMIENA stays off.  Idempotent.
 */
void tiku_stm32n6_mpu_enable(void);

/** @brief Number of regions the MPU implements (MPU_TYPE.DREGION). */
uint32_t tiku_stm32n6_mpu_regions(void);

/** @brief Segment access mask tiku_mpu_arch_get_sam() returns until set. */
#define TIKU_MPU_DEFAULT_SAM    0x0555U

/** @brief Stored segment access mask. @return The mask last set */
uint16_t tiku_mpu_arch_get_sam(void);

/** @brief Store the segment access mask; no MPU register changes. */
void     tiku_mpu_arch_set_sam(uint16_t sam);

/** @brief MPU control word. @return 0: the MPU is disabled */
uint16_t tiku_mpu_arch_get_ctl(void);

/** @brief Does nothing: interrupts are not masked. */
void     tiku_mpu_arch_disable_irq(void);

/** @brief Does nothing. */
void     tiku_mpu_arch_enable_irq(void);

/** @brief Does nothing: no MPU region is programmed. */
void     tiku_mpu_arch_init_segments(void);

/** @brief Does nothing; the stored mask keeps its value. */
void     tiku_mpu_arch_set_default_protection(void);

/** @brief Ignores @p seg and @p perm; the stored mask keeps its value. */
void     tiku_mpu_arch_set_seg_perm(uint8_t seg, uint8_t perm);

/**
 * @brief Make the durable region writable.
 *
 * Durable data is SRAM here and always writable, so nothing changes.
 *
 * @return The stored segment access mask, for tiku_mpu_arch_lock_nvm()
 */
uint16_t tiku_mpu_arch_unlock_nvm(void);

/** @brief Ignores @p saved_state; nothing changes. */
void     tiku_mpu_arch_lock_nvm(uint16_t saved_state);

/** @brief Violation flags. @return 0: no violation is ever latched */
uint16_t tiku_mpu_arch_get_violation_flags(void);

/** @brief Does nothing: no violation is latched. */
void     tiku_mpu_arch_clear_violation_flags(void);

/** @brief Does nothing. */
void     tiku_mpu_arch_enable_violation_nmi(void);

#endif /* TIKU_STM32N6_MPU_ARCH_H_ */
