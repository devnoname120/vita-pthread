#include "pte_backend.h"
#include "sce_stubs.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <psp2/kernel/cpu.h>
#include <psp2/kernel/error.h>

#define PTE_CHECK_EQ(actual_expression, expected_expression)                  \
    do {                                                                      \
        long long actual_value = (long long)(actual_expression);              \
        long long expected_value = (long long)(expected_expression);          \
        if (actual_value != expected_value) {                                  \
            (void)printf("%s:%d: %s=%lld expected %lld\n",                  \
                         __FILE__, __LINE__, #actual_expression,               \
                         actual_value, expected_value);                        \
            return 1;                                                         \
        }                                                                     \
    } while (0)

#define PTE_CHECK_TRUE(expression)                                             \
    do {                                                                      \
        if (!(expression)) {                                                  \
            (void)printf("%s:%d: %s\n", __FILE__, __LINE__, #expression);   \
            return 1;                                                         \
        }                                                                     \
    } while (0)

static int pte_stub_entry(size_t arg_size, void *argument_block)
{
    (void)arg_size;
    (void)argument_block;
    return 0;
}

static int test_thread_translation(void)
{
    struct pte_os_thread_info info;
    uintptr_t expected_entry = 0U;
    uint32_t timeout = 20U;
    int status = 0;
    int argument = 7;
    pte_os_uid_t thread;

    pte_sce_stub_reset();
    thread = pte_os_thread_create("contract", pte_stub_entry, 159,
                                  65536U, 0x40U, 5);
    PTE_CHECK_EQ(thread, 0x101);
    PTE_CHECK_EQ(pte_sce_stub.last_priority, 159);
    PTE_CHECK_EQ(pte_sce_stub.last_stack_size, 65536U);
    PTE_CHECK_EQ(pte_sce_stub.last_attr, 0x40U);
    PTE_CHECK_EQ(pte_sce_stub.last_affinity,
                 SCE_KERNEL_CPU_MASK_USER_0 |
                     SCE_KERNEL_CPU_MASK_USER_2);
    PTE_CHECK_TRUE(pte_sce_stub.last_entry == pte_stub_entry);

    PTE_CHECK_EQ(pte_os_thread_create("default", pte_stub_entry, 159,
                                      65536U, 0U, 0),
                 0x101);
    PTE_CHECK_EQ(pte_sce_stub.last_affinity,
                 SCE_KERNEL_THREAD_CPU_AFFINITY_MASK_DEFAULT);
    PTE_CHECK_EQ(pte_os_thread_create(NULL, pte_stub_entry, 159,
                                      65536U, 0U, 0),
                 PTE_OS_ERROR_INVALID);
    PTE_CHECK_EQ(pte_os_thread_create("invalid", NULL, 159,
                                      65536U, 0U, 0),
                 PTE_OS_ERROR_INVALID);

    PTE_CHECK_EQ(pte_os_thread_create("invalid", pte_stub_entry, 159,
                                      65536U, 0U, 8),
                 PTE_OS_ERROR_INVALID_AFFINITY);
    PTE_CHECK_EQ(pte_os_thread_create("invalid", pte_stub_entry, 159,
                                      (size_t)UINT32_MAX + 1U, 0U, 0),
                 PTE_OS_ERROR_INVALID_STACK);

    pte_sce_stub.forced_result = (int)SCE_KERNEL_ERROR_NO_MEMORY;
    PTE_CHECK_EQ(pte_os_thread_create("oom", pte_stub_entry, 159,
                                      65536U, 0U, 0),
                 PTE_OS_ERROR_NO_MEMORY);
    pte_sce_stub.forced_result = PTE_SCE_STUB_DEFAULT;

    PTE_CHECK_EQ(pte_os_thread_start(thread, sizeof(argument), &argument),
                 PTE_OS_OK);
    PTE_CHECK_EQ(pte_sce_stub.last_uid, thread);
    PTE_CHECK_EQ(pte_sce_stub.last_arg_size, sizeof(argument));
    PTE_CHECK_TRUE(pte_sce_stub.last_argument_block == &argument);
    PTE_CHECK_EQ(pte_os_thread_start(thread, 1U, NULL),
                 PTE_OS_ERROR_INVALID);
    PTE_CHECK_EQ(pte_os_thread_start(
                     thread, (size_t)UINT32_MAX + 1U, &argument),
                 PTE_OS_ERROR_INVALID);
    pte_sce_stub.thread_info.exitStatus = 91;
    PTE_CHECK_EQ(pte_os_thread_wait(thread, &status, &timeout), PTE_OS_OK);
    PTE_CHECK_EQ(status, 91);
    PTE_CHECK_EQ(timeout, 19U);

    pte_sce_stub.thread_info.status = SCE_THREAD_DORMANT;
    pte_sce_stub.thread_info.entry = pte_stub_entry;
    pte_sce_stub.thread_info.stack = (void *)(uintptr_t)0x12340000U;
    pte_sce_stub.thread_info.stackSize = 65536;
    pte_sce_stub.thread_info.currentPriority = 144;
    pte_sce_stub.thread_info.currentCpuAffinityMask =
        SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2;
    memcpy(&expected_entry, &pte_sce_stub.thread_info.entry,
           sizeof(pte_sce_stub.thread_info.entry));
    PTE_CHECK_EQ(pte_os_thread_get_info(thread, &info), PTE_OS_OK);
    PTE_CHECK_EQ(info.uid, thread);
    PTE_CHECK_EQ(info.entry, expected_entry);
    PTE_CHECK_EQ(info.dormant, 1);
    PTE_CHECK_EQ(info.stack_base, (uintptr_t)0x12340000U);
    PTE_CHECK_EQ(info.stack_size, 65536U);
    PTE_CHECK_EQ(info.priority, 144);
    PTE_CHECK_EQ(info.affinity, 6);
    PTE_CHECK_EQ(pte_os_thread_get_info(thread, NULL),
                 PTE_OS_ERROR_INVALID);
    pte_sce_stub.thread_info.stackSize = -1;
    PTE_CHECK_EQ(pte_os_thread_get_info(thread, &info),
                 PTE_OS_ERROR_GENERIC);
    pte_sce_stub.thread_info.stackSize = 65536;
    pte_sce_stub.thread_info.currentCpuAffinityMask =
        SCE_KERNEL_CPU_MASK_USER_0 | SCE_KERNEL_CPU_MASK_SYSTEM;
    PTE_CHECK_EQ(pte_os_thread_get_info(thread, &info),
                 PTE_OS_ERROR_INVALID_AFFINITY);

    PTE_CHECK_EQ(pte_os_thread_change_priority(thread, 135), PTE_OS_OK);
    PTE_CHECK_EQ(pte_sce_stub.last_priority, 135);
    PTE_CHECK_EQ(pte_os_thread_change_affinity(thread, 3), PTE_OS_OK);
    PTE_CHECK_EQ(pte_sce_stub.last_affinity,
                 SCE_KERNEL_CPU_MASK_USER_0 |
                     SCE_KERNEL_CPU_MASK_USER_1);
    PTE_CHECK_EQ(pte_os_thread_change_affinity(thread, 8),
                 PTE_OS_ERROR_INVALID_AFFINITY);
    pte_sce_stub.current_affinity = SCE_KERNEL_CPU_MASK_USER_0 |
                                    SCE_KERNEL_CPU_MASK_USER_2;
    PTE_CHECK_EQ(pte_os_thread_get_affinity(thread), 5);
    pte_sce_stub.current_affinity =
        SCE_KERNEL_CPU_MASK_USER_0 | SCE_KERNEL_CPU_MASK_SYSTEM;
    PTE_CHECK_EQ(pte_os_thread_get_affinity(thread),
                 PTE_OS_ERROR_INVALID_AFFINITY);
    pte_sce_stub.current_priority = 137;
    PTE_CHECK_EQ(pte_os_thread_current_priority(), 137);
    PTE_CHECK_EQ(pte_os_thread_current(), pte_sce_stub.current_thread);
    PTE_CHECK_EQ(pte_os_thread_delete(thread), PTE_OS_OK);
    PTE_CHECK_EQ(pte_sce_stub.last_uid, thread);
    pte_sce_stub.forced_result = (int)SCE_KERNEL_ERROR_UNKNOWN_THREAD_ID;
    PTE_CHECK_EQ(pte_os_thread_current(), PTE_OS_ERROR_NOT_FOUND);
    PTE_CHECK_EQ(pte_os_thread_current_priority(),
                 PTE_OS_ERROR_NOT_FOUND);
    return 0;
}

static int test_error_translation(void)
{
    struct {
        uint32_t sce_error;
        int pte_error;
    } cases[] = {
        {SCE_KERNEL_ERROR_WAIT_TIMEOUT, PTE_OS_ERROR_TIMEOUT},
        {SCE_KERNEL_ERROR_EVF_COND, PTE_OS_ERROR_BUSY},
        {SCE_KERNEL_ERROR_EVF_MULTI, PTE_OS_ERROR_BUSY},
        {SCE_KERNEL_ERROR_MUTEX_FAILED_TO_OWN, PTE_OS_ERROR_BUSY},
        {SCE_KERNEL_ERROR_RW_LOCK_FAILED_TO_LOCK, PTE_OS_ERROR_BUSY},
        {SCE_KERNEL_ERROR_MUTEX_NOT_OWNED, PTE_OS_ERROR_NOT_OWNER},
        {SCE_KERNEL_ERROR_RW_LOCK_FAILED_TO_UNLOCK,
         PTE_OS_ERROR_NOT_OWNER},
        {SCE_KERNEL_ERROR_MUTEX_RECURSIVE, PTE_OS_ERROR_RECURSIVE},
        {SCE_KERNEL_ERROR_RW_LOCK_RECURSIVE, PTE_OS_ERROR_RECURSIVE},
        {SCE_KERNEL_ERROR_MUTEX_LOCK_OVF, PTE_OS_ERROR_OVERFLOW},
        {SCE_KERNEL_ERROR_RW_LOCK_LOCK_OVF, PTE_OS_ERROR_OVERFLOW},
        {SCE_KERNEL_ERROR_CAN_NOT_WAIT, PTE_OS_ERROR_CANNOT_WAIT},
        {SCE_KERNEL_ERROR_UNKNOWN_MUTEX_ID, PTE_OS_ERROR_NOT_FOUND},
        {SCE_KERNEL_ERROR_UNKNOWN_RW_LOCK_ID, PTE_OS_ERROR_NOT_FOUND},
        {SCE_KERNEL_ERROR_WAIT_DELETE, PTE_OS_ERROR_DELETED},
        {SCE_KERNEL_ERROR_WAIT_CANCEL, PTE_OS_ERROR_DELETED},
        {SCE_KERNEL_ERROR_DORMANT, PTE_OS_ERROR_DORMANT},
        {SCE_KERNEL_ERROR_NOT_DORMANT, PTE_OS_ERROR_NOT_DORMANT},
        {SCE_KERNEL_ERROR_ILLEGAL_PRIORITY,
         PTE_OS_ERROR_INVALID_PRIORITY},
        {SCE_KERNEL_ERROR_ILLEGAL_STACK_SIZE,
         PTE_OS_ERROR_INVALID_STACK},
        {SCE_KERNEL_ERROR_ILLEGAL_CPU_AFFINITY_MASK,
         PTE_OS_ERROR_INVALID_AFFINITY},
        {SCE_KERNEL_ERROR_INVALID_CPU_AFFINITY,
         PTE_OS_ERROR_INVALID_AFFINITY},
        {SCE_KERNEL_ERROR_ILLEGAL_COUNT, PTE_OS_ERROR_INVALID},
        {SCE_KERNEL_ERROR_ILLEGAL_ADDR, PTE_OS_ERROR_INVALID}
    };
    size_t index;

    for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        pte_sce_stub_reset();
        pte_sce_stub.forced_result = (int)cases[index].sce_error;
        PTE_CHECK_EQ(pte_os_mutex_try_lock(0x101, 1),
                     cases[index].pte_error);
    }
    pte_sce_stub_reset();
    pte_sce_stub.forced_result = (int)0x81234567U;
    PTE_CHECK_EQ(pte_os_mutex_try_lock(0x101, 1),
                 PTE_OS_ERROR_GENERIC);
    return 0;
}

