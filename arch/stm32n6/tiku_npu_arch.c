/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 *
 * Author: Jeremy Goh
 *
 * tiku_npu_arch.c - STM32N6 board bring-up for the LL-ATON backend.
 *
 * LL-ATON owns the ATON clock gates, ATON interrupt controller, epoch
 * controller, relocation, and inference execution. This file retains only
 * board-level power/security setup. NPU SRAM is reserved by the boot-owned
 * STM32N6 NPU memory module before this backend can be initialized.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>

#include <kernel/memory/tiku_mem.h>
#include <interfaces/npu/tiku_npu.h>
#include <kernel/timers/tiku_prof.h>
#include "tiku_npu_arch.h"
#include "tiku_npu_llaton.h"
#include "tiku_npu_mem.h"
#include "tiku_sram_arch.h"
#include "tiku_cpu_common.h"
#include "tiku_stm32n6_regs.h"

/* Keep the non-secure NPU alias selection local to this board backend. The
 * generic STM32N6 register header is also used by unrelated drivers. */
#define TIKU_STM32N6_NPU_RCC_NS_AHB5ENR   (STM32N6_RCC_BASE + 0x260U)
#define TIKU_STM32N6_NPU_RCC_NS_AHB5RSTR  (STM32N6_RCC_BASE + 0x220U)
#define TIKU_STM32N6_NPU_RCC_NS_AHB5LPENR (STM32N6_RCC_BASE + 0x2A0U)
#define TIKU_STM32N6_CACHEAXI_NS_CR1      (STM32N6_CACHEAXI_BASE_NS + 0x00U)

static uint8_t npu_initialized;

/* The boot ROM leaves the outer NPU domain in reset on this SRAM-boot path. */
static void npu_reset_release(void)
{
    TIKU_REG32(TIKU_STM32N6_NPU_RCC_NS_AHB5RSTR) |=
        STM32N6_RCC_AHB5RSTR_NPU;
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
    TIKU_REG32(TIKU_STM32N6_NPU_RCC_NS_AHB5RSTR) &=
        ~STM32N6_RCC_AHB5RSTR_NPU;
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
}

/* CACHEAXI is outside the ATON block and is not initialized by LL-ATON. */
static void npu_cacheaxi_enable(void)
{
    TIKU_REG32(TIKU_STM32N6_NPU_RCC_NS_AHB5ENR) |=
        STM32N6_RCC_AHB5ENR_CACHEAXI;
    TIKU_REG32(TIKU_STM32N6_NPU_RCC_NS_AHB5LPENR) &=
        ~STM32N6_RCC_AHB5LPENR_CACHEAXI;
    TIKU_REG32(TIKU_STM32N6_NPU_RCC_NS_AHB5RSTR) |=
        STM32N6_RCC_AHB5RSTR_CACHEAXI;
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
    TIKU_REG32(TIKU_STM32N6_NPU_RCC_NS_AHB5RSTR) &=
        ~STM32N6_RCC_AHB5RSTR_CACHEAXI;
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
    /* The clock enable and the reset release reach CACHEAXI over the slower
     * AHB; a core at 600 MHz would otherwise write CR1 before they land and
     * take a bus fault.  Read both back, then give the block a microsecond. */
    (void)TIKU_REG32(TIKU_STM32N6_NPU_RCC_NS_AHB5ENR);
    (void)TIKU_REG32(TIKU_STM32N6_NPU_RCC_NS_AHB5RSTR);
    tiku_cpu_stm32n6_delay_us(2U);
    TIKU_REG32(TIKU_STM32N6_CACHEAXI_NS_CR1) |= STM32N6_CACHEAXI_CR1_EN;
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
}

static void npu_cacheaxi_disable(void)
{
    TIKU_REG32(TIKU_STM32N6_CACHEAXI_NS_CR1) &=
        ~STM32N6_CACHEAXI_CR1_EN;
    TIKU_REG32(TIKU_STM32N6_NPU_RCC_NS_AHB5RSTR) |=
        STM32N6_RCC_AHB5RSTR_CACHEAXI;
    TIKU_REG32(TIKU_STM32N6_NPU_RCC_NS_AHB5ENR) &=
        ~STM32N6_RCC_AHB5ENR_CACHEAXI;
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
}

static void npu_reset_assert(void)
{
    TIKU_REG32(TIKU_STM32N6_NPU_RCC_NS_AHB5RSTR) |=
        STM32N6_RCC_AHB5RSTR_NPU;
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
}

static void npu_board_disable(void)
{
    npu_reset_assert();
    npu_cacheaxi_disable();
    TIKU_REG32(TIKU_STM32N6_NPU_RCC_NS_AHB5ENR) &=
        ~STM32N6_RCC_AHB5ENR_NPU;
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
}

