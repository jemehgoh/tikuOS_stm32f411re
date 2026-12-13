/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Jeremy Goh
 *
 * tiku_hspi_arch.h - STM32N6570-DK external PSRAM over XSPI1 (hexadeca-SPI).
 *
 * The DK carries an AP Memory APS256XX, 32 MB, x16 DDR, on port 1 of the XSPI
 * I/O manager.  XSPI1 maps it at 0x90000000 for both reads and writes; the
 * NUCLEO-N657X0-Q has no such part, and this driver refuses to build there.
 *
 * It follows the XSPI2 NOR driver's conventions (tiku_ospi_arch.h): a fixed
 * layout of byte offsets into the device below, a window opened at boot, and
 * consumers that form pointers as TIKU_HSPI_MMAP_BASE + a slot address after
 * tiku_hspi_ready() and tiku_hspi_mmap_enable().  The linker script knows
 * nothing about the PSRAM.
 *
 * Unlike the NOR, the window stays up: the LTDC and DCMIPP stream through it,
 * and a window taken down stalls them on the bus.  Only the mode-register
 * calls run indirect, and they reopen the window before they return.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_STM32N6_HSPI_ARCH_H_
#define TIKU_STM32N6_HSPI_ARCH_H_

#if !defined(TIKU_BOARD_STM32N6570_DK)
#error "tiku_hspi_arch: the XSPI1 PSRAM is fitted on the STM32N6570-DK only"
#endif
#if !(TIKU_DRV_HSPI_ENABLE + 0)
#error "tiku_hspi_arch: build with TIKU_DRV_HSPI_ENABLE=1 (the DK's default)"
#endif

#include <stddef.h>
#include <stdint.h>

/** @brief Result of a PSRAM operation. */
typedef enum {
    TIKU_HSPI_OK = 0,       /**< success                                   */
    TIKU_HSPI_ERR_ARG,      /**< bad argument or range                     */
    TIKU_HSPI_ERR_TIMEOUT,  /**< a wait timed out or a transfer failed     */
    TIKU_HSPI_ERR_ID,       /**< the device answered with a wrong identity */
    TIKU_HSPI_ERR_STATE,    /**< called before a successful init           */
    TIKU_HSPI_ERR_TIER,     /**< ready, but the tier allocator refused it  */
} tiku_hspi_err_t;

/** @brief How the CPU caches the window (MPU region TIKU_MPU_REGION_HSPI). */
typedef enum {
    TIKU_HSPI_CACHE_WB = 0, /**< write-back, R/W allocate: after a good init */
    TIKU_HSPI_CACHE_WT,     /**< write-through, read allocate               */
    TIKU_HSPI_CACHE_OFF,    /**< Device: uncached, no speculation           */
} tiku_hspi_cache_t;

/** @brief Identity read from the device's mode registers. */
typedef struct {
    uint8_t vendor;     /**< MR1[4:0], TIKU_HSPI_VENDOR_APMEMORY expected */
    uint8_t density;    /**< MR2[2:0], TIKU_HSPI_DENSITY_256M expected    */
    uint8_t generation; /**< MR2[4:3], device generation minus one        */
} tiku_hspi_id_t;

/* APS256XX: 256 Mbit = 32 MB, x16 DDR.  Vendor and density codes per ST's
 * aps256xx.h (APS256XX_MR1_VENDOR_ID_APM, APS256XX_MR2_DENSITY_256_MB). */
#define TIKU_HSPI_SIZE_BYTES        0x02000000UL
#define TIKU_HSPI_VENDOR_APMEMORY   0x0DU
#define TIKU_HSPI_DENSITY_256M      0x07U

/**
 * @brief Interface clock the driver brings the PSRAM to: 200 MHz, or 50 MHz.
 *
 * XSPI1 has its own divider, IC4 (PLL1 / 6 = 200 MHz kernel clock), not IC3,
 * which the NOR on XSPI2 keeps at 50 MHz.  The controller starts with its
 * prescaler at 4 (50 MHz) for the reset, the mode-register writes and the
 * identity check, then drops it to 1, which makes it recalibrate its delay
 * line.  50 keeps the prescaler at 4 for good (the old bus rate), as a
 * fallback to build with.  The Makefile's TIKU_HSPI_CLOCK_MHZ sets it.
 *
 * tiku_hspi_clock_hz() reports what is actually running: init falls back to
 * 50 MHz when the identity check fails at 200.
 */
