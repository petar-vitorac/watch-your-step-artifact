/*
 * User-space calibration tool for the cache-activation check in the AEX-Notify
 * stub (sdk/intel-sdk/0002-enforce-cache-enabled.patch). It runs the same
 * instruction sequence as the stub and prints, per measurement, the miss and
 * hit intervals (in TSC ticks, each including the rdtscp overhead) and whether
 * the stub would pass. Run it pinned to a core, once with caches enabled and
 * once with them disabled on that core (../disable-cache), to pick
 * CT_CACHE_MIN/CT_CACHE_RATIO.
 *
 *   usage: taskset -c <cpu> ./cache_check [n] > out.csv
 *   columns: miss,hit,pass
 *   (miss/hit of the last executed round; pass = 1 iff all CT_CACHE_ROUNDS
 *   rounds passed)
 *
 * Unlike in the stub, an interrupt here is not detected and shows up as an
 * outlier; in the stub, it restarts the mitigation including the check.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#define CT_CACHE_MIN   32   /* keep in sync with the stub */
#define CT_CACHE_RATIO 3
#define CT_CACHE_ROUNDS 3  /* all rounds must pass back to back */

static char probe[64] __attribute__((aligned(64)));

#define STR_(x) #x
#define STR(x) STR_(x)

/* Same sequence as the stub: CT_CACHE_ROUNDS back-to-back rounds, each
 * flush + miss + hit, with the same flag-free pass test. Where the stub
 * executes ud2 on a failing round (restarting the check), we stop early.
 * Returns the number of rounds that passed; miss/hit are from the last round. */
static int measure(int64_t *miss, int64_t *hit)
{
    int64_t rounds;
    asm volatile(
        ".macro CT_RDTSC64 dst\n"
        "    rdtscp\n    mov $32, %%ecx\n"
        "    shlx %%rcx, %%rdx, %%rdx\n    lea (%%rax, %%rdx), \\dst\n"
        ".endm\n"
        "    xor     %%esi, %%esi\n"             /* rounds passed */
        "    lea     %[p], %%rdi\n"
        ".rept " STR(CT_CACHE_ROUNDS) "\n"
        "    clflush (%%rdi)\n"
        "    mfence\n"
        "    CT_RDTSC64 %%rbx\n"                 /* t1 */
        "    lfence\n"
        "    mov     (%%rdi), %%rax\n"           /* miss */
        "    CT_RDTSC64 %%rbp\n"                 /* t2 */
        "    lfence\n"
        "    mov     (%%rdi), %%rax\n"           /* hit iff caching is on */
        "    CT_RDTSC64 %%rax\n"                 /* t3 */
        "    not     %%rbx\n"
        "    lea     1(%%rbp, %%rbx), %%rbx\n"   /* miss = t2 - t1 */
        "    not     %%rbp\n"
        "    lea     1(%%rax, %%rbp), %%rax\n"   /* hit  = t3 - t2 */
        "    mov     %%rbx, %[m]\n"
        "    mov     %%rax, %[h]\n"
        "    lea     (%%rax, %%rax, " STR(CT_CACHE_RATIO) "-1), %%rax\n"
        "    not     %%rax\n"
        "    lea     1(%%rbx, %%rax), %%rax\n"   /* miss - RATIO*hit */
        "    lea     -" STR(CT_CACHE_MIN) "(%%rbx), %%rdx\n" /* miss - MIN */
        "    mov     $63, %%ecx\n"
        "    shrx    %%rcx, %%rax, %%rax\n"
        "    shrx    %%rcx, %%rdx, %%rdx\n"
        "    lea     (%%rax, %%rdx), %%rcx\n"
        "    jrcxz   1f\n"
        "    jmp     9f\n"                       /* stub: ud2 */
        "1:  lea     1(%%rsi), %%rsi\n"
        ".endr\n"
        "9:  mov     %%rsi, %[r]\n"
        ".purgem CT_RDTSC64\n"
        : [m] "=m"(*miss), [h] "=m"(*hit), [r] "=m"(rounds)
        : [p] "m"(probe)
        : "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "memory");
    return (int)rounds;
}

int main(int argc, char **argv)
{
    long n = argc > 1 ? atol(argv[1]) : 10000, fails = 0;
    printf("miss,hit,pass\n");
    for (long i = 0; i < n; i++) {
        int64_t m, h;
        int pass = measure(&m, &h) == CT_CACHE_ROUNDS;
        fails += !pass;
        printf("%ld,%ld,%d\n", (long)m, (long)h, pass);
    }
    fprintf(stderr, "%ld/%ld measurements would fail the check\n", fails, n);
    return 0;
}
