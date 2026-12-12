/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_cpu_freq_boot_arch.h - STM32N6 clock tree: state, measurement, control.
 *
 * PLL1 feeds IC1 for the core and IC2 for the system bus, so the core rate
 * changes on its own while the bus stays at ST's rate.  IC6 (the NPU) and
 * IC11 (the NPU RAMs) come from PLL2 at 800 MHz with
 * TIKU_STM32N6_NPU_CLK_800, from PLL1 otherwise.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_STM32N6_CPU_FREQ_BOOT_ARCH_H_
#define TIKU_STM32N6_CPU_FREQ_BOOT_ARCH_H_

/**
 * @brief 1 runs the NPU (IC6) and the NPU RAMs (IC11) at ST's nominal-voltage
 *        800 MHz from PLL2; 0 divides both from PLL1 (300 and 400 MHz).
 *
 * The Makefile defaults it to 1 for a build with the NPU and 0 without.  PLL2
 * runs from HSI, divided by 2 and multiplied by 25, and is started on every
 * clock configuration, once.  If it does not lock, IC6 and IC11 fall back to
 * the PLL1 dividers and tiku_stm32n6_clock_t.npu_clk_fault reads 1.
 */
#ifndef TIKU_STM32N6_NPU_CLK_800
#define TIKU_STM32N6_NPU_CLK_800 0
#endif

/**
 * @brief Core rate the delay loops assume until the spin rate is measured.
 *
 * Boot sets MAIN_CPU_FREQ in tiku_cpu_freq_init(), the first thing it does,
 * before any delay that matters, so this follows it: the Makefile passes both
 * from TIKU_STM32N6_CPU_MHZ (default 150, the boot ROM's hand-over rate with
 * PLL1 1200 MHz over an IC1 divider of 8).
 */
#ifndef TIKU_STM32N6_CPU_HZ
#define TIKU_STM32N6_CPU_HZ     150000000UL
#endif

/** @brief Spin iterations per millisecond before the first measurement. */
#ifndef TIKU_STM32N6_SPIN_ITERS_PER_MS
#define TIKU_STM32N6_SPIN_ITERS_PER_MS  (TIKU_STM32N6_CPU_HZ / 1000UL)
#endif

/**
 * @brief Turn HSI on and wait for it to be ready.
 *
 * The bus clock tree is left as the boot ROM configured it.
 *
 * @note Returns after 1000000 polls without HSIRDY; then
 *       tiku_cpu_stm32n6_clock_has_fault() returns 1.
 */
void tiku_cpu_boot_stm32n6_init(void);

/**
 * @brief CPU clock rate in Hz, measured against LPTIM1.
 *
 * Measured once per clock configuration after the tick starts; before that
 * the rate is decoded from the RCC clock tree.
 *
 * @return Measured rate, or the clock-tree rate until LPTIM1 runs
 */
unsigned long tiku_cpu_stm32n6_clock_get_hz(void);

/**
 * @brief Peripheral clock rate in Hz.
 *
 * @return HSI after HSIDIV, in Hz
 */
unsigned long tiku_cpu_stm32n6_smclk_get_hz(void);

/**
 * @brief Delay-loop iterations per millisecond, measured on this core.
 *
 * @return Measured loop rate, or TIKU_STM32N6_SPIN_ITERS_PER_MS before the
 *         first measurement
 */
unsigned long tiku_cpu_stm32n6_spin_per_ms(void);

/**
 * @brief Report whether HSI, the clock of the tick and the console, is off.
 *
 * @return 1 when HSI is not ready, 0 when the clock is usable
 */
int tiku_cpu_stm32n6_clock_has_fault(void);

/*---------------------------------------------------------------------------*/
/* CORE FREQUENCY                                                            */
/*---------------------------------------------------------------------------*/

#include <stdint.h>