#ifndef TIKU_HSPI_CLOCK_MHZ
#define TIKU_HSPI_CLOCK_MHZ         200U
#endif
#if (TIKU_HSPI_CLOCK_MHZ != 200U) && (TIKU_HSPI_CLOCK_MHZ != 50U)
#error "TIKU_HSPI_CLOCK_MHZ must be 200 or 50"
#endif
#define TIKU_HSPI_CLOCK_HZ          ((unsigned long)TIKU_HSPI_CLOCK_MHZ * 1000000UL)

/** @brief Base of the memory-mapped window, reads and writes alike. */
#define TIKU_HSPI_MMAP_BASE         0x90000000UL

/* PSRAM layout of the 32 MB device:
 *
 *   0x0000000  frame slot   4 MB  fixed DMA buffers: LTDC layers, DCMIPP targets
 *   0x0400000  tier        27 MB  TIKU_MEM_PSRAM, attached at boot
 *   0x1F00000  NPU slot     1 MB  Neural-ART working RAM (data only)
 *
 * Growing the frame slot is one constant; the tier takes the rest.  The slot
 * is used only through TIKU_HSPI_MMAP_BASE + TIKU_HSPI_FRAME_ADDR, and each
 * user asserts its buffers fit in TIKU_HSPI_FRAME_BYTES.
 *
 * The NPU slot exists only with TIKU_NPU_EXEC_PSRAM=1 (the Makefile's default
 * on a build with both the NPU and this driver); without it the tier runs to
 * the end of the device, 28 MB, as before.  It is its own MPU region, like
 * the rest of the window execute-never: an XIP-mode model keeps only its
 * data there and runs its code from the NOR; see tiku_hspi_npu_slot().  The
 * tier never hands the slot out.
 *
 * TIKU_NPU_EXT_PSRAM=1 (it needs TIKU_NPU_EXEC_PSRAM=1) grows the slot with an
 * ext part, TIKU_HSPI_NPU_EXT_BYTES (3 MB), right above the working-RAM part,
 * for a model's external activation RAM (relocatable pool id 1; see
 * tiku_hspi_npu_ext_slot()).  The slot is then TIKU_HSPI_NPU_BYTES = working
 * RAM part + ext part, still one MPU region, and the tier shrinks by the ext
 * part (27 MB to 24 MB):
 *
 *   TIKU_HSPI_NPU_ADDR                      working-RAM part, 1 MB
 *   TIKU_HSPI_NPU_ADDR + EXEC_BYTES         ext part
 *   TIKU_HSPI_SIZE_BYTES                    end of the device
 */
#ifndef TIKU_NPU_EXEC_PSRAM
#define TIKU_NPU_EXEC_PSRAM         0
#endif
#ifndef TIKU_NPU_EXT_PSRAM
#define TIKU_NPU_EXT_PSRAM          0
#endif
#ifndef TIKU_HSPI_NPU_EXEC_BYTES
#if TIKU_NPU_EXEC_PSRAM
#define TIKU_HSPI_NPU_EXEC_BYTES    (1UL * 1024UL * 1024UL)
#else
#define TIKU_HSPI_NPU_EXEC_BYTES    0UL
#endif
#endif
#ifndef TIKU_HSPI_NPU_EXT_BYTES
#if TIKU_NPU_EXT_PSRAM
#define TIKU_HSPI_NPU_EXT_BYTES     (3UL * 1024UL * 1024UL)
#else
#define TIKU_HSPI_NPU_EXT_BYTES     0UL
#endif
#endif
#define TIKU_HSPI_NPU_BYTES         (TIKU_HSPI_NPU_EXEC_BYTES + \
                                     TIKU_HSPI_NPU_EXT_BYTES)
#define TIKU_HSPI_FRAME_ADDR        0x0000000UL
#define TIKU_HSPI_FRAME_BYTES       (4UL * 1024UL * 1024UL)
#define TIKU_HSPI_TIER_ADDR         (TIKU_HSPI_FRAME_ADDR + TIKU_HSPI_FRAME_BYTES)
#define TIKU_HSPI_NPU_ADDR          (TIKU_HSPI_SIZE_BYTES - TIKU_HSPI_NPU_BYTES)
#define TIKU_HSPI_TIER_BYTES        (TIKU_HSPI_NPU_ADDR - TIKU_HSPI_TIER_ADDR)

