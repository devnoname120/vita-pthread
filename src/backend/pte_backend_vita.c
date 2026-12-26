#include "pte_backend.h"

#include <limits.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include <psp2/kernel/cpu.h>
#include <psp2/kernel/error.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <vitasdk/utils.h>

enum {
    /* The most urgent priority a user thread can have. */
    PTE_VITA_CEILING_PRIORITY = 64
};

static int pte_vita_result(int result)
{
    if (result >= 0)
        return PTE_OS_OK;

    switch ((uint32_t)result) {
    case SCE_KERNEL_ERROR_NO_MEMORY:
        return PTE_OS_ERROR_NO_MEMORY;
    case SCE_KERNEL_ERROR_WAIT_TIMEOUT:
        return PTE_OS_ERROR_TIMEOUT;
    case SCE_KERNEL_ERROR_EVF_COND:
    case SCE_KERNEL_ERROR_EVF_MULTI:
    case SCE_KERNEL_ERROR_MUTEX_FAILED_TO_OWN:
        return PTE_OS_ERROR_BUSY;
    case SCE_KERNEL_ERROR_MUTEX_NOT_OWNED:
    case SCE_KERNEL_ERROR_MUTEX_UNLOCK_UDF:
        return PTE_OS_ERROR_NOT_OWNER;
    case SCE_KERNEL_ERROR_MUTEX_RECURSIVE:
        return PTE_OS_ERROR_RECURSIVE;
    case SCE_KERNEL_ERROR_MUTEX_LOCK_OVF:
        return PTE_OS_ERROR_OVERFLOW;
    case SCE_KERNEL_ERROR_CAN_NOT_WAIT:
        return PTE_OS_ERROR_CANNOT_WAIT;
    case SCE_KERNEL_ERROR_UNKNOWN_UID:
    case SCE_KERNEL_ERROR_UNKNOWN_THREAD_ID:
    case SCE_KERNEL_ERROR_UNKNOWN_MUTEX_ID:
    case SCE_KERNEL_ERROR_UNKNOWN_EVF_ID:
        return PTE_OS_ERROR_NOT_FOUND;
    case SCE_KERNEL_ERROR_WAIT_DELETE:
    case SCE_KERNEL_ERROR_WAIT_CANCEL:
    case SCE_KERNEL_ERROR_DELETED:
    case SCE_KERNEL_ERROR_WAIT_DELETE_MUTEX:
    case SCE_KERNEL_ERROR_WAIT_CANCEL_MUTEX:
    case SCE_KERNEL_ERROR_WAIT_DELETE_COND:
    case SCE_KERNEL_ERROR_WAIT_CANCEL_COND:
    case SCE_KERNEL_ERROR_WAIT_DELETE_LW_MUTEX:
    case SCE_KERNEL_ERROR_WAIT_DELETE_LW_COND:
        return PTE_OS_ERROR_DELETED;
    case SCE_KERNEL_ERROR_DORMANT:
        return PTE_OS_ERROR_DORMANT;
    case SCE_KERNEL_ERROR_NOT_DORMANT:
        return PTE_OS_ERROR_NOT_DORMANT;
    case SCE_KERNEL_ERROR_ILLEGAL_PRIORITY:
        return PTE_OS_ERROR_INVALID_PRIORITY;
    case SCE_KERNEL_ERROR_INVALID_CPU_AFFINITY:
    case SCE_KERNEL_ERROR_ILLEGAL_CPU_AFFINITY_MASK:
        return PTE_OS_ERROR_INVALID_AFFINITY;
    case SCE_KERNEL_ERROR_ILLEGAL_STACK_SIZE:
        return PTE_OS_ERROR_INVALID_STACK;
    case SCE_KERNEL_ERROR_ILLEGAL_ADDR:
    case SCE_KERNEL_ERROR_ILLEGAL_ALIGNMENT:
    case SCE_KERNEL_ERROR_ILLEGAL_SIZE:
    case SCE_KERNEL_ERROR_ILLEGAL_TYPE:
    case SCE_KERNEL_ERROR_ILLEGAL_PATTERN:
    case SCE_KERNEL_ERROR_ILLEGAL_ATTR:
    case SCE_KERNEL_ERROR_ILLEGAL_COUNT:
    case SCE_KERNEL_ERROR_ILLEGAL_MODE:
    case SCE_KERNEL_ERROR_ILLEGAL_THREAD_ID:
    case SCE_KERNEL_ERROR_ILLEGAL_THREAD_PARAM_COMBINATION:
        return PTE_OS_ERROR_INVALID;
    default:
        return PTE_OS_ERROR_GENERIC;
    }
}