static int test_sync_translation(void)
{
    struct pte_os_mutex_info mutex_info;
    struct pte_os_rwlock_info rwlock_info;
    uint32_t bits = 0U;
    uint32_t timeout = 9U;
    pte_os_uid_t object;

    pte_sce_stub_reset();
    object = pte_os_mutex_create("mutex", PTE_OS_MUTEX_RECURSIVE, 0);
    PTE_CHECK_EQ(object, 0x101);
    PTE_CHECK_EQ(pte_sce_stub.last_attr, SCE_KERNEL_MUTEX_ATTR_RECURSIVE);
    PTE_CHECK_EQ(pte_os_mutex_create(NULL, 0U, 0),
                 PTE_OS_ERROR_INVALID);
    PTE_CHECK_EQ(pte_os_mutex_create("invalid", 0x80U, 0),
                 PTE_OS_ERROR_INVALID);
    PTE_CHECK_EQ(pte_os_mutex_lock(object, 2, &timeout), PTE_OS_OK);
    PTE_CHECK_EQ(pte_sce_stub.last_uid, object);
    PTE_CHECK_EQ(pte_sce_stub.last_count, 2);
    PTE_CHECK_EQ(timeout, 8U);
    PTE_CHECK_EQ(pte_os_mutex_try_lock(object, 1), PTE_OS_OK);
    PTE_CHECK_EQ(pte_sce_stub.last_count, 1);
    PTE_CHECK_EQ(pte_os_mutex_unlock(object, 1), PTE_OS_OK);
    PTE_CHECK_EQ(pte_sce_stub.last_count, 1);
    pte_sce_stub.mutex_info.currentCount = 3;
    pte_sce_stub.mutex_info.currentOwnerId = 0x303;
    pte_sce_stub.mutex_info.numWaitThreads = 4;
    PTE_CHECK_EQ(pte_os_mutex_get_info(object, &mutex_info), PTE_OS_OK);
    PTE_CHECK_EQ(mutex_info.lock_count, 3);
    PTE_CHECK_EQ(mutex_info.owner, 0x303);
    PTE_CHECK_EQ(mutex_info.waiters, 4);
    PTE_CHECK_EQ(pte_os_mutex_get_info(object, NULL),
                 PTE_OS_ERROR_INVALID);
    pte_sce_stub.mutex_info.numWaitThreads = -1;
    PTE_CHECK_EQ(pte_os_mutex_get_info(object, &mutex_info),
                 PTE_OS_ERROR_GENERIC);
    PTE_CHECK_EQ(pte_os_mutex_delete(object), PTE_OS_OK);
    PTE_CHECK_EQ(pte_sce_stub.last_uid, object);

    object = pte_os_event_create("event", UINT32_C(0x80000055));
    PTE_CHECK_EQ(object, 0x101);
    PTE_CHECK_EQ(pte_sce_stub.last_attr, SCE_EVENT_WAITMULTIPLE);
    PTE_CHECK_EQ(pte_sce_stub.last_bits, UINT32_C(0x80000055));
    PTE_CHECK_EQ(pte_os_event_create(NULL, 0U),
                 PTE_OS_ERROR_INVALID);
    PTE_CHECK_EQ(pte_os_event_set(object, 0x10U), PTE_OS_OK);
    PTE_CHECK_EQ(pte_sce_stub.last_bits, 0x10U);
    PTE_CHECK_EQ(pte_os_event_clear(object, UINT32_C(0xffffffef)),
                 PTE_OS_OK);
    PTE_CHECK_EQ(pte_sce_stub.last_bits, UINT32_C(0xffffffef));
    PTE_CHECK_EQ(pte_os_event_poll(object, 0x01U, PTE_OS_WAIT_AND,
                                  &bits),
                 PTE_OS_OK);
    PTE_CHECK_EQ(bits, 0x01U);
    PTE_CHECK_EQ(pte_sce_stub.last_mode, SCE_EVENT_WAITAND);
    PTE_CHECK_EQ(pte_os_event_poll(object, 0x01U, 0x80U, &bits),
                 PTE_OS_ERROR_INVALID);
    timeout = 9U;
    PTE_CHECK_EQ(pte_os_event_wait(
                     object, 0x03U,
                     PTE_OS_WAIT_OR | PTE_OS_WAIT_CLEAR_PATTERN,
                     &bits, &timeout),
                 PTE_OS_OK);
    PTE_CHECK_EQ(bits, 0x03U);
    PTE_CHECK_EQ(timeout, 8U);
    PTE_CHECK_EQ(pte_sce_stub.last_mode,
                 SCE_EVENT_WAITOR | SCE_EVENT_WAITCLEAR_PAT);
    PTE_CHECK_EQ(pte_os_event_delete(object), PTE_OS_OK);
    PTE_CHECK_EQ(pte_sce_stub.last_uid, object);

    object = pte_os_rwlock_create("rwlock", 0U);
    PTE_CHECK_EQ(object, 0x101);
    PTE_CHECK_EQ(pte_sce_stub.last_attr, 0U);
    PTE_CHECK_EQ(pte_os_rwlock_create("invalid", 0x80U),
                 PTE_OS_ERROR_INVALID);
    PTE_CHECK_EQ(pte_os_rwlock_create(NULL, 0U),
                 PTE_OS_ERROR_INVALID);
    timeout = 11U;
    PTE_CHECK_EQ(pte_os_rwlock_read_lock(object, &timeout), PTE_OS_OK);
    PTE_CHECK_EQ(timeout, 10U);
    timeout = 13U;
    PTE_CHECK_EQ(pte_os_rwlock_write_lock(object, &timeout), PTE_OS_OK);
    PTE_CHECK_EQ(timeout, 12U);
    PTE_CHECK_EQ(pte_os_rwlock_try_read_lock(object), PTE_OS_OK);
    PTE_CHECK_EQ(pte_os_rwlock_try_write_lock(object), PTE_OS_OK);
    PTE_CHECK_EQ(pte_os_rwlock_read_unlock(object), PTE_OS_OK);
    PTE_CHECK_EQ(pte_os_rwlock_write_unlock(object), PTE_OS_OK);
    pte_sce_stub.rwlock_info.lockCount = -2;
    pte_sce_stub.rwlock_info.writeOwnerId = 0x404;
    pte_sce_stub.rwlock_info.numReadWaitThreads = 5U;
    pte_sce_stub.rwlock_info.numWriteWaitThreads = 6U;
    PTE_CHECK_EQ(pte_os_rwlock_get_info(object, &rwlock_info), PTE_OS_OK);
    PTE_CHECK_EQ(rwlock_info.lock_count, -2);
    PTE_CHECK_EQ(rwlock_info.write_owner, 0x404);
    PTE_CHECK_EQ(rwlock_info.read_waiters, 5);
    PTE_CHECK_EQ(rwlock_info.write_waiters, 6);
    PTE_CHECK_EQ(pte_os_rwlock_get_info(object, NULL),
                 PTE_OS_ERROR_INVALID);
    PTE_CHECK_EQ(pte_os_rwlock_delete(object), PTE_OS_OK);
    PTE_CHECK_EQ(pte_sce_stub.last_uid, object);
    return 0;
}

