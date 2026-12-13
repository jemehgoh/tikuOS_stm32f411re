/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Jeremy Goh
 *
 * tiku_eth_arch.h - STM32N6570-DK Ethernet (ETH1, RGMII) MAC and PHY access.
 *
 * ETH1 is a Synopsys Ethernet QoS MAC wired over RGMII to a Realtek RTL8211F
 * (10/100/1000) on the DK, RJ45 connector CN16.  The PHY's MDIO address is
 * found at run time by tiku_eth_phy_scan().  The NUCLEO-N657X0-Q has no
 * Ethernet connector, and this driver refuses to build there.
 *
 * The MAC kernel clock is HCLK; the PHY supplies the 125 MHz transmit clock
 * on PF2.  Frames go out and come in through polled single-queue rings; there
 * are no interrupts.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_STM32N6_ETH_ARCH_H_
#define TIKU_STM32N6_ETH_ARCH_H_

#if !defined(TIKU_BOARD_STM32N6570_DK)
#error "tiku_eth_arch: ETH1 is wired to an RJ45 connector on the STM32N6570-DK only"
#endif
#if !(TIKU_DRV_ETH_ENABLE + 0)
#error "tiku_eth_arch: build with TIKU_DRV_ETH_ENABLE=1"
#endif

#include <stdint.h>

/** @brief Result of an Ethernet operation. */
typedef enum {
    TIKU_ETH_OK = 0,        /**< success                                    */
    TIKU_ETH_ERR_ARG,       /**< bad argument or range                      */
    TIKU_ETH_ERR_TIMEOUT,   /**< an MDIO transfer or a wait timed out       */
    TIKU_ETH_ERR_NOPHY,     /**< no PHY answered on any MDIO address        */
    TIKU_ETH_ERR_STATE,     /**< called before the step it depends on       */
    TIKU_ETH_ERR_DENIED,    /**< a RIF write did not stick (locked RIMC)    */
    TIKU_ETH_ERR_DMA,       /**< the DMA reported a fatal bus error         */
    TIKU_ETH_ERR_TX         /**< the descriptor came back with an error     */
} tiku_eth_err_t;

/** @brief Negotiated link speed. */
typedef enum {
    TIKU_ETH_SPEED_10 = 0,  /**< 10 Mbit/s   */
    TIKU_ETH_SPEED_100,     /**< 100 Mbit/s  */
    TIKU_ETH_SPEED_1000     /**< 1000 Mbit/s */
} tiku_eth_speed_t;

/** @brief PHY identity from MDIO registers 2 and 3. */
typedef struct {
    uint8_t  addr;          /**< MDIO address, 0..31                        */
    uint32_t oui;           /**< organisationally unique identifier, 22 bit */
    uint8_t  model;         /**< model number, 6 bit                        */
    uint8_t  revision;      /**< revision number, 4 bit                     */
} tiku_eth_phy_id_t;

/** @brief Link state read from the PHY. */
typedef struct {
    uint8_t          up;       /**< 1 when the link is up                    */
    uint8_t          full;     /**< 1 for full duplex                        */
    tiku_eth_speed_t speed;    /**< valid when up is 1                       */
} tiku_eth_link_t;

/**
 * @brief Bring ETH1 up as an RGMII MAC with working MDIO.
 *
 * Sets the RIF attributes of ETH1 and its bus master, the pad compensation,
 * the interface and kernel clock selects, the clock enables and the pins,
 * then runs the MAC software reset and picks the MDC divider from HCLK.  The
 * MAC transmitter and receiver stay off.
 *
 * @return TIKU_ETH_OK, TIKU_ETH_ERR_DENIED when a RIF read-back differs, or
 *         TIKU_ETH_ERR_TIMEOUT when the MAC reset does not finish
 */
tiku_eth_err_t tiku_eth_init(void);

/** @brief Read RIFSC_RIMC_ATTR6, the ETH1 bus-master attributes. */
uint32_t tiku_eth_rimc_attr(void);

/** @brief HCLK in Hz as decoded from the RCC clock tree. */
unsigned long tiku_eth_hclk_hz(void);

/**
 * @brief Read one PHY register over MDIO.
 *
 * @param phy  MDIO address, 0..31
 * @param reg  Register, 0..31
 * @param out  Receives the 16-bit value
 * @return TIKU_ETH_OK, TIKU_ETH_ERR_ARG, TIKU_ETH_ERR_STATE or
 *         TIKU_ETH_ERR_TIMEOUT
 */
