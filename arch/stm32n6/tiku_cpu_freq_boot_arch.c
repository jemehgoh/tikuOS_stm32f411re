/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cpu_freq_boot_arch.c - STM32N6 clock tree: state, measurement, control.
 *
 * Measures the core rate with the DWT cycle counter against LPTIM1, sets it
 * from PLL1 or HSI, and raises the core rail for the 800 MHz overdrive.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stddef.h>

#include <arch/stm32n6/tiku_device_select.h>

#include "tiku_cpu_freq_boot_arch.h"
#include "tiku_cycles_arch.h"
#include "tiku_debug_arch.h"
#include "tiku_gpio_arch.h"
#if (TIKU_DRV_HSPI_ENABLE + 0)
#include "tiku_hspi_arch.h"
#endif
#include "tiku_ospi_arch.h"
#include "tiku_timer_arch.h"
#include "tiku_stm32n6_regs.h"

/* HSIRDY polls before tiku_cpu_boot_stm32n6_init() gives up. */
#define HSI_READY_SPINS     1000000UL

void tiku_cpu_boot_stm32n6_init(void) {
#if (TIKU_BOARD_DEBUG_OPEN + 0)
    /* First, so the PMU may count from the start; see the board header. */
    (void)tiku_stm32n6_debug_open();
#endif

    TIKU_REG32(STM32N6_RCC_CR) |= STM32N6_RCC_CR_HSION;

    unsigned long spins = HSI_READY_SPINS;
    while ((TIKU_REG32(STM32N6_RCC_SR) & STM32N6_RCC_SR_HSIRDY) == 0UL) {
        if (--spins == 0UL) {
            return;
        }
    }
}

/** @brief CPU rate measured against LPTIM1; 0 until measured, and again
 *         after each clock change. */
static unsigned long stm32n6_measured_hz;

/** @brief Delay-loop iterations per millisecond, measured with the rate. */
static unsigned long stm32n6_spin_per_ms;

/**
 * @brief Run @p iters iterations of the delay loop.
 *
 * The cycles per iteration depend on alignment and cache hits;
 * cpu_measure_hz() times the loop against LPTIM1.
 *
 * @param iters  Iterations to run; must not be 0
 */
static void cpu_cal_spin(unsigned long iters) {
    __asm__ volatile (
        "1: subs %0, %0, #1\n"
        "   bne  1b\n"
        : "+r" (iters)
        :
        : "cc");
}

/** @brief Read the LPTIM1 counter until two reads agree; it is asynchronous. */
static uint32_t cpu_lptim_count(void) {
    uint32_t a, b;
    do {
        a = TIKU_REG32(STM32N6_LPTIM_CNT(STM32N6_LPTIM1_BASE));
        b = TIKU_REG32(STM32N6_LPTIM_CNT(STM32N6_LPTIM1_BASE));
    } while (a != b);
    return a;
}

/**
 * @brief Measure the core clock and the delay-loop rate against LPTIM1.
 *
 * Counts DWT core cycles and delay-loop iterations over one window of 2000
 * LPTIM1 counts, and stores the loop rate in stm32n6_spin_per_ms.
 *
 * @return Core rate in Hz, or 0 when LPTIM1 or the cycle counter is unusable
 */
static unsigned long cpu_measure_hz(void) {
    if ((TIKU_REG32(STM32N6_LPTIM_CR(STM32N6_LPTIM1_BASE)) &
         STM32N6_LPTIM_CR_ENABLE) == 0UL) {
        return 0UL;
    }

    /* This can run before tiku_cycles_init(); enabling twice is harmless.
     * A core without CYCCNT reads 0 cycles below, which is handled. */
    (void)tiku_cycles_arch_enable();

    uint32_t start = cpu_lptim_count();
    cpu_cal_spin(20000UL);              /* confirm the counter is advancing */
    if (cpu_lptim_count() == start) {
        return 0UL;
    }

    /* 2000 counts at 500 kHz is 4 ms, inside the 3906-count reload period so
     * at most one wrap can occur. */
    const uint32_t want  = 2000UL;
    const uint32_t chunk = 20000UL;
    unsigned long  iters = 0UL;
    uint32_t elapsed = 0UL;

    start = cpu_lptim_count();
    uint32_t cyc0 = TIKU_REG32(STM32N6_DWT_CYCCNT);

    while (elapsed < want) {
        cpu_cal_spin(chunk);
        iters += chunk;
        uint32_t now = cpu_lptim_count();
        elapsed = (now >= start) ? (now - start)
                                 : (now + TIKU_CLOCK_ARCH_INTERVAL - start);
    }
    uint32_t cycles = TIKU_REG32(STM32N6_DWT_CYCCNT) - cyc0;

    /* Loop rate first: it holds even when the cycle counter is unavailable. */
    stm32n6_spin_per_ms = (unsigned long)(((unsigned long long)iters *
                                           TIKU_STM32N6_LPTIM_HZ)
                                          / ((unsigned long long)elapsed * 1000ULL));
    if (cycles == 0UL) {
        return 0UL;                     /* DWT not counting: no exact rate */
    }
    return (unsigned long)(((unsigned long long)cycles * TIKU_STM32N6_LPTIM_HZ)
                           / elapsed);
}