static int test_clock_cache_and_yield(void)
{
    pte_os_time_us_t time_value = 0U;
    int marker = 17;

    pte_sce_stub_reset();
    PTE_CHECK_EQ(pte_os_clock_get(PTE_OS_CLOCK_MONOTONIC, &time_value),
                 PTE_OS_OK);
    PTE_CHECK_EQ(time_value, UINT64_C(123456789));
    PTE_CHECK_EQ(pte_os_clock_get(PTE_OS_CLOCK_REALTIME, &time_value),
                 PTE_OS_OK);
    PTE_CHECK_EQ(time_value, UINT64_C(1234567000));
    PTE_CHECK_EQ(pte_os_clock_get((enum pte_os_clock)99, &time_value),
                 PTE_OS_ERROR_INVALID);
    PTE_CHECK_EQ(pte_os_clock_get(PTE_OS_CLOCK_REALTIME, NULL),
                 PTE_OS_ERROR_INVALID);
    pte_sce_stub.clock_result = -1;
    PTE_CHECK_EQ(pte_os_clock_get(PTE_OS_CLOCK_REALTIME, &time_value),
                 PTE_OS_ERROR_GENERIC);
    pte_sce_stub.clock_result = 0;
    pte_sce_stub.realtime.tv_sec = -1;
    PTE_CHECK_EQ(pte_os_clock_get(PTE_OS_CLOCK_REALTIME, &time_value),
                 PTE_OS_ERROR_GENERIC);
    pte_sce_stub.realtime.tv_sec = 1;
    pte_sce_stub.realtime.tv_nsec = 1000000000L;
    PTE_CHECK_EQ(pte_os_clock_get(PTE_OS_CLOCK_REALTIME, &time_value),
                 PTE_OS_ERROR_GENERIC);
    pte_sce_stub.realtime.tv_sec = LONG_MAX;
    pte_sce_stub.realtime.tv_nsec = 999999999L;
    PTE_CHECK_EQ(pte_os_clock_get(PTE_OS_CLOCK_REALTIME, &time_value),
                 PTE_OS_ERROR_OVERFLOW);

    pte_sce_stub.last_delay = 123U;
    PTE_CHECK_EQ(pte_os_delay_us(0U), PTE_OS_OK);
    PTE_CHECK_EQ(pte_sce_stub.last_delay, 123U);
    PTE_CHECK_EQ(pte_os_yield(), PTE_OS_OK);
    PTE_CHECK_EQ(pte_sce_stub.last_delay, 1U);
    pte_sce_stub.forced_result = (int)SCE_KERNEL_ERROR_CAN_NOT_WAIT;
    PTE_CHECK_EQ(pte_os_delay_us(1U), PTE_OS_ERROR_CANNOT_WAIT);
    pte_sce_stub.forced_result = PTE_SCE_STUB_DEFAULT;

    PTE_CHECK_TRUE(pte_os_thread_cache_get() == NULL);
    pte_os_thread_cache_set(&marker);
    PTE_CHECK_TRUE(pte_os_thread_cache_get() == &marker);
    PTE_CHECK_EQ(pte_sce_stub.pthread_slot_thread, 0);
    pte_sce_stub.provide_pthread_slot = 0;
    pte_os_thread_cache_set(NULL);
    PTE_CHECK_TRUE(pte_os_thread_cache_get() == NULL);
    return 0;
}

int main(void)
{
    int result = test_thread_translation();

    if (result != 0)
        return result;
    result = test_error_translation();
    if (result != 0)
        return result;
    result = test_sync_translation();
    if (result != 0)
        return result;
    return test_clock_cache_and_yield();
}
