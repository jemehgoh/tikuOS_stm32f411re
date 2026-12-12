/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_debug_arch.h - STM32N6 debug authentication through BSEC.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_STM32N6_DEBUG_ARCH_H_
#define TIKU_STM32N6_DEBUG_ARCH_H_

#include <stdint.h>

/** @brief tiku_stm32n6_debug_open() result: DBGCR holds what was written. */
#define TIKU_STM32N6_DEBUG_OPEN_OK          0
/** @brief Not attempted: built with TIKU_BOARD_DEBUG_OPEN=0. */
#define TIKU_STM32N6_DEBUG_OPEN_DISABLED    (-1)
/** @brief Not attempted: HDPLSR held no known level code. */
#define TIKU_STM32N6_DEBUG_OPEN_BAD_HDPL    (-2)
/** @brief Written, but DBGCR reads back otherwise (it takes one write per
 *         reset, and something earlier wrote it). */
#define TIKU_STM32N6_DEBUG_OPEN_REFUSED     (-3)

/**
 * @brief Open Secure and Non-secure debug authentication at the current HDPL.
 *
 * Enables the BSEC clock, unlocks the debug access port and writes DBGCR.
 * Runs once, from the boot, when TIKU_BOARD_DEBUG_OPEN is 1.  Lets the PMU
 * count in Secure state, and lets a debugger in: see the board header.
 *
 * @return One of TIKU_STM32N6_DEBUG_OPEN_*
 */
int tiku_stm32n6_debug_open(void);

/**
 * @brief Result of the boot's tiku_stm32n6_debug_open().
 * @return One of TIKU_STM32N6_DEBUG_OPEN_*
 */
int tiku_stm32n6_debug_open_status(void);

#endif /* TIKU_STM32N6_DEBUG_ARCH_H_ */
