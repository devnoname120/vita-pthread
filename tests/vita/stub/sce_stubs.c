#include "sce_stubs.h"

#include <limits.h>
#include <string.h>

#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <vitasdk/utils.h>

int errno;
struct pte_sce_stub_state pte_sce_stub;

int sceClibPrintf(const char *format, ...)
{
    (void)format;
    return 0;
}

static int pte_sce_stub_result(int success)
{
    if (pte_sce_stub.forced_result != PTE_SCE_STUB_DEFAULT)
        return pte_sce_stub.forced_result;
    return success;
}

void pte_sce_stub_reset(void)
{
    memset(&pte_sce_stub, 0, sizeof(pte_sce_stub));
    pte_sce_stub.forced_result = PTE_SCE_STUB_DEFAULT;
    pte_sce_stub.next_uid = 0x101;
    pte_sce_stub.current_thread = 0x202;
    pte_sce_stub.current_priority = 160;
    pte_sce_stub.current_affinity = SCE_KERNEL_CPU_MASK_USER_ALL;
    pte_sce_stub.process_time_us = UINT64_C(123456789);
    pte_sce_stub.realtime.tv_sec = 1234;
    pte_sce_stub.realtime.tv_nsec = 567000000L;
    pte_sce_stub.provide_pthread_slot = 1;
    pte_sce_stub.thread_info.size = sizeof(pte_sce_stub.thread_info);
    pte_sce_stub.mutex_info.size = sizeof(pte_sce_stub.mutex_info);
    pte_sce_stub.rwlock_info.size = sizeof(pte_sce_stub.rwlock_info);
}

SceUID sceKernelCreateThread(const char *name, SceKernelThreadEntry entry,
                             int priority, SceSize stack_size,
                             SceUInt attr, int affinity,
                             const SceKernelThreadOptParam *options)
{
    (void)options;
    pte_sce_stub.last_name = name;
    pte_sce_stub.last_entry = entry;
    pte_sce_stub.last_priority = priority;
    pte_sce_stub.last_stack_size = stack_size;
    pte_sce_stub.last_attr = attr;
    pte_sce_stub.last_affinity = affinity;
    return (SceUID)pte_sce_stub_result(pte_sce_stub.next_uid);
}

