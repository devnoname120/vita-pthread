#ifndef PTE_VITA_STUB_PSP2_KERNEL_THREADMGR_H
#define PTE_VITA_STUB_PSP2_KERNEL_THREADMGR_H

#include <stddef.h>
#include <psp2/kernel/cpu.h>
#include <psp2/types.h>

typedef SceInt32 (*SceKernelThreadEntry)(size_t arg_size,
                                         void *argument_block);

typedef struct SceKernelThreadOptParam {
    SceSize size;
    SceUInt32 attr;
    SceUInt32 reserved[5];
} SceKernelThreadOptParam;

typedef struct SceKernelThreadInfo {
    SceSize size;
    SceUID processId;
    char name[32];
    SceUInt32 attr;
    SceUInt32 status;
    SceKernelThreadEntry entry;
    void *stack;
    SceInt32 stackSize;
    SceInt32 initPriority;
    SceInt32 currentPriority;
    SceInt32 initCpuAffinityMask;
    SceInt32 currentCpuAffinityMask;
    SceInt32 currentCpuId;
    SceInt32 lastExecutedCpuId;
    SceUInt32 waitType;
    SceUID waitId;
    SceInt32 exitStatus;
    SceUInt64 runClocks;
    SceUInt32 intrPreemptCount;
    SceUInt32 threadPreemptCount;
    SceUInt32 threadReleaseCount;
    SceInt32 changeCpuCount;
    SceInt32 fNotifyCallback;
    SceInt32 reserved;
} SceKernelThreadInfo;

typedef struct SceKernelMutexOptParam {
    SceSize size;
    SceInt32 ceilingPriority;
} SceKernelMutexOptParam;

typedef struct SceKernelMutexInfo {
    SceSize size;
    SceUID mutexId;
    char name[32];
    SceUInt32 attr;
    SceInt32 initCount;
    SceInt32 currentCount;
    SceUID currentOwnerId;
    SceInt32 numWaitThreads;
} SceKernelMutexInfo;

typedef struct SceKernelEventFlagOptParam {
    SceSize size;
} SceKernelEventFlagOptParam;

typedef struct SceKernelRWLockOptParam {
    SceSize size;
} SceKernelRWLockOptParam;

typedef struct SceKernelRWLockInfo {
    SceSize size;
    SceUID rwLockId;
    char name[32];
    SceUInt32 attr;
    SceInt32 lockCount;
    SceUID writeOwnerId;
    SceUInt32 numReadWaitThreads;
    SceUInt32 numWriteWaitThreads;
} SceKernelRWLockInfo;

#define SCE_THREAD_DORMANT 16U
#define SCE_KERNEL_THREAD_CPU_AFFINITY_MASK_DEFAULT 0
#define SCE_KERNEL_MUTEX_ATTR_RECURSIVE 0x00000002U
#define SCE_KERNEL_RW_LOCK_ATTR_RECURSIVE 0x00000002U
#define SCE_EVENT_WAITMULTIPLE 0x00001000U
#define SCE_EVENT_WAITAND 0U
#define SCE_EVENT_WAITOR 1U
#define SCE_EVENT_WAITCLEAR 2U
#define SCE_EVENT_WAITCLEAR_PAT 4U

SceUID sceKernelCreateThread(const char *name, SceKernelThreadEntry entry,
                             int priority, SceSize stack_size,
                             SceUInt attr, int affinity,
                             const SceKernelThreadOptParam *options);
int sceKernelStartThread(SceUID thread, SceSize arg_size,
                         void *argument_block);
int sceKernelWaitThreadEnd(SceUID thread, int *status,
                           SceUInt *timeout);
int sceKernelDeleteThread(SceUID thread);
int sceKernelExitThread(int status);
int sceKernelExitDeleteThread(int status);
SceUID sceKernelGetThreadId(void);
int sceKernelGetThreadInfo(SceUID thread, SceKernelThreadInfo *info);
int sceKernelChangeThreadPriority(SceUID thread, int priority);
int sceKernelGetThreadCurrentPriority(void);
int sceKernelChangeThreadCpuAffinityMask(SceUID thread, int affinity);
int sceKernelGetThreadCpuAffinityMask(SceUID thread);
int sceKernelDelayThread(SceUInt delay);

SceUID sceKernelCreateMutex(const char *name, SceUInt attr,
                            int initial_count,
                            SceKernelMutexOptParam *options);
int sceKernelDeleteMutex(SceUID mutex);
int sceKernelLockMutex(SceUID mutex, int count, SceUInt *timeout);
int sceKernelTryLockMutex(SceUID mutex, int count);
int sceKernelUnlockMutex(SceUID mutex, int count);
int sceKernelGetMutexInfo(SceUID mutex, SceKernelMutexInfo *info);

SceUID sceKernelCreateEventFlag(const char *name, int attr, int bits,
                                SceKernelEventFlagOptParam *options);
int sceKernelDeleteEventFlag(SceUID event);
int sceKernelSetEventFlag(SceUID event, SceUInt bits);
int sceKernelClearEventFlag(SceUID event, SceUInt mask);
int sceKernelPollEventFlag(SceUID event, SceUInt bits, SceUInt mode,
                           SceUInt *result_bits);
int sceKernelWaitEventFlag(SceUID event, SceUInt bits, SceUInt mode,
                           SceUInt *result_bits, SceUInt *timeout);

SceUID sceKernelCreateRWLock(const char *name, SceUInt32 attr,
                             const SceKernelRWLockOptParam *options);
int sceKernelDeleteRWLock(SceUID rwlock);
int sceKernelLockReadRWLock(SceUID rwlock, SceUInt *timeout);
int sceKernelLockWriteRWLock(SceUID rwlock, SceUInt *timeout);
int sceKernelTryLockReadRWLock(SceUID rwlock);
int sceKernelTryLockWriteRWLock(SceUID rwlock);
int sceKernelUnlockReadRWLock(SceUID rwlock);
int sceKernelUnlockWriteRWLock(SceUID rwlock);
int sceKernelGetRWLockInfo(SceUID rwlock, SceKernelRWLockInfo *info);

#endif
