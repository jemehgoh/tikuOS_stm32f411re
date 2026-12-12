/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_prof.c - region profiler: state, overhead calibration, region 0's
 * reference and interrupt samples, snapshot.
 *
 * Built only with TIKU_PROF_ENABLE=1.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_prof.h"

#include <hal/tiku_cpu.h>

/* Region used to calibrate the overhead; cleared afterwards. */
#define PROF_CAL_REGION     (TIKU_PROF_MAX_REGIONS - 1u)
#define PROF_CAL_TRIES      16u

uint8_t           tiku_prof_on_;
uint16_t          tiku_prof_started_;
uint16_t          tiku_prof_valid_;
tiku_cycles_t     tiku_prof_t0_[TIKU_PROF_MAX_REGIONS];
uint32_t          tiku_prof_cyc_[TIKU_PROF_MAX_REGIONS];
volatile uint16_t tiku_prof_irq_count_[TIKU_PROF_IRQ_SOURCES];

static uint32_t s_overhead;
static uint32_t s_mismatches;

/* Region 0 samples, taken at begin and turned into deltas at end. */
static uint32_t s_ref0;
static uint16_t s_exc0;
static uint16_t s_exp0;
static uint32_t s_ref_npu;
static uint16_t s_irq_npu;

/* Sum of the expected-handler entry counts, modulo 2^16 like the PMU. */
static uint16_t expected_now(void)
{
    uint16_t sum = 0u;
    unsigned i;

    for (i = 0u; i < (unsigned)TIKU_PROF_IRQ_SOURCES; i++) {
        sum = (uint16_t)(sum + tiku_prof_irq_count_[i]);
    }
    return sum;
}

void
tiku_prof_npu_mark_begin_(void)
{
    /* Together, so an interrupt lands in both counts or in neither. */
    tiku_atomic_enter();
    s_exc0 = tiku_cycles_exc_now();
    s_exp0 = expected_now();
    tiku_atomic_exit();
    s_ref0 = tiku_cycles_ref_now();
}

void
tiku_prof_npu_mark_end_(void)
{
    uint32_t ref1 = tiku_cycles_ref_now();
    uint16_t exc1, exp1;
    int32_t  unexpected;

    tiku_atomic_enter();
    exc1 = tiku_cycles_exc_now();
    exp1 = expected_now();
    tiku_atomic_exit();

    s_ref_npu = ref1 - s_ref0;
    unexpected = (int32_t)tiku_cycles_exc_delta(s_exc0, exc1) -
                 (int32_t)(uint16_t)(exp1 - s_exp0);
    if (unexpected < 0) {
        /* More expected entries than exceptions: the counts disagree. */
        s_mismatches++;
        unexpected = 0;
    }
    s_irq_npu = (uint16_t)unexpected;
}

void
tiku_prof_init(void)
{
    uint32_t best = 0xFFFFFFFFUL;
    unsigned i;

    (void)tiku_cycles_init();
    /* A port may measure its cycle rate on the first query (the N6 spends
     * about 4.5 ms against LPTIM1).  Take that here, not inside the first
     * region of a caller that converts cycles to time. */
    (void)tiku_cycles_hz();

    /* Overhead of an empty pair.  Region 0's extra samples sit outside the
     * measured span, so one figure holds for every region. */
    tiku_prof_on_ = 1u;
    for (i = 0u; i < PROF_CAL_TRIES; i++) {
        tiku_prof_begin(PROF_CAL_REGION);
        tiku_prof_end(PROF_CAL_REGION);
        if (tiku_prof_cyc_[PROF_CAL_REGION] < best) {
            best = tiku_prof_cyc_[PROF_CAL_REGION];
        }
    }
    s_overhead = best;

    tiku_prof_on_ = 0u;
    tiku_prof_started_ = 0u;
    tiku_prof_valid_ = 0u;
    memset(tiku_prof_cyc_, 0, sizeof tiku_prof_cyc_);
    s_ref_npu = 0u;
    s_irq_npu = 0u;
}

void
tiku_prof_enable(int on)
{
    tiku_prof_on_ = on ? 1u : 0u;
}

uint32_t
tiku_prof_overhead(void)
{
    return s_overhead;
}

void
tiku_prof_snapshot(tiku_prof_snapshot_t *out)
{
    memset(out, 0, sizeof *out);
    out->cpu_hz    = tiku_cycles_hz();
    out->ref_hz    = tiku_cycles_ref_hz();
    out->valid     = tiku_prof_valid_;
    out->irq_valid = (uint8_t)tiku_cycles_exc_available();
    memcpy(out->cyc, tiku_prof_cyc_, sizeof out->cyc);
    if ((tiku_prof_valid_ & (1u << TIKU_PROF_REGION_NPU)) != 0u) {
        out->ref_npu = s_ref_npu;
        out->irq_npu = out->irq_valid ? s_irq_npu : 0u;
    }

    /* A region begun and not yet ended keeps its start. */
    tiku_prof_valid_ = 0u;
    memset(tiku_prof_cyc_, 0, sizeof tiku_prof_cyc_);
    s_ref_npu = 0u;
    s_irq_npu = 0u;
}

uint32_t
tiku_prof_irq_mismatches(void)
{
    return s_mismatches;
}
