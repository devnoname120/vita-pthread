#ifndef PTE_VITA_SCE_STUBS_H
#define PTE_VITA_SCE_STUBS_H

#include <psp2/kernel/threadmgr.h>
#include <time.h>

#define PTE_SCE_STUB_DEFAULT INT32_MIN

struct pte_sce_stub_state {
    int forced_result;
    SceUID next_uid;
    SceUID current_thread;
    int current_priority;
    int current_affinity;
    SceUInt64 process_time_us;
    struct timespec realtime;
    int clock_result;
    int provide_pthread_slot;
    void *pthread_slot;
    SceUID pthread_slot_thread;

    const char *last_name;
    SceKernelThreadEntry last_entry;
    int last_priority;
    SceSize last_stack_size;
    SceUInt last_attr;
    int last_affinity;
    SceUID last_uid;
    SceSize last_arg_size;
    void *last_argument_block;
    int last_count;
    SceUInt last_bits;
    SceUInt last_mode;
    SceUInt last_delay;

    SceKernelThreadInfo thread_info;
    SceKernelMutexInfo mutex_info;
    int last_ceiling;
    int reent_deletions;
    unsigned int missing_pthread_data;
};

extern struct pte_sce_stub_state pte_sce_stub;

void pte_sce_stub_reset(void);

#endif
