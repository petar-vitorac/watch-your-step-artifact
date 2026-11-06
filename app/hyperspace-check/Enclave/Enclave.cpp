#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>

#include "thread_data.h"
#include "arch.h"

#include <sgx_trts_exception.h>
#include <sgx_trts_aex.h>
#include <sgx_trts.h>

#include "Enclave_t.h"

/* Debug logging via ocall_print; set COLOC_DEBUG to 0 to silence. */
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

/* Per-thread debug counters, printed once after checking is done (an ocall
 * during the check would perturb the race). Indexed by role. */
struct coloc_stats {
    int blocks;          // simulated AEXs (ud2)
    int joins;           // sibling races joined
    int retries;
    int checkpoints_ok;
    int aborted;
};
static struct coloc_stats coloc_stats_arr[2];

/*
 * Test harness for the co-location race, which runs in the AEX-Notify stub
 * (patch 0003). It arms a thread's role, drives AEXs with ud2, and implements
 * the sibling check by hand (coloc_check). Race state lives in the stub.
 */
extern "C" {
    extern volatile uint64_t coloc_v;             // raced variable
    extern volatile uint64_t coloc_sync0;         // handshake words
    extern volatile uint64_t coloc_sync1;
    extern volatile uint64_t coloc_wait0;
    extern volatile uint64_t coloc_wait1;
    extern volatile uint64_t coloc_verdict0;      // 1 = co-located
    extern volatile uint64_t coloc_verdict1;
    extern volatile uint64_t coloc_pad0;          // padding iterations
    extern volatile uint64_t coloc_pad1;
    extern volatile uint64_t coloc_threshold;     // verdict cutoff
    extern volatile uint64_t coloc_enforce0;      // 1 = abort on failure
    extern volatile uint64_t coloc_enforce1;
    extern volatile uint64_t coloc_tries0;        // consecutive failures
    extern volatile uint64_t coloc_tries1;
    extern volatile uint64_t coloc_abort;         // set before the abort trap
    extern volatile uint64_t coloc_scores0[16];   // consecutive hits per k
    extern volatile uint64_t coloc_scores1[16];
    extern volatile uint64_t coloc_raw0[16];      // any sibling hit per k (diagnostic)
    extern volatile uint64_t coloc_raw1[16];
}

#define COLOC_N_ROUNDS 256   // as in the stub

static uint64_t coloc_max16(volatile uint64_t *a) {
    uint64_t m = 0;
    for (int i = 0; i < 16; i++) if (a[i] > m) m = a[i];
    return m;
}

