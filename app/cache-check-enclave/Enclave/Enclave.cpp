/*
 * Test enclave for the cache-activation check in the AEX-Notify stub
 * (sdk/intel-sdk/0002-enforce-cache-enabled.patch). It only spins and counts
 * its progress; the AEX handler counts every AEX, including the #UD of a
 * failed check. With caching disabled, the stub should keep failing the check
 * (ud2 -> AEX -> restart), so the AEX count grows while progress stalls.
 */
#include <stdint.h>
#include <sgx_trts_aex.h>
#include <sgx_trts_exception.h>
#include "Enclave_t.h"

/* Bounds of the stub's mitigation region (sdk/trts/linux/trts_mitigation.S). */
extern "C" char __ct_mitigation_begin[], __ct_mitigation_ret[];

/*
 * The failing cache check executes ud2 inside the mitigation region. Without a
 * handler that accepts this #UD, the SDK marks the thread as crashed on the
 * second one. Resume without moving RIP: the stub's restart detector sees an
 * interrupted mitigation and reruns it, including the check.
 */
static int cache_check_ud_handler(sgx_exception_info_t *info)
{
    uintptr_t rip = info->cpu_context.rip;
    if (info->exception_vector == SGX_EXCEPTION_VECTOR_UD &&
        rip >= (uintptr_t)__ct_mitigation_begin && rip < (uintptr_t)__ct_mitigation_ret)
        return EXCEPTION_CONTINUE_EXECUTION;
    return EXCEPTION_CONTINUE_SEARCH;
}

static volatile uint64_t *g_aex;
static sgx_aex_mitigation_node_t g_node;

static void aex_handler(const sgx_exception_info_t *info, const void *args)
{
    (void)info; (void)args;
    (*g_aex)++;
}

void ecall_work(uint64_t *progress, uint64_t *aex, int *stop)
{
    volatile uint64_t *p = progress;
    volatile int *s = stop;

    g_aex = aex;
    sgx_register_exception_handler(1, cache_check_ud_handler);
    sgx_register_aex_handler(&g_node, aex_handler, NULL);
    while (!*s)
        (*p)++;
    sgx_unregister_aex_handler(aex_handler);
}