static pte_os_uid_t pte_vita_uid_result(SceUID result)
{
    if (result >= 0)
        return (pte_os_uid_t)result;
    return (pte_os_uid_t)pte_vita_result(result);
}

static int pte_vita_affinity_to_sce(int affinity, int *result)
{
    int native = SCE_KERNEL_THREAD_CPU_AFFINITY_MASK_DEFAULT;

    if (result == NULL || affinity < 0 ||
        (affinity & ~PTE_OS_AFFINITY_ALL) != 0)
        return PTE_OS_ERROR_INVALID_AFFINITY;
    if ((affinity & 0x01) != 0)
        native |= SCE_KERNEL_CPU_MASK_USER_0;
    if ((affinity & 0x02) != 0)
        native |= SCE_KERNEL_CPU_MASK_USER_1;
    if ((affinity & 0x04) != 0)
        native |= SCE_KERNEL_CPU_MASK_USER_2;
    if ((affinity & 0x08) != 0)
        native |= SCE_KERNEL_CPU_MASK_SYSTEM;
    *result = native;
    return PTE_OS_OK;
}

static int pte_vita_affinity_from_sce(int affinity, int *result)
{
    int logical = 0;
    int known = SCE_KERNEL_CPU_MASK_USER_ALL | SCE_KERNEL_CPU_MASK_SYSTEM;

    if (result == NULL || affinity < 0 || (affinity & ~known) != 0)
        return PTE_OS_ERROR_INVALID_AFFINITY;
    if ((affinity & SCE_KERNEL_CPU_MASK_USER_0) != 0)
        logical |= 0x01;
    if ((affinity & SCE_KERNEL_CPU_MASK_USER_1) != 0)
        logical |= 0x02;
    if ((affinity & SCE_KERNEL_CPU_MASK_USER_2) != 0)
        logical |= 0x04;
    if ((affinity & SCE_KERNEL_CPU_MASK_SYSTEM) != 0)
        logical |= 0x08;
    *result = logical;
    return PTE_OS_OK;
}

static int pte_vita_wait_mode(unsigned mode, SceUInt *result)
{
    unsigned valid = PTE_OS_WAIT_OR | PTE_OS_WAIT_CLEAR_PATTERN;
    SceUInt native = SCE_EVENT_WAITAND;

    if (result == NULL || (mode & ~valid) != 0U)
        return PTE_OS_ERROR_INVALID;
    if ((mode & PTE_OS_WAIT_OR) != 0U)
        native |= SCE_EVENT_WAITOR;
    if ((mode & PTE_OS_WAIT_CLEAR_PATTERN) != 0U)
        native |= SCE_EVENT_WAITCLEAR_PAT;
    *result = native;
    return PTE_OS_OK;
}

pte_os_uid_t pte_os_thread_create(const char *name,
                                  pte_os_thread_entry_t entry,
                                  int priority,
                                  size_t stack_size,
                                  unsigned attr,
                                  int affinity)
{
    SceSize native_stack_size;
    int native_affinity;
    SceUID result;

    if (name == NULL || entry == NULL)
        return PTE_OS_ERROR_INVALID;
    if (stack_size > UINT32_MAX)
        return PTE_OS_ERROR_INVALID_STACK;
    if (pte_vita_affinity_to_sce(affinity, &native_affinity) != PTE_OS_OK)
        return PTE_OS_ERROR_INVALID_AFFINITY;
    native_stack_size = (SceSize)stack_size;
    result = sceKernelCreateThread(name, entry, priority,
                                   native_stack_size, (SceUInt)attr,
                                   native_affinity, NULL);
    return pte_vita_uid_result(result);
}

