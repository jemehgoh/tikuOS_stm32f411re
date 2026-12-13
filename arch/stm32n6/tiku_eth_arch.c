/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Jeremy Goh
 *
 * tiku_eth_arch.c - STM32N6570-DK Ethernet (ETH1, RGMII) MAC and PHY access.
 *
 * Interface select, clocks, pins and pad settings follow ST's STM32Cube_FW_N6
 * 1.4.0 DK Ethernet example (HAL_ETH_MspInit, HAL_ETH_Init) and its RTL8211
 * component driver.  The RGMII pad delays are left at their reset values, as
 * that example does; the PHY adds the clock delays.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#if !defined(TIKU_BOARD_STM32N6570_DK)
#error "tiku_eth_arch: ETH1 is wired to an RJ45 connector on the STM32N6570-DK only"
#endif
#if !(TIKU_DRV_ETH_ENABLE + 0)
#error "tiku_eth_arch: build with TIKU_DRV_ETH_ENABLE=1"
#endif

#include <stddef.h>

#include "tiku_eth_arch.h"
#include "tiku_cache_arch.h"
#include "tiku_cpu_common.h"
#include "tiku_cpu_freq_boot_arch.h"
#include "tiku_cycles_arch.h"
#include "tiku_gpio_arch.h"
#include "tiku_mpu_arch.h"
#include "tiku_stm32n6_regs.h"

/*---------------------------------------------------------------------------*/
/* PRIVATE DEFINITIONS                                                       */
/*---------------------------------------------------------------------------*/

#define ETH_REG(off)        TIKU_REG32(STM32N6_ETH1_BASE_S + (off))

#define ETH_MDIO_SPINS      200000UL    /* polls of MACMDIOAR.GB */
#define ETH_SWRESET_MS      500UL
#define ETH_PHY_RESET_MS    500UL
#define ETH_PHY_SETTLE_MS   100UL
#define ETH_PHY_ADDR_NONE   0xFFU

/* Generic IEEE 802.3 PHY registers. */
#define PHY_BMCR            0U
#define PHY_BMSR            1U
#define PHY_ID1             2U
#define PHY_ID2             3U
#define PHY_ANAR            4U
#define PHY_ANLPAR          5U
#define PHY_GBCR            9U
#define PHY_GBSR            10U
#define PHY_MACR            13U         /* MMD access control */
#define PHY_MAADR           14U         /* MMD access address / data */
#define PHY_PAGSR           31U         /* RTL8211F page select */

#define BMCR_RESET          0x8000U
#define BMCR_AN_EN          0x1000U
#define BMCR_RESTART_AN     0x0200U
#define BMSR_AN_COMPLETE    0x0020U
#define BMSR_LINK           0x0004U
#define ANAR_100FD          0x0100U
#define ANAR_100HD          0x0080U
#define ANAR_10FD           0x0040U
#define GBCR_1000FD         0x0200U
#define GBSR_LP_1000FD      0x0800U

/* RTL8211F: identity, the page holding its status register, and the EEE
 * switch.  The EEE sequence is ST's component driver's. */
#define RTL8211F_OUI        0x732UL
#define RTL8211F_MODEL      0x11U
#define RTL8211F_PAGE_STATUS 0xA43U
#define RTL8211F_PHYSR1     26U
#define RTL8211F_PHYSR1_1000 0x0020U
#define RTL8211F_PHYSR1_100  0x0010U
#define RTL8211F_PHYSR1_FULL 0x0008U

typedef struct {
    uint8_t port;
    uint8_t pin;
    uint8_t af;
    uint8_t speed;      /* OSPEEDR: 1 medium, 3 very high */
    uint8_t pullup;
} eth_pin_t;

/* DK wiring (UM3300 Table 24).  Every pad is AF11 except PF0, the 125 MHz
 * transmit clock output, which is AF12 and medium speed. */
static const eth_pin_t eth_pins[] = {
    { STM32N6_GPIO_PORT_D, 1U,  11U, 3U, 0U },  /* MDC */
    { STM32N6_GPIO_PORT_D, 12U, 11U, 3U, 0U },  /* MDIO */
    { STM32N6_GPIO_PORT_D, 3U,  11U, 3U, 0U },  /* PHY_INTN */
    { STM32N6_GPIO_PORT_F, 10U, 11U, 3U, 1U },  /* RX_CTL */
    { STM32N6_GPIO_PORT_F, 7U,  11U, 3U, 1U },  /* RX_CLK */
    { STM32N6_GPIO_PORT_F, 5U,  11U, 3U, 1U },  /* CLK */
    { STM32N6_GPIO_PORT_F, 15U, 11U, 3U, 1U },  /* RXD1 */
    { STM32N6_GPIO_PORT_F, 14U, 11U, 3U, 1U },  /* RXD0 */
    { STM32N6_GPIO_PORT_F, 8U,  11U, 3U, 1U },  /* RXD2 */
    { STM32N6_GPIO_PORT_F, 2U,  11U, 3U, 1U },  /* CLK125 */
    { STM32N6_GPIO_PORT_F, 9U,  11U, 3U, 1U },  /* RXD3 */
    { STM32N6_GPIO_PORT_F, 11U, 11U, 3U, 1U },  /* TX_CTL */
    { STM32N6_GPIO_PORT_F, 13U, 11U, 3U, 1U },  /* TXD1 */
    { STM32N6_GPIO_PORT_F, 12U, 11U, 3U, 1U },  /* TXD0 */
    { STM32N6_GPIO_PORT_G, 4U,  11U, 3U, 1U },  /* TXD3 */
    { STM32N6_GPIO_PORT_G, 3U,  11U, 3U, 1U },  /* TXD2 */
    { STM32N6_GPIO_PORT_F, 0U,  12U, 1U, 1U },  /* GTX_CLK */
};

/*---------------------------------------------------------------------------*/
/* PRIVATE STATE                                                             */
/*---------------------------------------------------------------------------*/

static uint8_t eth_ready;                       /* init completed */
static uint8_t eth_link_applied;                /* MAC speed and duplex set */
static uint8_t eth_tx_started;
static uint8_t eth_dma_nc;                      /* ring memory is non-cacheable */
static uint8_t eth_tx_idx;
static uint8_t eth_rx_started;
static uint8_t eth_ptp_on;
static tiku_eth_tx_stamp_t eth_last_tx_stamp;
static tiku_eth_rx_stamp_t eth_last_rx_stamp;
static uint8_t eth_rx_idx;
static uint32_t eth_rx_errors;
static uint32_t eth_last_desc3;
static uint8_t eth_phy_addr = ETH_PHY_ADDR_NONE;
static uint8_t eth_phy_rtl8211f;

