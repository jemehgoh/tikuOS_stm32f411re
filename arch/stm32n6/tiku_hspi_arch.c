/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Jeremy Goh
 *
 * tiku_hspi_arch.c - STM32N6570-DK external PSRAM over XSPI1.
 *
 * H1: controller bring-up, identity, mode registers and the memory-mapped
 * window.  H2: tiku_hspi_read()/tiku_hspi_write() through the window.  H3: a
 * successful init makes the window write-back cacheable with MPU region
 * TIKU_MPU_REGION_HSPI (execute-never); a failed one makes it Device, so the
 * CPU never speculates into a dead aperture.  With TIKU_NPU_EXEC_PSRAM the
 * top 1 MB is its own region, TIKU_MPU_REGION_HSPI_NPU, with the same
 * attribute and also execute-never: an XIP-mode Neural-ART model keeps its
 * working RAM (data only) there, and the separate region only marks the
 * slot's extent.  With TIKU_NPU_EXT_PSRAM the region also covers the ext
 * part above it, for the model's external activation RAM.  H5:
 * tiku_hspi_attach(), called at boot, also hands the tier region to the tier
 * allocator as TIKU_MEM_PSRAM.  H6: TIKU_HSPI_FAULT_INJECT (test builds only)
 * forces each kind of init failure, to prove the boot survives with the tier
 * absent and the window Device.
 *
 * Write-back means dirty PSRAM lines can sit in the D-cache.  Whenever the
 * window goes down (indirect mode-register commands, mmap_disable), the
 * driver first masks interrupts, cleans the whole D-cache and switches the
 * region to Device: an eviction or a speculative read while the controller
 * is out of mapped mode would fault or lose data.
 *
 * Settings follow ST's DK BSP (STM32Cube_FW_N6 1.4.0, BSP_XSPI_RAM_Init and
 * the aps256xx component): AP Memory 16-bit mode, CSHT 5 cycles, chip-select
 * boundary 2^11 bytes, refresh 129 cycles, DHQC, MR0 = 0x30
 * (full drive, read latency 7, fixed), MR4 = 0x20 (write latency 7),
 * MR8 = 0x40 (x16), prefetch off ("Hotfix for xspi" in ST's validation
 * project; TIKU_HSPI_NOPREF=0 turns it back on, see below), very-high-speed
 * pads.  The clock follows ST's order too: the
 * kernel clock is 200 MHz (IC4, XSPI1's own divider), the controller starts
 * at prescaler 4 (50 MHz) for the reset, the mode registers and the identity
 * check, then the prescaler drops to 1, which recalibrates its delay line
 * (there is no delay-block code), and the identity is read again at 200 MHz.
 * One difference: the XSPI I/O manager is neither reset nor written, since
 * the NOR runs through it.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#if !defined(TIKU_BOARD_STM32N6570_DK)
#error "tiku_hspi_arch: the XSPI1 PSRAM is fitted on the STM32N6570-DK only"
#endif
#if !(TIKU_DRV_HSPI_ENABLE + 0)
#error "tiku_hspi_arch: build with TIKU_DRV_HSPI_ENABLE=1 (the DK's default)"
#endif

#include <stddef.h>
#include <string.h>

#include "tiku_hspi_arch.h"
#include "tiku_cache_arch.h"
#include "tiku_cpu_common.h"
#include "tiku_cpu_freq_boot_arch.h"
#include "tiku_device_select.h"
#include "tiku_gpio_arch.h"
#include "tiku_mpu_arch.h"
#include "tiku_stm32n6_regs.h"
#include "kernel/memory/tiku_mem.h"

/* XSPI1's kernel clock is IC4 from PLL1, 200 MHz: PLL1 / 6 at 1200 MHz.  IC3
 * stays the NOR's, at 50 MHz. */
#define HSPI_IC_INDEX           4U
#define HSPI_KERNEL_HZ          200000000UL

/* DCR2.PRESCALER is the divider minus one.  3 gives 50 MHz from the 200 MHz
 * kernel clock, the rate for the reset, the mode registers and the identity
 * check; 0 gives 200 MHz. */
#define HSPI_PRESCALER_SLOW     3U
#define HSPI_PRESCALER_FAST     0U

/* Controller timing (BSP values).  The refresh is ST's own count: CS is
 * released every 129 clocks, 0.65 us at 200 MHz and 2.6 us at 50 MHz, so it
 * is under the part's 4 us chip-select-low limit at either rate and needs no
 * rewrite after a fall-back to 50 MHz. */
#define HSPI_CSHT_CYCLES        5U
#define HSPI_CSBOUND            11U     /* split bursts at 2 KB */
#define HSPI_REFRESH_CYCLES     129U

/* APS256XX commands: 8-bit instruction on 8 lines, single data rate. */
#define CMD_READ_LINEAR         0x20U
#define CMD_WRITE_LINEAR        0xA0U
#define CMD_READ_REG            0x40U
#define CMD_WRITE_REG           0xC0U
#define CMD_GLOBAL_RESET        0xFFU

/* Latency 7 in MR0 and MR4; the controller issues latency - 1 dummy cycles and
 * DQS marks the data. */
#define HSPI_LATENCY            7U
#define HSPI_DUMMY              (HSPI_LATENCY - 1U)
/* CR.NOPREF: 1 turns the controller's read prefetch off, as ST's validation
 * project does ("Hotfix for xspi"; the reason is not documented).  0 leaves
 * it on.  Measured on the DK at 200 MHz, with prefetch on: NPU inference 5%
 * faster in the sync test and 6% in the edge app (43.6 ms against 46.3 ms),
 * and every PSRAM test, the masters test and a 120-cycle soak passed.  Off
 * stays the default until that is accepted as enough. */
#ifndef TIKU_HSPI_NOPREF
#define TIKU_HSPI_NOPREF        1
#endif

/* LPTR counts bus clocks: about 1 us, so 0x34 at 50 MHz and 0xD0 at 200. */
#define HSPI_CS_TIMEOUT(mhz)    ((mhz) + (mhz) / 25U)

/* DEVSIZE one step above the 32 MB part.  The core fills a cache line
 * critical-word first; for the device's last line that wrapping burst
 * becomes a linear read running past the end.  Past DEVSIZE that read
 * leaves XSPI1 in a state where the next write-back stream stalls the bus
 * for good (seen on the DK in H3; write-through survived it).  With 64 MB
 * declared the overrun is an ordinary read: the part ignores the address
 * bit above its size and wraps to 0, and the extra bytes are discarded.
 * The window and the MPU region stay 32 MB. */
#define HSPI_DEVSIZE            STM32N6_XSPI_DCR1_DEVSIZE_64MB

/* XSPI1's 256 MB aperture past the 32 MB device. */
#define HSPI_GUARD_BASE         (TIKU_HSPI_MMAP_BASE + TIKU_HSPI_SIZE_BYTES)
#define HSPI_GUARD_LIMIT        0x9FFFFFFFUL

/* TIKU_HSPI_DEBUG prints the raw mode-register pairs init reads. */
#if defined(TIKU_HSPI_DEBUG)
#include <hal/tiku_printf_hal.h>
#define HSPI_DBG(...)           TIKU_PRINTF(__VA_ARGS__)
#else
#define HSPI_DBG(...)           do { } while (0)
#endif

/* Test-only fault injection (H6), set through the dk_hspi_fail test:
 *   1  identity mismatch after the real mode-register traffic (ERR_ID)
 *   2  VDDIO2 wait polls for the wrong level and times out (ERR_TIMEOUT)
 *   3  clock bring-up refused before any register write (ERR_STATE)
 * 0, the default, compiles none of it. */
#ifndef TIKU_HSPI_FAULT_INJECT
#define TIKU_HSPI_FAULT_INJECT  0
#endif
#if (TIKU_HSPI_FAULT_INJECT < 0) || (TIKU_HSPI_FAULT_INJECT > 3)
#error "TIKU_HSPI_FAULT_INJECT must be 0 (off), 1 (ID), 2 (timeout) or 3 (clock)"
#endif

#define MR0_VALUE               0x30U
#define MR4_VALUE               0x20U
#define MR8_VALUE               0x40U
#define MR1_VENDOR_MSK          0x1FU
#define MR2_DENSITY_MSK         0x07U
#define MR2_GENERATION_POS      3U
#define MR2_GENERATION_MSK      0x03U

/* tRST after a global reset; ST waits 1 ms. */
#define HSPI_RESET_US           1000U
#define HSPI_SPINS              2000000UL

/* The mode registers init writes, and checks after writing. */
static const uint8_t hspi_mr_cfg[][2] = {
    { 0U, MR0_VALUE }, { 4U, MR4_VALUE }, { 8U, MR8_VALUE },
};

typedef struct {
    uint8_t  instruction;
    uint8_t  use_address;
    uint8_t  address_24;    /* 24-bit single-rate address (global reset) */
    uint8_t  write;
    uint8_t  dqs;
    uint8_t  dummy_cycles;
    uint32_t address;
    void    *buf;
    uint32_t len;
} hspi_cmd_t;

static uint8_t hspi_ready;
static uint8_t hspi_mmap;
static uint32_t hspi_err_count;

/** @brief The interface clock in Hz, as last programmed. */
static unsigned long hspi_bus_hz;

/** @brief Set once init has programmed the MPU region (either outcome). */
static uint8_t hspi_mpu_on;

/** @brief Cache mode the region has while the window is up. */
static tiku_hspi_cache_t hspi_cache = TIKU_HSPI_CACHE_OFF;

/** @brief What tiku_hspi_attach() last returned; not attached until it runs. */
static tiku_hspi_err_t hspi_boot_rc = TIKU_HSPI_ERR_STATE;

/** @brief Reject a range that does not lie inside the device. */
static int hspi_range_ok(uint32_t addr, uint32_t len) {
    return len != 0U && addr <= TIKU_HSPI_SIZE_BYTES &&
           len <= (TIKU_HSPI_SIZE_BYTES - addr);
}

static uint32_t hspi_irq_off(void) {
    uint32_t primask;
    __asm__ volatile ("mrs %0, primask\n\tcpsid i" : "=r" (primask) ::
                      "memory");
    return primask;
}

static void hspi_irq_restore(uint32_t primask) {
    __asm__ volatile ("msr primask, %0" :: "r" (primask) : "memory");
}

/**
 * @brief Program the window's regions with one memory attribute.
 *
 * The whole window is execute-never.  The NPU slot (when there is one) is its
 * own region with the same attribute, only so its extent is visible: it holds
 * an XIP-mode model's data, never code.  Region 0 ends where region 2 begins,
 * since PMSAv8 regions must not overlap.
 */
static int hspi_region(uint8_t attr) {
    int rc = tiku_stm32n6_mpu_region_set(TIKU_MPU_REGION_HSPI,
                                         TIKU_HSPI_MMAP_BASE,
                                         TIKU_HSPI_WINDOW_LIMIT, attr, 1);
#if TIKU_HSPI_NPU_BYTES
    rc |= tiku_stm32n6_mpu_region_set(TIKU_MPU_REGION_HSPI_NPU,
                                      TIKU_HSPI_MMAP_BASE + TIKU_HSPI_NPU_ADDR,
                                      TIKU_HSPI_MMAP_BASE +
                                          TIKU_HSPI_SIZE_BYTES - 1UL,
                                      attr, 1);
#endif
    return rc;
}

static uint8_t hspi_cache_attr(tiku_hspi_cache_t mode) {
    switch (mode) {
    case TIKU_HSPI_CACHE_WB: return TIKU_MPU_ATTR_WB;
    case TIKU_HSPI_CACHE_WT: return TIKU_MPU_ATTR_WT;
    default:                 return TIKU_MPU_ATTR_DEVICE;
    }
}

/**
 * @brief Make the window safe to take down: no dirty PSRAM line left in the
 *        D-cache, and no cacheable or speculative access to the aperture.
 *
 * Call with interrupts masked.  Nothing to do before init programs the MPU.
 */
static void hspi_quiesce(void) {
    if (!hspi_mpu_on) {
        return;
    }
    tiku_stm32n6_dcache_clean_all();
    (void)hspi_region(TIKU_MPU_ATTR_DEVICE);
}

/** @brief Give the open window its cache mode back. */
static void hspi_resume(void) {
    if (hspi_mpu_on && hspi_mmap) {
        (void)hspi_region(hspi_cache_attr(hspi_cache));
    }
}

static int hspi_wait(uint32_t reg, uint32_t mask, int want_set,
                     unsigned long spins) {
    while (spins-- > 0UL) {
        uint32_t value = TIKU_REG32(reg) & mask;
        if (want_set ? (value != 0UL) : (value == 0UL)) {
            return 1;
        }
    }
    return 0;
}

static void hspi_finish(void) {
    TIKU_REG32(STM32N6_XSPI1_FCR) = STM32N6_XSPI_FCR_ALL;
}

/** @brief Wait for FIFO room or data: 1 ready, 0 timeout, -1 transfer error. */
static int hspi_wait_fifo(unsigned long spins) {
    while (spins-- > 0UL) {
        uint32_t status = TIKU_REG32(STM32N6_XSPI1_SR);
        if ((status & STM32N6_XSPI_SR_TEF) != 0UL) {
            return -1;
        }
        if ((status & (STM32N6_XSPI_SR_FTF | STM32N6_XSPI_SR_TCF)) != 0UL) {
            return 1;
        }
    }
    return 0;
}

static tiku_hspi_err_t hspi_fail(void) {
    hspi_err_count++;
    hspi_finish();
    return TIKU_HSPI_ERR_TIMEOUT;
}

static void hspi_set_fmode(uint32_t fmode) {
    uint32_t cr = TIKU_REG32(STM32N6_XSPI1_CR);
    cr &= ~STM32N6_XSPI_CR_FMODE_MSK;
    cr |= fmode << STM32N6_XSPI_CR_FMODE_POS;
    TIKU_REG32(STM32N6_XSPI1_CR) = cr;
}

/** @brief Take the window down: abort the outstanding mapped access. */
static tiku_hspi_err_t hspi_mmap_close(void) {
    if (!hspi_mmap) {
        return TIKU_HSPI_OK;
    }
    TIKU_REG32(STM32N6_XSPI1_CR) |= STM32N6_XSPI_CR_ABORT;
    if (!hspi_wait(STM32N6_XSPI1_CR, STM32N6_XSPI_CR_ABORT, 0, HSPI_SPINS) ||
        !hspi_wait(STM32N6_XSPI1_SR, STM32N6_XSPI_SR_BUSY, 0, HSPI_SPINS)) {
        return hspi_fail();
    }
    hspi_finish();
    hspi_set_fmode(0UL);
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
    hspi_mmap = 0U;
    return TIKU_HSPI_OK;
}

/**
 * @brief Program the window's read and write commands and open it.
 *
 * Linear-burst read 0x20 and write 0xA0: 8-line DTR address, 16-line DTR
 * data, latency 7, DQS on (read strobe, and the write data mask).
 */
static tiku_hspi_err_t hspi_mmap_open(void) {
    if (hspi_mmap) {
        return TIKU_HSPI_OK;
    }
    if (!hspi_wait(STM32N6_XSPI1_SR, STM32N6_XSPI_SR_BUSY, 0, HSPI_SPINS)) {
        return hspi_fail();
    }
    hspi_finish();
    hspi_set_fmode(0UL);

    const uint32_t ccr = STM32N6_XSPI_CCR_IMODE_8L |
                         STM32N6_XSPI_CCR_ADMODE_8L |
                         STM32N6_XSPI_CCR_ADSIZE_32 |
                         STM32N6_XSPI_CCR_ADDTR |
                         STM32N6_XSPI_CCR_DMODE_16L |
                         STM32N6_XSPI_CCR_DDTR |
                         STM32N6_XSPI_CCR_DQSE;
    const uint32_t tcr = STM32N6_XSPI_TCR_DHQC |
                         (((uint32_t)HSPI_DUMMY << STM32N6_XSPI_TCR_DCYC_POS) &
                          STM32N6_XSPI_TCR_DCYC_MSK);

    TIKU_REG32(STM32N6_XSPI1_CCR)  = ccr;
    TIKU_REG32(STM32N6_XSPI1_TCR)  = tcr;
    TIKU_REG32(STM32N6_XSPI1_IR)   = CMD_READ_LINEAR;
    TIKU_REG32(STM32N6_XSPI1_WCCR) = ccr;
    TIKU_REG32(STM32N6_XSPI1_WTCR) = tcr;
    TIKU_REG32(STM32N6_XSPI1_WIR)  = CMD_WRITE_LINEAR;

    /* Release chip select once the prefetch FIFO has sat full this many
     * cycles, as ST's PSRAM example does, rather than hold a read open
     * while the window idles.  The count is bus clocks, for about 1 us. */
    TIKU_REG32(STM32N6_XSPI1_LPTR) =
        HSPI_CS_TIMEOUT((uint32_t)(hspi_bus_hz / 1000000UL));
    /* No prefetch, as ST's validation project sets it after enabling the
     * map ("Hotfix for xspi"); the rest of CR is kept. */
    TIKU_REG32(STM32N6_XSPI1_CR) |= STM32N6_XSPI_CR_TCEN |
        (TIKU_HSPI_NOPREF ? STM32N6_XSPI_CR_NOPREF : 0UL);

    hspi_set_fmode(STM32N6_XSPI_FMODE_MMAP);
    __asm__ volatile ("dsb\n\tisb" ::: "memory");
    hspi_mmap = 1U;
    return TIKU_HSPI_OK;
}

/** @brief One indirect command with the window already down. */
static tiku_hspi_err_t hspi_cmd_run(const hspi_cmd_t *cmd) {
    if (!hspi_wait(STM32N6_XSPI1_SR, STM32N6_XSPI_SR_BUSY, 0, HSPI_SPINS)) {
        return hspi_fail();
    }
    hspi_finish();
    hspi_set_fmode(cmd->write ? STM32N6_XSPI_FMODE_WRITE
                              : STM32N6_XSPI_FMODE_READ);

    uint32_t ccr = STM32N6_XSPI_CCR_IMODE_8L;
    if (cmd->use_address) {
        ccr |= STM32N6_XSPI_CCR_ADMODE_8L;
        ccr |= cmd->address_24 ? STM32N6_XSPI_CCR_ADSIZE_24
                               : (STM32N6_XSPI_CCR_ADSIZE_32 |
                                  STM32N6_XSPI_CCR_ADDTR);
    }
    if (cmd->len != 0U) {
        ccr |= STM32N6_XSPI_CCR_DMODE_8L | STM32N6_XSPI_CCR_DDTR;
        if (cmd->dqs) {
            ccr |= STM32N6_XSPI_CCR_DQSE;
        }
        TIKU_REG32(STM32N6_XSPI1_DLR) = cmd->len - 1UL;
    }
    TIKU_REG32(STM32N6_XSPI1_CCR) = ccr;
    TIKU_REG32(STM32N6_XSPI1_TCR) =
        STM32N6_XSPI_TCR_DHQC |
        (((uint32_t)cmd->dummy_cycles << STM32N6_XSPI_TCR_DCYC_POS) &
         STM32N6_XSPI_TCR_DCYC_MSK);
    TIKU_REG32(STM32N6_XSPI1_IR) = cmd->instruction;
    if (cmd->use_address) {
        TIKU_REG32(STM32N6_XSPI1_AR) = cmd->address;
    }

    uint8_t *p = (uint8_t *)cmd->buf;
    for (uint32_t i = 0U; i < cmd->len; i++) {
        if (hspi_wait_fifo(HSPI_SPINS) <= 0) {
            return hspi_fail();
        }
        if (cmd->write) {
            TIKU_REG8(STM32N6_XSPI1_DR) = p[i];
        } else {
            p[i] = TIKU_REG8(STM32N6_XSPI1_DR);
        }
    }

    /* Drain what a DTR read leaves in the FIFO (FLEVEL, SR[14:8]). */
    while ((TIKU_REG32(STM32N6_XSPI1_SR) & (127UL << 8)) != 0UL) {
        (void)TIKU_REG8(STM32N6_XSPI1_DR);
    }

    if (!hspi_wait(STM32N6_XSPI1_SR, STM32N6_XSPI_SR_TCF, 1, HSPI_SPINS) ||
        !hspi_wait(STM32N6_XSPI1_SR, STM32N6_XSPI_SR_BUSY, 0, HSPI_SPINS) ||
        (TIKU_REG32(STM32N6_XSPI1_SR) & STM32N6_XSPI_SR_TEF) != 0UL) {
        return hspi_fail();
    }
    hspi_finish();
    return TIKU_HSPI_OK;
}

/**
 * @brief Run one indirect command, leaving the window as it found it.
 *
 * The window must not stay down: the LTDC and DCMIPP stall on it.  A failed
 * reopen outranks the command's own result.
 */
static tiku_hspi_err_t hspi_cmd(const hspi_cmd_t *cmd) {
    uint8_t was_mapped = hspi_mmap;
    /* With the MPU region live, nothing may dirty or touch the window
     * between the clean and the reopen. */
    uint32_t primask = hspi_mpu_on ? hspi_irq_off() : 0U;
    hspi_quiesce();

    tiku_hspi_err_t rc = hspi_mmap_close();
    if (rc == TIKU_HSPI_OK) {
        rc = hspi_cmd_run(cmd);
        if (was_mapped) {
            tiku_hspi_err_t reopen = hspi_mmap_open();
            if (reopen != TIKU_HSPI_OK) {
                rc = reopen;
            }
        }
    }

    hspi_resume();
    if (hspi_mpu_on) {
        hspi_irq_restore(primask);
    }
    return rc;
}

/**
 * @brief Read the even-aligned register pair holding MRn.
 *
 * The DDR beat carries two registers, and the part answers any address with
 * the pair {MR(n & ~1), MR(n | 1)}: a read at 1 returns MR0 and MR1, not MR1
 * and MR2 (measured on the DK; ST's APS256XX_ReadID assumes the latter).
 * Dummy cycles 6 and 13 read the same, since DQS marks the data.
 */
static tiku_hspi_err_t hspi_mr_pair(uint8_t mr, uint8_t out[2]) {
    const hspi_cmd_t cmd = {
        .instruction = CMD_READ_REG, .use_address = 1U, .address_24 = 0U,
        .write = 0U, .dqs = 1U, .dummy_cycles = HSPI_DUMMY,
        .address = (uint32_t)(mr & ~1U), .buf = out, .len = 2U,
    };
    return hspi_cmd(&cmd);
}

/** @brief Read one mode register. */
static tiku_hspi_err_t hspi_mr_read(uint8_t mr, uint8_t *out) {
    uint8_t pair[2] = { 0U, 0U };
    tiku_hspi_err_t rc = hspi_mr_pair(mr, pair);
    *out = pair[mr & 1U];
    return rc;
}

/** @brief Identity from MR1 and MR2, which sit in different pairs. */
static tiku_hspi_err_t hspi_identity(tiku_hspi_id_t *out) {
    uint8_t mr1 = 0U;
    uint8_t mr2 = 0U;
    tiku_hspi_err_t rc = hspi_mr_read(1U, &mr1);
    if (rc == TIKU_HSPI_OK) {
        rc = hspi_mr_read(2U, &mr2);
    }
    out->vendor     = mr1 & MR1_VENDOR_MSK;
    out->density    = mr2 & MR2_DENSITY_MSK;
    out->generation = (mr2 >> MR2_GENERATION_POS) & MR2_GENERATION_MSK;
    return rc;
}

/** @brief Write MRn; the second byte of the DTR beat is ignored. */
static tiku_hspi_err_t hspi_mr_write(uint8_t mr, uint8_t val) {
    uint8_t data[2] = { val, 0U };
    const hspi_cmd_t cmd = {
        .instruction = CMD_WRITE_REG, .use_address = 1U, .address_24 = 0U,
        .write = 1U, .dqs = 0U, .dummy_cycles = 0U,
        .address = mr, .buf = data, .len = 2U,
    };
    return hspi_cmd(&cmd);
}

static tiku_hspi_err_t hspi_global_reset(void) {
    const hspi_cmd_t cmd = {
        .instruction = CMD_GLOBAL_RESET, .use_address = 1U, .address_24 = 1U,
        .write = 1U, .dqs = 0U, .dummy_cycles = 0U,
        .address = 0U, .buf = NULL, .len = 0U,
    };
    tiku_hspi_err_t rc = hspi_cmd(&cmd);
    tiku_cpu_stm32n6_delay_us(HSPI_RESET_US);
    return rc;
}

static int hspi_mr_readable(uint8_t mr) {
    return mr <= 4U || mr == 8U;
}

static int hspi_mr_writable(uint8_t mr) {
    return mr == 0U || mr == 4U || mr == 8U;
}

/** @brief Port 1 pins at AF9 with pull-ups, as ST's BSP sets them. */
static void hspi_pins(void) {
    static const uint8_t ctrl[] = {
        TIKU_BOARD_HSPI_NCS_PIN, TIKU_BOARD_HSPI_DQS0_PIN,
        TIKU_BOARD_HSPI_DQS1_PIN, TIKU_BOARD_HSPI_CLK_PIN,
    };
    uint32_t pupdr;

    pupdr = TIKU_REG32(STM32N6_GPIO_PUPDR(TIKU_BOARD_HSPI_CTRL_PORT));
    for (size_t i = 0U; i < sizeof(ctrl); i++) {
        tiku_stm32n6_gpio_init_alt(TIKU_BOARD_HSPI_CTRL_PORT, ctrl[i],
                                   TIKU_BOARD_HSPI_AF);
        pupdr &= ~(3UL << (ctrl[i] * 2U));
        pupdr |= 1UL << (ctrl[i] * 2U);
    }
    TIKU_REG32(STM32N6_GPIO_PUPDR(TIKU_BOARD_HSPI_CTRL_PORT)) = pupdr;

    for (uint8_t pin = 0U; pin < 16U; pin++) {
        tiku_stm32n6_gpio_init_alt(TIKU_BOARD_HSPI_DATA_PORT, pin,
                                   TIKU_BOARD_HSPI_AF);
    }
    TIKU_REG32(STM32N6_GPIO_PUPDR(TIKU_BOARD_HSPI_DATA_PORT)) = 0x55555555UL;

    /* Very high speed (OSPEEDR 3) on every XSPI1 pad, as ST's BSP does. */
    for (size_t i = 0U; i < sizeof(ctrl); i++) {
        tiku_stm32n6_gpio_set_speed(TIKU_BOARD_HSPI_CTRL_PORT, ctrl[i], 3U);
    }
    for (uint8_t pin = 0U; pin < 16U; pin++) {
        tiku_stm32n6_gpio_set_speed(TIKU_BOARD_HSPI_DATA_PORT, pin, 3U);
    }
}

/**
 * @brief Give XSPI1 its own kernel clock: IC4 = PLL1 / n at 200 MHz.
 *
 * Needs PLL1 locked on HSI and a rate 200 MHz divides into (6 at 1200 MHz,
 * 8 at 1600 MHz).  IC3, the NOR's, is not touched.  PLL1 is fixed for the boot: the change that reconfigures it refuses
 * to run once this driver is up (tiku_cpu_freq_stm32n6_blocked()); the core
 * rate alone can still change (tiku_cpu_stm32n6_set_core_hz()).
 *
 * @return 1 when XSPI1 now takes IC4, 0 when PLL1 cannot supply it
 */
static int hspi_clock_up(void) {
    tiku_stm32n6_clock_t c;
    unsigned long div;
    uint32_t ic;
    uint32_t ccipr;

    tiku_cpu_stm32n6_clock_probe(&c);
    if (!c.pll1_ready || c.pll1_src != 0U || c.pll1_hz < HSPI_KERNEL_HZ ||
        (c.pll1_hz % HSPI_KERNEL_HZ) != 0UL) {
        return 0;
    }
    div = c.pll1_hz / HSPI_KERNEL_HZ;
    if (div < 1UL || div > 256UL) {
        return 0;
    }

    ic = TIKU_REG32(STM32N6_RCC_ICCFGR(HSPI_IC_INDEX));
    ic &= ~(STM32N6_IC_INT_MSK | STM32N6_IC_SEL_MSK);
    ic |= (STM32N6_IC_SEL_PLL1 << STM32N6_IC_SEL_POS) |
          ((div - 1UL) << STM32N6_IC_INT_POS);
    TIKU_REG32(STM32N6_RCC_ICCFGR(HSPI_IC_INDEX)) = ic;
    TIKU_REG32(STM32N6_RCC_DIVENR) |= (1UL << (HSPI_IC_INDEX - 1U));

    ccipr = TIKU_REG32(STM32N6_RCC_CCIPR6);
    ccipr &= ~STM32N6_CCIPR6_XSPI1SEL_MSK;
    ccipr |= STM32N6_CCIPR6_XSPI1SEL_IC4;
    TIKU_REG32(STM32N6_RCC_CCIPR6) = ccipr;
    return 1;
}

#if TIKU_HSPI_CLOCK_MHZ == 200
/**
 * @brief Write DCR2.PRESCALER (the divider minus one) and wait for the
 *        controller to finish recalibrating its delay line, which a write
 *        triggers.
 *
 * @return 1 when the controller is idle again, 0 on a timeout
 */
static int hspi_set_prescaler(uint32_t prescaler) {
    if (!hspi_wait(STM32N6_XSPI1_SR, STM32N6_XSPI_SR_BUSY, 0, HSPI_SPINS)) {
        return 0;
    }
    TIKU_REG32(STM32N6_XSPI1_DCR2) = STM32N6_XSPI_DCR2_PRESCALER(prescaler);
    __asm__ volatile ("dsb" ::: "memory");
    return hspi_wait(STM32N6_XSPI1_SR, STM32N6_XSPI_SR_BUSY, 0, HSPI_SPINS);
}
#endif

/** @brief Port 1 routed straight to XSPI1 on NCS1 (MUXEN, MODE, O1 clear). */
static int hspi_xspim_ok(void) {
    uint32_t m = TIKU_REG32(STM32N6_XSPIM_CR);
    if ((m & (STM32N6_XSPIM_CR_MUXEN | STM32N6_XSPIM_CR_MODE)) != 0UL) {
        return 0;
    }
    /* With the override off, port 1 follows XSPI1's own CSSEL (NCS1 here). */
    return (m & STM32N6_XSPIM_CR_CSSEL_OVR_EN) == 0UL ||
           (m & STM32N6_XSPIM_CR_CSSEL_OVR_O1) == 0UL;
}

/**
 * @brief Check the part answers: vendor and density from MR1 and MR2, then
 *        the three mode registers init wrote read back as written.
 *
 * Runs at whatever interface clock is set, with the window down.
 */
static tiku_hspi_err_t hspi_verify(void) {
    tiku_hspi_id_t id;
    tiku_hspi_err_t rc = hspi_identity(&id);

    if (rc != TIKU_HSPI_OK) {
        return rc;
    }
#if TIKU_HSPI_FAULT_INJECT == 1
    id.vendor ^= MR1_VENDOR_MSK;
#endif
    if (id.vendor != TIKU_HSPI_VENDOR_APMEMORY ||
        id.density != TIKU_HSPI_DENSITY_256M) {
        return TIKU_HSPI_ERR_ID;
    }
    for (size_t i = 0U; i < sizeof(hspi_mr_cfg) / sizeof(hspi_mr_cfg[0]); i++) {
        uint8_t v = 0U;
        rc = hspi_mr_read(hspi_mr_cfg[i][0], &v);
        if (rc != TIKU_HSPI_OK) {
            return rc;
        }
        if (v != hspi_mr_cfg[i][1]) {
            HSPI_DBG("hspi dbg: MR%u=%02x want %02x\n",
                     (unsigned)hspi_mr_cfg[i][0], (unsigned)v,
                     (unsigned)hspi_mr_cfg[i][1]);
            return TIKU_HSPI_ERR_ID;
        }
    }
    return TIKU_HSPI_OK;
}

/** @brief Controller, pads and device bring-up; leaves the window open. */
static tiku_hspi_err_t hspi_init_hw(void) {
#if TIKU_HSPI_FAULT_INJECT == 3
    return TIKU_HSPI_ERR_STATE;
#endif
    if (!hspi_clock_up()) {
        return TIKU_HSPI_ERR_STATE;
    }

    TIKU_REG32(STM32N6_RCC_AHB5ENR) |= STM32N6_RCC_AHB5ENR_XSPI1;
    TIKU_REG32(STM32N6_RCC_AHB4ENR) |= STM32N6_RCC_AHB4ENR_GPIOO |
                                       STM32N6_RCC_AHB4ENR_GPIOP;
    (void)TIKU_REG32(STM32N6_RCC_AHB5ENR);

    /* XSPI1 alone: a reset of the I/O manager would cut the NOR off. */
    TIKU_REG32(STM32N6_RCC_AHB5RSTSR) = STM32N6_RCC_AHB5RSTSR_XSPI1;
    (void)TIKU_REG32(STM32N6_RCC_AHB5RSTSR);
    TIKU_REG32(STM32N6_RCC_AHB5RSTCR) = STM32N6_RCC_AHB5RSTCR_XSPI1;
    (void)TIKU_REG32(STM32N6_RCC_AHB5RSTCR);
    hspi_mmap = 0U;

    /* VDDIO2 powers ports O and P: monitor, wait for the rail, then declare
     * it valid at 1.8 V (the same sequence as VDDIO3 for the NOR). */
    TIKU_REG32(STM32N6_PWR_SVMCR3) |= STM32N6_PWR_SVMCR3_VDDIO2VMEN;
    if (!hspi_wait(STM32N6_PWR_SVMCR3, STM32N6_PWR_SVMCR3_VDDIO2RDY, 1,
                   HSPI_SPINS)) {
        return TIKU_HSPI_ERR_TIMEOUT;
    }
#if TIKU_HSPI_FAULT_INJECT == 2
    /* The rail is up now, so RDY never clears: a real timeout.  (Polling
     * for 0 before the first wait would pass at once, before the rail.) */
    if (!hspi_wait(STM32N6_PWR_SVMCR3, STM32N6_PWR_SVMCR3_VDDIO2RDY, 0,
                   HSPI_SPINS)) {
        return TIKU_HSPI_ERR_TIMEOUT;
    }
#endif
    TIKU_REG32(STM32N6_PWR_SVMCR3) |= STM32N6_PWR_SVMCR3_VDDIO2SV |
                                      STM32N6_PWR_SVMCR3_VDDIO2VRSEL;

    hspi_pins();

    if (!hspi_xspim_ok()) {
        return TIKU_HSPI_ERR_STATE;
    }

    TIKU_REG32(STM32N6_XSPI1_CR)   = 0UL;            /* NCS1, configure disabled */
    TIKU_REG32(STM32N6_XSPI1_DCR1) =
        STM32N6_XSPI_DCR1_MTYP_APMEM16 |
        HSPI_DEVSIZE |
        ((HSPI_CSHT_CYCLES - 1UL) << STM32N6_XSPI_DCR1_CSHT_POS);
    TIKU_REG32(STM32N6_XSPI1_DCR2) = STM32N6_XSPI_DCR2_PRESCALER(HSPI_PRESCALER_SLOW);
    TIKU_REG32(STM32N6_XSPI1_DCR3) =
        (HSPI_CSBOUND << STM32N6_XSPI_DCR3_CSBOUND_POS) &
        STM32N6_XSPI_DCR3_CSBOUND_MSK;
    TIKU_REG32(STM32N6_XSPI1_DCR4) =
        (uint32_t)HSPI_REFRESH_CYCLES << STM32N6_XSPI_DCR4_REFRESH_POS;
    TIKU_REG32(STM32N6_XSPI1_TCR)  = STM32N6_XSPI_TCR_DHQC;
    TIKU_REG32(STM32N6_XSPI1_CR)   = STM32N6_XSPI_CR_EN;

    hspi_bus_hz = HSPI_KERNEL_HZ / (HSPI_PRESCALER_SLOW + 1UL);

    tiku_hspi_err_t rc = hspi_global_reset();
    if (rc != TIKU_HSPI_OK) {
        return rc;
    }

    /* Latencies first: the reads below assume MR0's latency 7. */
    for (size_t i = 0U; i < sizeof(hspi_mr_cfg) / sizeof(hspi_mr_cfg[0]); i++) {
        rc = hspi_mr_write(hspi_mr_cfg[i][0], hspi_mr_cfg[i][1]);
        if (rc != TIKU_HSPI_OK) {
            return rc;
        }
    }

#if defined(TIKU_HSPI_DEBUG)
    for (uint8_t mr = 0U; mr <= 8U; mr += 2U) {
        uint8_t dbg[2] = { 0U, 0U };
        tiku_hspi_err_t drc = hspi_mr_pair(mr, dbg);
        HSPI_DBG("hspi dbg: MR%u/%u rc=%d raw=%02x %02x\n",
                 (unsigned)mr, (unsigned)mr + 1U, (int)drc,
                 (unsigned)dbg[0], (unsigned)dbg[1]);
    }
#endif

    rc = hspi_verify();
    if (rc != TIKU_HSPI_OK) {
        return rc;
    }

#if TIKU_HSPI_CLOCK_MHZ == 200
    /* ST's order: the registers are set at 50 MHz, then the prescaler drops.
     * If the part does not answer at 200 MHz, go back to 50 and check again;
     * a part that fails there too fails the init as before. */
    if (hspi_set_prescaler(HSPI_PRESCALER_FAST)) {
        hspi_bus_hz = HSPI_KERNEL_HZ / (HSPI_PRESCALER_FAST + 1UL);
        if (hspi_verify() != TIKU_HSPI_OK) {
            hspi_bus_hz = 0UL;
        }
    }
    if (hspi_bus_hz != HSPI_KERNEL_HZ / (HSPI_PRESCALER_FAST + 1UL)) {
        if (!hspi_set_prescaler(HSPI_PRESCALER_SLOW)) {
            return TIKU_HSPI_ERR_TIMEOUT;
        }
        hspi_bus_hz = HSPI_KERNEL_HZ / (HSPI_PRESCALER_SLOW + 1UL);
        rc = hspi_verify();
        if (rc != TIKU_HSPI_OK) {
            return rc;
        }
    }
#endif

    hspi_ready = 1U;
    rc = hspi_mmap_open();
    if (rc != TIKU_HSPI_OK) {
        hspi_ready = 0U;
    }
    return rc;
}

tiku_hspi_err_t tiku_hspi_init(void) {
    if (hspi_ready) {
        return TIKU_HSPI_OK;
    }
    tiku_hspi_err_t rc = hspi_init_hw();

    /* Any line the default (write-through) map cached from the aperture
     * goes before the attributes change. */
    uint32_t primask = hspi_irq_off();
    tiku_stm32n6_dcache_clean_all();
    hspi_cache = (rc == TIKU_HSPI_OK) ? TIKU_HSPI_CACHE_WB
                                      : TIKU_HSPI_CACHE_OFF;
    /* The rest of the XSPI1 aperture has no device behind it, and a read
     * past DEVSIZE can wedge the controller (see HSPI_DEVSIZE).  Device
     * memory there keeps the core's prefetcher and speculation out. */
    int guard = tiku_stm32n6_mpu_region_set(TIKU_MPU_REGION_HSPI_GUARD,
                                            HSPI_GUARD_BASE, HSPI_GUARD_LIMIT,
                                            TIKU_MPU_ATTR_DEVICE, 1);
    if (guard != 0 || hspi_region(hspi_cache_attr(hspi_cache)) != 0) {
        /* No MPU region to give it: the window cannot be made safe. */
        hspi_ready = 0U;
        rc = TIKU_HSPI_ERR_STATE;
    } else {
        tiku_stm32n6_mpu_enable();
        hspi_mpu_on = 1U;
    }
    hspi_irq_restore(primask);
    return rc;
}

tiku_hspi_err_t tiku_hspi_cache_set(tiku_hspi_cache_t mode) {
    if (mode != TIKU_HSPI_CACHE_WB && mode != TIKU_HSPI_CACHE_WT &&
        mode != TIKU_HSPI_CACHE_OFF) {
        return TIKU_HSPI_ERR_ARG;
    }
    if (!hspi_ready || !hspi_mpu_on) {
        return TIKU_HSPI_ERR_STATE;
    }
    uint32_t primask = hspi_irq_off();
    tiku_stm32n6_dcache_clean_all();
    hspi_cache = mode;
    /* A window that is down keeps Device until mmap_enable reopens it. */
    (void)hspi_region(hspi_mmap ? hspi_cache_attr(mode)
                                : TIKU_MPU_ATTR_DEVICE);
    hspi_irq_restore(primask);
    return TIKU_HSPI_OK;
}

tiku_hspi_cache_t tiku_hspi_cache_get(void) {
    return hspi_cache;
}

tiku_hspi_err_t tiku_hspi_read_id(tiku_hspi_id_t *out) {
    if (out == NULL) {
        return TIKU_HSPI_ERR_ARG;
    }
    if (!hspi_ready) {
        return TIKU_HSPI_ERR_STATE;
    }
    return hspi_identity(out);
}

tiku_hspi_err_t tiku_hspi_reg_read(uint8_t mr, uint8_t *out) {
    if (out == NULL || !hspi_mr_readable(mr)) {
        return TIKU_HSPI_ERR_ARG;
    }
    if (!hspi_ready) {
        return TIKU_HSPI_ERR_STATE;
    }
    uint8_t v = 0U;
    tiku_hspi_err_t rc = hspi_mr_read(mr, &v);
    if (rc == TIKU_HSPI_OK) {
        *out = v;
    }
    return rc;
}

tiku_hspi_err_t tiku_hspi_reg_write(uint8_t mr, uint8_t val) {
    if (!hspi_mr_writable(mr)) {
        return TIKU_HSPI_ERR_ARG;
    }
    if (!hspi_ready) {
        return TIKU_HSPI_ERR_STATE;
    }
    return hspi_mr_write(mr, val);
}

tiku_hspi_err_t tiku_hspi_read(uint32_t addr, void *buf, uint32_t len) {
    if (buf == NULL || !hspi_range_ok(addr, len)) {
        return TIKU_HSPI_ERR_ARG;
    }
    if (!hspi_ready) {
        return TIKU_HSPI_ERR_STATE;
    }
    tiku_hspi_err_t rc = hspi_mmap_open();
    if (rc != TIKU_HSPI_OK) {
        return rc;
    }
    const void *src = (const void *)(uintptr_t)(TIKU_HSPI_MMAP_BASE + addr);
    /* Clean and invalidate in one pass: a plain invalidate drops whole lines,
     * and an edge line may hold a direct-pointer user's dirty data. */
    tiku_stm32n6_dcache_clean_invalidate(src, len);
    memcpy(buf, src, len);
    return TIKU_HSPI_OK;
}

tiku_hspi_err_t tiku_hspi_write(uint32_t addr, const void *buf, uint32_t len) {
    if (buf == NULL || !hspi_range_ok(addr, len)) {
        return TIKU_HSPI_ERR_ARG;
    }
    if (!hspi_ready) {
        return TIKU_HSPI_ERR_STATE;
    }
    tiku_hspi_err_t rc = hspi_mmap_open();
    if (rc != TIKU_HSPI_OK) {
        return rc;
    }
    void *dst = (void *)(uintptr_t)(TIKU_HSPI_MMAP_BASE + addr);
    memcpy(dst, buf, len);
    __asm__ volatile ("dsb" ::: "memory");
    /* Push the write-back lines out to the PSRAM, where DMA masters read. */
    tiku_stm32n6_dcache_clean(dst, len);
    __asm__ volatile ("dsb" ::: "memory");
    return TIKU_HSPI_OK;
}

tiku_hspi_err_t tiku_hspi_mmap_enable(void) {
    if (!hspi_ready) {
        return TIKU_HSPI_ERR_STATE;
    }
    if (hspi_mmap) {
        return TIKU_HSPI_OK;
    }
    tiku_hspi_err_t rc = hspi_mmap_open();
    hspi_resume();
    return rc;
}

tiku_hspi_err_t tiku_hspi_mmap_disable(void) {
    if (!hspi_mmap) {
        return TIKU_HSPI_OK;
    }
    uint32_t primask = hspi_mpu_on ? hspi_irq_off() : 0U;
    hspi_quiesce();
    tiku_hspi_err_t rc = hspi_mmap_close();
    if (hspi_mpu_on) {
        hspi_irq_restore(primask);
    }
    return rc;
}

#if TIKU_HSPI_NPU_BYTES
/* Both parts of the NPU slot exist only while the driver is ready, the
 * window is up, and it is cacheable. */
static int hspi_npu_slot_usable(const uintptr_t *base, const size_t *bytes) {
    return base != NULL && bytes != NULL && hspi_ready && hspi_mpu_on &&
           hspi_mmap && hspi_cache != TIKU_HSPI_CACHE_OFF;
}
#endif

int tiku_hspi_npu_slot(uintptr_t *base, size_t *bytes) {
#if TIKU_HSPI_NPU_EXEC_BYTES
    if (!hspi_npu_slot_usable(base, bytes)) {
        return -1;
    }
    *base = TIKU_HSPI_MMAP_BASE + TIKU_HSPI_NPU_ADDR;
    *bytes = TIKU_HSPI_NPU_EXEC_BYTES;
    return 0;
#else
    (void)base;
    (void)bytes;
    return -1;
#endif
}

int tiku_hspi_npu_ext_slot(uintptr_t *base, size_t *bytes) {
#if TIKU_HSPI_NPU_EXT_BYTES
    if (!hspi_npu_slot_usable(base, bytes)) {
        return -1;
    }
    *base = TIKU_HSPI_MMAP_BASE + TIKU_HSPI_NPU_ADDR +
            TIKU_HSPI_NPU_EXEC_BYTES;
    *bytes = TIKU_HSPI_NPU_EXT_BYTES;
    return 0;
#else
    (void)base;
    (void)bytes;
    return -1;
#endif
}

int tiku_hspi_tier_attached(void) {
    const uint8_t *base = NULL;
    tiku_mem_stats_t st;

    if (tiku_tier_span_stats(TIKU_MEM_PSRAM, 0U, &base, &st) != TIKU_MEM_OK) {
        return 0;
    }
    return (base == (const uint8_t *)(TIKU_HSPI_MMAP_BASE + TIKU_HSPI_TIER_ADDR)
            && st.total_bytes == (tiku_mem_arch_size_t)TIKU_HSPI_TIER_BYTES)
           ? 1 : 0;
}

tiku_hspi_err_t tiku_hspi_attach(void) {
    tiku_hspi_err_t rc = tiku_hspi_init();

    if (rc == TIKU_HSPI_OK && !tiku_hspi_tier_attached()) {
        if (tiku_tier_attach_psram(
                (void *)(TIKU_HSPI_MMAP_BASE + TIKU_HSPI_TIER_ADDR),
                (tiku_mem_arch_size_t)TIKU_HSPI_TIER_BYTES) != TIKU_MEM_OK) {
            rc = TIKU_HSPI_ERR_TIER;
        }
    }
    hspi_boot_rc = rc;
    return rc;
}

tiku_hspi_err_t tiku_hspi_boot_status(void) {
    return hspi_boot_rc;
}

unsigned long tiku_hspi_clock_hz(void) {
    return hspi_ready ? hspi_bus_hz : 0UL;
}

int tiku_hspi_ready(void) {
    return hspi_ready ? 1 : 0;
}

uint32_t tiku_hspi_errors(void) {
    return hspi_err_count;
}