/** @brief Live clock-tree state, as read back from RCC and PWR. */
typedef struct {
    uint8_t       cpu_src;      /**< CPUSWS: 0 HSI, 1 MSI, 2 HSE, 3 IC1 */
    uint8_t       sys_src;      /**< SYSSWS, same encoding */
    uint8_t       pll1_on;      /**< PLL1 enabled */
    uint8_t       pll1_ready;   /**< PLL1 locked */
    uint8_t       pll1_src;     /**< PLL1SEL: 0 HSI, 1 MSI, 2 HSE */
    uint8_t       pll1_p1;      /**< PLL1 post-divider 1 */
    uint8_t       pll1_p2;      /**< PLL1 post-divider 2 */
    uint8_t       vos_high;     /**< VOS range 0 (high frequency) selected */
    uint16_t      pll1_m;       /**< PLL1 reference pre-divider */
    uint16_t      pll1_n;       /**< PLL1 multiplier */
    uint32_t      pll1_frac;    /**< PLL1 fractional multiplier */
    uint16_t      ic1_div;      /**< CPU divider */
    uint16_t      ic2_div;      /**< bus divider */
    uint8_t       ic1_sel;      /**< which PLL feeds IC1 */
    unsigned long pll1_hz;      /**< PLL1 output, computed */
    unsigned long cpu_hz;       /**< CPU rate implied by the tree, computed */
    unsigned long ahb_div;      /**< AHB prescaler, as a divisor */

    /* PLL2, which supplies the NPU and its RAMs when the knob
     * TIKU_STM32N6_NPU_CLK_800 is on. */
    uint8_t       pll2_on;      /**< PLL2 enabled */
    uint8_t       pll2_ready;   /**< PLL2 locked */
    uint8_t       pll2_src;     /**< PLL2SEL: 0 HSI, 1 MSI, 2 HSE */
    uint8_t       pll2_p1;      /**< PLL2 post-divider 1 */
    uint8_t       pll2_p2;      /**< PLL2 post-divider 2 */
    uint16_t      pll2_m;       /**< PLL2 reference pre-divider */
    uint16_t      pll2_n;       /**< PLL2 multiplier */
    uint32_t      pll2_frac;    /**< PLL2 fractional multiplier */
    unsigned long pll2_hz;      /**< PLL2 output; 0 when not locked */

    /* The dividers behind the system buses, the NPU and the external
     * memories.  *_sel is the feeding PLL minus one (0 PLL1 .. 3 PLL4) and
     * *_div the division factor. */
    uint8_t       ic3_sel;      /**< IC3, the XSPI1/XSPI2 kernel clock */
    uint8_t       ic6_sel;      /**< IC6, the NPU */
    uint8_t       ic11_sel;     /**< IC11, AXISRAM3-6 (the NPU RAMs) */
    uint16_t      ic3_div;
    uint16_t      ic6_div;
    uint16_t      ic11_div;
    uint8_t       xspi1_on_ic3; /**< XSPI1 kernel clock is IC3 */
    uint8_t       xspi1_on_ic4; /**< XSPI1 kernel clock is IC4 */
    uint8_t       xspi2_on_ic3; /**< XSPI2 kernel clock is IC3 */
    uint8_t       ic4_sel;      /**< IC4, XSPI1's own kernel clock (PSRAM) */
    uint16_t      ic4_div;
    uint8_t       npu_clk_fault;/**< knob on, but PLL2 did not lock */
    unsigned long npu_hz;       /**< NPU clock (IC6), 0 if its PLL is down */
    unsigned long npuram_hz;    /**< NPU RAM clock (IC11), same rule */
    unsigned long xspi_hz;      /**< IC3, the NOR's kernel clock; the bus runs
                                     at this divided by the XSPI prescaler,
                                     which the probe does not read */
    unsigned long xspi1_hz;     /**< XSPI1's kernel clock (IC4 or IC3), the
                                     PSRAM's; 0 if neither feeds it */
} tiku_stm32n6_clock_t;

/**
 * @brief Read the live clock tree.
 *
 * @param out  Receives the current configuration; NULL is ignored
 */
void tiku_cpu_stm32n6_clock_probe(tiku_stm32n6_clock_t *out);

