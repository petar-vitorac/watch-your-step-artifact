#include <stdint.h>
#include <stdlib.h>   /* abort() */
#include <stdio.h>    /* vsnprintf */
#include <stdarg.h>

#include "thread_data.h"
#include "arch.h"

#include <sgx_trts_exception.h>
#include <sgx_trts_aex.h>
#include <sgx_trts.h>

#include "Enclave_t.h"   /* generated: struct coloc_dbg for ecall_peek, ocall_print */

/*
 * Debug logging. Set COLOC_DEBUG to 0 to silence. The enclave cannot printf,
 * so we format a line and hand it to the host via ocall_print (see Enclave.edl).
 */
#define COLOC_DEBUG 1
#if COLOC_DEBUG
static void coloc_log(const char *fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    ocall_print(buf);
}
#else
static inline void coloc_log(const char *, ...) {}
#endif

/*
 * Per-thread debug counters. We must NOT ocall_print() during the co-location
 * check: an ocall exits and re-enters the enclave, perturbing the timing the
 * race relies on (and opening an interrupt window). So the check only bumps
 * these in-memory counters, and we emit one summary afterwards, when no check
 * is in flight. Indexed by role: [0] = T0, [1] = T1.
 */
struct coloc_stats {
    int blocks;          // simulated benign AEXs (ud2) we triggered
    int joins;           // times we saw the sibling's SSA marker set and joined
    int retries;         // failed checks we retried
    int checkpoints_ok;  // checkpoints that confirmed co-location
    int aborted;         // set if we gave up and aborted
};
static struct coloc_stats coloc_stats_arr[2];

/*
 * The Racing-in-Hyperspace co-location race now lives entirely in the AEX-Notify
 * mitigation stub (sdk/intel-sdk/.../trts_mitigation.S), where it runs on every
 * AEX with AEX-Notify enabled. This file is just the test harness: it arms a
 * thread's role, drives AEXs with ud2, and provides the manual I2 sibling check
 * that stands in for the future LLVM pass (see coloc_check below).
 *
 * Shared race state is defined in the stub's .data and imported here:
 *   coloc_v            deliberately-raced variable
 *   coloc_sync0/1      epoch-tagged, monotonic handshake words
 *   coloc_verdict0/1   per-role verdict written by the stub (1 = co-located)
 *   coloc_pad0/1       per-role padding iteration counts (tunable)
 */
extern "C" {
    extern volatile uint64_t coloc_v;
    extern volatile uint64_t coloc_sync0;
    extern volatile uint64_t coloc_sync1;
    extern volatile uint64_t coloc_wait0;
    extern volatile uint64_t coloc_wait1;
    extern volatile uint64_t coloc_verdict0;
    extern volatile uint64_t coloc_verdict1;
    extern volatile uint64_t coloc_pad0;
    extern volatile uint64_t coloc_pad1;
    extern volatile uint64_t coloc_threshold;     // verdict cutoff (tunable)
    extern volatile uint64_t coloc_enforce0;      // stub: per-thread; 1=abort when THIS thread
    extern volatile uint64_t coloc_enforce1;      //   can't confirm co-loc, 0=measure-only/teardown
    extern volatile uint64_t coloc_tries0;        // stub retry counters (per thread)
    extern volatile uint64_t coloc_tries1;
    extern volatile uint64_t coloc_abort;         // stub set it -> coloc_ud_handler abort()s
    extern volatile uint64_t coloc_scores0[16];   // consecutive-run hits (per k)
    extern volatile uint64_t coloc_scores1[16];
    extern volatile uint64_t coloc_raw0[16];      // range-only hits (per k), diagnostic
    extern volatile uint64_t coloc_raw1[16];
}

#define COLOC_N_ROUNDS 256   // mirrors the stub; scores are counts out of this

static uint64_t coloc_max16(volatile uint64_t *a) {
    uint64_t m = 0;
    for (int i = 0; i < 16; i++) if (a[i] > m) m = a[i];
    return m;
}

