#include "pte_api.h"
#include "pte_backend.h"
#include "pte_backend_host_test.h"
#include "pte_internal.h"
#include "test.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>

enum {
    MUTEX_THREADS = 12,
    MUTEX_ITERATIONS = 5000,
    WAIT_LIMIT = 1000000
};

struct mutex_counter_probe {
    pte_pthread_mutex_t *mutex;
    atomic_int *go;
    int *counter;
    int iterations;
};

struct mutex_operation_probe {
    pte_pthread_mutex_t *mutex;
    atomic_int ready;
    atomic_int go;
    struct timespec deadline;
    int operation;
    int result;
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

static struct timespec realtime_after_us(int64_t delta_us)
{
    pte_os_time_us_t now = 0;
    int64_t target;
    struct timespec result;

    (void)pte_os_clock_get(PTE_OS_CLOCK_REALTIME, &now);
    target = (int64_t)now + delta_us;
    if (target < 0)
        target = 0;
    result.tv_sec = (time_t)(target / INT64_C(1000000));
    result.tv_nsec = (long)((target % INT64_C(1000000)) * INT64_C(1000));
    return result;
}

static void *mutex_counter_worker(void *value)
{
    struct mutex_counter_probe *probe = value;
    int iteration;

    while (atomic_load_explicit(probe->go, memory_order_acquire) == 0)
        (void)pte_os_yield();
    for (iteration = 0; iteration < probe->iterations; ++iteration) {
        int result = PTE_API(pthread_mutex_lock)(probe->mutex);

        if (result != 0)
            return (void *)(intptr_t)result;
        ++*probe->counter;
        result = PTE_API(pthread_mutex_unlock)(probe->mutex);
        if (result != 0)
            return (void *)(intptr_t)result;
    }
    return NULL;
}

static void *mutex_operation_worker(void *value)
{
    struct mutex_operation_probe *probe = value;

    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    while (atomic_load_explicit(&probe->go, memory_order_acquire) == 0)
        (void)pte_os_yield();
    if (probe->operation == 0)
        probe->result = PTE_API(pthread_mutex_unlock)(probe->mutex);
    else if (probe->operation == 1)
        probe->result = PTE_API(pthread_mutex_trylock)(probe->mutex);
    else
        probe->result = PTE_API(pthread_mutex_timedlock)(probe->mutex,
                                                         &probe->deadline);
    if (probe->result == 0 && probe->operation != 0)
        (void)PTE_API(pthread_mutex_unlock)(probe->mutex);
    return NULL;
}

static int mutex_attributes_validate(void)
{
    pte_pthread_mutexattr_t attr = NULL;
    int value = -1;

    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_init)(&attr), 0);
    PTE_EXPECT_TRUE(attr != NULL);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_gettype)(&attr, &value), 0);
    PTE_EXPECT_EQ(value, PTE_PTHREAD_MUTEX_NORMAL);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_settype)(
                      &attr, PTE_PTHREAD_MUTEX_RECURSIVE),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_gettype)(&attr, &value), 0);
    PTE_EXPECT_EQ(value, PTE_PTHREAD_MUTEX_RECURSIVE);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_settype)(
                      &attr, PTE_PTHREAD_MUTEX_ERRORCHECK),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_settype)(&attr, 99), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_getpshared)(&attr, &value), 0);
    PTE_EXPECT_EQ(value, PTE_PTHREAD_PROCESS_PRIVATE);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_setpshared)(
                      &attr, PTE_PTHREAD_PROCESS_SHARED),
                  ENOTSUP);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_getpshared)(&attr, &value), 0);
    PTE_EXPECT_EQ(value, PTE_PTHREAD_PROCESS_PRIVATE);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_destroy)(&attr), 0);
    PTE_EXPECT_TRUE(attr == NULL);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_destroy)(&attr), EINVAL);
    return 0;
}

static int mutex_explicit_and_static_initialization(void)
{
    pte_pthread_mutex_t explicit_mutex = NULL;
    pte_pthread_mutex_t normal = PTE_PTHREAD_MUTEX_INITIALIZER;
    pte_pthread_mutex_t recursive =
        PTE_PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
    pte_pthread_mutex_t errorcheck =
        PTE_PTHREAD_ERRORCHECK_MUTEX_INITIALIZER;

    PTE_EXPECT_EQ(PTE_API(pthread_mutex_init)(&explicit_mutex, NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&explicit_mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&explicit_mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&explicit_mutex), 0);
    PTE_EXPECT_TRUE(explicit_mutex == NULL);

    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&normal), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&normal), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&normal), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&recursive), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&recursive), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&recursive), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&recursive), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&recursive), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&errorcheck), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&errorcheck), EDEADLK);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&errorcheck), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&errorcheck), 0);
    return 0;
}