int pte_os_thread_start(pte_os_uid_t thread, size_t args,
                        const void *argp)
{
    SceSize native_args;

    if (args > UINT32_MAX || (args != 0U && argp == NULL))
        return PTE_OS_ERROR_INVALID;
    native_args = (SceSize)args;
    return pte_vita_result(sceKernelStartThread(
        (SceUID)thread, native_args, (void *)argp));
}

int pte_os_thread_provide_stack(pte_os_uid_t thread, void *address,
                                size_t size)
{
    (void)thread;
    (void)address;
    (void)size;
    return PTE_OS_OK;
}

#if defined(__vita__)
__attribute__((naked, noinline)) static void *pte_vita_switch_stack(
    __attribute__((unused)) void *(*function)(void *),
    __attribute__((unused)) void *argument, __attribute__((unused)) void *top)
{
    __asm__("push {r4, lr}\n"
            "mov r4, sp\n"
            "mov sp, r2\n"
            "mov r3, r0\n"
            "mov r0, r1\n"
            "blx r3\n"
            "mov sp, r4\n"
            "pop {r4, pc}\n");
}

enum {
    /* The highest and lowest address of the current stack; SceFiber keeps them
     * up to date in the same way.  When a thread makes some of the system
     * calls from outside of them, the kernel ends the process, with stop reason
     * 0x10006 in the crash dump. */
    PTE_VITA_STACK_LIMIT_TLS_INDEX = 2
};

void *pte_os_call_on_stack(void *(*function)(void *), void *argument,
                           void *address, size_t size,
                           struct pte_os_stack_limits *previous)
{
    uintptr_t *limit = sceKernelGetTLSAddr(PTE_VITA_STACK_LIMIT_TLS_INDEX);
    uintptr_t top = ((uintptr_t)address + size) & ~(uintptr_t)7U;

    previous->words = limit;
    previous->top = limit[0];
    previous->bottom = limit[1];
    limit[0] = top;
    limit[1] = (uintptr_t)address;
    return pte_vita_switch_stack(function, argument, (void *)top);
}

void pte_os_stack_returned(const struct pte_os_stack_limits *previous)
{
    /* Nothing may be called before the limits are right again. */
    previous->words[0] = previous->top;
    previous->words[1] = previous->bottom;
}
#else
void *pte_os_call_on_stack(void *(*function)(void *), void *argument,
                           void *address, size_t size,
                           struct pte_os_stack_limits *previous)
{
    (void)address;
    (void)size;
    (void)previous;
    return function(argument);
}

void pte_os_stack_returned(const struct pte_os_stack_limits *previous)
{
    (void)previous;
}
#endif

int pte_os_thread_wait(pte_os_uid_t thread, int *status,
                       uint32_t *timeout_us)
{
    SceUInt native_timeout;
    SceUInt *native_timeout_ptr = NULL;
    int result;

    if (timeout_us != NULL) {
        native_timeout = (SceUInt)*timeout_us;
        native_timeout_ptr = &native_timeout;
    }
    result = sceKernelWaitThreadEnd((SceUID)thread, status,
                                    native_timeout_ptr);
    if (timeout_us != NULL)
        *timeout_us = (uint32_t)native_timeout;
    return pte_vita_result(result);
}

int pte_os_thread_delete(pte_os_uid_t thread)
{
    return pte_vita_result(sceKernelDeleteThread((SceUID)thread));
}

_Noreturn void pte_os_thread_exit(int status, int delete_self)
{
    /* newlib never learns that a thread ended.  Give its entry back, as the
     * last use of newlib by this thread: any later one would take a new one. */
    (void)vitasdk_delete_thread_reent(0);
    if (delete_self != 0)
        (void)sceKernelExitDeleteThread(status);
    else
        (void)sceKernelExitThread(status);
    /* Keep a failed exit path quiescent instead of returning into user code. */
    for (;;)
        (void)sceKernelDelayThread(1000000U);
}