/** @brief Last byte of the execute-never window region, below the NPU slot. */
#define TIKU_HSPI_WINDOW_LIMIT      (TIKU_HSPI_MMAP_BASE + TIKU_HSPI_NPU_ADDR - 1UL)

_Static_assert((TIKU_HSPI_FRAME_ADDR % 4096UL) == 0U,
               "hspi frame slot must be 4 KB aligned");
_Static_assert((TIKU_HSPI_TIER_ADDR % 4096UL) == 0U,
               "hspi tier must be 4 KB aligned");
_Static_assert((TIKU_HSPI_NPU_EXEC_BYTES % 4096UL) == 0U,
               "hspi NPU working-RAM part must be a multiple of 4 KB");
_Static_assert((TIKU_HSPI_NPU_EXT_BYTES % 4096UL) == 0U,
               "hspi NPU ext part must be a multiple of 4 KB");
_Static_assert(TIKU_HSPI_NPU_EXT_BYTES == 0UL ||
                   TIKU_HSPI_NPU_EXEC_BYTES != 0UL,
               "the hspi NPU ext part needs the working-RAM part "
               "(TIKU_NPU_EXT_PSRAM needs TIKU_NPU_EXEC_PSRAM)");
_Static_assert(TIKU_HSPI_NPU_BYTES < TIKU_HSPI_SIZE_BYTES &&
                   TIKU_HSPI_TIER_ADDR < TIKU_HSPI_NPU_ADDR,
               "hspi frame and NPU slots leave no room for the tier");

/**
 * @brief Bring up XSPI1, its pins and the VDDIO2 pads, program the device's
 *        mode registers, check the identity, then open the window.
 *
 * Never writes or resets the XSPI I/O manager: XSPI2 is already serving the
 * NOR through it when this runs, and the NOR driver must have set it up
 * first.  Takes its own kernel clock, IC4 (PLL1 divided to 200 MHz), and
 * leaves IC3, the NOR's, alone; PLL1 must be locked and divide to 200 MHz.
 * Idempotent: once ready, returns TIKU_HSPI_OK without touching the
 * hardware.
 *
 * Enables the MPU (PRIVDEFENA: the rest of the map is unchanged) with region
 * TIKU_MPU_REGION_HSPI over the window up to TIKU_HSPI_WINDOW_LIMIT (all 32 MB
 * without the NPU slot), execute-never: write-back on success, Device on
 * failure, so a dead aperture is never speculated into.  With the NPU slot,
 * region TIKU_MPU_REGION_HSPI_NPU covers it (both parts) with the same
 * attribute, also execute-never.
 * Region TIKU_MPU_REGION_HSPI_GUARD makes the rest of the XSPI1 aperture
 * (0x92000000-0x9FFFFFFF) Device, execute-never.
 *
 * A failed init can be retried.  Test builds can force a failure with
 * TIKU_HSPI_FAULT_INJECT: 1 identity, 2 timeout, 3 clock precondition.
 *
 * @return TIKU_HSPI_OK; TIKU_HSPI_ERR_STATE when PLL1 cannot give IC4 200 MHz
 *         or the I/O manager is not as the NOR driver leaves it; TIKU_HSPI_ERR_TIMEOUT or
 *         TIKU_HSPI_ERR_ID with the driver left unusable
 */
tiku_hspi_err_t tiku_hspi_init(void);

/**
 * @brief Read the identity from MR1 and MR2.
 *
 * @param out  Receives the identity
 * @return TIKU_HSPI_OK, TIKU_HSPI_ERR_ARG for NULL @p out,
 *         TIKU_HSPI_ERR_STATE before init, or TIKU_HSPI_ERR_TIMEOUT
 * @note Runs indirect and reopens the window: bring-up only, never while a
 *       DMA master reads or writes the PSRAM.
 */
tiku_hspi_err_t tiku_hspi_read_id(tiku_hspi_id_t *out);

/**
 * @brief Read one mode register.
 *
 * @param mr   Mode register number: 0, 1, 2, 3, 4 or 8
 * @param out  Receives the value
 * @return TIKU_HSPI_OK, TIKU_HSPI_ERR_ARG for another @p mr or NULL @p out,
 *         TIKU_HSPI_ERR_STATE before init, or TIKU_HSPI_ERR_TIMEOUT
 * @note Same restriction as tiku_hspi_read_id().
 */
tiku_hspi_err_t tiku_hspi_reg_read(uint8_t mr, uint8_t *out);

