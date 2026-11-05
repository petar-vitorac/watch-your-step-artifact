#include <sgx_trts_aex.h>
#include "encl_t.h"

void *get_enclave_base(void);

extern uint64_t target_loc;
void update_target_loc(void);

uint64_t g_aex_count = 0;
int g_aex_debug = 1;

void my_aex_notify_handler(const sgx_exception_info_t *info, const void * args)
{
    if (g_aex_debug)
    {
        ocall_print_string("hi from aex @%p\n", info->cpu_context.rip - (uint64_t) get_enclave_base());
        ocall_print_string("\tL__> base =%p\n", (uint64_t) get_enclave_base());
    }

    g_aex_count++;
}

void ecall_access_target_loc(void)
{
    const char* args = NULL; 
    sgx_aex_mitigation_node_t node;

    //sgx_register_aex_handler(&node, my_aex_notify_handler, (const void*)args);
    sgx_set_ssa_aexnotify(1);

    /* this will fault and trigger AEX-Notify */
    update_target_loc();
}

void *get_target_addr(void)
{
    return (void*) &target_loc;
}

void *get_code_addr(void)
{
    return update_target_loc;
}

void ct_decode(void);
void *get_ctd_addr(void)
{
    return ct_decode;
}