/*---------------------------------------------------------------------------*/
/* HELPERS                                                                   */
/*---------------------------------------------------------------------------*/

/** @brief Busy-wait for @p ms milliseconds on the calibrated spin loop. */
static void eth_delay_ms(uint32_t ms)
{
    volatile unsigned long n = tiku_cpu_stm32n6_spin_per_ms() * ms;

    while (n != 0UL) {
        n--;
    }
}

/** @brief Poll @p reg until @p mask reads as zero, for at most @p ms. */
static int eth_wait_clear(uint32_t reg, uint32_t mask, uint32_t ms)
{
    for (uint32_t i = 0U; i < ms; i++) {
        if ((TIKU_REG32(reg) & mask) == 0UL) {
            return 1;
        }
        eth_delay_ms(1U);
    }
    return (TIKU_REG32(reg) & mask) == 0UL;
}

unsigned long tiku_eth_hclk_hz(void)
{
    tiku_stm32n6_clock_t clk;
    unsigned long sys;

    tiku_cpu_stm32n6_clock_probe(&clk);
    if (clk.sys_src == STM32N6_CLKSRC_IC) {
        /* The system bus divider IC2 runs from PLL1 in every clock plan. */
        sys = clk.pll1_hz / (clk.ic2_div != 0U ? clk.ic2_div : 1U);
    } else {
        sys = tiku_cpu_stm32n6_smclk_get_hz();
    }
    return sys / (clk.ahb_div != 0UL ? clk.ahb_div : 1UL);
}

/** @brief MACMDIOAR.CR code that keeps MDC at or below 2.5 MHz. */
static uint32_t eth_mdc_range(unsigned long hclk)
{
    if (hclk < 35000000UL)  { return 2UL; }     /* hclk / 16  */
    if (hclk < 60000000UL)  { return 3UL; }     /* hclk / 26  */
    if (hclk < 100000000UL) { return 0UL; }     /* hclk / 42  */
    if (hclk < 150000000UL) { return 1UL; }     /* hclk / 62  */
    if (hclk < 250000000UL) { return 4UL; }     /* hclk / 102 */
    if (hclk < 300000000UL) { return 5UL; }     /* hclk / 124 */
    if (hclk < 500000000UL) { return 6UL; }     /* hclk / 204 */
    return 7UL;                                 /* hclk / 324 */
}

/*---------------------------------------------------------------------------*/
/* INIT                                                                      */
/*---------------------------------------------------------------------------*/

/* ETH1 is an AXI bus master (RIMU 6) and its configuration port sits in RIFSC
 * register 1.  With the peripheral nonsecure, the RIMC secure bit is ignored
 * and every DMA access goes out nonsecure, which RISAF refuses for the secure
 * AXISRAM alias the image runs from.  Peripheral first, then the master. */
static tiku_eth_err_t eth_rif_configure(void)
{
    const uint32_t attr_mask = STM32N6_RIFSC_RIMC_ATTR_MCID |
                               STM32N6_RIFSC_RIMC_ATTR_SEC |
                               STM32N6_RIFSC_RIMC_ATTR_PRIV;
    const uint32_t attr = STM32N6_RIFSC_RIMC_ATTR_SEC |
                          STM32N6_RIFSC_RIMC_ATTR_PRIV |
                          STM32N6_RIFSC_RIMC_ATTR_CID1;
    const uintptr_t reg = STM32N6_RIFSC_RIMC_ATTR(STM32N6_RIFSC_RIMC_ETH1);

    TIKU_REG32(STM32N6_RIFSC_RISC_SECCFGR1) |= STM32N6_RIFSC_ETH1_BIT;
    TIKU_REG32(STM32N6_RIFSC_RISC_PRIVCFGR1) |= STM32N6_RIFSC_ETH1_BIT;
    if ((TIKU_REG32(STM32N6_RIFSC_RISC_SECCFGR1) &
         STM32N6_RIFSC_ETH1_BIT) == 0UL ||
        (TIKU_REG32(STM32N6_RIFSC_RISC_PRIVCFGR1) &
         STM32N6_RIFSC_ETH1_BIT) == 0UL) {
        return TIKU_ETH_ERR_DENIED;
    }

    TIKU_REG32(reg) = attr;
    if ((TIKU_REG32(reg) & attr_mask) != attr) {
        return TIKU_ETH_ERR_DENIED;
    }
    return TIKU_ETH_OK;
}

uint32_t tiku_eth_rimc_attr(void)
{
    return TIKU_REG32(STM32N6_RIFSC_RIMC_ATTR(STM32N6_RIFSC_RIMC_ETH1));
}

/* The compensation cell of the VDD pad domain is left off with fixed codes,
 * the setting ST's startup code applies for errata ES0620.  A cell already
 * switched on, or already given codes, is left alone. */
static void eth_pad_compensation(void)
{
    TIKU_REG32(STM32N6_RCC_APB4HENR) |= STM32N6_RCC_APB4HENR_SYSCFGEN;
    (void)TIKU_REG32(STM32N6_RCC_APB4HENR);

    if ((TIKU_REG32(STM32N6_SYSCFG_VDDCCCR) &
         (STM32N6_SYSCFG_VDDCCCR_EN | STM32N6_SYSCFG_VDDCCCR_CS)) == 0UL) {
        TIKU_REG32(STM32N6_SYSCFG_VDDCCCR) = STM32N6_SYSCFG_VDDCCCR_ST;
    }
}

static void eth_pins_init(void)
{
    for (size_t i = 0U; i < sizeof(eth_pins) / sizeof(eth_pins[0]); i++) {
        const eth_pin_t *p = &eth_pins[i];
        uint32_t pupdr = TIKU_REG32(STM32N6_GPIO_PUPDR(p->port));

        tiku_stm32n6_gpio_init_alt(p->port, p->pin, p->af);
        tiku_stm32n6_gpio_set_speed(p->port, p->pin, p->speed);
        pupdr &= ~(3UL << (p->pin * 2U));
        if (p->pullup != 0U) {
            pupdr |= 1UL << (p->pin * 2U);
        }
        TIKU_REG32(STM32N6_GPIO_PUPDR(p->port)) = pupdr;
    }
}