// One-shot summary, emitted only after a thread's checking is finished (no check
// in flight), so the ocall never perturbs a live co-location test.
static void coloc_print_stats(int me) {
    struct coloc_stats *s = &coloc_stats_arr[me];
    // best-k score of the LAST race: consec = contiguous-run hits (what the
    // threshold 242 is compared against); raw = read-any-sibling-value hits.
    // If raw is high (~256) but consec is ~0, we ARE reading the sibling, just
    // not contiguously -> a padding/timing problem, not a "can't see it" problem.
    coloc_log("[T%d] summary: verdicts=%lu/%lu | "
              "T0 consec=%lu/%d raw=%lu/%d | T1 consec=%lu/%d raw=%lu/%d | "
              "blocks=%d joins=%d retries=%d ok=%d %s\n",
              me, (unsigned long)coloc_verdict0, (unsigned long)coloc_verdict1,
              (unsigned long)coloc_max16(coloc_scores0), COLOC_N_ROUNDS,
              (unsigned long)coloc_max16(coloc_raw0), COLOC_N_ROUNDS,
              (unsigned long)coloc_max16(coloc_scores1), COLOC_N_ROUNDS,
              (unsigned long)coloc_max16(coloc_raw1), COLOC_N_ROUNDS,
              s->blocks, s->joins, s->retries, s->checkpoints_ok,
              s->aborted ? "ABORT" : "ok");
}

/* Diagnostic: number of times the stub ran per thread (== AEXs on the
 * mitigation path), filled by the registered AEX handlers below. */
uint64_t aex_count_t0 = 0;
uint64_t aex_count_t1 = 0;

/* Per-thread AEX-Notify handler registration nodes (one per role). */
static sgx_aex_mitigation_node_t coloc_aex_node[2];


/*
 * Manual I2 check, standing in for the LLVM pass. The marker is the thread's
 * SSA[0].rip, which the CPU sets on every AEX (so it self-arms). Semantics:
 *   marker != 0  -> this thread was interrupted and NO co-location check has run
 *                   since (a check is pending).
 *   marker == 0  -> a check has run for the last interrupt.
 * Only the owner's own stub writes 0, and only when its race actually
 * rendezvoused and completed. A give-up (no rendezvous) leaves it set so the
 * check retries; coloc_check (the watcher) never writes it. So a *set* sibling
 * marker means "the sibling has an un-checked AEX" -- we raise our own AEX, whose
 * stub joins the other half of the race.
 */
static volatile uint64_t *volatile coloc_marker[2];
static volatile int coloc_done[2];

extern "C" void ecall_coloc_reset(void) {
    coloc_v = 0;
    coloc_sync0 = 0;
    coloc_sync1 = 0;
    coloc_wait0 = 0;
    coloc_wait1 = 0;
    coloc_verdict0 = 0;
    coloc_verdict1 = 0;

    coloc_marker[0] = 0;
    coloc_marker[1] = 0;
    coloc_done[0] = 0;
    coloc_done[1] = 0;

    coloc_enforce0 = 0;     // stub enforcement off until a thread arms
    coloc_enforce1 = 0;
    coloc_tries0 = 0;
    coloc_tries1 = 0;
    coloc_abort = 0;
}

extern "C" void ecall_set_padding(int p0, int p1) {
    // Tune the stub-side race padding (per-CPU).
    coloc_pad0 = (uint64_t)p0;
    coloc_pad1 = (uint64_t)p1;
}

extern "C" void ecall_set_threshold(uint64_t t) {
    // Tune the verdict cutoff (best-k consecutive-run count, out of 256).
    coloc_threshold = t;
}

/*
 * User mode cannot raise an AEX directly, so we execute a ud2 (#UD). It enters
 * the SDK exception path and, because AEX-Notify is enabled, flows into the
 * mitigation stub, which runs the co-location race. coloc_ud_handler skips the
 * 2-byte ud2 and resumes so the main flow continues afterwards.
 */
static inline void coloc_trigger_aex(void) {
    __asm__ volatile("ud2" ::: "memory");
}

