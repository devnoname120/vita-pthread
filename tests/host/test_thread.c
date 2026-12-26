#include "pte_api.h"
#include "pte_backend.h"
#include "pte_backend_host_test.h"
#include "pte_internal.h"
#include "test.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>

enum {
    WAIT_LIMIT = 1000000,
    REUSE_ITERATIONS = 200
};

struct gate_probe {
    atomic_int ready;
    atomic_int go;
    atomic_int done;
};

struct join_probe {
    pte_pthread_t target;
    atomic_int *ready;
    atomic_int *go;
    atomic_int *completed;
};

static int wait_for_value(atomic_int *value, int expected)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        if (atomic_load_explicit(value, memory_order_acquire) == expected)
            return 0;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static int wait_for_token_reap(pte_pthread_t token)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        struct pte_thread *record = NULL;
        int result = pte_registry_lookup(token, &record);

        if (result == ESRCH)
            return 0;
        if (result != 0)
            return result;
        pte_thread_record_release(record);
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static int wait_for_lifecycle(pte_pthread_t token, int lifecycle)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        struct pte_thread *record = NULL;
        int result = pte_registry_lookup(token, &record);

        if (result != 0)
            return result;
        if (atomic_load_explicit(&record->lifecycle,
                                 memory_order_acquire) == lifecycle) {
            pte_thread_record_release(record);
            return 0;
        }
        pte_thread_record_release(record);
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static int wait_for_object_count(size_t expected)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        if (pte_host_object_count() == expected)
            return 0;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static void *return_argument(void *value)
{
    return value;
}

static void *call_explicit_exit(void *value)
{
    PTE_API(pthread_exit)(value);
}

static void *wait_on_gate(void *value)
{
    struct gate_probe *probe = value;

    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    while (atomic_load_explicit(&probe->go, memory_order_acquire) == 0)
        (void)pte_os_yield();
    atomic_store_explicit(&probe->done, 1, memory_order_release);
    return value;
}

static void *join_target(void *value)
{
    struct join_probe *probe = value;
    int result;

    atomic_fetch_add_explicit(probe->ready, 1, memory_order_acq_rel);
    while (atomic_load_explicit(probe->go, memory_order_acquire) == 0)
        (void)pte_os_yield();
    result = PTE_API(pthread_join)(probe->target, NULL);
    atomic_fetch_add_explicit(probe->completed, 1, memory_order_acq_rel);
    return (void *)(intptr_t)result;
}

static void *try_self_join(void *value)
{
    int *result = value;

    *result = PTE_API(pthread_join)(PTE_API(pthread_self)(), NULL);
    return NULL;
}