/* ETH1SEL changes only while ETH1 is in reset and before its clocks are on.
 * The transmit clock is the PHY's 125 MHz on PF2 (GTXCLKSEL 0), and the MAC
 * kernel clock is HCLK. */
static tiku_eth_err_t eth_clocks_and_pins(void)
{
    uint32_t ccipr2;

    TIKU_REG32(STM32N6_RCC_AHB5RSTSR) = STM32N6_RCC_AHB5RSTR_ETH1;
    (void)TIKU_REG32(STM32N6_RCC_AHB5RSTSR);

    ccipr2 = TIKU_REG32(STM32N6_RCC_CCIPR2);
    ccipr2 &= ~(STM32N6_RCC_CCIPR2_ETH1SEL_MSK |
                STM32N6_RCC_CCIPR2_ETH1CLKSEL_MSK |
                STM32N6_RCC_CCIPR2_ETH1GTXCLKSEL);
    ccipr2 |= STM32N6_RCC_CCIPR2_ETH1SEL_RGMII |
              STM32N6_RCC_CCIPR2_ETH1CLKSEL_HCLK;
    TIKU_REG32(STM32N6_RCC_CCIPR2) = ccipr2;

    TIKU_REG32(STM32N6_RCC_AHB5ENR) |= STM32N6_RCC_AHB5ENR_ETH1_ALL;
    (void)TIKU_REG32(STM32N6_RCC_AHB5ENR);

    TIKU_REG32(STM32N6_RCC_AHB5RSTCR) = STM32N6_RCC_AHB5RSTR_ETH1;
    (void)TIKU_REG32(STM32N6_RCC_AHB5RSTCR);

    eth_pins_init();

    /* The MAC reset needs the PHY's clocks on the RGMII pins. */
    ETH_REG(STM32N6_ETH1_DMAMR) |= STM32N6_ETH1_DMAMR_SWR;
    if (!eth_wait_clear(STM32N6_ETH1_BASE_S + STM32N6_ETH1_DMAMR,
                        STM32N6_ETH1_DMAMR_SWR, ETH_SWRESET_MS)) {
        return TIKU_ETH_ERR_TIMEOUT;
    }
    return TIKU_ETH_OK;
}

tiku_eth_err_t tiku_eth_init(void)
{
    tiku_eth_err_t rc;
    uint32_t mdioar;

    eth_ready = 0U;
    eth_link_applied = 0U;
    eth_tx_started = 0U;
    eth_rx_started = 0U;
    eth_ptp_on = 0U;
    eth_phy_addr = ETH_PHY_ADDR_NONE;

    rc = eth_rif_configure();
    if (rc != TIKU_ETH_OK) {
        return rc;
    }
    eth_pad_compensation();
    rc = eth_clocks_and_pins();
    if (rc != TIKU_ETH_OK) {
        return rc;
    }

    mdioar = ETH_REG(STM32N6_ETH1_MACMDIOAR);
    mdioar &= ~STM32N6_ETH1_MDIO_CR_MSK;
    mdioar |= eth_mdc_range(tiku_eth_hclk_hz()) << STM32N6_ETH1_MDIO_CR_POS;
    ETH_REG(STM32N6_ETH1_MACMDIOAR) = mdioar;

    eth_ready = 1U;
    return TIKU_ETH_OK;
}

/*---------------------------------------------------------------------------*/
/* MDIO                                                                      */
/*---------------------------------------------------------------------------*/

static int eth_mdio_idle(void)
{
    for (unsigned long i = 0UL; i < ETH_MDIO_SPINS; i++) {
        if ((ETH_REG(STM32N6_ETH1_MACMDIOAR) & STM32N6_ETH1_MDIO_GB) == 0UL) {
            return 1;
        }
    }
    return 0;
}

/** @brief Start a frame with the CR field kept and wait for it to finish. */
static tiku_eth_err_t eth_mdio_xfer(uint8_t phy, uint8_t reg, uint32_t goc)
{
    uint32_t ar;

    if (!eth_mdio_idle()) {
        return TIKU_ETH_ERR_TIMEOUT;
    }
    ar = ETH_REG(STM32N6_ETH1_MACMDIOAR) & STM32N6_ETH1_MDIO_CR_MSK;
    ar |= ((uint32_t)phy << STM32N6_ETH1_MDIO_PA_POS) |
          ((uint32_t)reg << STM32N6_ETH1_MDIO_RDA_POS) |
          goc | STM32N6_ETH1_MDIO_GB;
    ETH_REG(STM32N6_ETH1_MACMDIOAR) = ar;
    return eth_mdio_idle() ? TIKU_ETH_OK : TIKU_ETH_ERR_TIMEOUT;
}

tiku_eth_err_t tiku_eth_mdio_read(uint8_t phy, uint8_t reg, uint16_t *out)
{
    tiku_eth_err_t rc;

    if (phy > 31U || reg > 31U || out == NULL) {
        return TIKU_ETH_ERR_ARG;
    }
    if (!eth_ready) {
        return TIKU_ETH_ERR_STATE;
    }
    rc = eth_mdio_xfer(phy, reg, STM32N6_ETH1_MDIO_GOC_READ);
    if (rc == TIKU_ETH_OK) {
        *out = (uint16_t)(ETH_REG(STM32N6_ETH1_MACMDIODR) &
                          STM32N6_ETH1_MDIODR_GD_MSK);
    }
    return rc;
}

tiku_eth_err_t tiku_eth_mdio_write(uint8_t phy, uint8_t reg, uint16_t val)
{
    if (phy > 31U || reg > 31U) {
        return TIKU_ETH_ERR_ARG;
    }
    if (!eth_ready) {
        return TIKU_ETH_ERR_STATE;
    }
    ETH_REG(STM32N6_ETH1_MACMDIODR) = val;
    return eth_mdio_xfer(phy, reg, STM32N6_ETH1_MDIO_GOC_WRITE);
}

/*---------------------------------------------------------------------------*/
/* PHY                                                                       */
/*---------------------------------------------------------------------------*/

static tiku_eth_err_t eth_phy_read(uint8_t reg, uint16_t *out)
{
    return tiku_eth_mdio_read(eth_phy_addr, reg, out);
}

static tiku_eth_err_t eth_phy_write(uint8_t reg, uint16_t val)
{
    return tiku_eth_mdio_write(eth_phy_addr, reg, val);
}