pte_os_uid_t pte_os_thread_current(void)
{
    return pte_vita_uid_result(sceKernelGetThreadId());
}

int pte_os_thread_get_info(pte_os_uid_t thread,
                           struct pte_os_thread_info *info)
{
    SceKernelThreadInfo native;
    uintptr_t entry = 0U;
    int affinity;
    int result;

    if (info == NULL)
        return PTE_OS_ERROR_INVALID;
    memset(&native, 0, sizeof(native));
    native.size = sizeof(native);
    result = sceKernelGetThreadInfo((SceUID)thread, &native);
    if (result < 0)
        return pte_vita_result(result);
    if (native.stackSize < 0)
        return PTE_OS_ERROR_GENERIC;
    result = pte_vita_affinity_from_sce(
        native.currentCpuAffinityMask, &affinity);
    if (result != PTE_OS_OK)
        return result;
    _Static_assert(sizeof(native.entry) <= sizeof(entry),
                   "thread entry must fit uintptr_t");
    memcpy(&entry, &native.entry, sizeof(native.entry));
    info->uid = thread;
    info->entry = entry;
    info->stack_base = (uintptr_t)native.stack;
    info->stack_size = (size_t)native.stackSize;
    info->priority = native.currentPriority;
    info->affinity = affinity;
    info->dormant = (native.status & SCE_THREAD_DORMANT) != 0U;
    return PTE_OS_OK;
}

int pte_os_thread_change_priority(pte_os_uid_t thread, int priority)
{
    return pte_vita_result(sceKernelChangeThreadPriority(
        (SceUID)thread, priority));
}

int pte_os_thread_current_priority(void)
{
    int result = sceKernelGetThreadCurrentPriority();

    if (result >= 0)
        return result;
    return pte_vita_result(result);
}

int pte_os_thread_change_affinity(pte_os_uid_t thread, int affinity)
{
    int native_affinity;
    int result = pte_vita_affinity_to_sce(affinity, &native_affinity);

    if (result != PTE_OS_OK)
        return result;
    return pte_vita_result(sceKernelChangeThreadCpuAffinityMask(
        (SceUID)thread, native_affinity));
}

int pte_os_thread_get_affinity(pte_os_uid_t thread)
{
    int native_affinity = sceKernelGetThreadCpuAffinityMask((SceUID)thread);
    int affinity;
    int result;

    if (native_affinity < 0)
        return pte_vita_result(native_affinity);
    result = pte_vita_affinity_from_sce(native_affinity, &affinity);
    if (result != PTE_OS_OK)
        return result;
    return affinity;
}

/*
 * newlib keeps per-thread state in a table of 256 entries.  When raw SCE
 * threads have used it up, the call that finds it full reclaims dead entries
 * but still fails, and the failure looks like an offset from NULL rather than
 * NULL.  The entry is available on the next call.
 */
static void **pte_vita_cache_slot(void)
{
    int attempt;

    for (attempt = 0; attempt < 2; ++attempt) {
        uintptr_t slot = (uintptr_t)vitasdk_get_pthread_data(0);

        if (slot != 0U && slot < (uintptr_t)-0x1000)
            return (void **)slot;
    }
    return NULL;
}

#if defined(__vita__)
int pte_vita_tls_offset;

enum {
    /* Where newlib keeps its per-thread pointer; see its threading.c. */
    PTE_VITA_NEWLIB_TLS_INDEX = 0x89
};

static void pte_vita_check_layout(void *const *slot)
{
    const uintptr_t *data = sceKernelGetTLSAddr(PTE_VITA_NEWLIB_TLS_INDEX);
    uintptr_t thread_register;
    int offset;

    __asm__("mrc p15, 0, %0, c13, c0, 3" : "=r"(thread_register));
    offset = (int)((uintptr_t)data - thread_register);
    if (data == NULL || *data != (uintptr_t)slot + sizeof(void *))
        offset = 0;
    pte_vita_tls_offset = offset;
}
#else
static void pte_vita_check_layout(void *const *slot)
{
    (void)slot;
}
#endif