/* The NPU masters the bus on its own: the exec arena, activation pool and
 * epoch-controller blobs sit in the secure AXISRAM alias (0x34xxxxxx), so the
 * NPU master must be secure, privileged and CID 1 or the epoch controller
 * cannot fetch its blob (ERR_START before the first opcode).  The CPU runs
 * secure, as the DCMIPP and LTDC drivers rely on when they program RIFSC.
 * Returns non-zero when a locked RIMC refused the write. */
static int npu_rif_configure(void)
{
    const uint32_t attr_mask = STM32N6_RIFSC_RIMC_ATTR_MCID |
                               STM32N6_RIFSC_RIMC_ATTR_SEC |
                               STM32N6_RIFSC_RIMC_ATTR_PRIV;
    const uint32_t attr = STM32N6_RIFSC_RIMC_NPU_CID1 |
                          STM32N6_RIFSC_RIMC_ATTR_SEC |
                          STM32N6_RIFSC_RIMC_ATTR_PRIV;
    uint32_t value;

    /* ST's example also makes the NPU slave secure and privileged. */
    TIKU_REG32(STM32N6_RIFSC_RISC_SECCFGR3) |= STM32N6_RIFSC_NPU_BIT;
    TIKU_REG32(STM32N6_RIFSC_RISC_PRIVCFGR3) |= STM32N6_RIFSC_NPU_BIT;
    value = TIKU_REG32(STM32N6_RIFSC_RIMC_ATTR1);
    value &= ~attr_mask;
    value |= attr;
    TIKU_REG32(STM32N6_RIFSC_RIMC_ATTR1) = value;
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
    return (TIKU_REG32(STM32N6_RIFSC_RIMC_ATTR1) & attr_mask) == attr &&
           (TIKU_REG32(STM32N6_RIFSC_RISC_SECCFGR3) &
            STM32N6_RIFSC_NPU_BIT) != 0U;
}

/* The vector entry is retained as a thin bridge to ATON_STD_IRQHandler.
 * It marks itself expected here, not in the bridge: a test that calls the
 * bridge directly takes no exception, so must not count one. */
void tiku_stm32n6_npu_end_of_epoch_isr(void)
{
    TIKU_PROF_IRQ_EXPECTED(TIKU_PROF_IRQ_NPU);
    tiku_npu_llaton_irq_bridge();
}

static int npu_extent_is_valid(void)
{
    const tiku_arena_t *root = tiku_stm32n6_npu_mem_root();

    return root != NULL && root->capacity ==
        (tiku_mem_arch_size_t)TIKU_NPU_SRAM_RESERVE_SIZE;
}

uint32_t tiku_npu_clock_readback(void)
{
    return TIKU_REG32(TIKU_STM32N6_NPU_RCC_NS_AHB5ENR);
}

int tiku_npu_power_enabled(void)
{
    return tiku_stm32n6_sram_npu_powered();
}

int tiku_npu_init(void)
{
    uint32_t clock_readback;

    if (npu_initialized) {
        return TIKU_NPU_INIT_ALREADY;
    }
    if (!npu_extent_is_valid()) {
        return TIKU_NPU_INIT_ERR_CONFIG;
    }
    if (!tiku_npu_power_enabled()) {
        return TIKU_NPU_INIT_ERR_POWER;
    }

    /* Outer RCC and security setup must precede LL_ATON_Init(). */
    TIKU_REG32(TIKU_STM32N6_NPU_RCC_NS_AHB5ENR) |=
        STM32N6_RCC_AHB5ENR_NPU;
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
    clock_readback = tiku_npu_clock_readback();
    if ((clock_readback & STM32N6_RCC_AHB5ENR_NPU) == 0U) {
        npu_board_disable();
        return TIKU_NPU_INIT_ERR_CLOCK;
    }

    npu_reset_release();
    npu_cacheaxi_enable();
    if (!npu_rif_configure()) {
        npu_board_disable();
        return TIKU_NPU_INIT_ERR_CONFIG;
    }

    /* LL_ATON_RT_RuntimeInit() owns ATON clocks, OSAL, and ATON interrupts. */
    if (tiku_npu_llaton_runtime_init() != TIKU_NPU_OK) {
        (void)tiku_npu_llaton_runtime_deinit();
        npu_board_disable();
        return TIKU_NPU_INIT_ERR_CONFIG;
    }

    npu_initialized = 1U;
    return TIKU_NPU_INIT_OK;
}

int tiku_npu_shutdown(void)
{
    int rc;

    if (!npu_initialized) {
        return tiku_npu_llaton_runtime_deinit();
    }

    rc = tiku_npu_llaton_runtime_deinit();
    if (rc != TIKU_NPU_OK) {
        return rc;
    }
    npu_board_disable();
    npu_initialized = 0U;
    return TIKU_NPU_OK;
}