tiku_eth_err_t tiku_eth_phy_scan(tiku_eth_phy_id_t *id)
{
    if (id == NULL) {
        return TIKU_ETH_ERR_ARG;
    }
    if (!eth_ready) {
        return TIKU_ETH_ERR_STATE;
    }
    for (unsigned n = 0U; n < 32U; n++) {
        uint8_t addr = (uint8_t)((n + 1U) & 31U);   /* 1..31, then 0 */
        uint16_t id1;
        uint16_t id2;

        if (tiku_eth_mdio_read(addr, PHY_ID1, &id1) != TIKU_ETH_OK ||
            id1 == 0xFFFFU) {
            continue;
        }
        if (tiku_eth_mdio_read(addr, PHY_ID2, &id2) != TIKU_ETH_OK) {
            continue;
        }
        id->addr     = addr;
        id->oui      = ((uint32_t)id1 << 6) | ((uint32_t)id2 >> 10);
        id->model    = (uint8_t)((id2 >> 4) & 0x3FU);
        id->revision = (uint8_t)(id2 & 0xFU);
        eth_phy_addr = addr;
        eth_phy_rtl8211f = (id->oui == RTL8211F_OUI &&
                            id->model == RTL8211F_MODEL) ? 1U : 0U;
        return TIKU_ETH_OK;
    }
    return TIKU_ETH_ERR_NOPHY;
}

/* Turns off EEE in the RTL8211F: ST's component driver writes 0x1110 to
 * register 17 of page 0xA4B, then 0 to the EEE advertisement (MMD 7, 0x3C). */
static tiku_eth_err_t eth_rtl8211f_eee_off(void)
{
    tiku_eth_err_t rc = eth_phy_write(PHY_PAGSR, 0xA4BU);

    if (rc == TIKU_ETH_OK) { rc = eth_phy_write(17U, 0x1110U); }
    if (rc == TIKU_ETH_OK) { rc = eth_phy_write(PHY_PAGSR, 0U); }
    if (rc == TIKU_ETH_OK) { rc = eth_phy_write(PHY_MACR, 7U); }
    if (rc == TIKU_ETH_OK) { rc = eth_phy_write(PHY_MAADR, 0x3CU); }
    if (rc == TIKU_ETH_OK) { rc = eth_phy_write(PHY_MACR, 0x4007U); }
    if (rc == TIKU_ETH_OK) { rc = eth_phy_write(PHY_MAADR, 0U); }
    return rc;
}

/** @brief Read BMSR twice: link-down is latched until the first read. */
static tiku_eth_err_t eth_phy_bmsr(uint16_t *bmsr)
{
    tiku_eth_err_t rc = eth_phy_read(PHY_BMSR, bmsr);

    if (rc == TIKU_ETH_OK) {
        rc = eth_phy_read(PHY_BMSR, bmsr);
    }
    return rc;
}

tiku_eth_err_t tiku_eth_phy_start(uint32_t timeout_ms)
{
    tiku_eth_err_t rc;
    uint16_t v = 0U;

    if (eth_phy_addr == ETH_PHY_ADDR_NONE) {
        return TIKU_ETH_ERR_STATE;
    }

    rc = eth_phy_write(PHY_BMCR, BMCR_RESET);
    if (rc != TIKU_ETH_OK) {
        return rc;
    }
    for (uint32_t i = 0U; i < ETH_PHY_RESET_MS; i++) {
        eth_delay_ms(1U);
        if (eth_phy_read(PHY_BMCR, &v) == TIKU_ETH_OK &&
            (v & BMCR_RESET) == 0U) {
            break;
        }
    }
    if ((v & BMCR_RESET) != 0U) {
        return TIKU_ETH_ERR_TIMEOUT;
    }
    eth_delay_ms(ETH_PHY_SETTLE_MS);

    if (eth_phy_rtl8211f) {
        rc = eth_rtl8211f_eee_off();
        if (rc != TIKU_ETH_OK) {
            return rc;
        }
    }

    rc = eth_phy_write(PHY_BMCR, BMCR_AN_EN | BMCR_RESTART_AN);
    if (rc != TIKU_ETH_OK) {
        return rc;
    }
    for (uint32_t i = 0U; i < timeout_ms; i += 10U) {
        rc = eth_phy_bmsr(&v);
        if (rc != TIKU_ETH_OK) {
            return rc;
        }
        if ((v & BMSR_LINK) != 0U && (v & BMSR_AN_COMPLETE) != 0U) {
            return TIKU_ETH_OK;
        }
        eth_delay_ms(10U);
    }
    return TIKU_ETH_ERR_TIMEOUT;
}

/** @brief Speed and duplex from the RTL8211F's PHY status register. */
static tiku_eth_err_t eth_link_rtl8211f(tiku_eth_link_t *link)
{
    uint16_t v = 0U;
    tiku_eth_err_t rc = eth_phy_write(PHY_PAGSR, RTL8211F_PAGE_STATUS);

    if (rc == TIKU_ETH_OK) { rc = eth_phy_read(RTL8211F_PHYSR1, &v); }
    (void)eth_phy_write(PHY_PAGSR, 0U);
    if (rc != TIKU_ETH_OK) {
        return rc;
    }
    link->full = (v & RTL8211F_PHYSR1_FULL) != 0U;
    if ((v & RTL8211F_PHYSR1_1000) != 0U) {
        link->speed = TIKU_ETH_SPEED_1000;
    } else if ((v & RTL8211F_PHYSR1_100) != 0U) {
        link->speed = TIKU_ETH_SPEED_100;
    } else {
        link->speed = TIKU_ETH_SPEED_10;
    }
    return TIKU_ETH_OK;
}