/**
 * @brief Write one mode register.
 *
 * MR1..MR3 are read-only.  MR6 is refused: it puts the part into half-sleep or
 * deep power-down, which the live window cannot survive.
 *
 * @param mr   Mode register number: 0, 4 or 8
 * @param val  Value
 * @return TIKU_HSPI_OK, TIKU_HSPI_ERR_ARG for another @p mr,
 *         TIKU_HSPI_ERR_STATE before init, or TIKU_HSPI_ERR_TIMEOUT
 * @note Same restriction as tiku_hspi_read_id().
 */
tiku_hspi_err_t tiku_hspi_reg_write(uint8_t mr, uint8_t val);

/*
 * Cache rules for direct-pointer users of the window (TIKU_HSPI_MMAP_BASE +
 * offset), as for AXISRAM.  The window is write-back, so these are required,
 * not advisory: clean the D-cache over a buffer after the CPU writes it and
 * before a DMA master reads it; invalidate it after a DMA master writes and
 * before the CPU reads (clean-and-invalidate when the buffer's edges share
 * lines with other data).  tiku_hspi_read()/tiku_hspi_write() do this
 * themselves.  Mapped accesses report failures as bus faults, not return
 * codes.
 */

/**
 * @brief Copy out of the PSRAM through the window.
 *
 * Cleans, then invalidates, the D-cache over the range first, so data a DMA
 * master wrote is seen and no dirty line sharing the range's edges is lost.
 *
 * @param addr  Byte offset into the device
 * @param buf   Destination
 * @param len   Byte count
 * @return TIKU_HSPI_OK, TIKU_HSPI_ERR_ARG, TIKU_HSPI_ERR_STATE before init,
 *         or TIKU_HSPI_ERR_TIMEOUT if the window would not reopen
 */
tiku_hspi_err_t tiku_hspi_read(uint32_t addr, void *buf, uint32_t len);

/**
 * @brief Copy into the PSRAM through the window.
 *
 * Cleans the D-cache over the range afterwards, so a DMA master sees the data.
 *
 * @param addr  Byte offset into the device
 * @param buf   Source
 * @param len   Byte count
 * @return TIKU_HSPI_OK, TIKU_HSPI_ERR_ARG, TIKU_HSPI_ERR_STATE before init,
 *         or TIKU_HSPI_ERR_TIMEOUT if the window would not reopen
 */
tiku_hspi_err_t tiku_hspi_write(uint32_t addr, const void *buf, uint32_t len);

/**
 * @brief Open the read/write window at TIKU_HSPI_MMAP_BASE.
 *
 * Idempotent: an open window returns TIKU_HSPI_OK at once.
 *
 * @return TIKU_HSPI_OK, TIKU_HSPI_ERR_STATE before init, or
 *         TIKU_HSPI_ERR_TIMEOUT
 */
tiku_hspi_err_t tiku_hspi_mmap_enable(void);

/**
 * @brief Take the window down.
 *
 * Cleans the whole D-cache and makes the region Device first, with interrupts
 * masked, so no write-back line or speculative read reaches the controller
 * outside mapped mode.  tiku_hspi_mmap_enable() restores the cache mode.
 *
 * @return TIKU_HSPI_OK, or TIKU_HSPI_ERR_TIMEOUT
 * @note Stop every DMA master using the PSRAM first (LTDC layers, DCMIPP
 *       pipes): their accesses stall while the window is down.  CPU code
 *       must not touch the window until it is reopened.
 */
tiku_hspi_err_t tiku_hspi_mmap_disable(void);

/**
 * @brief Change how the CPU caches the window (bring-up and tests).
 *
 * Cleans and invalidates the whole D-cache with interrupts masked, then
 * reprograms the region.  Init leaves TIKU_HSPI_CACHE_WB.
 *
 * @param mode  TIKU_HSPI_CACHE_WB, _WT or _OFF
 * @return TIKU_HSPI_OK, TIKU_HSPI_ERR_ARG, or TIKU_HSPI_ERR_STATE before a
 *         successful init
 */
tiku_hspi_err_t tiku_hspi_cache_set(tiku_hspi_cache_t mode);

/** @brief Cache mode the open window has. @return The mode */
tiku_hspi_cache_t tiku_hspi_cache_get(void);