/**
 * @brief Set the core frequency.
 *
 * Accepts 64 (the core on HSI directly), any exact divisor of 1200 up to 600,
 * and 800, which also raises the core rail through the board's SMPS.
 *
 * @param mhz  Requested core frequency in MHz
 * @note Makes no change for an unsupported rate or when HSI does not start;
 *       when PLL1 does not lock, the core and buses stay on HSI.
 * @note Makes no change while tiku_cpu_freq_stm32n6_blocked() is 1: the change
 *       parks the buses on HSI and stops PLL1, which feeds the NOR clock
 *       (IC3) and the PSRAM clock (IC4).  The NPU's weights and an XIP
 *       model's code are read through the NOR window during an inference.
 *       Boot runs before any inference and before the PSRAM is up, so it is
 *       never refused.
 */
void tiku_cpu_freq_stm32n6_init(unsigned int mhz);

/**
 * @brief Report whether a clock change would pull a clock out from under a
 *        user of PLL1.
 *
 * True while the NOR window is held, which tiku_npu_run() does from the
 * submission to its completion (or abort), and once the PSRAM driver is up:
 * XSPI1 and XSPI2 take their kernel clocks from PLL1, the PSRAM at 200 MHz
 * recalibrates its delay line only when its prescaler is written, and the
 * frame buffers, the NPU's working RAM and the allocator's PSRAM tier live
 * behind it.  This guards tiku_cpu_freq_stm32n6_init(), which reconfigures
 * PLL1.  A change of the core rate alone does not need it: use
 * tiku_cpu_stm32n6_set_core_hz().  Thread context only.
 *
 * @return 1 while a clock change would be refused, 0 otherwise
 */
int tiku_cpu_freq_stm32n6_blocked(void);

/**
 * @brief Report whether a frequency is one this port can select.
 *
 * @param mhz  Frequency in MHz
 * @return 1 when supported, 0 otherwise
 */
int tiku_cpu_freq_stm32n6_supported(unsigned int mhz);

/**
 * @brief Report whether @p hz can be set at boot by changing IC1 alone.
 *
 * The first call captures the PLL1 rate and voltage range.  A rate qualifies
 * from 100 MHz to 600 MHz (800 MHz with VOS high) when it divides that PLL1
 * rate by a whole number up to 256.
 *
 * @param hz  Core rate in Hz
 * @return 1 when the rate qualifies, 0 otherwise
 * @note Nothing qualifies when PLL1 was unlocked, fed by MSI or HSE, or
 *       fractional at the first call.
 */
int tiku_cpu_stm32n6_boot_rate_supported(unsigned long hz);

/**
 * @brief Set the core rate at boot by changing the IC1 divider alone.
 *
 * PLL1, the bus clocks, the XSPI clock and the core voltage do not change.
 *
 * @param hz  Core rate in Hz
 * @note Does nothing unless tiku_cpu_stm32n6_boot_rate_supported() accepts
 *       @p hz.
 */
void tiku_cpu_stm32n6_boot_divide(unsigned long hz);

/** @name tiku_cpu_stm32n6_set_core_hz() results */
/**@{*/
#define TIKU_STM32N6_FREQ_BUSY   (-1)   /**< the NOR window is held */
#define TIKU_STM32N6_FREQ_INVAL  (-2)   /**< a rate IC1 alone cannot make */
#define TIKU_STM32N6_FREQ_IO     (-3)   /**< the core would not park on HSI */
/**@}*/

/**
 * @brief Set the core rate at run time by changing IC1 alone.
 *
 * Works with the PSRAM up: PLL1, IC2 to IC4, PLL2, the NPU clocks and the core
 * voltage do not change, and the core spends a few microseconds on HSI with
 * interrupts masked.  Accepts 64 MHz (the core on HSI) and the rates
 * tiku_cpu_stm32n6_boot_rate_supported() accepts.  The measured rate is
 * recalibrated on the next read.  The change lasts until reset; the boot rate
 * is the saved preference or MAIN_CPU_FREQ.  Thread context only.
 *
 * @param hz  Core rate in Hz
 * @return 0 on success; TIKU_STM32N6_FREQ_INVAL for an unsupported rate;
 *         TIKU_STM32N6_FREQ_BUSY while the NOR window is held (an inference
 *         is running); TIKU_STM32N6_FREQ_IO if the core did not park on HSI
 *         (the clock source is then unknown)
 */
int tiku_cpu_stm32n6_set_core_hz(unsigned long hz);

#endif /* TIKU_STM32N6_CPU_FREQ_BOOT_ARCH_H_ */