/** @brief Speed and duplex from the advertised and partner abilities. */
static tiku_eth_err_t eth_link_generic(tiku_eth_link_t *link)
{
    uint16_t anar = 0U, lpar = 0U, gbcr = 0U, gbsr = 0U, common;
    tiku_eth_err_t rc = eth_phy_read(PHY_ANAR, &anar);

    if (rc == TIKU_ETH_OK) { rc = eth_phy_read(PHY_ANLPAR, &lpar); }
    if (rc == TIKU_ETH_OK) { rc = eth_phy_read(PHY_GBCR, &gbcr); }
    if (rc == TIKU_ETH_OK) { rc = eth_phy_read(PHY_GBSR, &gbsr); }
    if (rc != TIKU_ETH_OK) {
        return rc;
    }
    common = (uint16_t)(anar & lpar);
    if ((gbcr & GBCR_1000FD) != 0U && (gbsr & GBSR_LP_1000FD) != 0U) {
        link->speed = TIKU_ETH_SPEED_1000;
        link->full = 1U;
    } else if ((common & ANAR_100FD) != 0U) {
        link->speed = TIKU_ETH_SPEED_100;
        link->full = 1U;
    } else if ((common & ANAR_100HD) != 0U) {
        link->speed = TIKU_ETH_SPEED_100;
        link->full = 0U;
    } else {
        link->speed = TIKU_ETH_SPEED_10;
        link->full = ((common & ANAR_10FD) != 0U) ? 1U : 0U;
    }
    return TIKU_ETH_OK;
}

tiku_eth_err_t tiku_eth_link_status(tiku_eth_link_t *link)
{
    uint16_t bmsr = 0U;
    tiku_eth_err_t rc;

    if (link == NULL) {
        return TIKU_ETH_ERR_ARG;
    }
    if (eth_phy_addr == ETH_PHY_ADDR_NONE) {
        return TIKU_ETH_ERR_STATE;
    }
    link->up = 0U;
    link->full = 0U;
    link->speed = TIKU_ETH_SPEED_10;

    rc = eth_phy_bmsr(&bmsr);
    if (rc != TIKU_ETH_OK || (bmsr & BMSR_LINK) == 0U) {
        return rc;
    }
    rc = eth_phy_rtl8211f ? eth_link_rtl8211f(link) : eth_link_generic(link);
    if (rc == TIKU_ETH_OK) {
        link->up = 1U;
    }
    return rc;
}

tiku_eth_err_t tiku_eth_link_apply(const tiku_eth_link_t *link)
{
    uint32_t maccr;

    if (link == NULL || !link->up) {
        return TIKU_ETH_ERR_ARG;
    }
    if (!eth_ready) {
        return TIKU_ETH_ERR_STATE;
    }
    maccr = ETH_REG(STM32N6_ETH1_MACCR);
    maccr &= ~(STM32N6_ETH1_MACCR_PS | STM32N6_ETH1_MACCR_FES |
               STM32N6_ETH1_MACCR_DM);
    if (link->speed == TIKU_ETH_SPEED_100) {
        maccr |= STM32N6_ETH1_MACCR_PS | STM32N6_ETH1_MACCR_FES;
    } else if (link->speed == TIKU_ETH_SPEED_10) {
        maccr |= STM32N6_ETH1_MACCR_PS;
    }
    if (link->full) {
        maccr |= STM32N6_ETH1_MACCR_DM;
    }
    ETH_REG(STM32N6_ETH1_MACCR) = maccr;
    eth_link_applied = 1U;
    return TIKU_ETH_OK;
}

/*---------------------------------------------------------------------------*/
/* TRANSMIT                                                                  */
/*---------------------------------------------------------------------------*/

#define ETH_TX_DESC_COUNT   4U
#define ETH_TX_BUF_BYTES    1536U
#define ETH_RX_DESC_COUNT   16U
#define ETH_RX_BUF_BYTES    1536U
#define ETH_TX_FRAME_MIN    14U
#define ETH_TX_FRAME_MAX    1514U
#define ETH_TX_SPINS        500000UL
#define ETH_FLUSH_MS        10U

typedef struct {
    volatile uint32_t w[4];     /* buffer 1, buffer 2, lengths, control */
} eth_tx_desc_t;

/* One block so a single MPU region covers it.  64-byte alignment keeps every
 * descriptor group and buffer on its own D-cache lines; the size is a
 * multiple of 64. */
typedef struct {
    eth_tx_desc_t desc[ETH_TX_DESC_COUNT];
    eth_tx_desc_t rdesc[ETH_RX_DESC_COUNT];     /* receive descriptors, same layout */
    uint8_t       buf[ETH_TX_DESC_COUNT][ETH_TX_BUF_BYTES];
    uint8_t       rbuf[ETH_RX_DESC_COUNT][ETH_RX_BUF_BYTES];
} eth_dma_t;

static eth_dma_t eth_dma __attribute__((section(".axisram1.eth"), aligned(64)));

/**
 * @brief Copy @p n bytes, in 16-byte bursts when both ends are word aligned.
 *
 * The ring buffers are non-cacheable, so every access goes to the bus; a
 * load-store-multiple moves four words in one burst where a byte loop pays
 * for each byte separately.
 */
static void eth_copy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    if ((((uintptr_t)d | (uintptr_t)s) & 3U) == 0U) {
        while (n >= 16U) {
            __asm__ volatile ("ldmia %0!, {r3-r6}\n\t"
                              "stmia %1!, {r3-r6}"
                              : "+r"(s), "+r"(d)
                              :
                              : "r3", "r4", "r5", "r6", "memory");
            n -= 16U;
        }
    }
    while (n >= 4U) {
        uint32_t w;

        __builtin_memcpy(&w, s, 4);
        __builtin_memcpy(d, &w, 4);
        s += 4;
        d += 4;
        n -= 4U;
    }
    while (n != 0U) {
        *d++ = *s++;
        n--;
    }
}

static uint32_t eth_desc_addr(unsigned idx)
{
    return (uint32_t)(uintptr_t)&eth_dma.desc[idx];
}

/** @brief Make CPU writes visible to the DMA when the ring is cacheable. */
static void eth_sync_to_dma(const void *p, size_t n)
{
    if (!eth_dma_nc) {
        tiku_stm32n6_dcache_clean(p, n);
    }
}

/** @brief Discard stale cache lines before reading what the DMA wrote. */
static void eth_sync_from_dma(const void *p, size_t n)
{
    if (!eth_dma_nc) {
        tiku_stm32n6_dcache_invalidate(p, n);
    }
}

