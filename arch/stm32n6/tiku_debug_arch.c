/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_debug_arch.c - STM32N6 debug authentication through BSEC.
 *
 * The sequence follows ST's HAL_BSEC_UnlockDebug() and HAL_BSEC_ConfigDebug()
 * (STM32Cube_FW_N6 V1.4.0).  The authentication BSEC drives covers invasive
 * and non-invasive debug together, so opening it for the PMU also opens the
 * debug port; the board header says when that is acceptable.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <arch/stm32n6/tiku_device_select.h>

#include "tiku_debug_arch.h"
#include "tiku_stm32n6_regs.h"

static int s_status = TIKU_STM32N6_DEBUG_OPEN_DISABLED;

int tiku_stm32n6_debug_open(void) {
    uint32_t hdpl, want;

    /* BSEC registers read as zero until its clock runs. */
    TIKU_REG32(STM32N6_RCC_APB4HENR) |= STM32N6_RCC_APB4HENR_BSECEN;
    (void)TIKU_REG32(STM32N6_RCC_APB4HENR);

    /* Open at the level the core runs at now (HDPL1 for an image the boot
     * ROM started), so authentication takes effect at once. */
    hdpl = TIKU_REG32(STM32N6_BSEC_HDPLSR) & 0xFFUL;
    if (hdpl != STM32N6_BSEC_HDPL_0 && hdpl != STM32N6_BSEC_HDPL_1 &&
        hdpl != STM32N6_BSEC_HDPL_2 && hdpl != STM32N6_BSEC_HDPL_3) {
        s_status = TIKU_STM32N6_DEBUG_OPEN_BAD_HDPL;
        return s_status;
    }

    want = (hdpl << STM32N6_BSEC_DBGCR_AUTH_HDPL_POS) |
           STM32N6_BSEC_DBGCR_AUTH_SEC | STM32N6_BSEC_DBGCR_UNLOCK;
    TIKU_REG32(STM32N6_BSEC_AP_UNLOCK) = STM32N6_BSEC_AP_UNLOCK_KEY;
    TIKU_REG32(STM32N6_BSEC_DBGCR)     = want;

    s_status = (TIKU_REG32(STM32N6_BSEC_DBGCR) == want)
                   ? TIKU_STM32N6_DEBUG_OPEN_OK
                   : TIKU_STM32N6_DEBUG_OPEN_REFUSED;
    return s_status;
}

int tiku_stm32n6_debug_open_status(void) {
    return s_status;
}