unsigned long tiku_cpu_stm32n6_clock_get_hz(void) {
    if (stm32n6_measured_hz == 0UL) {
        stm32n6_measured_hz = cpu_measure_hz();
    }
    /* Until LPTIM1 runs, the rate is decoded from the clock tree. */
    if (stm32n6_measured_hz == 0UL) {
        tiku_stm32n6_clock_t p;
        tiku_cpu_stm32n6_clock_probe(&p);
        return p.cpu_hz;
    }
    return stm32n6_measured_hz;
}

unsigned long tiku_cpu_stm32n6_spin_per_ms(void) {
    if (stm32n6_spin_per_ms == 0UL) {
        (void)tiku_cpu_stm32n6_clock_get_hz();      /* measures both */
    }
    return (stm32n6_spin_per_ms != 0UL) ? stm32n6_spin_per_ms
                                        : TIKU_STM32N6_SPIN_ITERS_PER_MS;
}

unsigned long tiku_cpu_stm32n6_smclk_get_hz(void) {
    uint32_t div = (TIKU_REG32(STM32N6_RCC_HSICFGR) & STM32N6_RCC_HSICFGR_DIV_MSK)
                   >> STM32N6_RCC_HSICFGR_DIV_POS;
    return STM32N6_HSI_HZ >> div;
}

int tiku_cpu_stm32n6_clock_has_fault(void) {
    return ((TIKU_REG32(STM32N6_RCC_SR) & STM32N6_RCC_SR_HSIRDY) == 0UL) ? 1 : 0;
}

/*---------------------------------------------------------------------------*/
/* CORE FREQUENCY                                                            */
/*---------------------------------------------------------------------------*/

/* PLL1 runs from HSI with a fixed /4 reference, so the VCO is 16 MHz x N.
 * N=75 gives the 1200 MHz ST ships on this board; N=100 gives 1600 MHz, which
 * IC1 divides by 2 for the 800 MHz overdrive. */
#define PLL_REF_DIV_M       4U
#define PLL_N_NOMINAL       75U      /* 1200 MHz VCO */
#define PLL_N_OVERDRIVE     100U     /* 1600 MHz VCO */
#define PLL_VCO_NOMINAL_MHZ 1200U
#define PLL_OVERDRIVE_MHZ   800U

/* Bus dividers for each VCO.  IC2 gives the 400 MHz system bus at both, and
 * AHB is half of it.  IC6 (the NPU) and IC11 (the NPU RAMs) take these PLL1
 * dividers without TIKU_STM32N6_NPU_CLK_800, or when PLL2 does not lock; they
 * are the original conservative rates.  ST's own nominal-voltage
 * configuration runs both at 800 MHz, so the limit is not 300 MHz. */
#define BUS_IC2_AT_1200     3U       /* 400 MHz */
#define BUS_IC6_AT_1200     4U       /* 300 MHz */
#define BUS_IC11_AT_1200    3U       /* 400 MHz */
#define BUS_IC2_AT_1600     4U       /* 400 MHz */
#define BUS_IC6_AT_1600     6U       /* 267 MHz */
#define BUS_IC11_AT_1600    4U       /* 400 MHz */

/* PLL2, for the NPU and its RAMs: HSI (64 MHz) / 2 = 32 MHz reference times
 * 25 = an 800 MHz VCO with both post-dividers at 1, ST's settings for a PLL
 * at that rate.  IC6 and IC11 then divide by 1.  It is independent of PLL1,
 * so a core-rate change never moves it. */
#define PLL2_REF_DIV_M      2U
#define PLL2_N              25U

/* Polls of a clock status bit before a wait gives up. */
#define CLK_SWITCH_SPINS    1000000UL

/** @brief Wait for a register bit, returning 0 if it never appears. */
static int clk_wait_set(uint32_t reg, uint32_t mask) {
    for (unsigned long spins = CLK_SWITCH_SPINS; spins > 0UL; spins--) {
        if (TIKU_REG32(reg) & mask) {
            return 1;
        }
    }
    return 0;
}