tiku_eth_err_t tiku_eth_tx_start(const uint8_t mac[6])
{
    const uint32_t base = (uint32_t)(uintptr_t)&eth_dma;
    uint32_t v;

    if (mac == NULL) {
        return TIKU_ETH_ERR_ARG;
    }
    if (!eth_ready || !eth_link_applied) {
        return TIKU_ETH_ERR_STATE;
    }
    eth_tx_started = 0U;

    /* Lines cached before the attribute change would otherwise survive it. */
    tiku_stm32n6_dcache_clean_invalidate(&eth_dma, sizeof(eth_dma));
    eth_dma_nc = (TIKU_MPU_REGION_ETH < tiku_stm32n6_mpu_regions() &&
                  tiku_stm32n6_mpu_region_set(TIKU_MPU_REGION_ETH, base,
                                              base + sizeof(eth_dma) - 1U,
                                              TIKU_MPU_ATTR_NC, 1) == 0) ? 1U : 0U;
    if (eth_dma_nc) {
        tiku_stm32n6_mpu_enable();
    }

    for (unsigned i = 0U; i < ETH_TX_DESC_COUNT; i++) {
        for (unsigned j = 0U; j < 4U; j++) {
            eth_dma.desc[i].w[j] = 0UL;
        }
    }
    for (unsigned i = 0U; i < ETH_RX_DESC_COUNT; i++) {
        for (unsigned j = 0U; j < 4U; j++) {
            eth_dma.rdesc[i].w[j] = 0UL;
        }
    }
    eth_sync_to_dma(eth_dma.desc, sizeof(eth_dma.desc) + sizeof(eth_dma.rdesc));
    eth_tx_idx = 0U;
    eth_last_desc3 = 0UL;

    ETH_REG(STM32N6_ETH1_MACA0HR) = STM32N6_ETH1_MACA0HR_AE |
        ((uint32_t)mac[5] << 8) | mac[4];
    ETH_REG(STM32N6_ETH1_MACA0LR) = ((uint32_t)mac[3] << 24) |
        ((uint32_t)mac[2] << 16) | ((uint32_t)mac[1] << 8) | mac[0];

    /* MTL queue 0: store and forward, 2 KB, enabled.  DMA: ST's bus settings
     * and 32-beat transmit bursts; descriptors are contiguous (DSL 0). */
    ETH_REG(STM32N6_ETH1_MTLTXQ0OMR) = STM32N6_ETH1_MTLTXQOMR_TXQEN |
        STM32N6_ETH1_MTLTXQOMR_TSF | STM32N6_ETH1_MTLTXQOMR_TQS_2K;
    ETH_REG(STM32N6_ETH1_DMASBMR) = STM32N6_ETH1_DMASBMR_AAL |
        STM32N6_ETH1_DMASBMR_FB | STM32N6_ETH1_DMASBMR_BLEN4 |
        STM32N6_ETH1_DMASBMR_RD_OSR3 | STM32N6_ETH1_DMASBMR_WR_OSR3;
    v = ETH_REG(STM32N6_ETH1_DMACTXCR);
    v &= ~STM32N6_ETH1_DMACTXCR_TXPBL_MSK;
    ETH_REG(STM32N6_ETH1_DMACTXCR) = v | STM32N6_ETH1_DMACTXCR_TXPBL_32;

    ETH_REG(STM32N6_ETH1_DMACTXRLR)  = ETH_TX_DESC_COUNT - 1U;
    ETH_REG(STM32N6_ETH1_DMACTXDLAR) = eth_desc_addr(0U);
    ETH_REG(STM32N6_ETH1_DMACTXDTPR) = eth_desc_addr(0U);

    ETH_REG(STM32N6_ETH1_MTLTXQ0OMR) |= STM32N6_ETH1_MTLTXQOMR_FTQ;
    (void)eth_wait_clear(STM32N6_ETH1_BASE_S + STM32N6_ETH1_MTLTXQ0OMR,
                         STM32N6_ETH1_MTLTXQOMR_FTQ, ETH_FLUSH_MS);
    ETH_REG(STM32N6_ETH1_DMACTXCR) |= STM32N6_ETH1_DMACTXCR_ST;
    ETH_REG(STM32N6_ETH1_DMACSR) = STM32N6_ETH1_DMACSR_TPS |
        STM32N6_ETH1_DMACSR_TBU | STM32N6_ETH1_DMACSR_TI;
    ETH_REG(STM32N6_ETH1_MACCR) |= STM32N6_ETH1_MACCR_TE;

    eth_tx_started = 1U;
    return TIKU_ETH_OK;
}

tiku_eth_err_t tiku_eth_tx(const void *frame, uint16_t len)
{
    eth_tx_desc_t *d;
    uint8_t *buf;
    const uint8_t *src = (const uint8_t *)frame;
    unsigned next;
    const uint32_t t_enter = tiku_cycles_arch_now();

    if (frame == NULL || len < ETH_TX_FRAME_MIN || len > ETH_TX_FRAME_MAX) {
        return TIKU_ETH_ERR_ARG;
    }
    if (!eth_tx_started) {
        return TIKU_ETH_ERR_STATE;
    }
    d = &eth_dma.desc[eth_tx_idx];
    buf = eth_dma.buf[eth_tx_idx];

    eth_sync_from_dma(d, sizeof(*d));
    if ((d->w[3] & STM32N6_ETH1_TDES3_OWN) != 0UL) {
        return TIKU_ETH_ERR_TIMEOUT;
    }

    eth_copy(buf, src, len);
    eth_sync_to_dma(buf, len);

    d->w[0] = (uint32_t)(uintptr_t)buf;
    d->w[1] = 0UL;
    d->w[2] = ((uint32_t)len & STM32N6_ETH1_TDES2_B1L_MSK) |
              (eth_ptp_on ? STM32N6_ETH1_TDES2_TTSE : 0UL);
    d->w[3] = STM32N6_ETH1_TDES3_FD | STM32N6_ETH1_TDES3_LD |
              STM32N6_ETH1_TDES3_CPC_CRCPAD |
              ((uint32_t)len & STM32N6_ETH1_TDES3_FL_MSK);
    /* Everything but OWN is in place before the DMA may see the descriptor. */
    __asm__ volatile ("dmb" ::: "memory");
    d->w[3] |= STM32N6_ETH1_TDES3_OWN;
    eth_sync_to_dma(d, sizeof(*d));

    next = (unsigned)(eth_tx_idx + 1U) % ETH_TX_DESC_COUNT;
    __asm__ volatile ("dsb" ::: "memory");
    ETH_REG(STM32N6_ETH1_DMACTXDTPR) = eth_desc_addr(next);
    eth_last_tx_stamp.t_enter = t_enter;
    eth_last_tx_stamp.t_desc = tiku_cycles_arch_now();

    for (unsigned long i = 0UL; i < ETH_TX_SPINS; i++) {
        eth_sync_from_dma(d, sizeof(*d));
        if ((d->w[3] & STM32N6_ETH1_TDES3_OWN) == 0UL) {
            break;
        }
        if ((ETH_REG(STM32N6_ETH1_DMACSR) & STM32N6_ETH1_DMACSR_FBE) != 0UL) {
            return TIKU_ETH_ERR_DMA;
        }
    }
    if ((d->w[3] & STM32N6_ETH1_TDES3_OWN) != 0UL) {
        return TIKU_ETH_ERR_TIMEOUT;
    }
    eth_last_tx_stamp.t_done = tiku_cycles_arch_now();
    eth_last_desc3 = d->w[3];
    eth_last_tx_stamp.hw_valid = 0U;
    if ((eth_last_desc3 & STM32N6_ETH1_TDES3_TTSS) != 0UL) {
        /* The DMA wrote the stamp over the buffer address words. */
        eth_last_tx_stamp.hw_ns = d->w[0];
        eth_last_tx_stamp.hw_s = d->w[1];
        eth_last_tx_stamp.hw_valid = 1U;
    }
    eth_tx_idx = (uint8_t)next;
    ETH_REG(STM32N6_ETH1_DMACSR) = STM32N6_ETH1_DMACSR_TI;
    return ((eth_last_desc3 & STM32N6_ETH1_TDES3_ES) != 0UL) ?
           TIKU_ETH_ERR_TX : TIKU_ETH_OK;
}

