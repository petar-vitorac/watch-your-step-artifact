#define _GNU_SOURCE

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#include "sgx_urts.h"
#include "Enclave_u.h"

#define ENCLAVE_PATH "enclave.signed.so"

static sgx_enclave_id_t eid;

// Debug sink for the enclave's coloc logging (see Enclave.edl untrusted).
extern "C" void ocall_print(const char *s) {
    fputs(s, stderr);
    fflush(stderr);
}

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

// Reference-cycle counter (TSC); rdtscp serializes against prior instructions.
// We time from the host for simplicity -- TSC is invariant and synchronized
// across cores, and the enclave-boundary overhead is negligible over these
// regions. (On SGX2 the enclave itself *can* rdtsc, but its TSC is still
// OS-manipulable/untrusted -- which is exactly why the co-location test uses a
// data race rather than a clock -- so an in-enclave rdtsc would be for tighter
// benchmarking only, never for the security mechanism.)
static inline uint64_t now_cyc(void) {
    unsigned lo, hi, aux;
    __asm__ volatile("rdtscp" : "=a"(lo), "=d"(hi), "=c"(aux));
    return ((uint64_t)hi << 32) | lo;
}

struct timing { double sec; uint64_t cyc; };

static int pin_to_cpu(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    return pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

/* ============================== demo mode ============================== */

struct worker_arg {
    int which;
    int sibling_cpu;
    int ok;
};

static void *demo_worker(void *opaque) {
    struct worker_arg *arg = (struct worker_arg *)opaque;
    uint64_t work_status = 0;

    fprintf(stderr, "[T%d] worker start, pinning to cpu %d\n", arg->which, arg->sibling_cpu);
    if (pin_to_cpu(arg->sibling_cpu) != 0) {
        fprintf(stderr, "[T%d] pin_to_cpu failed\n", arg->which);
        arg->ok = 0;
        return NULL;
    }

    sgx_status_t st;
    fprintf(stderr, "[T%d] entering ecall_confidential_work\n", arg->which);
    if (arg->which == 0)
        st = ecall_confidential_work_t0(eid, &work_status);
    else
        st = ecall_confidential_work_t1(eid, &work_status);
    fprintf(stderr, "[T%d] ecall_confidential_work RETURNED st=%#x verdict=%lu\n",
            arg->which, st, (unsigned long)work_status);

    if (st != SGX_SUCCESS)
        work_status = 0;
    arg->ok = (int)work_status;

    uint64_t aex_cnt = 0;
    ecall_get_aex_count(eid, &aex_cnt, arg->which);
    fprintf(stderr, "aex count (T%d): %lu\n", arg->which, aex_cnt);
    return NULL;
}

static int run_demo(int cpu0, int cpu1) {
    ecall_coloc_reset(eid);

    struct worker_arg a0; a0.which = 0; a0.sibling_cpu = cpu0; a0.ok = 0;
    struct worker_arg a1; a1.which = 1; a1.sibling_cpu = cpu1; a1.ok = 0;

    pthread_t th0, th1;
    pthread_create(&th0, NULL, demo_worker, &a0);
    pthread_create(&th1, NULL, demo_worker, &a1);

    /* Concurrent monitor on the main thread's TCS (needs TCSNum>=3). */
    for (int t = 0; t < 240; t++) {
        struct coloc_dbg d;
        if (ecall_peek(eid, &d) == SGX_SUCCESS) {
            if (d.done0 && d.done1) break;
        }
        usleep(250000);
    }

    pthread_join(th0, NULL);
    pthread_join(th1, NULL);

    printf("T0: verdict=%d\n", a0.ok);
    printf("T1: verdict=%d\n", a1.ok);
    printf("co-located=%s\n", (a0.ok && a1.ok) ? "yes" : "no");
    return (a0.ok && a1.ok) ? 0 : 2;
}

/* ============================= micro mode ============================= */

struct micro_arg {
    int which;
    int cpu;
    uint64_t iters;
    int arm;
    uint64_t aex;
};

static void *micro_worker(void *opaque) {
    struct micro_arg *a = (struct micro_arg *)opaque;
    pin_to_cpu(a->cpu);
    ecall_bench_micro(eid, &a->aex, a->which, a->iters, a->arm);
    return NULL;
}

/* Two co-located threads each drive `iters` AEXs; returns wall-clock seconds. */
static struct timing run_micro_pass(int cpu0, int cpu1, uint64_t iters, int arm,
                                    uint64_t *aex0, uint64_t *aex1) {
    ecall_coloc_reset(eid);
    struct micro_arg a0; a0.which = 0; a0.cpu = cpu0; a0.iters = iters; a0.arm = arm; a0.aex = 0;
    struct micro_arg a1; a1.which = 1; a1.cpu = cpu1; a1.iters = iters; a1.arm = arm; a1.aex = 0;

    pthread_t t0, t1;
    uint64_t c0 = now_cyc(); double start = now_sec();
    pthread_create(&t0, NULL, micro_worker, &a0);
    pthread_create(&t1, NULL, micro_worker, &a1);
    pthread_join(t0, NULL);
    pthread_join(t1, NULL);
    struct timing r; r.sec = now_sec() - start; r.cyc = now_cyc() - c0;
    *aex0 = a0.aex; *aex1 = a1.aex;
    return r;
}

static int run_micro(int cpu0, int cpu1, uint64_t N) {
    uint64_t a0, a1, b0, b1;
    printf("[micro] %lu AEXs/thread on cpus %d,%d\n", (unsigned long)N, cpu0, cpu1);

    struct timing off = run_micro_pass(cpu0, cpu1, N, 0, &a0, &a1);
    struct timing on  = run_micro_pass(cpu0, cpu1, N, 1, &b0, &b1);

    double ns_off = off.sec / (double)N * 1e9, ns_on = on.sec / (double)N * 1e9;
    double cyc_off = (double)off.cyc / (double)N, cyc_on = (double)on.cyc / (double)N;
    printf("  baseline (AEX-Notify, no check): %.3f s  (%.1f ns, %.0f cyc / resumption; aex=%lu/%lu)\n",
           off.sec, ns_off, cyc_off, (unsigned long)a0, (unsigned long)a1);
    printf("  with co-location check:          %.3f s  (%.1f ns, %.0f cyc / resumption; aex=%lu/%lu)\n",
           on.sec, ns_on, cyc_on, (unsigned long)b0, (unsigned long)b1);
    printf("  >> check penalty: %.1f ns, %.0f cyc / resumption  (%.2fx)\n",
           ns_on - ns_off, cyc_on - cyc_off, ns_off > 0 ? ns_on / ns_off : 0.0);
    return 0;
}

/* ============================= macro mode ============================= */

// memwalk: a = nchains, b = steps per chain. Checkpoint fires every loop iter.
struct macro_arg {
    int which, cpu, nthreads;
    uint64_t nchains, steps;
    int do_check;
    uint64_t count;
};

static void *macro_worker(void *opaque) {
    struct macro_arg *m = (struct macro_arg *)opaque;
    pin_to_cpu(m->cpu);
    ecall_bench_macro_mem(eid, &m->count, m->which, m->nthreads,
                          m->nchains, m->steps, m->do_check);
    return NULL;
}

static struct timing run_macro_1(int cpu0, uint64_t nchains, uint64_t steps, uint64_t *total) {
    ecall_coloc_reset(eid);
    struct macro_arg m; m.which = 0; m.cpu = cpu0; m.nthreads = 1;
    m.nchains = nchains; m.steps = steps; m.do_check = 0; m.count = 0;

    pthread_t t;
    uint64_t c0 = now_cyc(); double start = now_sec();
    pthread_create(&t, NULL, macro_worker, &m);
    pthread_join(t, NULL);
    struct timing r; r.sec = now_sec() - start; r.cyc = now_cyc() - c0;
    *total = m.count;
    return r;
}

static struct timing run_macro_2(int cpu0, int cpu1, uint64_t nchains, uint64_t steps,
                                 int do_check, uint64_t *total) {
    ecall_coloc_reset(eid);
    struct macro_arg m0; m0.which = 0; m0.cpu = cpu0; m0.nthreads = 2;
    m0.nchains = nchains; m0.steps = steps; m0.do_check = do_check; m0.count = 0;
    struct macro_arg m1 = m0; m1.which = 1; m1.cpu = cpu1;

    pthread_t t0, t1;
    uint64_t c0 = now_cyc(); double start = now_sec();
    pthread_create(&t0, NULL, macro_worker, &m0);
    pthread_create(&t1, NULL, macro_worker, &m1);
    pthread_join(t0, NULL);
    pthread_join(t1, NULL);
    struct timing r; r.sec = now_sec() - start; r.cyc = now_cyc() - c0;
    *total = m0.count + m1.count;
    return r;
}

static int run_macro(int cpu0, int cpu1, uint64_t nchains, uint64_t steps, int reps) {
    ecall_bench_mem_init(eid);   // build the table once, before timing
    printf("[macro] memwalk: %lu chains x %lu dependent loads; cpus %d,%d; "
           "checkpoint every iter; avg of %d runs\n",
           (unsigned long)nchains, (unsigned long)steps, cpu0, cpu1, reps);

    uint64_t c1 = 0, c2nc = 0, c2c = 0;
    double t1 = 0, t2nc = 0, t2c = 0;    // seconds
    double y1 = 0, y2nc = 0, y2c = 0;    // TSC cycles
    for (int r = 0; r < reps; r++) {           // interleave the 3 configs each rep
        struct timing a = run_macro_1(cpu0, nchains, steps, &c1);
        struct timing b = run_macro_2(cpu0, cpu1, nchains, steps, 0, &c2nc);
        struct timing d = run_macro_2(cpu0, cpu1, nchains, steps, 1, &c2c);
        t1 += a.sec; t2nc += b.sec; t2c += d.sec;
        y1 += (double)a.cyc; y2nc += (double)b.cyc; y2c += (double)d.cyc;
    }
    t1 /= reps; t2nc /= reps; t2c /= reps;
    y1 /= reps; y2nc /= reps; y2c /= reps;
    double loads = (double)nchains * (double)steps;   // total dependent loads

    printf("  result: 1-thread=%lu  2-thread-nocheck=%lu  2-thread-check=%lu  %s\n",
           (unsigned long)c1, (unsigned long)c2nc, (unsigned long)c2c,
           (c1 == c2nc && c1 == c2c) ? "(match)" : "(MISMATCH!)");
    printf("  1 thread (HT off):        %.3f s  %.2f Gcyc  (%.0f cyc/load)\n",
           t1, y1 / 1e9, y1 / loads);
    printf("  2 HT threads, no check:   %.3f s  %.2f Gcyc  (%.0f cyc/load)  HT speedup %.2fx\n",
           t2nc, y2nc / 1e9, y2nc / loads, t2nc > 0 ? t1 / t2nc : 0.0);
    printf("  2 HT threads + check:     %.3f s  %.2f Gcyc  (%.0f cyc/load)  speedup vs 1-thread %.2fx\n",
           t2c, y2c / 1e9, y2c / loads, t2c > 0 ? t1 / t2c : 0.0);
    printf("  >> check overhead: %.2fx (+%.0f cyc/load)   |   HT+check worth it vs no-HT: %s\n",
           t2nc > 0 ? t2c / t2nc : 0.0, (y2c - y2nc) / loads, (t2c < t1) ? "YES" : "no");
    return (c1 == c2nc && c1 == c2c) ? 0 : 3;
}

/* ================================ main ================================ */

int main(int argc, char **argv) {
    /*
     * Usage:
     *   ./app [demo] [cpu0 cpu1] [pad0 pad1 [threshold]]
     *   ./app micro    [cpu0 cpu1] [iters]
     *   ./app macro    [cpu0 cpu1] [nchains] [steps] [reps]  # memwalk; avg over reps (default 100)
     * cpu0/cpu1 should be the two logical CPUs of ONE physical core (siblings):
     *   cat /sys/devices/system/cpu/cpu0/topology/thread_siblings_list
     */
    const char *mode = "demo";
    int argi = 1;
    if (argc >= 2 && (!strcmp(argv[1], "demo") || !strcmp(argv[1], "micro") ||
                      !strcmp(argv[1], "macro"))) {
        mode = argv[1];
        argi = 2;
    }

    int cpu0 = 0, cpu1 = 8;
    if (argc >= argi + 2) { cpu0 = atoi(argv[argi]); cpu1 = atoi(argv[argi + 1]); argi += 2; }

    sgx_launch_token_t token = {0};
    int updated = 0;
    sgx_status_t st = sgx_create_enclave(ENCLAVE_PATH, SGX_DEBUG_FLAG, &token,
                                         &updated, &eid, NULL);
    if (st != SGX_SUCCESS) {
        fprintf(stderr, "sgx_create_enclave failed: %#x\n", st);
        return 1;
    }

    int rc = 0;
    if (!strcmp(mode, "micro")) {
        uint64_t N = (argc >= argi + 1) ? strtoull(argv[argi], NULL, 0) : 100000ULL;
        rc = run_micro(cpu0, cpu1, N);
    } else if (!strcmp(mode, "macro")) {
        uint64_t nchains = (argc >= argi + 1) ? strtoull(argv[argi], NULL, 0) : 2048ULL;
        uint64_t steps   = (argc >= argi + 2) ? strtoull(argv[argi + 1], NULL, 0) : 4096ULL;
        int reps         = (argc >= argi + 3) ? atoi(argv[argi + 2]) : 100;
        if (reps < 1) reps = 1;
        rc = run_macro(cpu0, cpu1, nchains, steps, reps);
    } else {
        if (argc >= argi + 2)
            ecall_set_padding(eid, atoi(argv[argi]), atoi(argv[argi + 1]));
        if (argc >= argi + 3)
            ecall_set_threshold(eid, strtoull(argv[argi + 2], NULL, 0));
        rc = run_demo(cpu0, cpu1);
    }

    sgx_destroy_enclave(eid);
    return rc;
}