/** @brief Wait for a register bit to clear, returning 0 if it never does. */
static int clk_wait_clear(uint32_t reg, uint32_t mask) {
    for (unsigned long spins = CLK_SWITCH_SPINS; spins > 0UL; spins--) {
        if ((TIKU_REG32(reg) & mask) == 0UL) {
            return 1;
        }
    }
    return 0;
}

/**
 * @brief Point the CPU, and optionally the buses, at a clock source.
 *
 * @param src      One of the STM32N6_CLKSRC_* encodings
 * @param with_sys Non-zero to move the system buses to the same source
 */
static void clk_select_source(uint32_t src, int with_sys) {
    uint32_t cfgr = TIKU_REG32(STM32N6_RCC_CFGR1);
    cfgr &= ~STM32N6_CFGR1_CPUSW_MSK;
    cfgr |= (src << STM32N6_CFGR1_CPUSW_POS);
    if (with_sys) {
        cfgr &= ~STM32N6_CFGR1_SYSSW_MSK;
        cfgr |= (src << STM32N6_CFGR1_SYSSW_POS);
    }
    TIKU_REG32(STM32N6_RCC_CFGR1) = cfgr;

    /* Wait for the switch to be acknowledged in the status field. */
    for (unsigned long spins = CLK_SWITCH_SPINS; spins > 0UL; spins--) {
        uint32_t now = TIKU_REG32(STM32N6_RCC_CFGR1);
        uint32_t cpu_ok = ((now >> STM32N6_CFGR1_CPUSWS_POS) & 3UL) == src;
        uint32_t sys_ok = !with_sys ||
                          (((now >> STM32N6_CFGR1_SYSSWS_POS) & 3UL) == src);
        if (cpu_ok && sys_ok) {
            break;
        }
    }
}

/**
 * @brief Program one IC divider from a chosen PLL and enable it.
 *
 * @param ic   Divider index, 1-based
 * @param sel  STM32N6_IC_SEL_PLL1 .. STM32N6_IC_SEL_PLL4
 * @param div  Division factor, 1 to 256
 */
static void clk_set_ic_src(unsigned ic, uint32_t sel, unsigned div) {
    uint32_t cfg = TIKU_REG32(STM32N6_RCC_ICCFGR(ic));
    cfg &= ~(STM32N6_IC_INT_MSK | STM32N6_IC_SEL_MSK);
    cfg |= (sel << STM32N6_IC_SEL_POS);
    cfg |= (((uint32_t)div - 1UL) << STM32N6_IC_INT_POS);
    TIKU_REG32(STM32N6_RCC_ICCFGR(ic)) = cfg;
    TIKU_REG32(STM32N6_RCC_DIVENR) |= (1UL << (ic - 1U));
}

/** @brief Program one IC divider from PLL1 and enable it. */
static void clk_set_ic(unsigned ic, unsigned div) {
    clk_set_ic_src(ic, STM32N6_IC_SEL_PLL1, div);
}

/* Set when the knob is on but PLL2 did not lock, so IC6 and IC11 stayed on
 * their PLL1 dividers.  Read back by the clock probe. */
static uint8_t npu_clk_fault;

#if TIKU_STM32N6_NPU_CLK_800
/**
 * @brief Start PLL2 at 800 MHz from HSI, unless it already runs that way.
 *
 * Nothing may be using PLL2 while it is reconfigured.  Both callers have the
 * core and the buses parked on HSI, and the only users of PLL2 are IC6 and
 * IC11, which belong to that group.
 *
 * @return 1 when PLL2 is locked at 800 MHz, 0 when it did not lock (it is
 *         then switched off again)
 */