void tiku_eth_tx_diag(tiku_eth_txdiag_t *diag)
{
    if (diag == NULL) {
        return;
    }
    diag->dmacsr    = ETH_REG(STM32N6_ETH1_DMACSR);
    diag->txq0dr    = ETH_REG(STM32N6_ETH1_MTLTXQ0DR);
    diag->macrxtxsr = ETH_REG(STM32N6_ETH1_MACRXTXSR);
    diag->txq0ur    = ETH_REG(STM32N6_ETH1_MTLTXQ0UR);
    diag->desc3     = eth_last_desc3;
    diag->cur_desc  = ETH_REG(STM32N6_ETH1_DMACCATXDR);
    diag->mmc_good  = ETH_REG(STM32N6_ETH1_MMCTPCGR);
}

/*---------------------------------------------------------------------------*/
/* RECEIVE                                                                   */
/*---------------------------------------------------------------------------*/

static uint32_t eth_rdesc_addr(unsigned idx)
{
    return (uint32_t)(uintptr_t)&eth_dma.rdesc[idx];
}

/** @brief Give descriptor @p idx and its buffer to the DMA. */
static void eth_rx_arm(unsigned idx)
{
    eth_tx_desc_t *d = &eth_dma.rdesc[idx];

    d->w[0] = (uint32_t)(uintptr_t)eth_dma.rbuf[idx];
    d->w[1] = 0UL;
    d->w[2] = 0UL;
    __asm__ volatile ("dmb" ::: "memory");
    d->w[3] = STM32N6_ETH1_RDES3_OWN | STM32N6_ETH1_RDES3_BUF1V;
    eth_sync_to_dma(d, sizeof(*d));
}

tiku_eth_err_t tiku_eth_rx_start(void)
{
    uint32_t v;

    if (!eth_tx_started) {
        return TIKU_ETH_ERR_STATE;
    }
    eth_rx_started = 0U;
    eth_rx_idx = 0U;
    eth_rx_errors = 0UL;

    for (unsigned i = 0U; i < ETH_RX_DESC_COUNT; i++) {
        eth_rx_arm(i);
    }

    v = ETH_REG(STM32N6_ETH1_MACRXQC0R) & ~STM32N6_ETH1_MACRXQC0R_RXQ0EN_MSK;
    ETH_REG(STM32N6_ETH1_MACRXQC0R) = v | STM32N6_ETH1_MACRXQC0R_RXQ0EN_GT;
    ETH_REG(STM32N6_ETH1_MTLRXQ0OMR) = STM32N6_ETH1_MTLRXQOMR_RSF |
        STM32N6_ETH1_MTLRXQOMR_RQS_4K;

    ETH_REG(STM32N6_ETH1_DMACRXRLR)  = ETH_RX_DESC_COUNT - 1U;
    ETH_REG(STM32N6_ETH1_DMACRXDLAR) = eth_rdesc_addr(0U);
    v = ETH_REG(STM32N6_ETH1_DMACRXCR);
    v &= ~(STM32N6_ETH1_DMACRXCR_RBSZ_MSK | STM32N6_ETH1_DMACRXCR_RXPBL_MSK);
    v |= (ETH_RX_BUF_BYTES << STM32N6_ETH1_DMACRXCR_RBSZ_POS) |
         STM32N6_ETH1_DMACRXCR_RXPBL_32;
    ETH_REG(STM32N6_ETH1_DMACRXCR) = v;
    /* The tail points at the last descriptor handed over. */
    ETH_REG(STM32N6_ETH1_DMACRXDTPR) = eth_rdesc_addr(ETH_RX_DESC_COUNT - 1U);
    ETH_REG(STM32N6_ETH1_DMACRXCR) |= STM32N6_ETH1_DMACRXCR_SR;
    ETH_REG(STM32N6_ETH1_DMACSR) = STM32N6_ETH1_DMACSR_RPS |
        STM32N6_ETH1_DMACSR_RBU | STM32N6_ETH1_DMACSR_RI;

    /* The MAC strips the FCS, so the packet length excludes it. */
    ETH_REG(STM32N6_ETH1_MACCR) |= STM32N6_ETH1_MACCR_ACS |
        STM32N6_ETH1_MACCR_CST | STM32N6_ETH1_MACCR_RE;

    eth_rx_started = 1U;
    return TIKU_ETH_OK;
}