/* Only reached until the thread has a cached value. */
void *pte_os_thread_cache_get(void)
{
    void **slot = pte_vita_cache_slot();

    if (slot == NULL)
        return NULL;
    pte_vita_check_layout(slot);
    return *slot;
}

void pte_os_thread_cache_set(void *value)
{
    void **slot = pte_vita_cache_slot();

    if (slot != NULL)
        *slot = value;
}

/*
 * Every kernel mutex here guards the library's own bookkeeping, never user
 * code.  A holder runs at the ceiling priority, because SCE schedules by
 * strict priority: otherwise a low-priority thread preempted inside a pthread
 * call would block unrelated threads on other cores for as long as the
 * preempting thread keeps running.
 */
pte_os_uid_t pte_os_mutex_create(const char *name, unsigned attr,
                                 int initial_count)
{
    SceUInt native_attr = SCE_KERNEL_MUTEX_ATTR_CEILING;
    SceKernelMutexOptParam option;
    SceUID result;

    if (name == NULL ||
        (attr & ~(unsigned)PTE_OS_MUTEX_RECURSIVE) != 0U)
        return PTE_OS_ERROR_INVALID;
    if ((attr & (unsigned)PTE_OS_MUTEX_RECURSIVE) != 0U)
        native_attr |= SCE_KERNEL_MUTEX_ATTR_RECURSIVE;
    memset(&option, 0, sizeof(option));
    option.size = sizeof(option);
    option.ceilingPriority = PTE_VITA_CEILING_PRIORITY;
    result = sceKernelCreateMutex(name, native_attr,
                                  initial_count, &option);
    if (result < 0 && result != (SceUID)SCE_KERNEL_ERROR_NO_MEMORY) {
        /* The ceiling only bounds latency; without it the lock still works. */
        native_attr &= ~(SceUInt)SCE_KERNEL_MUTEX_ATTR_CEILING;
        result = sceKernelCreateMutex(name, native_attr, initial_count, NULL);
    }
    return pte_vita_uid_result(result);
}

int pte_os_mutex_delete(pte_os_uid_t mutex)
{
    return pte_vita_result(sceKernelDeleteMutex((SceUID)mutex));
}

int pte_os_mutex_lock(pte_os_uid_t mutex, int count,
                      uint32_t *timeout_us)
{
    SceUInt native_timeout;
    SceUInt *native_timeout_ptr = NULL;
    int result;

    if (timeout_us != NULL) {
        native_timeout = (SceUInt)*timeout_us;
        native_timeout_ptr = &native_timeout;
    }
    result = sceKernelLockMutex((SceUID)mutex, count,
                                native_timeout_ptr);
    if (timeout_us != NULL)
        *timeout_us = (uint32_t)native_timeout;
    return pte_vita_result(result);
}

int pte_os_mutex_unlock(pte_os_uid_t mutex, int count)
{
    return pte_vita_result(sceKernelUnlockMutex((SceUID)mutex, count));
}

pte_os_uid_t pte_os_event_create(const char *name,
                                 uint32_t initial_pattern)
{
    int native_pattern;
    SceUID result;

    if (name == NULL)
        return PTE_OS_ERROR_INVALID;
    _Static_assert(sizeof(native_pattern) == sizeof(initial_pattern),
                   "event pattern width mismatch");
    memcpy(&native_pattern, &initial_pattern, sizeof(native_pattern));
    result = sceKernelCreateEventFlag(name, SCE_EVENT_WAITMULTIPLE,
                                      native_pattern, NULL);
    return pte_vita_uid_result(result);
}

int pte_os_event_delete(pte_os_uid_t event)
{
    return pte_vita_result(sceKernelDeleteEventFlag((SceUID)event));
}

int pte_os_event_set(pte_os_uid_t event, uint32_t bits)
{
    return pte_vita_result(sceKernelSetEventFlag((SceUID)event,
                                                 (SceUInt)bits));
}