static int clk_pll2_start(void) {
    const uint32_t cfg1_mask = STM32N6_PLL2_DIVM_MSK | STM32N6_PLL2_DIVN_MSK |
                               STM32N6_PLL2_SEL_MSK | STM32N6_PLL2_BYP;
    /* SEL 0 selects HSI and the bypass bit stays clear. */
    const uint32_t cfg1_want = ((uint32_t)PLL2_REF_DIV_M << STM32N6_PLL2_DIVM_POS) |
                               ((uint32_t)PLL2_N << STM32N6_PLL2_DIVN_POS);
    const uint32_t cfg3_mask = STM32N6_PLL2_PDIV1_MSK | STM32N6_PLL2_PDIV2_MSK |
                               STM32N6_PLL2_PDIVEN;
    const uint32_t cfg3_want = (1UL << STM32N6_PLL2_PDIV1_POS) |
                               (1UL << STM32N6_PLL2_PDIV2_POS) |
                               STM32N6_PLL2_PDIVEN;
    uint32_t cfg;

    if ((TIKU_REG32(STM32N6_RCC_CR) & STM32N6_RCC_CR_PLL2ON) != 0UL &&
        (TIKU_REG32(STM32N6_RCC_SR) & STM32N6_RCC_SR_PLL2RDY) != 0UL &&
        (TIKU_REG32(STM32N6_RCC_PLL2CFGR1) & cfg1_mask) == cfg1_want &&
        (TIKU_REG32(STM32N6_RCC_PLL2CFGR2) & 0xFFFFFFUL) == 0UL &&
        (TIKU_REG32(STM32N6_RCC_PLL2CFGR3) & cfg3_mask) == cfg3_want) {
        return 1;
    }

    if ((TIKU_REG32(STM32N6_RCC_CR) & STM32N6_RCC_CR_PLL2ON) != 0UL) {
        TIKU_REG32(STM32N6_RCC_CR) &= ~STM32N6_RCC_CR_PLL2ON;
        if (!clk_wait_clear(STM32N6_RCC_SR, STM32N6_RCC_SR_PLL2RDY)) {
            return 0;
        }
    }

    cfg = TIKU_REG32(STM32N6_RCC_PLL2CFGR1);
    cfg &= ~cfg1_mask;
    cfg |= cfg1_want;
    TIKU_REG32(STM32N6_RCC_PLL2CFGR1) = cfg;
    TIKU_REG32(STM32N6_RCC_PLL2CFGR2) = 0UL;            /* integer mode */
    cfg = TIKU_REG32(STM32N6_RCC_PLL2CFGR3);
    cfg &= ~cfg3_mask;
    cfg |= cfg3_want | STM32N6_PLL2_MODSSDIS;
    TIKU_REG32(STM32N6_RCC_PLL2CFGR3) = cfg;

    TIKU_REG32(STM32N6_RCC_CR) |= STM32N6_RCC_CR_PLL2ON;
    if (!clk_wait_set(STM32N6_RCC_SR, STM32N6_RCC_SR_PLL2RDY)) {
        TIKU_REG32(STM32N6_RCC_CR) &= ~STM32N6_RCC_CR_PLL2ON;
        return 0;
    }
    return 1;
}
#endif /* TIKU_STM32N6_NPU_CLK_800 */

/**
 * @brief Set IC6 (the NPU) and IC11 (the NPU RAMs).
 *
 * With TIKU_STM32N6_NPU_CLK_800 both run from PLL2 at 800 MHz.  If PLL2 does
 * not lock, or without the knob, they divide PLL1 as they always did.  Called
 * while the core and buses are parked on HSI, after PLL1 has locked.
 *
 * @param overdrive  Non-zero when PLL1 runs at 1600 MHz
 */
static void clk_set_npu_ics(int overdrive) {
#if TIKU_STM32N6_NPU_CLK_800
    if (clk_pll2_start()) {
        clk_set_ic_src(6U,  STM32N6_IC_SEL_PLL2, 1U);
        clk_set_ic_src(11U, STM32N6_IC_SEL_PLL2, 1U);
        npu_clk_fault = 0U;
        return;
    }
    npu_clk_fault = 1U;
#endif
    clk_set_ic(6U,  overdrive ? BUS_IC6_AT_1600  : BUS_IC6_AT_1200);
    clk_set_ic(11U, overdrive ? BUS_IC11_AT_1600 : BUS_IC11_AT_1200);
}

/**
 * @brief Move the core supply between the nominal and overdrive rails.
 *
 * The board's SMPS control and the regulator range from PWR must both settle
 * before the core may run above the nominal range.
 *
 * @param high  Non-zero to select overdrive
 */
static void clk_set_voltage(int high) {
    tiku_stm32n6_gpio_init_output(TIKU_BOARD_SMPS_PORT, TIKU_BOARD_SMPS_PIN);
    tiku_stm32n6_gpio_set(TIKU_BOARD_SMPS_PORT, TIKU_BOARD_SMPS_PIN,
                          high ? TIKU_BOARD_SMPS_ON_LEVEL
                               : (TIKU_BOARD_SMPS_ON_LEVEL ? 0U : 1U));

    if (high) {
        TIKU_REG32(STM32N6_PWR_VOSCR) |= STM32N6_PWR_VOSCR_VOS;
    } else {
        TIKU_REG32(STM32N6_PWR_VOSCR) &= ~STM32N6_PWR_VOSCR_VOS;
    }
    (void)clk_wait_set(STM32N6_PWR_VOSCR, STM32N6_PWR_VOSCR_VOSRDY);
}

int tiku_cpu_freq_stm32n6_supported(unsigned int mhz) {
    if (mhz == (STM32N6_HSI_HZ / 1000000UL)) {
        return 1;                                   /* HSI direct */
    }
    if (mhz == PLL_OVERDRIVE_MHZ) {
        return 1;
    }
    return (mhz != 0U && mhz <= 600U &&
            (PLL_VCO_NOMINAL_MHZ % mhz) == 0U) ? 1 : 0;
}