static int coloc_ud_handler(sgx_exception_info_t *info) {
    if (info->exception_vector == SGX_EXCEPTION_VECTOR_UD) {
        // A confirmed co-location failure jumps to the out-of-region abort trap
        // (coloc_abort_trap) after setting coloc_abort. This handler runs on
        // EVERY #UD, BEFORE the AEX-Notify mitigation stub (trts_veh.cpp), so we
        // catch the trap here and hard-exit instead of stepping over its ud2.
        if (coloc_abort) {
            abort();   // terminate the enclave; does not return
        }
        info->cpu_context.REG(ip) += 2;   // trigger ud2 (coloc_trigger_aex): 0F 0B, skip it
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static volatile int coloc_handler_registered = 0;

static void coloc_register_handler_once(void) {
    if (!coloc_handler_registered) {
        sgx_register_exception_handler(1, coloc_ud_handler);
        coloc_handler_registered = 1;
    }
}

extern "C" uint64_t* ecall_get_ssa_rip() {
    thread_data_t* td = get_thread_data();
    // first_ssa_gpr is the base of SSA slot 0 GPR save area.
    ssa_gpr_t* ssa = reinterpret_cast<ssa_gpr_t*>(td->first_ssa_gpr);
    // &SSA[0].rip -- the per-thread AEX marker (set by the CPU on every AEX).
    return (uint64_t*)(&ssa->REG(ip));
}

static void aex_notify_handler_t0(const sgx_exception_info_t *info, const void *args) {
    (void)info; (void)args;
    aex_count_t0++;
}

static void aex_notify_handler_t1(const sgx_exception_info_t *info, const void *args) {
    (void)info; (void)args;
    aex_count_t1++;
}

/* What the LLVM pass would insert at the end of every basic block: if the
 * sibling has an uncovered AEX, join its stub race by raising our own AEX. */
static void coloc_check(int me) {
    volatile uint64_t *m = coloc_marker[1 - me];
    if (m && *m) {
        // Do NOT clear the sibling's marker here. SSA[0].rip == 0 means "a
        // co-location check was performed since the last interrupt", and only
        // the owner's own stub may write that, and only when its race actually
        // rendezvoused. Clearing it from the watcher side would drop the request
        // if our join fails to rendezvous -- the sibling would then sit parked
        // until its next hardware AEX happened to re-arm the marker.
        coloc_stats_arr[me].joins++;   // count only; NO ocall during the check
        coloc_trigger_aex();
    }
}

/* Arm this thread (me = 0 for T0, 1 for T1) for the co-location check. enforce:
 * 1 = the stub aborts the enclave when THIS thread cannot confirm co-location --
 * a verdict of 0 OR a sibling that won't join (demo); 0 = measure-only (benchmarks
 * run the race but never abort). No arm barrier: if the sibling isn't armed yet,
 * the stub's own retry loop (COLOC_ENFORCE_MAX rounds) waits it out. */
static void coloc_arm(int me, int enforce) {
    coloc_register_handler_once();
    sgx_register_aex_handler(&coloc_aex_node[me],
                             me ? aex_notify_handler_t1 : aex_notify_handler_t0, NULL);
    if (me) { aex_count_t1 = 0; coloc_verdict1 = 0; coloc_tries1 = 0; }
    else    { aex_count_t0 = 0; coloc_verdict0 = 0; coloc_tries0 = 0; }
    coloc_stats_arr[me] = {};
    if (me) coloc_enforce1 = (uint64_t)enforce;  // per-thread: arming the peer does
    else    coloc_enforce0 = (uint64_t)enforce;  // not change my enforcement
    get_thread_data()->coloc_role = me + 1;   // 1 = T0, 2 = T1 (enforcement begins)
    *ecall_get_ssa_rip() = 0;                  // clear our marker
    coloc_marker[me] = ecall_get_ssa_rip();
}

/* Tear down: stay available (join the sibling's lingering races) until BOTH
 * threads are done, then disarm the role and unregister the handler. */
static void coloc_disarm(int me) {
    // My protected work is done, so stop aborting on MY OWN non-joins -- but keep
    // my role set and keep responding to the peer's races, so the peer (which may
    // still be mid-work with ITS enforcement on) can keep confirming co-location
    // against me. Per-thread flag: clearing mine does NOT unprotect the peer.
    if (me) coloc_enforce1 = 0; else coloc_enforce0 = 0;
    // Both threads reach this barrier before either drops its role.
    for (coloc_done[me] = 1; !coloc_done[1 - me]; )
        coloc_check(me);
    get_thread_data()->coloc_role = 0;
    sgx_unregister_aex_handler(me ? aex_notify_handler_t1 : aex_notify_handler_t0);
}

/*
 * Number of resumption points (basic-block boundaries) in the simulated
 * confidential work. The LLVM pass would emit one coloc_checkpoint() per block;
 * here we unroll COLOC_TEST_TRIGGERS of them by hand in the "work" loop below.
 */
#define COLOC_TEST_TRIGGERS 4

/* ===========================================================================
 * INSTRUMENTATION (I2) -- what the LLVM pass inserts at the end of every basic
 * block. NOT part of the confidential work.
 *
 * Marker semantics (paper S6.3.2): once its atomic stub completes a co-location
 * test, a thread's stub writes 0 to its own SSA[0].rip; the CPU overwrites that
 * with the real RIP on its next AEX. So a nonzero SIBLING marker means "the
 * sibling was interrupted". This checkpoint does ONLY that join: if the sibling's
 * marker is set, execute ud2 so our own stub rejoins the co-location re-test.
 *
 * The VERDICT enforcement (check/retry/abort) now lives in the atomic stub, so it
 * runs on EVERY AEX resumption -- not just at these basic-block boundaries --
 * closing the window where a non-instrumented resumption would skip the check.
 * =========================================================================== */
static void coloc_checkpoint(void) {
    int me = (get_thread_data()->coloc_role == 2) ? 1 : 0;
    coloc_check(me);   // sibling interrupted? -> ud2 to rejoin its re-test
}

/* Body shared by the two demo ecalls: arm, run COLOC_TEST_TRIGGERS instrumented
 * basic blocks (each forces an AEX to simulate a benign interrupt, then runs the
 * pass-inserted checkpoint which aborts if co-location is lost), then tear down. */
static uint64_t coloc_confidential_work(int me) {
    coloc_arm(me, 1);           // demo: stub enforces (aborts on a failed check)

    for (int i = 0; i < COLOC_TEST_TRIGGERS; i++) {
        /* ... confidential work of basic block i would run here ... */

        // TEST SCAFFOLDING ONLY: there is no real attacker here, so simulate an
        // interrupt landing in this block (sets our SSA marker, runs the stub
        // race once). In production a real IRQ / SGX-Step AEX does this and the
        // enclave never triggers its own.
        coloc_stats_arr[me].blocks++;
        coloc_trigger_aex();

        coloc_checkpoint();      // <-- instrumentation the pass inserts
    }

    coloc_disarm(me);
    coloc_print_stats(me);       // one summary, now that all checking is done (safe ocall)
    // If a check had confirmed a failure, the stub would have abort()ed before we
    // got here. Report the real measured verdict (not a hardcoded 1), so that a
    // measure-only run -- or a build with enforcement off -- still tells the truth.
    return me ? coloc_verdict1 : coloc_verdict0;
}

extern "C" uint64_t ecall_confidential_work_t0() { return coloc_confidential_work(0); }
extern "C" uint64_t ecall_confidential_work_t1() { return coloc_confidential_work(1); }

/* =============================== BENCHMARKS =============================== */

/*
 * Micro-benchmark: drive `iters` AEXs on this thread.
 *  - arm != 0: role armed, so each ud2 -> AEX runs the co-location race in the
 *    stub (rendezvousing with the sibling via the epoch barrier). The two
 *    threads self-pace through the barrier, so no explicit join is needed.
 *  - arm == 0: role stays 0, so each ud2 -> AEX runs the plain AEX-Notify
 *    mitigation with NO race -- the baseline.
 * The App times both and takes the difference to get the per-resumption penalty.
 */
extern "C" uint64_t ecall_bench_micro(int which, uint64_t iters, int arm) {
    if (arm) coloc_arm(which, 0);         // measure-only: race runs, stub never exits
    else     coloc_register_handler_once();   // still handle the ud2, just no race

    for (uint64_t i = 0; i < iters; i++)
        coloc_trigger_aex();              // ud2 -> AEX -> stub (race iff armed)

    if (arm) coloc_disarm(which);
    return (which == 0) ? aex_count_t0 : aex_count_t1;
}

/*
 * Macro-benchmark kernel: memory-latency-bound dependent pointer-chase over a
 * large random permutation (64 MB >> LLC). Each `idx = buf[idx]` is a cache miss
 * that can't be prefetched (random) or overlapped (dependent), so a single thread
 * stalls on memory almost continuously -- the case Hyper-Threading accelerates
 * (the sibling runs during those stalls). Models traversing a big in-enclave
 * index. The co-location checkpoint fires on EVERY loop iteration (== real
 * per-basic-block LLVM instrumentation). CHECK is a template param so the
 * no-check configs compile to pure compute with zero checkpoint branches.
 * The chain sum is independent of the partition, so all configs agree.
 */
#define MEMWALK_BUFN (8ULL * 1024 * 1024)   // 8M u64 = 64 MB (bump HeapMaxSize to match)
static uint64_t *memwalk_buf = nullptr;

static void memwalk_init(void) {
    if (memwalk_buf) return;
    memwalk_buf = (uint64_t *)malloc(MEMWALK_BUFN * sizeof(uint64_t));
    for (uint64_t i = 0; i < MEMWALK_BUFN; i++) memwalk_buf[i] = i;
    // Fisher-Yates shuffle (xorshift PRNG) -> random permutation -> unprefetchable.
    uint64_t s = 0x9e3779b97f4a7c15ULL;
    for (uint64_t i = MEMWALK_BUFN - 1; i > 0; i--) {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        uint64_t j = s % (i + 1);
        uint64_t t = memwalk_buf[i]; memwalk_buf[i] = memwalk_buf[j]; memwalk_buf[j] = t;
    }
}

// Build the table once, before timing (so init cost isn't charged to a config).
extern "C" void ecall_bench_mem_init(void) { memwalk_init(); }

template <bool CHECK>
static uint64_t memwalk_slice(int which, int nthreads, uint64_t nchains, uint64_t steps) {
    uint64_t acc = 0;
    for (uint64_t c = (uint64_t)which; c < nchains; c += (uint64_t)nthreads) {
        uint64_t idx = c % MEMWALK_BUFN;
        for (uint64_t st = 0; st < steps; st++) {
            idx = memwalk_buf[idx];          // dependent cache-miss load (HT win here)
            acc += idx;
            if (CHECK) coloc_checkpoint();   // EVERY iteration == per basic block
        }
    }
    return acc;
}

extern "C" uint64_t ecall_bench_macro_mem(int which, int nthreads, uint64_t nchains,
                                          uint64_t steps, int do_check) {
    memwalk_init();
    if (!do_check)
        return memwalk_slice<false>(which, nthreads, nchains, steps);

    coloc_arm(which, 0);        // measure-only: race runs, stub never exits
    uint64_t acc = memwalk_slice<true>(which, nthreads, nchains, steps);
    coloc_disarm(which);
    return acc;
}

// Read back the per-thread AEX count (which == stub-race invocations).
extern "C" uint64_t ecall_get_aex_count(int which) {
    return (which == 0) ? aex_count_t0 : aex_count_t1;
}

/*
 * Debug snapshot of the shared race state, readable CONCURRENTLY by the host's
 * main thread while the two workers are (possibly) stuck in their stub races.
 * sync0/1 encode (epoch<<32 | round): if they advance between peeks the race is
 * progressing; if frozen, a thread is spinning in that round's barrier wait.
 */
extern "C" void ecall_peek(struct coloc_dbg *o) {
    o->sync0    = coloc_sync0;
    o->sync1    = coloc_sync1;
    o->wait0    = coloc_wait0;
    o->wait1    = coloc_wait1;
    o->v        = coloc_v;
    o->verdict0 = coloc_verdict0;
    o->verdict1 = coloc_verdict1;
    o->aex0     = aex_count_t0;
    o->aex1     = aex_count_t1;
    o->marker0  = coloc_marker[0] ? *coloc_marker[0] : 0;
    o->marker1  = coloc_marker[1] ? *coloc_marker[1] : 0;
    o->done0    = coloc_done[0];
    o->done1    = coloc_done[1];
}