int pte_os_event_clear(pte_os_uid_t event, uint32_t mask)
{
    return pte_vita_result(sceKernelClearEventFlag((SceUID)event,
                                                   (SceUInt)mask));
}

int pte_os_event_poll(pte_os_uid_t event, uint32_t bits,
                      unsigned mode, uint32_t *result_bits)
{
    SceUInt native_mode;
    SceUInt native_result = 0U;
    int result = pte_vita_wait_mode(mode, &native_mode);

    if (result != PTE_OS_OK)
        return result;
    result = sceKernelPollEventFlag((SceUID)event, (SceUInt)bits,
                                    native_mode, &native_result);
    if (result >= 0 && result_bits != NULL)
        *result_bits = (uint32_t)native_result;
    return pte_vita_result(result);
}

int pte_os_event_wait(pte_os_uid_t event, uint32_t bits,
                      unsigned mode, uint32_t *result_bits,
                      uint32_t *timeout_us)
{
    SceUInt native_mode;
    SceUInt native_result = 0U;
    SceUInt native_timeout;
    SceUInt *native_timeout_ptr = NULL;
    int result = pte_vita_wait_mode(mode, &native_mode);

    if (result != PTE_OS_OK)
        return result;
    if (timeout_us != NULL) {
        native_timeout = (SceUInt)*timeout_us;
        native_timeout_ptr = &native_timeout;
    }
    result = sceKernelWaitEventFlag((SceUID)event, (SceUInt)bits,
                                    native_mode, &native_result,
                                    native_timeout_ptr);
    if (timeout_us != NULL)
        *timeout_us = (uint32_t)native_timeout;
    if (result >= 0 && result_bits != NULL)
        *result_bits = (uint32_t)native_result;
    return pte_vita_result(result);
}

#if defined(__vita__)
uint32_t pte_os_fpu_get(void)
{
    uint32_t state;

    __asm__ volatile("vmrs %0, fpscr" : "=r"(state));
    return state;
}

void pte_os_fpu_set(uint32_t state)
{
    __asm__ volatile("vmsr fpscr, %0" : : "r"(state) : "vfpcc");
}
#else
uint32_t pte_os_fpu_get(void)
{
    return 0U;
}

void pte_os_fpu_set(uint32_t state)
{
    (void)state;
}
#endif

int pte_os_clock_get(enum pte_os_clock clock_id,
                     pte_os_time_us_t *time_us)
{
    struct timespec value;
    uint64_t seconds;
    uint64_t microseconds;

    if (time_us == NULL)
        return PTE_OS_ERROR_INVALID;
    if (clock_id == PTE_OS_CLOCK_MONOTONIC) {
        *time_us = (pte_os_time_us_t)sceKernelGetProcessTimeWide();
        return PTE_OS_OK;
    }
    if (clock_id != PTE_OS_CLOCK_REALTIME)
        return PTE_OS_ERROR_INVALID;
    if (clock_gettime(CLOCK_REALTIME, &value) != 0)
        return PTE_OS_ERROR_GENERIC;
    if (value.tv_sec < 0 || value.tv_nsec < 0 ||
        value.tv_nsec >= 1000000000L)
        return PTE_OS_ERROR_GENERIC;
    seconds = (uint64_t)value.tv_sec;
    microseconds = (uint64_t)value.tv_nsec / UINT64_C(1000);
    if (seconds > (UINT64_MAX - microseconds) / UINT64_C(1000000))
        return PTE_OS_ERROR_OVERFLOW;
    *time_us = seconds * UINT64_C(1000000) + microseconds;
    return PTE_OS_OK;
}

int pte_os_delay_us(uint32_t delay_us)
{
    if (delay_us == 0U)
        return PTE_OS_OK;
    return pte_vita_result(sceKernelDelayThread((SceUInt)delay_us));
}

int pte_os_yield(void)
{
    /* SCE rejects zero, so use the minimum nonzero public delay. */
    return pte_vita_result(sceKernelDelayThread(1U));
}