int tiku_cpu_freq_stm32n6_blocked(void) {
#if (TIKU_DRV_HSPI_ENABLE + 0)
    if (tiku_hspi_ready()) {
        return 1;
    }
#endif
    return tiku_ospi_window_held();
}

void tiku_cpu_freq_stm32n6_init(unsigned int mhz) {
    if (!tiku_cpu_freq_stm32n6_supported(mhz)) {
        return;
    }
    if (tiku_cpu_freq_stm32n6_blocked()) {
        return;                 /* an inference is reading the NOR window */
    }

    /* HSI backs every transition, so it must be up before anything moves. */
    TIKU_REG32(STM32N6_RCC_CR) |= STM32N6_RCC_CR_HSION;
    if (!clk_wait_set(STM32N6_RCC_SR, STM32N6_RCC_SR_HSIRDY)) {
        return;
    }

    if (mhz == (STM32N6_HSI_HZ / 1000000UL)) {
        /* Straight to HSI. PLL1 is left running because the buses may still
         * be drawing from it; only the core moves. */
        clk_select_source(STM32N6_CLKSRC_HSI, 0);
        clk_set_voltage(0);
        stm32n6_measured_hz = 0UL;
    stm32n6_spin_per_ms = 0UL;
        return;
    }

    unsigned pll_n   = (mhz == PLL_OVERDRIVE_MHZ) ? PLL_N_OVERDRIVE : PLL_N_NOMINAL;
    unsigned ic1_div = (mhz == PLL_OVERDRIVE_MHZ) ? 2U
                                                  : (PLL_VCO_NOMINAL_MHZ / mhz);
    int overdrive    = (mhz == PLL_OVERDRIVE_MHZ);

    /* Raise the rail before the frequency, and lower it only afterwards. */
    if (overdrive) {
        clk_set_voltage(1);
    }

    /* Park core and buses on HSI: PLL1 cannot be reconfigured while anything
     * is drawing from it. */
    clk_select_source(STM32N6_CLKSRC_HSI, 1);

    TIKU_REG32(STM32N6_RCC_CR) &= ~STM32N6_RCC_CR_PLL1ON;
    (void)clk_wait_clear(STM32N6_RCC_SR, STM32N6_RCC_SR_PLL1RDY);

    uint32_t cfg1 = TIKU_REG32(STM32N6_RCC_PLL1CFGR1);
    cfg1 &= ~(STM32N6_PLL1_DIVN_MSK | STM32N6_PLL1_DIVM_MSK |
              STM32N6_PLL1_SEL_MSK | STM32N6_PLL1_BYP);
    cfg1 |= ((uint32_t)pll_n << STM32N6_PLL1_DIVN_POS);
    cfg1 |= ((uint32_t)PLL_REF_DIV_M << STM32N6_PLL1_DIVM_POS);
    /* PLL1SEL 0 selects HSI, matching the reference divider above. */
    TIKU_REG32(STM32N6_RCC_PLL1CFGR1) = cfg1;
    TIKU_REG32(STM32N6_RCC_PLL1CFGR2) = 0UL;        /* integer mode */

    uint32_t cfg3 = TIKU_REG32(STM32N6_RCC_PLL1CFGR3);
    cfg3 &= ~(STM32N6_PLL1_PDIV1_MSK | STM32N6_PLL1_PDIV2_MSK);
    cfg3 |= (1UL << STM32N6_PLL1_PDIV1_POS) | (1UL << STM32N6_PLL1_PDIV2_POS);
    cfg3 |= STM32N6_PLL1_PDIVEN;
    TIKU_REG32(STM32N6_RCC_PLL1CFGR3) = cfg3;

    TIKU_REG32(STM32N6_RCC_CR) |= STM32N6_RCC_CR_PLL1ON;
    if (!clk_wait_set(STM32N6_RCC_SR, STM32N6_RCC_SR_PLL1RDY)) {
        /* No lock: the core and buses stay on HSI. */
        clk_set_voltage(0);
        stm32n6_measured_hz = 0UL;
    stm32n6_spin_per_ms = 0UL;
        return;
    }

    clk_set_ic(1U, ic1_div);
    clk_set_ic(2U,  overdrive ? BUS_IC2_AT_1600  : BUS_IC2_AT_1200);
    clk_set_npu_ics(overdrive);

    /* AHB at half of SYSCLK and the APB buses undivided, ST's ratios. */
    uint32_t cfgr2 = TIKU_REG32(STM32N6_RCC_CFGR2);
    cfgr2 &= ~(STM32N6_CFGR2_HPRE_MSK | STM32N6_CFGR2_PPRE1_MSK |
               STM32N6_CFGR2_PPRE2_MSK | STM32N6_CFGR2_PPRE4_MSK |
               STM32N6_CFGR2_PPRE5_MSK);
    cfgr2 |= (1UL << STM32N6_CFGR2_HPRE_POS);
    TIKU_REG32(STM32N6_RCC_CFGR2) = cfgr2;

    clk_select_source(STM32N6_CLKSRC_IC, 1);

    if (!overdrive) {
        clk_set_voltage(0);
    }
    stm32n6_measured_hz = 0UL;
    stm32n6_spin_per_ms = 0UL;      /* re-measure against the new rate */
}