uint8_t tiku_eth_rx_poll(uint8_t *buf, uint16_t size, uint16_t *len)
{
    for (unsigned n = 0U; n < ETH_RX_DESC_COUNT; n++) {
        eth_tx_desc_t *d = &eth_dma.rdesc[eth_rx_idx];
        unsigned idx = eth_rx_idx;
        unsigned used = 1U;
        uint32_t st;
        uint32_t t_seen;
        uint16_t flen;
        uint8_t hw_valid = 0U;
        uint32_t hw_s = 0UL;
        uint32_t hw_ns = 0UL;
        int good;

        if (!eth_rx_started || buf == NULL || len == NULL) {
            return 0U;
        }
        eth_sync_from_dma(d, sizeof(*d));
        st = d->w[3];
        if ((st & STM32N6_ETH1_RDES3_OWN) != 0UL) {
            return 0U;
        }
        t_seen = tiku_cycles_arch_now();
        if ((st & STM32N6_ETH1_RDES3_CTXT) != 0UL) {
            /* A context descriptor whose frame was already returned. */
            used = 1U;
            good = 0;
        } else {
            flen = (uint16_t)(st & STM32N6_ETH1_RDES3_PL_MSK);
            good = ((st & STM32N6_ETH1_RDES3_FD) != 0UL) &&
                   ((st & STM32N6_ETH1_RDES3_LD) != 0UL) &&
                   ((st & STM32N6_ETH1_RDES3_ES) == 0UL) &&
                   flen != 0U && flen <= size && flen <= ETH_RX_BUF_BYTES;
            if ((st & STM32N6_ETH1_RDES3_LD) != 0UL &&
                (d->w[1] & STM32N6_ETH1_RDES1_TSA) != 0UL) {
                /* The stamp follows in a context descriptor. */
                unsigned nidx = (idx + 1U) % ETH_RX_DESC_COUNT;
                eth_tx_desc_t *dn = &eth_dma.rdesc[nidx];

                for (unsigned spin = 0U; spin < 2000U; spin++) {
                    eth_sync_from_dma(dn, sizeof(*dn));
                    if ((dn->w[3] & STM32N6_ETH1_RDES3_OWN) == 0UL) {
                        break;
                    }
                }
                if ((dn->w[3] & STM32N6_ETH1_RDES3_OWN) == 0UL &&
                    (dn->w[3] & STM32N6_ETH1_RDES3_CTXT) != 0UL) {
                    hw_ns = dn->w[0];
                    hw_s = dn->w[1];
                    /* All ones means the stamp is corrupt. */
                    hw_valid = (hw_ns != 0xFFFFFFFFUL ||
                                hw_s != 0xFFFFFFFFUL) ? 1U : 0U;
                    used = 2U;
                }
            }
            if (good) {
                const uint8_t *src = eth_dma.rbuf[idx];

                eth_sync_from_dma(src, flen);
                eth_copy(buf, src, flen);
                *len = flen;
                eth_last_rx_stamp.t_seen = t_seen;
                eth_last_rx_stamp.hw_s = hw_s;
                eth_last_rx_stamp.hw_ns = hw_ns;
                eth_last_rx_stamp.hw_valid = hw_valid;
            } else {
                eth_rx_errors++;
            }
        }

        for (unsigned k = 0U; k < used; k++) {
            eth_rx_arm((idx + k) % ETH_RX_DESC_COUNT);
        }
        __asm__ volatile ("dsb" ::: "memory");
        ETH_REG(STM32N6_ETH1_DMACRXDTPR) =
            eth_rdesc_addr((idx + used - 1U) % ETH_RX_DESC_COUNT);
        eth_rx_idx = (uint8_t)((idx + used) % ETH_RX_DESC_COUNT);
        if (good) {
            return 1U;
        }
    }
    return 0U;
}

uint32_t tiku_eth_rx_errors(void)
{
    return eth_rx_errors;
}

/*---------------------------------------------------------------------------*/
/* TIMESTAMPS                                                                */
/*---------------------------------------------------------------------------*/

tiku_eth_err_t tiku_eth_ptp_start(void)
{
    const unsigned long hclk = tiku_eth_hclk_hz();
    unsigned long ns;
    uint32_t v;

    if (!eth_ready || eth_tx_started) {
        return TIKU_ETH_ERR_STATE;
    }
    if (hclk == 0UL || 1000000000UL % hclk != 0UL) {
        return TIKU_ETH_ERR_STATE;
    }
    ns = 1000000000UL / hclk;
    if (ns > 255UL) {
        return TIKU_ETH_ERR_STATE;
    }

    /* The stamp clock is HCLK undivided. */
    v = TIKU_REG32(STM32N6_RCC_CCIPR2);
    v &= ~(STM32N6_RCC_CCIPR2_ETH1PTPSEL_MSK | STM32N6_RCC_CCIPR2_ETH1PTPDIV_MSK);
    TIKU_REG32(STM32N6_RCC_CCIPR2) = v;

    ETH_REG(STM32N6_ETH1_MACTSCR) = STM32N6_ETH1_MACTSCR_TSENA |
        STM32N6_ETH1_MACTSCR_TSCTRLSSR | STM32N6_ETH1_MACTSCR_TSENALL;
    ETH_REG(STM32N6_ETH1_MACSSIR) = (uint32_t)ns << STM32N6_ETH1_MACSSIR_SSINC_POS;
    ETH_REG(STM32N6_ETH1_MACSTSUR) = 0UL;
    ETH_REG(STM32N6_ETH1_MACSTNUR) = 0UL;
    ETH_REG(STM32N6_ETH1_MACTSCR) |= STM32N6_ETH1_MACTSCR_TSINIT;
    if (!eth_wait_clear(STM32N6_ETH1_BASE_S + STM32N6_ETH1_MACTSCR,
                        STM32N6_ETH1_MACTSCR_TSINIT, ETH_FLUSH_MS)) {
        return TIKU_ETH_ERR_TIMEOUT;
    }
    eth_ptp_on = 1U;
    return TIKU_ETH_OK;
}

uint8_t tiku_eth_ptp_now(uint32_t *s, uint32_t *ns)
{
    uint32_t sec;
    uint32_t nsec;

    if (!eth_ptp_on || s == NULL || ns == NULL) {
        return 0U;
    }
    /* A rollover between the two reads shows as the seconds changing. */
    do {
        sec = ETH_REG(STM32N6_ETH1_MACSTSR);
        nsec = ETH_REG(STM32N6_ETH1_MACSTNR);
    } while (sec != ETH_REG(STM32N6_ETH1_MACSTSR));
    *s = sec;
    *ns = nsec;
    return 1U;
}

void tiku_eth_last_tx(tiku_eth_tx_stamp_t *out)
{
    if (out != NULL) {
        *out = eth_last_tx_stamp;
    }
}

void tiku_eth_last_rx(tiku_eth_rx_stamp_t *out)
{
    if (out != NULL) {
        *out = eth_last_rx_stamp;
    }
}