// Summary of the last race: consec = contiguous hits (compared against
// coloc_threshold), raw = any sibling value read.
static void coloc_print_stats(int me) {
    struct coloc_stats *s = &coloc_stats_arr[me];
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

/* AEXs per thread, counted by the AEX handlers below. */
uint64_t aex_count_t0 = 0;
uint64_t aex_count_t1 = 0;

static sgx_aex_mitigation_node_t coloc_aex_node[2];

/*
 * Per-thread marker: SSA[0].rip. The CPU sets it on every AEX and only the
 * owner's stub clears it, after a completed race. A nonzero sibling marker
 * thus means the sibling has an unchecked AEX, and we join its race.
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

    coloc_enforce0 = 0;
    coloc_enforce1 = 0;
    coloc_tries0 = 0;
    coloc_tries1 = 0;
    coloc_abort = 0;
}

extern "C" void ecall_set_padding(int p0, int p1) {
    coloc_pad0 = (uint64_t)p0;
    coloc_pad1 = (uint64_t)p1;
}

extern "C" void ecall_set_threshold(uint64_t t) {
    coloc_threshold = t;
}

/* Raise an AEX with ud2; the stub runs the race and coloc_ud_handler skips it. */
static inline void coloc_trigger_aex(void) {
    __asm__ volatile("ud2" ::: "memory");
}

static int coloc_ud_handler(sgx_exception_info_t *info) {
    if (info->exception_vector == SGX_EXCEPTION_VECTOR_UD) {
        // The stub's abort trap: confirmed co-location failure.
        if (coloc_abort) {
            abort();
        }
        info->cpu_context.REG(ip) += 2;   // skip ud2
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
    ssa_gpr_t* ssa = reinterpret_cast<ssa_gpr_t*>(td->first_ssa_gpr);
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

/* If the sibling has an unchecked AEX, join its race by raising our own AEX.
 * The sibling's marker is left for its own stub to clear. */
static void coloc_check(int me) {
    volatile uint64_t *m = coloc_marker[1 - me];
    if (m && *m) {
        coloc_stats_arr[me].joins++;
        coloc_trigger_aex();
    }
}

/* Arm this thread (me = 0 for T0, 1 for T1). enforce = 1: the stub aborts
 * when this thread cannot confirm co-location; 0: measure only. */
static void coloc_arm(int me, int enforce) {
    coloc_register_handler_once();
    sgx_register_aex_handler(&coloc_aex_node[me],
                             me ? aex_notify_handler_t1 : aex_notify_handler_t0, NULL);
    if (me) { aex_count_t1 = 0; coloc_verdict1 = 0; coloc_tries1 = 0; }
    else    { aex_count_t0 = 0; coloc_verdict0 = 0; coloc_tries0 = 0; }
    coloc_stats_arr[me] = {};
    if (me) coloc_enforce1 = (uint64_t)enforce;
    else    coloc_enforce0 = (uint64_t)enforce;
    get_thread_data()->coloc_role = me + 1;   // 1 = T0, 2 = T1
    *ecall_get_ssa_rip() = 0;                  // clear our marker
    coloc_marker[me] = ecall_get_ssa_rip();
}

/* Stop enforcing, but keep joining the sibling's races until both threads are
 * done; then drop the role. */
static void coloc_disarm(int me) {
    if (me) coloc_enforce1 = 0; else coloc_enforce0 = 0;
    for (coloc_done[me] = 1; !coloc_done[1 - me]; )
        coloc_check(me);
    get_thread_data()->coloc_role = 0;
    sgx_unregister_aex_handler(me ? aex_notify_handler_t1 : aex_notify_handler_t0);
}

/* Number of simulated basic blocks in the demo workload. */
#define COLOC_TEST_TRIGGERS 4

/* Instrumentation at the end of every basic block (§4.3). */
static void coloc_checkpoint(void) {
    int me = (get_thread_data()->coloc_role == 2) ? 1 : 0;
    coloc_check(me);
}

/* Demo workload: each basic block simulates an interrupt, then runs the
 * checkpoint. A failed check aborts the enclave in the stub. */
static uint64_t coloc_confidential_work(int me) {
    coloc_arm(me, 1);

    for (int i = 0; i < COLOC_TEST_TRIGGERS; i++) {
        /* ... confidential work of basic block i ... */

        coloc_stats_arr[me].blocks++;
        coloc_trigger_aex();     // simulated interrupt

        coloc_checkpoint();
    }

    coloc_disarm(me);
    coloc_print_stats(me);
    return me ? coloc_verdict1 : coloc_verdict0;
}

extern "C" uint64_t ecall_confidential_work_t0() { return coloc_confidential_work(0); }
extern "C" uint64_t ecall_confidential_work_t1() { return coloc_confidential_work(1); }

/* =============================== BENCHMARKS =============================== */

/* Micro-benchmark: `iters` AEXs, with the race (arm) or plain AEX-Notify. */
extern "C" uint64_t ecall_bench_micro(int which, uint64_t iters, int arm) {
    if (arm) coloc_arm(which, 0);
    else     coloc_register_handler_once();

    for (uint64_t i = 0; i < iters; i++)
        coloc_trigger_aex();

    if (arm) coloc_disarm(which);
    return (which == 0) ? aex_count_t0 : aex_count_t1;
}

/*
 * Macro-benchmark: dependent pointer chase over a 64 MB random permutation,
 * which is memory-bound and thus benefits from Hyper-Threading. The checkpoint
 * runs on every iteration. The result is the same for all configurations.
 */
#define MEMWALK_BUFN (8ULL * 1024 * 1024)   // 64 MB, see HeapMaxSize
static uint64_t *memwalk_buf = nullptr;

static void memwalk_init(void) {
    if (memwalk_buf) return;
    memwalk_buf = (uint64_t *)malloc(MEMWALK_BUFN * sizeof(uint64_t));
    for (uint64_t i = 0; i < MEMWALK_BUFN; i++) memwalk_buf[i] = i;
    // Fisher-Yates shuffle (xorshift PRNG)
    uint64_t s = 0x9e3779b97f4a7c15ULL;
    for (uint64_t i = MEMWALK_BUFN - 1; i > 0; i--) {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        uint64_t j = s % (i + 1);
        uint64_t t = memwalk_buf[i]; memwalk_buf[i] = memwalk_buf[j]; memwalk_buf[j] = t;
    }
}

extern "C" void ecall_bench_mem_init(void) { memwalk_init(); }

template <bool CHECK>
static uint64_t memwalk_slice(int which, int nthreads, uint64_t nchains, uint64_t steps) {
    uint64_t acc = 0;
    for (uint64_t c = (uint64_t)which; c < nchains; c += (uint64_t)nthreads) {
        uint64_t idx = c % MEMWALK_BUFN;
        for (uint64_t st = 0; st < steps; st++) {
            idx = memwalk_buf[idx];
            acc += idx;
            if (CHECK) coloc_checkpoint();
        }
    }
    return acc;
}

extern "C" uint64_t ecall_bench_macro_mem(int which, int nthreads, uint64_t nchains,
                                          uint64_t steps, int do_check) {
    memwalk_init();
    if (!do_check)
        return memwalk_slice<false>(which, nthreads, nchains, steps);

    coloc_arm(which, 0);
    uint64_t acc = memwalk_slice<true>(which, nthreads, nchains, steps);
    coloc_disarm(which);
    return acc;
}

extern "C" uint64_t ecall_get_aex_count(int which) {
    return (which == 0) ? aex_count_t0 : aex_count_t1;
}

/* Debug snapshot of the race state, read by the host while the workers run. */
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