int tiku_cpu_stm32n6_boot_rate_supported(unsigned long hz) {
    static unsigned long boot_pll, boot_ceiling;
    static int captured;
    if (!captured) {
        tiku_stm32n6_clock_t p;
        tiku_cpu_stm32n6_clock_probe(&p);
        /* Captured once, at the first call during boot preference handling,
         * so the rates offered after a shell clock change are the ones the
         * next boot can set. */
        if (p.pll1_ready && p.pll1_src == 0 && p.pll1_frac == 0) {
            boot_pll = p.pll1_hz;
            boot_ceiling = p.vos_high ? 800000000UL : 600000000UL;
        }
        captured = 1;
    }
    return hz >= 100000000UL && hz <= boot_ceiling && boot_pll >= hz
        && boot_pll % hz == 0 && boot_pll / hz <= 256UL;
}

/**
 * @brief Move the core to @p hz by rewriting IC1 alone.
 *
 * Parks the core on HSI, sets the IC1 divider (@p hz of 64 MHz leaves it on
 * HSI), and switches back.  PLL1, the bus clocks, the XSPI clocks and the core
 * voltage do not change.  The cached rates are cleared either way.
 *
 * @return 0 on success, TIKU_STM32N6_FREQ_IO when the park did not take
 */
static int clk_core_divide(unsigned long hz, const tiku_stm32n6_clock_t *p) {
    unsigned long div;
    clk_select_source(STM32N6_CLKSRC_HSI, 0);
    stm32n6_measured_hz = 0UL;
    stm32n6_spin_per_ms = 0UL;
    if (((TIKU_REG32(STM32N6_RCC_CFGR1) >> STM32N6_CFGR1_CPUSWS_POS) & 3UL)
        != STM32N6_CLKSRC_HSI) {
        /* The park did not take and the core's source is unknown: IC1 is
         * left alone. */
        return TIKU_STM32N6_FREQ_IO;
    }
    if (hz == STM32N6_HSI_HZ) {
        return 0;                       /* stay on HSI; the rates read 0 */
    }
    div = (hz != 0UL) ? p->pll1_hz / hz : 0UL;
    /* IC1 holds dividers 1 to 256; any other value leaves IC1 as it is. */
    if (div >= 1UL && div <= 256UL) {
        TIKU_REG32(STM32N6_RCC_DIVENR) &= ~1UL;
        clk_set_ic(1U, (unsigned int)div);
    }
    clk_select_source(STM32N6_CLKSRC_IC, 0);
    stm32n6_measured_hz = 0UL;          /* measure again at the new rate */
    stm32n6_spin_per_ms = 0UL;
    return 0;
}

void tiku_cpu_stm32n6_boot_divide(unsigned long hz) {
    tiku_stm32n6_clock_t p;
    if (!tiku_cpu_stm32n6_boot_rate_supported(hz)) return;
    tiku_cpu_stm32n6_clock_probe(&p);
    /* Runs after the NOR mirror is restored, with the XSPI window still
     * mapped: only the core is parked on HSI, and PLL1 and the buses do not
     * change. */
    (void)clk_core_divide(hz, &p);
}

int tiku_cpu_stm32n6_set_core_hz(unsigned long hz) {
    tiku_stm32n6_clock_t p;
    uint32_t primask;
    int rc;

    if (hz != STM32N6_HSI_HZ && !tiku_cpu_stm32n6_boot_rate_supported(hz)) {
        return TIKU_STM32N6_FREQ_INVAL;
    }
    tiku_cpu_stm32n6_clock_probe(&p);
    if (hz != STM32N6_HSI_HZ && !p.pll1_ready) {
        return TIKU_STM32N6_FREQ_INVAL;
    }

    /* Masked, so the microseconds the core spends on HSI are not stretched by
     * an ISR, and so no inference can take the NOR window between the check
     * and the switch (tiku_npu_run() holds it from thread context). */
    __asm__ volatile ("mrs %0, primask\n\tcpsid i" : "=r" (primask) : : "memory");
    if (tiku_ospi_window_held()) {
        rc = TIKU_STM32N6_FREQ_BUSY;
    } else {
        rc = clk_core_divide(hz, &p);
    }
    __asm__ volatile ("msr primask, %0" : : "r" (primask) : "memory");
    return rc;
}