static int mutex_concurrent_static_initialization_and_stress(void)
{
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct mutex_counter_probe probes[MUTEX_THREADS];
    pte_pthread_t threads[MUTEX_THREADS];
    atomic_int go;
    size_t objects_before = pte_host_object_count();
    int counter = 0;
    int index;

    atomic_init(&go, 0);
    for (index = 0; index < MUTEX_THREADS; ++index) {
        probes[index].mutex = &mutex;
        probes[index].go = &go;
        probes[index].counter = &counter;
        probes[index].iterations = MUTEX_ITERATIONS;
        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &threads[index], NULL, mutex_counter_worker,
                          &probes[index]),
                      0);
    }
    atomic_store_explicit(&go, 1, memory_order_release);
    for (index = 0; index < MUTEX_THREADS; ++index) {
        void *result = NULL;

        PTE_EXPECT_EQ(PTE_API(pthread_join)(threads[index], &result), 0);
        PTE_EXPECT_EQ((intptr_t)result, 0);
    }
    PTE_EXPECT_EQ(counter, MUTEX_THREADS * MUTEX_ITERATIONS);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before + 1U);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    return 0;
}

static int mutex_ownership_try_timeout_and_destroy(void)
{
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct mutex_operation_probe probe;
    pte_pthread_t thread;
    struct timespec invalid_negative = {0, -1L};
    struct timespec invalid_large = {0, 1000000000L};

    atomic_init(&probe.ready, 0);
    atomic_init(&probe.go, 0);
    probe.mutex = &mutex;
    probe.operation = 0;
    probe.result = -1;
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_trylock)(&mutex), EBUSY);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_timedlock)(
                      &mutex, &invalid_negative),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_timedlock)(
                      &mutex, &invalid_large),
                  EINVAL);
    probe.deadline = realtime_after_us(-INT64_C(1000));
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_timedlock)(&mutex, &probe.deadline),
                  EDEADLK);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), EBUSY);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, mutex_operation_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&probe.ready, 1), 0);
    atomic_store_explicit(&probe.go, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, EPERM);

    atomic_store_explicit(&probe.ready, 0, memory_order_release);
    atomic_store_explicit(&probe.go, 0, memory_order_release);
    probe.operation = 1;
    probe.result = -1;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, mutex_operation_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&probe.ready, 1), 0);
    atomic_store_explicit(&probe.go, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, EBUSY);

    atomic_store_explicit(&probe.ready, 0, memory_order_release);
    atomic_store_explicit(&probe.go, 0, memory_order_release);
    probe.operation = 2;
    probe.deadline = realtime_after_us(INT64_C(20000));
    probe.result = -1;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, mutex_operation_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&probe.ready, 1), 0);
    atomic_store_explicit(&probe.go, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, ETIMEDOUT);

    atomic_store_explicit(&probe.ready, 0, memory_order_release);
    atomic_store_explicit(&probe.go, 0, memory_order_release);
    probe.deadline = realtime_after_us(-INT64_C(1000));
    probe.result = -1;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, mutex_operation_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&probe.ready, 1), 0);
    atomic_store_explicit(&probe.go, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, ETIMEDOUT);

    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    return 0;
}

static int mutex_condition_wait_helpers_validate_ownership(void)
{
    pte_pthread_mutexattr_t attr = NULL;
    pte_pthread_mutex_t mutex = NULL;
    struct pte_mutex *object = NULL;

    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_init)(&attr), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_settype)(
                      &attr, PTE_PTHREAD_MUTEX_RECURSIVE),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_init)(&mutex, &attr), 0);
    PTE_EXPECT_EQ(pte_mutex_wait_release(&mutex, &object), EPERM);
    PTE_EXPECT_TRUE(object == NULL);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&mutex), 0);
    PTE_EXPECT_EQ(pte_mutex_wait_release(&mutex, &object), EINVAL);
    PTE_EXPECT_TRUE(object == NULL);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&mutex), 0);
    PTE_EXPECT_EQ(pte_mutex_wait_release(&mutex, &object), 0);
    PTE_EXPECT_TRUE(object != NULL);
    PTE_EXPECT_EQ(pte_mutex_wait_reacquire(object), 0);
    pte_mutex_release(object);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_destroy)(&attr), 0);
    return 0;
}

int test_mutex_suite(void)
{
    int result = mutex_attributes_validate();

    if (result != 0)
        return result;
    result = mutex_explicit_and_static_initialization();
    if (result != 0)
        return result;
    result = mutex_concurrent_static_initialization_and_stress();
    if (result != 0)
        return result;
    result = mutex_ownership_try_timeout_and_destroy();
    if (result != 0)
        return result;
    return mutex_condition_wait_helpers_validate_ownership();
}