/**
 * @brief Boot entry: init, then attach the tier region as TIKU_MEM_PSRAM.
 *
 * The boot calls this from tiku_boot_init_memory() when the board sets
 * TIKU_BOARD_HSPI_TIER.  Non-fatal for the boot: on failure the tier stays
 * detached and tiku_hspi_boot_status() reports why.  Idempotent: with the
 * tier already attached over TIKU_HSPI_TIER_ADDR/TIKU_HSPI_TIER_BYTES it
 * returns TIKU_HSPI_OK.  After tiku_tier_detach_psram() it attaches again.
 *
 * @return TIKU_HSPI_OK; an init error; or TIKU_HSPI_ERR_TIER when the tier
 *         allocator refused the range (the driver itself stays ready)
 */
tiku_hspi_err_t tiku_hspi_attach(void);

/**
 * @brief Report the result of the last tiku_hspi_attach().
 *
 * @return TIKU_HSPI_OK, the error tiku_hspi_attach() returned, or
 *         TIKU_HSPI_ERR_STATE when it never ran
 */
tiku_hspi_err_t tiku_hspi_boot_status(void);

/**
 * @brief Report whether TIKU_MEM_PSRAM is attached over this driver's tier
 *        region right now.
 *
 * Asks the tier allocator, so a later tiku_tier_detach_psram() shows here.
 *
 * @return 1 when attached over TIKU_HSPI_TIER_ADDR, else 0
 */
int tiku_hspi_tier_attached(void);

/**
 * @brief Report the working-RAM part of the NPU slot, when a model's working
 *        RAM can go in it.
 *
 * An XIP-mode Neural-ART model keeps its data, GOT, .bss and epoch-controller
 * blobs here (TIKU_NPU_EXEC_PSRAM); its code runs from the NOR.  The slot is
 * execute-never.  Succeeds only while the driver is ready, the window is up
 * and its cache mode is not OFF: on Device memory the installer's copies
 * could make unaligned accesses, which fault.
 *
 * Only the working-RAM part (TIKU_HSPI_NPU_EXEC_BYTES): with
 * TIKU_NPU_EXT_PSRAM the ext part above it is tiku_hspi_npu_ext_slot()'s.
 *
 * @param base   Receives the part's mapped address (32-byte aligned)
 * @param bytes  Receives its size
 * @return 0, or -1 when there is no slot (built without TIKU_NPU_EXEC_PSRAM),
 *         the driver is not ready or its window is down, the cache mode is
 *         OFF, or an argument is NULL
 * @note Do not take the window down (tiku_hspi_mmap_disable()) or set the
 *       cache mode to OFF while a model is installed in the slot: the worker
 *       and the NPU interrupt read the model's relocated data (epoch blocks,
 *       GOT) there, and would fault.  Mode-register commands are safe for
 *       the CPU, since they run with interrupts masked, but they stall the
 *       NPU's reads of the slot for their duration, like any bus master.
 */
int tiku_hspi_npu_slot(uintptr_t *base, size_t *bytes);

/**
 * @brief Report the ext part of the NPU slot, when a model's external
 *        activation RAM can go in it.
 *
 * A model compiled with a writable external pool (relocatable pool id 1,
 * rt_ctx.ext_ram_sz) keeps its activations that did not fit the NPU SRAM
 * here (TIKU_NPU_EXT_PSRAM).  Same region, attribute and conditions as
 * tiku_hspi_npu_slot(), and the same rules for the window and the cache
 * mode; the NPU, not the CPU, reads and writes it.  It starts right above
 * the working-RAM part and ends at the end of the device.
 *
 * @param base   Receives the part's mapped address (32-byte aligned)
 * @param bytes  Receives its size (TIKU_HSPI_NPU_EXT_BYTES)
 * @return 0, or -1 when there is no ext part (built without
 *         TIKU_NPU_EXT_PSRAM), the driver is not ready or its window is
 *         down, the cache mode is OFF, or an argument is NULL
 */
int tiku_hspi_npu_ext_slot(uintptr_t *base, size_t *bytes);

/**
 * @brief Report the clock the PSRAM is being driven at.
 *
 * @return Interface clock in Hz (TIKU_HSPI_CLOCK_HZ, or 50 MHz after a
 *         fall-back), or 0 before a successful init
 */
unsigned long tiku_hspi_clock_hz(void);

/**
 * @brief Report whether init has succeeded this boot.
 *
 * @return 1 when the driver is usable
 */
int tiku_hspi_ready(void);

/**
 * @brief Count of transfer errors the controller has latched.
 *
 * @return Error count since boot
 */
uint32_t tiku_hspi_errors(void);

#endif /* TIKU_STM32N6_HSPI_ARCH_H_ */
