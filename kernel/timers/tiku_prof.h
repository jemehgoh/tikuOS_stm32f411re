/*
 * Tiku Operating System v0.06
 * Simple. Ubiquitous. Intelligence, Everywhere.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_prof.h - region profiler on the cycle counter (tiku_cycles).
 *
 * Times numbered regions of code in core cycles.  Region 0 is the kernel's
 * REGION_NPU, begun and ended by the NPU driver; applications number theirs
 * from TIKU_PROF_REGION_APP_FIRST.  Over region 0 the profiler also counts
 * reference-timer ticks and unexpected interrupts, for the serial harness's
 * timing_t (harness_protocol.md section 8).
 *
 * Unexpected interrupts: exceptions taken during region 0 (the PMU count)
 * minus entries into the handlers that mark themselves expected with
 * TIKU_PROF_IRQ_EXPECTED(): the kernel tick and the NPU.  Anything else
 * counts, PendSV and faults included, since it lengthens the run.  A thread
 * switch is one: an image that reports irq_npu, such as the serial harness,
 * must start no threads.
 *
 * Built with TIKU_PROF_ENABLE=1; otherwise every call here compiles to
 * nothing and the snapshot reads as "profiling off".  Call begin and end
 * from process context only, never from an interrupt handler.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TIKU_PROF_H_
#define TIKU_PROF_H_

#include <stdint.h>
#include <string.h>
#include <kernel/timers/tiku_cycles.h>

/*---------------------------------------------------------------------------*/
/* REGIONS AND SOURCES                                                       */
/*---------------------------------------------------------------------------*/

/** @brief The NPU run, from the input cache clean to the output invalidate. */
#define TIKU_PROF_REGION_NPU        0u
/** @brief First region number free for applications. */
#define TIKU_PROF_REGION_APP_FIRST  1u

#ifndef TIKU_PROF_MAX_REGIONS
#define TIKU_PROF_MAX_REGIONS       8u
#endif
#if TIKU_PROF_MAX_REGIONS > 16u
#error "TIKU_PROF_MAX_REGIONS is at most 16: valid is 16 bits"
#endif

/** @brief Interrupt sources expected during region 0. */
enum {
    TIKU_PROF_IRQ_TICK = 0,     /**< kernel tick (and htimer, same vector) */
    TIKU_PROF_IRQ_NPU,          /**< NPU end of epoch */
    TIKU_PROF_IRQ_SOURCES
};

/** @brief One image's measurements, from tiku_prof_snapshot(). */
typedef struct {
    uint32_t cpu_hz;            /**< cycle rate: divide cyc[] by it */
    uint32_t ref_hz;            /**< reference rate; 0 = no reference */
    uint32_t cyc[TIKU_PROF_MAX_REGIONS];  /**< cycles per region */
    uint32_t ref_npu;           /**< reference ticks over region 0 */
    uint16_t irq_npu;           /**< unexpected interrupts in region 0 */
    uint16_t valid;             /**< bit n set: cyc[n] measured */
    uint8_t  irq_valid;         /**< 0: interrupts were not counted */
} tiku_prof_snapshot_t;

#if (TIKU_PROF_ENABLE + 0)

/*---------------------------------------------------------------------------*/
/* STATE (read through the functions below; the inlines need it visible)     */
/*---------------------------------------------------------------------------*/

extern uint8_t                tiku_prof_on_;
extern uint16_t               tiku_prof_started_;
extern uint16_t               tiku_prof_valid_;
extern tiku_cycles_t          tiku_prof_t0_[TIKU_PROF_MAX_REGIONS];
extern uint32_t               tiku_prof_cyc_[TIKU_PROF_MAX_REGIONS];
extern volatile uint16_t      tiku_prof_irq_count_[TIKU_PROF_IRQ_SOURCES];

void tiku_prof_npu_mark_begin_(void);
void tiku_prof_npu_mark_end_(void);

