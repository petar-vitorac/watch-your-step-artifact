/*
 * Runs the test enclave pinned to the core on which utility/cache-control-kernel
 * disables caching (target_cpu in disable_cache.c, default 10), and prints the
 * enclave's progress and AEX count in three phases: caches on, off, on.
 *
 *   usage: sudo ./app [cpu] [seconds per phase]
 *
 * Expected with the patched stub: in the "off" phase, progress stops while
 * the AEX count keeps growing (the check fails, executes ud2 and restarts the
 * stub); progress resumes once caching is re-enabled.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#include <sys/ioctl.h>

#include "sgx_urts.h"
#include "Enclave_u.h"

#define ENCLAVE_PATH "enclave.signed.so"
#define CACHE_DEV    "/dev/cache_control"   /* ioctl 0 = disable, 1 = enable */

static sgx_enclave_id_t eid;
static volatile uint64_t progress, aex;
static volatile int stop;
static int worker_cpu = 10;

static void pin(int cpu)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

static void *worker(void *arg)
{
    (void)arg;
    pin(worker_cpu);
    sgx_status_t st = ecall_work(eid, (uint64_t *)&progress, (uint64_t *)&aex, (int *)&stop);
    if (st != SGX_SUCCESS)
        fprintf(stderr, "ecall_work failed: %#x\n", st);
    return NULL;
}

static void phase(const char *name, int seconds)
{
    for (int i = 0; i < 4 * seconds; i++) {
        uint64_t p0 = progress, a0 = aex;
        usleep(250000);
        printf("%-9s progress +%-12lu aex +%lu\n", name,
               (unsigned long)(progress - p0), (unsigned long)(aex - a0));
        fflush(stdout);
    }
}

int main(int argc, char **argv)
{
    if (argc > 1) worker_cpu = atoi(argv[1]);
    int seconds = argc > 2 ? atoi(argv[2]) : 2;

    int fd = open(CACHE_DEV, O_RDWR);
    if (fd < 0) {
        perror("open " CACHE_DEV " (is the disable-cache module loaded?)");
        return 1;
    }
    if (sgx_create_enclave(ENCLAVE_PATH, SGX_DEBUG_FLAG, NULL, NULL, &eid, NULL) != SGX_SUCCESS) {
        fprintf(stderr, "sgx_create_enclave failed\n");
        return 1;
    }
    pin(worker_cpu == 0 ? 1 : 0);   /* keep the host thread off the test core */

    pthread_t t;
    pthread_create(&t, NULL, worker, NULL);
    sleep(1);                       /* let the enclave start spinning */

    phase("cache on", seconds);
    if (ioctl(fd, 0) < 0) perror("disable cache");
    phase("cache off", seconds);
    if (ioctl(fd, 1) < 0) perror("enable cache");
    phase("cache on", seconds);

    stop = 1;
    pthread_join(t, NULL);
    sgx_destroy_enclave(eid);
    close(fd);
    return 0;
}