static int attributes_validate_defaults_and_mutations(void)
{
    pte_pthread_attr_t attr = NULL;
    struct pte_sched_param param;
    void *stack = NULL;
    size_t size = 0;
    int value = 0;

    PTE_EXPECT_EQ(PTE_API(pthread_attr_init)(&attr), 0);
    PTE_EXPECT_TRUE(attr != NULL);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_getdetachstate)(&attr, &value), 0);
    PTE_EXPECT_EQ(value, PTE_PTHREAD_CREATE_JOINABLE);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_getstacksize)(&attr, &size), 0);
    PTE_EXPECT_EQ(size, PTE_PTHREAD_STACK_MIN);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_getschedparam)(&attr, &param), 0);
    PTE_EXPECT_EQ(param.sched_priority, PTE_PTHREAD_PRIORITY_DEFAULT);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_getschedpolicy)(&attr, &value), 0);
    PTE_EXPECT_EQ(value, PTE_SCHED_OTHER);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_getinheritsched)(&attr, &value), 0);
    PTE_EXPECT_EQ(value, PTE_PTHREAD_EXPLICIT_SCHED);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_getscope)(&attr, &value), 0);
    PTE_EXPECT_EQ(value, PTE_PTHREAD_SCOPE_SYSTEM);
    /* The kernel provides one page. */
    PTE_EXPECT_EQ(PTE_API(pthread_attr_getguardsize)(&attr, &size), 0);
    PTE_EXPECT_EQ(size, 4096);

    PTE_EXPECT_EQ(PTE_API(pthread_attr_setdetachstate)(
                      &attr, PTE_PTHREAD_CREATE_DETACHED),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setdetachstate)(&attr, 7), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setstacksize)(
                      &attr, PTE_PTHREAD_STACK_MIN - 1U),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setstacksize)(
                      &attr, PTE_PTHREAD_STACK_MIN),
                  0);
    param.sched_priority = PTE_PTHREAD_PRIORITY_MIN;
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setschedparam)(&attr, &param), 0);
    param.sched_priority = PTE_PTHREAD_PRIORITY_MIN - 1;
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setschedparam)(&attr, &param), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setschedpolicy)(&attr, -1), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setschedpolicy)(
                      &attr, PTE_SCHED_FIFO),
                  ENOTSUP);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setinheritsched)(
                      &attr, PTE_PTHREAD_INHERIT_SCHED),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setinheritsched)(&attr, 0), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setscope)(
                      &attr, PTE_PTHREAD_SCOPE_PROCESS),
                  ENOTSUP);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setguardsize)(&attr, 4096), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setstack)(
                      &attr, (void *)(uintptr_t)0x1000,
                      PTE_PTHREAD_STACK_MIN),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_getstack)(&attr, &stack, &size), 0);
    PTE_EXPECT_EQ((uintptr_t)stack, (uintptr_t)0x1000);
    PTE_EXPECT_EQ(size, PTE_PTHREAD_STACK_MIN);

    PTE_EXPECT_EQ(PTE_API(pthread_attr_destroy)(&attr), 0);
    PTE_EXPECT_TRUE(attr == NULL);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_destroy)(&attr), EINVAL);
    attr = (pte_pthread_attr_t)(uintptr_t)1;
    PTE_EXPECT_EQ(PTE_API(pthread_attr_init)(&attr), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_destroy)(&attr), 0);
    return 0;
}

static int unsupported_creation_attributes_fail(void)
{
    pte_pthread_attr_t attr = NULL;
    pte_pthread_t thread = 0;

    PTE_EXPECT_EQ(PTE_API(pthread_attr_init)(&attr), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setguardsize)(&attr, 4097), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, &attr, return_argument, NULL),
                  ENOTSUP);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setguardsize)(&attr, 4096), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, &attr, return_argument, NULL),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    /* This does not say which end of the stack it means. */
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setstackaddr)(
                      &attr, (void *)(uintptr_t)0x1000),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, &attr, return_argument, NULL),
                  ENOTSUP);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_destroy)(&attr), 0);
    return 0;
}

static int create_join_and_explicit_exit_return_values(void)
{
    pte_pthread_t thread;
    void *result = NULL;
    uintptr_t first = UINT32_C(0x12345678);
    uintptr_t second = UINT32_C(0x87654321);

    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, return_argument, (void *)first),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, first);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), ESRCH);

    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, call_explicit_exit, (void *)second),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, second);
    return 0;
}

static int detached_thread_cannot_be_joined(void)
{
    struct gate_probe probe;
    pte_pthread_attr_t attr = NULL;
    pte_pthread_t thread;
    size_t objects_before = pte_host_object_count();

    atomic_init(&probe.ready, 0);
    atomic_init(&probe.go, 0);
    atomic_init(&probe.done, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_init)(&attr), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_setdetachstate)(
                      &attr, PTE_PTHREAD_CREATE_DETACHED),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, &attr, wait_on_gate, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&probe.ready, 1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), EINVAL);
    atomic_store_explicit(&probe.go, 1, memory_order_release);
    PTE_EXPECT_EQ(wait_for_value(&probe.done, 1), 0);
    PTE_EXPECT_EQ(wait_for_token_reap(thread), 0);
    PTE_EXPECT_EQ(wait_for_object_count(objects_before), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_attr_destroy)(&attr), 0);
    return 0;
}