/**
 * @brief Output rate of PLL @p n (1 to 4) in Hz, decoded from RCC.
 *
 * @return 0 when the PLL is not locked, is not sourced from HSI, or runs in
 *         fractional mode (those are not decoded)
 */
static unsigned long clk_pll_out_hz(unsigned n) {
    uint32_t base = STM32N6_RCC_PLL1CFGR1 + (uint32_t)(n - 1U) * 0x10UL;
    uint32_t c1 = TIKU_REG32(base);
    uint32_t c2 = TIKU_REG32(base + 0x4U);
    uint32_t c3 = TIKU_REG32(base + 0x8U);
    unsigned long m = (c1 >> STM32N6_PLL1_DIVM_POS) & 0x3FUL;
    unsigned long mul = (c1 >> STM32N6_PLL1_DIVN_POS) & 0xFFFUL;
    unsigned long p1 = (c3 >> STM32N6_PLL1_PDIV1_POS) & 7UL;
    unsigned long p2 = (c3 >> STM32N6_PLL1_PDIV2_POS) & 7UL;

    if ((TIKU_REG32(STM32N6_RCC_SR) & (1UL << (7U + n))) == 0UL ||
        ((c1 >> STM32N6_PLL1_SEL_POS) & 7UL) != 0UL ||
        (c1 & STM32N6_PLL1_BYP) != 0UL || (c2 & 0xFFFFFFUL) != 0UL ||
        m == 0UL) {
        return 0UL;
    }
    return ((tiku_cpu_stm32n6_smclk_get_hz() / m) * mul) /
           ((p1 ? p1 : 1UL) * (p2 ? p2 : 1UL));
}

/** @brief Read IC @p ic: its PLL (0 to 3), divider and output rate. */
static void clk_read_ic(unsigned ic, uint8_t *sel, uint16_t *div,
                        unsigned long *hz) {
    uint32_t cfg = TIKU_REG32(STM32N6_RCC_ICCFGR(ic));
    unsigned s = (unsigned)((cfg & STM32N6_IC_SEL_MSK) >> STM32N6_IC_SEL_POS);
    unsigned d = (unsigned)(((cfg & STM32N6_IC_INT_MSK) >> STM32N6_IC_INT_POS) + 1UL);

    *sel = (uint8_t)s;
    *div = (uint16_t)d;
    *hz = clk_pll_out_hz(s + 1U) / d;
}