tiku_eth_err_t tiku_eth_mdio_read(uint8_t phy, uint8_t reg, uint16_t *out);

/**
 * @brief Write one PHY register over MDIO.
 *
 * @param phy  MDIO address, 0..31
 * @param reg  Register, 0..31
 * @param val  16-bit value
 * @return TIKU_ETH_OK, TIKU_ETH_ERR_ARG, TIKU_ETH_ERR_STATE or
 *         TIKU_ETH_ERR_TIMEOUT
 */
tiku_eth_err_t tiku_eth_mdio_write(uint8_t phy, uint8_t reg, uint16_t val);

/**
 * @brief Find the PHY by reading registers 2 and 3, addresses 1 to 31, then 0.
 *
 * Address 0 goes last because the RTL8211F also answers broadcast writes
 * there.  The address found is remembered for the calls below.
 *
 * @param id  Receives the first responding PHY
 * @return TIKU_ETH_OK, TIKU_ETH_ERR_STATE before tiku_eth_init(), or
 *         TIKU_ETH_ERR_NOPHY when every address reads 0xFFFF
 */
tiku_eth_err_t tiku_eth_phy_scan(tiku_eth_phy_id_t *id);

/**
 * @brief Reset the PHY, turn off EEE, and run autonegotiation until link-up.
 *
 * EEE is turned off on the RTL8211F only; other parts are left as found.
 *
 * @param timeout_ms  Longest wait for link-up and negotiation complete
 * @return TIKU_ETH_OK when the link is up, TIKU_ETH_ERR_TIMEOUT when it is not
 *         up in time, TIKU_ETH_ERR_STATE before tiku_eth_phy_scan()
 */
tiku_eth_err_t tiku_eth_phy_start(uint32_t timeout_ms);

/**
 * @brief Read the negotiated link state from the PHY.
 *
 * @param link  Receives the state
 * @return TIKU_ETH_OK, TIKU_ETH_ERR_ARG, TIKU_ETH_ERR_STATE or
 *         TIKU_ETH_ERR_TIMEOUT
 */
tiku_eth_err_t tiku_eth_link_status(tiku_eth_link_t *link);

/**
 * @brief Program the MAC speed and duplex from a link state.
 *
 * @param link  A state with up set, from tiku_eth_link_status()
 * @return TIKU_ETH_OK, TIKU_ETH_ERR_ARG when the link is down, or
 *         TIKU_ETH_ERR_STATE before tiku_eth_init()
 */
tiku_eth_err_t tiku_eth_link_apply(const tiku_eth_link_t *link);

/** @brief Transmit state captured by tiku_eth_tx_diag(). */
typedef struct {
    uint32_t dmacsr;        /**< DMA channel 0 status                       */
    uint32_t txq0dr;        /**< MTL Tx queue 0 debug                       */
    uint32_t macrxtxsr;     /**< MAC Rx/Tx status                           */
    uint32_t txq0ur;        /**< Tx queue 0 underflow packet count          */
    uint32_t desc3;         /**< last descriptor word 3 after write-back    */
    uint32_t cur_desc;      /**< DMA's current descriptor address           */
    uint32_t mmc_good;      /**< MMC count of transmitted good packets      */
} tiku_eth_txdiag_t;

/**
 * @brief Set up the transmit ring and start the MAC and DMA transmit path.
 *
 * Marks the ring memory non-cacheable (MPU region TIKU_MPU_REGION_ETH) when
 * the core has that region, and otherwise cleans the D-cache around each
 * handoff.  The MAC transmitter turns on last, so the speed and duplex from
 * tiku_eth_link_apply() must already be in place.
 *
 * @param mac  Station address, 6 bytes
 * @return TIKU_ETH_OK, TIKU_ETH_ERR_ARG, or TIKU_ETH_ERR_STATE before
 *         tiku_eth_init() and tiku_eth_link_apply()
 */
tiku_eth_err_t tiku_eth_tx_start(const uint8_t mac[6]);