static int detach_works_before_and_after_exit(void)
{
    struct gate_probe probe;
    pte_pthread_t running;
    pte_pthread_t exited;
    size_t objects_before = pte_host_object_count();

    atomic_init(&probe.ready, 0);
    atomic_init(&probe.go, 0);
    atomic_init(&probe.done, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&running, NULL, wait_on_gate, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&probe.ready, 1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_detach)(running), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(running, NULL), EINVAL);
    atomic_store_explicit(&probe.go, 1, memory_order_release);
    PTE_EXPECT_EQ(wait_for_token_reap(running), 0);
    PTE_EXPECT_EQ(wait_for_object_count(objects_before), 0);

    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &exited, NULL, return_argument, NULL),
                  0);
    PTE_EXPECT_EQ(wait_for_lifecycle(exited, PTE_THREAD_EXITED), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_detach)(exited), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(exited, NULL), ESRCH);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    return 0;
}

static int self_join_and_competing_joiners_are_rejected(void)
{
    struct gate_probe target_probe;
    struct join_probe first_probe;
    struct join_probe second_probe;
    atomic_int join_ready;
    atomic_int join_go;
    atomic_int join_completed;
    pte_pthread_t target;
    pte_pthread_t first;
    pte_pthread_t second;
    pte_pthread_t self_test;
    void *first_result = NULL;
    void *second_result = NULL;
    int self_result = 0;

    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &self_test, NULL, try_self_join, &self_result),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(self_test, NULL), 0);
    PTE_EXPECT_EQ(self_result, EDEADLK);

    atomic_init(&target_probe.ready, 0);
    atomic_init(&target_probe.go, 0);
    atomic_init(&target_probe.done, 0);
    atomic_init(&join_ready, 0);
    atomic_init(&join_go, 0);
    atomic_init(&join_completed, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &target, NULL, wait_on_gate, &target_probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&target_probe.ready, 1), 0);

    first_probe.target = target;
    first_probe.ready = &join_ready;
    first_probe.go = &join_go;
    first_probe.completed = &join_completed;
    second_probe = first_probe;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &first, NULL, join_target, &first_probe),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &second, NULL, join_target, &second_probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&join_ready, 2), 0);
    atomic_store_explicit(&join_go, 1, memory_order_release);
    PTE_EXPECT_EQ(wait_for_value(&join_completed, 1), 0);
    atomic_store_explicit(&target_probe.go, 1, memory_order_release);

    PTE_EXPECT_EQ(PTE_API(pthread_join)(first, &first_result), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(second, &second_result), 0);
    PTE_EXPECT_TRUE(((intptr_t)first_result == 0 &&
                     (intptr_t)second_result == EINVAL) ||
                    ((intptr_t)second_result == 0 &&
                     (intptr_t)first_result == EINVAL));
    return 0;
}

static int slot_reuse_never_aliases_old_thread_tokens(void)
{
    pte_pthread_t previous = 0;
    int iteration;

    for (iteration = 0; iteration < REUSE_ITERATIONS; ++iteration) {
        pte_pthread_t thread;

        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &thread, NULL, return_argument, NULL),
                      0);
        PTE_EXPECT_TRUE(thread != 0);
        if (previous != 0)
            PTE_EXPECT_TRUE(thread != previous);
        PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
        PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), ESRCH);
        previous = thread;
    }
    return 0;
}

static int start_failure_rolls_back_all_objects(void)
{
    size_t objects_before = pte_host_object_count();
    size_t records_before = pte_registry_live_count();
    pte_pthread_t thread = 0;

    pte_host_fail_next_thread_start(PTE_OS_ERROR_NO_MEMORY);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, return_argument, NULL),
                  EAGAIN);
    PTE_EXPECT_EQ(thread, 0);
    PTE_EXPECT_EQ(pte_registry_live_count(), records_before);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    return 0;
}

int test_thread_suite(void)
{
    int result = attributes_validate_defaults_and_mutations();

    if (result != 0)
        return result;
    result = unsupported_creation_attributes_fail();
    if (result != 0)
        return result;
    result = create_join_and_explicit_exit_return_values();
    if (result != 0)
        return result;
    result = detached_thread_cannot_be_joined();
    if (result != 0)
        return result;
    result = detach_works_before_and_after_exit();
    if (result != 0)
        return result;
    result = self_join_and_competing_joiners_are_rejected();
    if (result != 0)
        return result;
    result = slot_reuse_never_aliases_old_thread_tokens();
    if (result != 0)
        return result;
    return start_failure_rolls_back_all_objects();
}