void tiku_cpu_stm32n6_clock_probe(tiku_stm32n6_clock_t *out) {
    if (out == NULL) {
        return;
    }
    uint32_t cfgr1 = TIKU_REG32(STM32N6_RCC_CFGR1);
    uint32_t cfgr2 = TIKU_REG32(STM32N6_RCC_CFGR2);
    uint32_t p1    = TIKU_REG32(STM32N6_RCC_PLL1CFGR1);
    uint32_t p3    = TIKU_REG32(STM32N6_RCC_PLL1CFGR3);

    out->cpu_src    = (uint8_t)((cfgr1 >> STM32N6_CFGR1_CPUSWS_POS) & 3UL);
    out->sys_src    = (uint8_t)((cfgr1 >> STM32N6_CFGR1_SYSSWS_POS) & 3UL);
    out->pll1_on    = (TIKU_REG32(STM32N6_RCC_CR) & STM32N6_RCC_CR_PLL1ON) ? 1U : 0U;
    out->pll1_ready = (TIKU_REG32(STM32N6_RCC_SR) & STM32N6_RCC_SR_PLL1RDY) ? 1U : 0U;
    out->pll1_src   = (uint8_t)((p1 >> STM32N6_PLL1_SEL_POS) & 7UL);
    out->pll1_m     = (uint16_t)((p1 >> STM32N6_PLL1_DIVM_POS) & 0x3FUL);
    out->pll1_n     = (uint16_t)((p1 >> STM32N6_PLL1_DIVN_POS) & 0xFFFUL);
    out->pll1_frac  = TIKU_REG32(STM32N6_RCC_PLL1CFGR2) & 0xFFFFFFUL;
    out->pll1_p1    = (uint8_t)((p3 >> STM32N6_PLL1_PDIV1_POS) & 7UL);
    out->pll1_p2    = (uint8_t)((p3 >> STM32N6_PLL1_PDIV2_POS) & 7UL);
    out->vos_high   = (TIKU_REG32(STM32N6_PWR_VOSCR) & STM32N6_PWR_VOSCR_VOS) ? 1U : 0U;
    out->ic1_sel    = (uint8_t)((TIKU_REG32(STM32N6_RCC_ICCFGR(1)) >> STM32N6_IC_SEL_POS) & 3UL);
    out->ic1_div    = (uint16_t)(((TIKU_REG32(STM32N6_RCC_ICCFGR(1)) >> STM32N6_IC_INT_POS)
                                  & 0xFFUL) + 1UL);
    out->ic2_div    = (uint16_t)(((TIKU_REG32(STM32N6_RCC_ICCFGR(2)) >> STM32N6_IC_INT_POS)
                                  & 0xFFUL) + 1UL);
    out->ahb_div    = 1UL << ((cfgr2 >> STM32N6_CFGR2_HPRE_POS) & 7UL);

    /* The reference is the PLL1 source divided by M.  Only an HSI source is
     * decoded; any other reports pll1_hz 0. */
    unsigned long ref = (out->pll1_src == 0U && out->pll1_m != 0U)
                        ? (tiku_cpu_stm32n6_smclk_get_hz() / out->pll1_m) : 0UL;
    unsigned long post = (unsigned long)(out->pll1_p1 ? out->pll1_p1 : 1U) *
                         (unsigned long)(out->pll1_p2 ? out->pll1_p2 : 1U);
    out->pll1_hz = (ref * out->pll1_n) / post;

    switch (out->cpu_src) {
    case 0:  out->cpu_hz = tiku_cpu_stm32n6_smclk_get_hz(); break;
    case 3:  out->cpu_hz = (out->ic1_div != 0U) ? (out->pll1_hz / out->ic1_div) : 0UL; break;
    default: out->cpu_hz = 0UL; break;   /* MSI/HSE rates are not tracked */
    }

    /* PLL2 and the dividers that feed the NPU and the external memories. */
    uint32_t q1 = TIKU_REG32(STM32N6_RCC_PLL2CFGR1);
    uint32_t q3 = TIKU_REG32(STM32N6_RCC_PLL2CFGR3);
    uint32_t ccipr6 = TIKU_REG32(STM32N6_RCC_CCIPR6);
    unsigned long hz3;

    out->pll2_on    = (TIKU_REG32(STM32N6_RCC_CR) & STM32N6_RCC_CR_PLL2ON) ? 1U : 0U;
    out->pll2_ready = (TIKU_REG32(STM32N6_RCC_SR) & STM32N6_RCC_SR_PLL2RDY) ? 1U : 0U;
    out->pll2_src   = (uint8_t)((q1 >> STM32N6_PLL2_SEL_POS) & 7UL);
    out->pll2_m     = (uint16_t)((q1 >> STM32N6_PLL2_DIVM_POS) & 0x3FUL);
    out->pll2_n     = (uint16_t)((q1 >> STM32N6_PLL2_DIVN_POS) & 0xFFFUL);
    out->pll2_frac  = TIKU_REG32(STM32N6_RCC_PLL2CFGR2) & 0xFFFFFFUL;
    out->pll2_p1    = (uint8_t)((q3 >> STM32N6_PLL2_PDIV1_POS) & 7UL);
    out->pll2_p2    = (uint8_t)((q3 >> STM32N6_PLL2_PDIV2_POS) & 7UL);
    out->pll2_hz    = clk_pll_out_hz(2U);

    unsigned long hz4;

    clk_read_ic(3U,  &out->ic3_sel,  &out->ic3_div,  &hz3);
    clk_read_ic(4U,  &out->ic4_sel,  &out->ic4_div,  &hz4);
    clk_read_ic(6U,  &out->ic6_sel,  &out->ic6_div,  &out->npu_hz);
    clk_read_ic(11U, &out->ic11_sel, &out->ic11_div, &out->npuram_hz);
    out->xspi_hz = hz3;
    out->xspi1_on_ic3 = ((ccipr6 & STM32N6_CCIPR6_XSPI1SEL_MSK) ==
                         STM32N6_CCIPR6_XSPI1SEL_IC3) ? 1U : 0U;
    out->xspi1_on_ic4 = ((ccipr6 & STM32N6_CCIPR6_XSPI1SEL_MSK) ==
                         STM32N6_CCIPR6_XSPI1SEL_IC4) ? 1U : 0U;
    out->xspi1_hz = out->xspi1_on_ic4 ? hz4 : (out->xspi1_on_ic3 ? hz3 : 0UL);
    out->xspi2_on_ic3 = ((ccipr6 & STM32N6_CCIPR6_XSPI2SEL_MSK) ==
                         STM32N6_CCIPR6_XSPI2SEL_IC3) ? 1U : 0U;
    out->npu_clk_fault = npu_clk_fault;
}