/**
 * @brief Send one frame and wait for the DMA to finish with it.
 *
 * The MAC pads a frame shorter than 60 bytes and appends the FCS.
 *
 * @param frame  Destination address through payload, no FCS
 * @param len    14 to 1514 bytes
 * @return TIKU_ETH_OK, TIKU_ETH_ERR_ARG, TIKU_ETH_ERR_STATE before
 *         tiku_eth_tx_start(), TIKU_ETH_ERR_TIMEOUT when the descriptor is
 *         still owned by the DMA after about 65 ms, TIKU_ETH_ERR_DMA on a
 *         fatal bus error, or TIKU_ETH_ERR_TX when the write-back flags an error
 */
tiku_eth_err_t tiku_eth_tx(const void *frame, uint16_t len);

/**
 * @brief Set up the receive ring and start the MAC and DMA receive path.
 *
 * The MAC accepts frames addressed to the station address and broadcast, and
 * strips the FCS.  The ring and its buffers sit in the block that
 * tiku_eth_tx_start() prepared.
 *
 * @return TIKU_ETH_OK, or TIKU_ETH_ERR_STATE before tiku_eth_tx_start()
 */
tiku_eth_err_t tiku_eth_rx_start(void);

/**
 * @brief Copy out the next received frame, if there is one.
 *
 * Frames with errors, split frames and frames longer than @p size are
 * dropped and counted by tiku_eth_rx_errors().  The frame is Ethernet header
 * through payload, without the FCS.
 *
 * @param buf   Receives the frame
 * @param size  Capacity of @p buf
 * @param len   Receives the frame length
 * @return 1 when a frame was copied, 0 when none is waiting
 */
uint8_t tiku_eth_rx_poll(uint8_t *buf, uint16_t size, uint16_t *len);

/** @brief Count of received frames dropped by tiku_eth_rx_poll(). */
uint32_t tiku_eth_rx_errors(void);

/** @brief Cycle-counter and MAC timestamps of the last frame sent. */
typedef struct {
    uint32_t t_enter;       /**< cycles: tiku_eth_tx() called                */
    uint32_t t_desc;        /**< cycles: descriptor handed over, tail written */
    uint32_t t_done;        /**< cycles: write-back seen, OWN clear          */
    uint32_t hw_s;          /**< MAC time at the start of the frame, seconds */
    uint32_t hw_ns;         /**< same, nanoseconds                           */
    uint8_t  hw_valid;      /**< 1 when the MAC stamped the frame            */
} tiku_eth_tx_stamp_t;

/** @brief Cycle-counter and MAC timestamps of the last frame received. */
typedef struct {
    uint32_t t_seen;        /**< cycles: ring poll saw the descriptor complete */
    uint32_t hw_s;          /**< MAC time at the start of the frame, seconds */
    uint32_t hw_ns;         /**< same, nanoseconds                           */
    uint8_t  hw_valid;      /**< 1 when the MAC stamped the frame            */
} tiku_eth_rx_stamp_t;

/**
 * @brief Start the MAC system time and stamp every frame, sent and received.
 *
 * The time base is HCLK; its period must be a whole number of nanoseconds
 * (200 MHz gives 5 ns).  The time starts at zero and is the MAC's own clock:
 * it is not synchronised to the cycle counter or to any other machine, so
 * only differences mean anything.  With stamping on, each received frame
 * uses two receive descriptors.
 *
 * @note Call after tiku_eth_link_apply() and before tiku_eth_tx_start().
 * @return TIKU_ETH_OK, TIKU_ETH_ERR_STATE when the transmitter is already
 *         running or HCLK has no whole-nanosecond period, or
 *         TIKU_ETH_ERR_TIMEOUT when the time does not load
 */
tiku_eth_err_t tiku_eth_ptp_start(void);

/** @brief Read the MAC system time. @return 1 on success, 0 before ptp_start */
uint8_t tiku_eth_ptp_now(uint32_t *s, uint32_t *ns);

/** @brief Stamps of the last frame sent by tiku_eth_tx(). */
void tiku_eth_last_tx(tiku_eth_tx_stamp_t *out);

/** @brief Stamps of the last frame returned by tiku_eth_rx_poll(). */
void tiku_eth_last_rx(tiku_eth_rx_stamp_t *out);

/** @brief Read the transmit status registers and the last write-back word. */
void tiku_eth_tx_diag(tiku_eth_txdiag_t *diag);

#endif /* TIKU_STM32N6_ETH_ARCH_H_ */