int sceKernelStartThread(SceUID thread, SceSize arg_size,
                         void *argument_block)
{
    pte_sce_stub.last_uid = thread;
    pte_sce_stub.last_arg_size = arg_size;
    pte_sce_stub.last_argument_block = argument_block;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelWaitThreadEnd(SceUID thread, int *status, SceUInt *timeout)
{
    pte_sce_stub.last_uid = thread;
    if (status != NULL)
        *status = pte_sce_stub.thread_info.exitStatus;
    if (timeout != NULL && *timeout > 0U)
        --*timeout;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelDeleteThread(SceUID thread)
{
    pte_sce_stub.last_uid = thread;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelExitThread(int status)
{
    pte_sce_stub.last_count = status;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelExitDeleteThread(int status)
{
    pte_sce_stub.last_count = status;
    return pte_sce_stub_result(SCE_OK);
}

SceUID sceKernelGetThreadId(void)
{
    return (SceUID)pte_sce_stub_result(pte_sce_stub.current_thread);
}

int sceKernelGetThreadInfo(SceUID thread, SceKernelThreadInfo *info)
{
    int result = pte_sce_stub_result(SCE_OK);

    pte_sce_stub.last_uid = thread;
    if (result >= 0 && info != NULL)
        *info = pte_sce_stub.thread_info;
    return result;
}

int sceKernelChangeThreadPriority(SceUID thread, int priority)
{
    pte_sce_stub.last_uid = thread;
    pte_sce_stub.last_priority = priority;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelGetThreadCurrentPriority(void)
{
    return pte_sce_stub_result(pte_sce_stub.current_priority);
}

int sceKernelChangeThreadCpuAffinityMask(SceUID thread, int affinity)
{
    pte_sce_stub.last_uid = thread;
    pte_sce_stub.last_affinity = affinity;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelGetThreadCpuAffinityMask(SceUID thread)
{
    pte_sce_stub.last_uid = thread;
    return pte_sce_stub_result(pte_sce_stub.current_affinity);
}

int sceKernelDelayThread(SceUInt delay)
{
    pte_sce_stub.last_delay = delay;
    return pte_sce_stub_result(SCE_OK);
}

SceUID sceKernelCreateMutex(const char *name, SceUInt attr,
                            int initial_count,
                            SceKernelMutexOptParam *options)
{
    (void)options;
    pte_sce_stub.last_name = name;
    pte_sce_stub.last_attr = attr;
    pte_sce_stub.last_count = initial_count;
    return (SceUID)pte_sce_stub_result(pte_sce_stub.next_uid);
}

int sceKernelDeleteMutex(SceUID mutex)
{
    pte_sce_stub.last_uid = mutex;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelLockMutex(SceUID mutex, int count, SceUInt *timeout)
{
    pte_sce_stub.last_uid = mutex;
    pte_sce_stub.last_count = count;
    if (timeout != NULL && *timeout > 0U)
        --*timeout;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelTryLockMutex(SceUID mutex, int count)
{
    pte_sce_stub.last_uid = mutex;
    pte_sce_stub.last_count = count;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelUnlockMutex(SceUID mutex, int count)
{
    pte_sce_stub.last_uid = mutex;
    pte_sce_stub.last_count = count;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelGetMutexInfo(SceUID mutex, SceKernelMutexInfo *info)
{
    int result = pte_sce_stub_result(SCE_OK);

    pte_sce_stub.last_uid = mutex;
    if (result >= 0 && info != NULL)
        *info = pte_sce_stub.mutex_info;
    return result;
}

SceUID sceKernelCreateEventFlag(const char *name, int attr, int bits,
                                SceKernelEventFlagOptParam *options)
{
    (void)options;
    pte_sce_stub.last_name = name;
    pte_sce_stub.last_attr = (SceUInt)attr;
    pte_sce_stub.last_bits = (SceUInt)bits;
    return (SceUID)pte_sce_stub_result(pte_sce_stub.next_uid);
}

int sceKernelDeleteEventFlag(SceUID event)
{
    pte_sce_stub.last_uid = event;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelSetEventFlag(SceUID event, SceUInt bits)
{
    pte_sce_stub.last_uid = event;
    pte_sce_stub.last_bits = bits;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelClearEventFlag(SceUID event, SceUInt mask)
{
    pte_sce_stub.last_uid = event;
    pte_sce_stub.last_bits = mask;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelPollEventFlag(SceUID event, SceUInt bits, SceUInt mode,
                           SceUInt *result_bits)
{
    pte_sce_stub.last_uid = event;
    pte_sce_stub.last_bits = bits;
    pte_sce_stub.last_mode = mode;
    if (result_bits != NULL)
        *result_bits = bits;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelWaitEventFlag(SceUID event, SceUInt bits, SceUInt mode,
                           SceUInt *result_bits, SceUInt *timeout)
{
    pte_sce_stub.last_uid = event;
    pte_sce_stub.last_bits = bits;
    pte_sce_stub.last_mode = mode;
    if (result_bits != NULL)
        *result_bits = bits;
    if (timeout != NULL && *timeout > 0U)
        --*timeout;
    return pte_sce_stub_result(SCE_OK);
}

SceUID sceKernelCreateRWLock(const char *name, SceUInt32 attr,
                             const SceKernelRWLockOptParam *options)
{
    (void)options;
    pte_sce_stub.last_name = name;
    pte_sce_stub.last_attr = attr;
    return (SceUID)pte_sce_stub_result(pte_sce_stub.next_uid);
}

int sceKernelDeleteRWLock(SceUID rwlock)
{
    pte_sce_stub.last_uid = rwlock;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelLockReadRWLock(SceUID rwlock, SceUInt *timeout)
{
    pte_sce_stub.last_uid = rwlock;
    if (timeout != NULL && *timeout > 0U)
        --*timeout;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelLockWriteRWLock(SceUID rwlock, SceUInt *timeout)
{
    return sceKernelLockReadRWLock(rwlock, timeout);
}

int sceKernelTryLockReadRWLock(SceUID rwlock)
{
    pte_sce_stub.last_uid = rwlock;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelTryLockWriteRWLock(SceUID rwlock)
{
    return sceKernelTryLockReadRWLock(rwlock);
}

int sceKernelUnlockReadRWLock(SceUID rwlock)
{
    pte_sce_stub.last_uid = rwlock;
    return pte_sce_stub_result(SCE_OK);
}

int sceKernelUnlockWriteRWLock(SceUID rwlock)
{
    return sceKernelUnlockReadRWLock(rwlock);
}

int sceKernelGetRWLockInfo(SceUID rwlock, SceKernelRWLockInfo *info)
{
    int result = pte_sce_stub_result(SCE_OK);

    pte_sce_stub.last_uid = rwlock;
    if (result >= 0 && info != NULL)
        *info = pte_sce_stub.rwlock_info;
    return result;
}

SceUInt64 sceKernelGetProcessTimeWide(void)
{
    return pte_sce_stub.process_time_us;
}

int sceKernelExitProcess(int status)
{
    pte_sce_stub.last_count = status;
    return pte_sce_stub_result(SCE_OK);
}

int clock_gettime(clockid_t clock_id, struct timespec *time_value)
{
    (void)clock_id;
    if (pte_sce_stub.clock_result == 0 && time_value != NULL)
        *time_value = pte_sce_stub.realtime;
    return pte_sce_stub.clock_result;
}

void *vitasdk_get_pthread_data(SceUID thread)
{
    pte_sce_stub.pthread_slot_thread = thread;
    if (pte_sce_stub.provide_pthread_slot == 0)
        return NULL;
    return &pte_sce_stub.pthread_slot;
}