/**
 * @brief Count one entry into an expected interrupt handler.
 *
 * First statement of the handler.  Each source has its own counter, written
 * only by its handler, so handlers that preempt each other lose no count.
 */
#define TIKU_PROF_IRQ_EXPECTED(src)  (tiku_prof_irq_count_[(src)]++)

/*---------------------------------------------------------------------------*/
/* API                                                                       */
/*---------------------------------------------------------------------------*/

/**
 * @brief Start the cycle counter and measure the begin/end overhead.
 *
 * Profiling starts disabled: see tiku_prof_enable().
 */
void tiku_prof_init(void);

/**
 * @brief Turn recording on or off.
 *
 * While off, begin and end record nothing and the snapshot's valid is 0.
 *
 * @param on  Nonzero to record
 */
void tiku_prof_enable(int on);

/**
 * @brief Cycles an empty begin/end pair measures, the same for every region.
 * @return The smallest of 16 tries at tiku_prof_init()
 */
uint32_t tiku_prof_overhead(void);

/**
 * @brief Start timing region @p r.
 *
 * The cycle counter is read last; region 0's extra samples come before it,
 * outside the measured span.
 *
 * @param r  Region number, below TIKU_PROF_MAX_REGIONS
 */
static inline void tiku_prof_begin(unsigned r)
{
    if (!tiku_prof_on_ || r >= TIKU_PROF_MAX_REGIONS) {
        return;
    }
    if (r == TIKU_PROF_REGION_NPU) {
        tiku_prof_npu_mark_begin_();
    }
    tiku_prof_started_ |= (uint16_t)(1u << r);
    tiku_prof_t0_[r] = tiku_cycles_now();
}

/**
 * @brief Stop timing region @p r and record its cycles.
 *
 * The cycle counter is read first; region 0's extra samples come after it.
 * Does nothing for a region not begun since the last snapshot.
 *
 * @param r  Region number, as given to tiku_prof_begin()
 */
static inline void tiku_prof_end(unsigned r)
{
    tiku_cycles_t t1 = tiku_cycles_now();

    if (!tiku_prof_on_ || r >= TIKU_PROF_MAX_REGIONS ||
        (tiku_prof_started_ & (1u << r)) == 0u) {
        return;
    }
    tiku_prof_cyc_[r] = tiku_cycles_delta(tiku_prof_t0_[r], t1);
    tiku_prof_started_ &= (uint16_t)~(1u << r);
    tiku_prof_valid_ |= (uint16_t)(1u << r);
    if (r == TIKU_PROF_REGION_NPU) {
        tiku_prof_npu_mark_end_();
    }
}

/**
 * @brief Copy out this image's measurements, then clear them.
 *
 * Call once per image, outside any region: reading the CPU rate can take
 * a few milliseconds after a clock change.
 *
 * @param out  Filled in full
 */
void tiku_prof_snapshot(tiku_prof_snapshot_t *out);

/**
 * @brief Times region 0 counted more expected interrupts than exceptions.
 *
 * Each such run reports irq_npu 0.  Nonzero means the counts disagree,
 * which the acceptance test checks never happens.
 *
 * @return Count since boot
 */
uint32_t tiku_prof_irq_mismatches(void);

#else /* !TIKU_PROF_ENABLE: everything compiles away */

#define TIKU_PROF_IRQ_EXPECTED(src)  ((void)0)

static inline void     tiku_prof_init(void) { }
static inline void     tiku_prof_enable(int on) { (void)on; }
static inline uint32_t tiku_prof_overhead(void) { return 0u; }
static inline void     tiku_prof_begin(unsigned r) { (void)r; }
static inline void     tiku_prof_end(unsigned r) { (void)r; }
static inline void     tiku_prof_snapshot(tiku_prof_snapshot_t *out)
{
    memset(out, 0, sizeof *out);
}
static inline uint32_t tiku_prof_irq_mismatches(void) { return 0u; }

#endif /* TIKU_PROF_ENABLE */

#endif /* TIKU_PROF_H_ */
