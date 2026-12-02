/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Jeremy Goh
 *
 * tiku_hspi_arch.c - STM32N6570-DK external PSRAM over XSPI1.
 *
 * H0 scaffold: every call checks its arguments and reports
 * TIKU_HSPI_ERR_STATE, as before a successful init.  The bodies land in H1
 * (init, identity, mode registers) through H5 (boot attach).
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

#include "tiku_hspi_arch.h"
#include "tiku_stm32n6_regs.h"

/** @brief What tiku_hspi_attach() last returned; not attached until it runs. */
static tiku_hspi_err_t hspi_boot_rc = TIKU_HSPI_ERR_STATE;

/** @brief Reject a range that does not lie inside the device. */
static int hspi_range_ok(uint32_t addr, uint32_t len) {
    return len != 0U && addr <= TIKU_HSPI_SIZE_BYTES &&
           len <= (TIKU_HSPI_SIZE_BYTES - addr);
}

tiku_hspi_err_t tiku_hspi_init(void) {
    return TIKU_HSPI_ERR_STATE;
}

tiku_hspi_err_t tiku_hspi_read_id(tiku_hspi_id_t *out) {
    if (out == NULL) {
        return TIKU_HSPI_ERR_ARG;
    }
    return TIKU_HSPI_ERR_STATE;
}

tiku_hspi_err_t tiku_hspi_reg_read(uint8_t mr, uint8_t *out) {
    (void)mr;
    if (out == NULL) {
        return TIKU_HSPI_ERR_ARG;
    }
    return TIKU_HSPI_ERR_STATE;
}

tiku_hspi_err_t tiku_hspi_reg_write(uint8_t mr, uint8_t val) {
    (void)mr;
    (void)val;
    return TIKU_HSPI_ERR_STATE;
}

tiku_hspi_err_t tiku_hspi_read(uint32_t addr, void *buf, uint32_t len) {
    if (buf == NULL || !hspi_range_ok(addr, len)) {
        return TIKU_HSPI_ERR_ARG;
    }
    return TIKU_HSPI_ERR_STATE;
}

tiku_hspi_err_t tiku_hspi_write(uint32_t addr, const void *buf, uint32_t len) {
    if (buf == NULL || !hspi_range_ok(addr, len)) {
        return TIKU_HSPI_ERR_ARG;
    }
    return TIKU_HSPI_ERR_STATE;
}

tiku_hspi_err_t tiku_hspi_mmap_enable(void) {
    return TIKU_HSPI_ERR_STATE;
}

tiku_hspi_err_t tiku_hspi_mmap_disable(void) {
    return TIKU_HSPI_OK;
}

tiku_hspi_err_t tiku_hspi_attach(void) {
    hspi_boot_rc = tiku_hspi_init();
    return hspi_boot_rc;
}

tiku_hspi_err_t tiku_hspi_boot_status(void) {
    return hspi_boot_rc;
}

unsigned long tiku_hspi_clock_hz(void) {
    return 0UL;
}

int tiku_hspi_ready(void) {
    return 0;
}

uint32_t tiku_hspi_errors(void) {
    return 0U;
}
