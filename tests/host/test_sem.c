#include "pte_backend.h"
#include "pte_backend_host_test.h"
#include "pte_internal.h"
#include "test.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>


enum {
    SEM_FIFO_THREADS = 4,
    SEM_MULTIPLE_THREADS = 3,
    WAIT_LIMIT = 1000000
};

struct sem_wait_probe {
    pte_sem_t *sem;
    atomic_int ready;
    atomic_int gate;
    atomic_int done;
    atomic_int cleanup_called;
    int timed;
    int install_cleanup;
    struct timespec deadline;
    int result;
    int error;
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

static int wait_for_sem_value(pte_sem_t *sem, int expected)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        int value = 0;

        if (PTE_API(sem_getvalue)(sem, &value) == 0 && value == expected)
            return 0;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static int wait_for_event_pause(void)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        if (pte_host_event_wait_is_paused() != 0)
            return 0;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static int wait_for_sem_resolution_pause(void)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        if (pte_host_sem_resolution_is_paused() != 0)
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

static void sem_wait_cleanup(void *value)
{
    struct sem_wait_probe *probe = value;

    atomic_store_explicit(&probe->cleanup_called, 1, memory_order_release);
}

static void *sem_wait_worker(void *value)
{
    struct sem_wait_probe *probe = value;
    pte_cleanup_t cleanup;

    if (probe->install_cleanup != 0)
        pte_push_cleanup(&cleanup, sem_wait_cleanup, probe);
    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    while (atomic_load_explicit(&probe->gate, memory_order_acquire) == 0)
        (void)pte_os_yield();
    errno = 0;
    if (probe->timed != 0)
        probe->result = PTE_API(sem_timedwait)(probe->sem,
                                               &probe->deadline);
    else
        probe->result = PTE_API(sem_wait)(probe->sem);
    probe->error = errno;
    if (probe->install_cleanup != 0)
        (void)pte_pop_cleanup(0);
    atomic_store_explicit(&probe->done, 1, memory_order_release);
    return (void *)(intptr_t)(probe->result == 0 ? 0 : probe->error);
}

static void sem_probe_init(struct sem_wait_probe *probe, pte_sem_t *sem)
{
    probe->sem = sem;
    atomic_init(&probe->ready, 0);
    atomic_init(&probe->gate, 1);
    atomic_init(&probe->done, 0);
    atomic_init(&probe->cleanup_called, 0);
    probe->timed = 0;
    probe->install_cleanup = 0;
    probe->deadline.tv_sec = 0;
    probe->deadline.tv_nsec = 0;
    probe->result = -2;
    probe->error = 0;
}

static int sem_initial_value_trywait_and_reporting(void)
{
    pte_sem_t sem = NULL;
    size_t objects_before;
    int value = -1;

    PTE_EXPECT_EQ(pte_runtime_ensure(), 0);
    PTE_EXPECT_TRUE(pte_os_thread_current() >= 0);
    objects_before = pte_host_object_count();

    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sem_init)(NULL, PTE_PTHREAD_PROCESS_PRIVATE, 0U),
                  -1);
    PTE_EXPECT_EQ(errno, EINVAL);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_SHARED, 0U),
                  -1);
    PTE_EXPECT_EQ(errno, ENOTSUP);
    PTE_EXPECT_TRUE(sem == NULL);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE,
                      (unsigned int)PTE_SEM_VALUE_MAX + 1U),
                  -1);
    PTE_EXPECT_EQ(errno, EINVAL);
    PTE_EXPECT_TRUE(sem == NULL);

    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE, 2U),
                  0);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before + 1U);
    PTE_EXPECT_EQ(PTE_API(sem_getvalue)(&sem, &value), 0);
    PTE_EXPECT_EQ(value, 2);
    PTE_EXPECT_EQ(PTE_API(sem_trywait)(&sem), 0);
    PTE_EXPECT_EQ(PTE_API(sem_getvalue)(&sem, &value), 0);
    PTE_EXPECT_EQ(value, 1);
    PTE_EXPECT_EQ(PTE_API(sem_trywait)(&sem), 0);
    PTE_EXPECT_EQ(PTE_API(sem_getvalue)(&sem, &value), 0);
    PTE_EXPECT_EQ(value, 0);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sem_trywait)(&sem), -1);
    PTE_EXPECT_EQ(errno, EAGAIN);
    PTE_EXPECT_EQ(PTE_API(sem_post)(&sem), 0);
    PTE_EXPECT_EQ(PTE_API(sem_getvalue)(&sem, &value), 0);
    PTE_EXPECT_EQ(value, 1);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);
    PTE_EXPECT_TRUE(sem == NULL);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), -1);
    PTE_EXPECT_EQ(errno, EINVAL);
    return 0;
}

static int sem_blocking_fifo_and_negative_reporting(void)
{
    pte_sem_t sem = NULL;
    struct sem_wait_probe probes[SEM_FIFO_THREADS];
    pte_pthread_t threads[SEM_FIFO_THREADS];
    int index;

    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE, 0U),
                  0);
    for (index = 0; index < SEM_FIFO_THREADS; ++index) {
        sem_probe_init(&probes[index], &sem);
        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &threads[index], NULL, sem_wait_worker,
                          &probes[index]),
                      0);
        PTE_EXPECT_EQ(wait_for_sem_value(&sem, -(index + 1)), 0);
    }

    for (index = 0; index < SEM_FIFO_THREADS; ++index) {
        int later;
        int expected = -(SEM_FIFO_THREADS - index - 1);

        PTE_EXPECT_EQ(PTE_API(sem_post)(&sem), 0);
        PTE_EXPECT_EQ(wait_for_value(&probes[index].done, 1), 0);
        PTE_EXPECT_EQ(wait_for_sem_value(&sem, expected), 0);
        for (later = index + 1; later < SEM_FIFO_THREADS; ++later) {
            PTE_EXPECT_EQ(atomic_load_explicit(
                              &probes[later].done, memory_order_acquire),
                          0);
        }
        PTE_EXPECT_EQ(PTE_API(pthread_join)(threads[index], NULL), 0);
        PTE_EXPECT_EQ(probes[index].result, 0);
    }
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);
    return 0;
}

static int sem_post_before_kernel_wait_is_persistent(void)
{
    pte_sem_t sem = NULL;
    struct sem_wait_probe probe;
    pte_pthread_t thread;

    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE, 0U),
                  0);
    sem_probe_init(&probe, &sem);
    pte_host_pause_next_event_wait();
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, sem_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, -1), 0);
    PTE_EXPECT_EQ(wait_for_event_pause(), 0);
    PTE_EXPECT_EQ(PTE_API(sem_post)(&sem), 0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, 0), 0);
    pte_host_release_event_wait();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);
    return 0;
}

static int sem_timedwait_and_resolution_races(void)
{
    pte_sem_t sem = NULL;
    struct sem_wait_probe probe;
    pte_pthread_t thread;
    struct timespec invalid = {0, 1000000000L};

    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE, 0U),
                  0);
    sem_probe_init(&probe, &sem);
    probe.timed = 1;
    probe.deadline = realtime_after_us(INT64_C(20000));
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, sem_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, -1);
    PTE_EXPECT_EQ(probe.error, ETIMEDOUT);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, 0), 0);

    PTE_EXPECT_EQ(PTE_API(sem_post)(&sem), 0);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sem_timedwait)(&sem, &invalid), -1);
    PTE_EXPECT_EQ(errno, EINVAL);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, 1), 0);
    PTE_EXPECT_EQ(PTE_API(sem_trywait)(&sem), 0);

    sem_probe_init(&probe, &sem);
    probe.timed = 1;
    probe.deadline = realtime_after_us(INT64_C(20000));
    pte_host_pause_next_sem_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, sem_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_sem_resolution_pause(), 0);
    PTE_EXPECT_EQ(PTE_API(sem_post)(&sem), 0);
    pte_host_release_sem_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, 0), 0);

    sem_probe_init(&probe, &sem);
    probe.install_cleanup = 1;
    probe.timed = 1;
    probe.deadline = realtime_after_us(INT64_C(20000));
    pte_host_pause_next_sem_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, sem_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_sem_resolution_pause(), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
    pte_host_release_sem_resolution();
    {
        void *result = NULL;

        PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
        PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    }
    PTE_EXPECT_EQ(atomic_load_explicit(
                      &probe.cleanup_called, memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, 0), 0);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);
    return 0;
}

static int sem_cancellation_before_and_during_wait(void)
{
    pte_sem_t sem = NULL;
    struct sem_wait_probe probe;
    pte_pthread_t thread;
    void *result = NULL;

    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE, 0U),
                  0);
    PTE_EXPECT_EQ(PTE_API(sem_post)(&sem), 0);
    sem_probe_init(&probe, &sem);
    probe.install_cleanup = 1;
    atomic_store_explicit(&probe.gate, 0, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, sem_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&probe.ready, 1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
    atomic_store_explicit(&probe.gate, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(atomic_load_explicit(
                      &probe.cleanup_called, memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, 1), 0);
    PTE_EXPECT_EQ(PTE_API(sem_trywait)(&sem), 0);

    sem_probe_init(&probe, &sem);
    probe.install_cleanup = 1;
    result = NULL;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, sem_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, -1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(atomic_load_explicit(
                      &probe.cleanup_called, memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, 0), 0);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);
    return 0;
}

static int sem_canceled_grantee_transfers_token(void)
{
    pte_sem_t sem = NULL;
    struct sem_wait_probe first;
    struct sem_wait_probe second;
    pte_pthread_t first_thread;
    pte_pthread_t second_thread;
    void *result = NULL;

    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE, 0U),
                  0);
    sem_probe_init(&first, &sem);
    first.install_cleanup = 1;
    sem_probe_init(&second, &sem);
    second.timed = 1;
    second.deadline = realtime_after_us(INT64_C(1000000));
    pte_host_pause_next_event_wait();
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &first_thread, NULL, sem_wait_worker, &first),
                  0);
    PTE_EXPECT_EQ(wait_for_event_pause(), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &second_thread, NULL, sem_wait_worker, &second),
                  0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, -2), 0);
    PTE_EXPECT_EQ(PTE_API(sem_post)(&sem), 0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, -1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(first_thread), 0);
    pte_host_release_event_wait();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(first_thread, &result), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(second_thread, NULL), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(atomic_load_explicit(
                      &first.cleanup_called, memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(second.result, 0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, 0), 0);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);
    return 0;
}

static int sem_cancel_after_wake_transfers_token(void)
{
    pte_sem_t sem = NULL;
    struct sem_wait_probe first;
    struct sem_wait_probe second;
    pte_pthread_t first_thread;
    pte_pthread_t second_thread;
    void *result = NULL;

    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE, 0U),
                  0);
    sem_probe_init(&first, &sem);
    first.install_cleanup = 1;
    sem_probe_init(&second, &sem);
    second.timed = 1;
    second.deadline = realtime_after_us(INT64_C(1000000));
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &first_thread, NULL, sem_wait_worker, &first),
                  0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, -1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &second_thread, NULL, sem_wait_worker, &second),
                  0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, -2), 0);
    pte_host_pause_next_sem_resolution();
    PTE_EXPECT_EQ(PTE_API(sem_post)(&sem), 0);
    PTE_EXPECT_EQ(wait_for_sem_resolution_pause(), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(first_thread), 0);
    pte_host_release_sem_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(first_thread, &result), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(second_thread, NULL), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(atomic_load_explicit(
                      &first.cleanup_called, memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(second.result, 0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, 0), 0);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);
    return 0;
}

static int sem_cancel_after_wake_returns_token(void)
{
    pte_sem_t sem = NULL;
    struct sem_wait_probe probe;
    pte_pthread_t thread;
    void *result = NULL;
    int value = -1;

    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE, 0U),
                  0);
    sem_probe_init(&probe, &sem);
    probe.install_cleanup = 1;
    pte_host_pause_next_sem_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, sem_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, -1), 0);
    PTE_EXPECT_EQ(PTE_API(sem_post)(&sem), 0);
    PTE_EXPECT_EQ(wait_for_sem_resolution_pause(), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
    pte_host_release_sem_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(atomic_load_explicit(
                      &probe.cleanup_called, memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(PTE_API(sem_getvalue)(&sem, &value), 0);
    PTE_EXPECT_EQ(value, 1);
    PTE_EXPECT_EQ(PTE_API(sem_trywait)(&sem), 0);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);
    return 0;
}

static int sem_transfer_wake_failure_preserves_cancellation(void)
{
    pte_sem_t sem = NULL;
    struct sem_wait_probe first;
    struct sem_wait_probe second;
    pte_pthread_t first_thread;
    pte_pthread_t second_thread;
    void *result = NULL;

    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE, 0U),
                  0);
    sem_probe_init(&first, &sem);
    first.install_cleanup = 1;
    sem_probe_init(&second, &sem);
    second.timed = 1;
    second.deadline = realtime_after_us(INT64_C(200000));
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &first_thread, NULL, sem_wait_worker, &first),
                  0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, -1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &second_thread, NULL, sem_wait_worker, &second),
                  0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, -2), 0);
    pte_host_pause_next_sem_resolution();
    PTE_EXPECT_EQ(PTE_API(sem_post)(&sem), 0);
    PTE_EXPECT_EQ(wait_for_sem_resolution_pause(), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(first_thread), 0);
    pte_host_fail_next_event_set(PTE_OS_ERROR_GENERIC);
    pte_host_release_sem_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(first_thread, &result), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(second_thread, NULL), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(atomic_load_explicit(
                      &first.cleanup_called, memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(second.result, 0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, 0), 0);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);
    return 0;
}

static int sem_multiple_post_and_overflow_are_atomic(void)
{
    pte_sem_t sem = NULL;
    struct sem_wait_probe probes[SEM_MULTIPLE_THREADS];
    pte_pthread_t threads[SEM_MULTIPLE_THREADS];
    int value = -1;
    int index;

    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE,
                      (unsigned int)PTE_SEM_VALUE_MAX),
                  0);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sem_post)(&sem), -1);
    PTE_EXPECT_EQ(errno, ERANGE);
    PTE_EXPECT_EQ(PTE_API(sem_getvalue)(&sem, &value), 0);
    PTE_EXPECT_EQ(value, PTE_SEM_VALUE_MAX);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sem_post_multiple)(&sem, 0), -1);
    PTE_EXPECT_EQ(errno, EINVAL);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);

    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE,
                      (unsigned int)PTE_SEM_VALUE_MAX - 1U),
                  0);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sem_post_multiple)(&sem, 2), -1);
    PTE_EXPECT_EQ(errno, ERANGE);
    PTE_EXPECT_EQ(PTE_API(sem_getvalue)(&sem, &value), 0);
    PTE_EXPECT_EQ(value, PTE_SEM_VALUE_MAX - 1);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);

    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE, 0U),
                  0);
    sem_probe_init(&probes[0], &sem);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &threads[0], NULL, sem_wait_worker, &probes[0]),
                  0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, -1), 0);
    PTE_EXPECT_EQ(PTE_API(sem_post_multiple)(
                      &sem, PTE_SEM_VALUE_MAX + 1),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(threads[0], NULL), 0);
    PTE_EXPECT_EQ(probes[0].result, 0);
    PTE_EXPECT_EQ(PTE_API(sem_getvalue)(&sem, &value), 0);
    PTE_EXPECT_EQ(value, PTE_SEM_VALUE_MAX);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sem_post)(&sem), -1);
    PTE_EXPECT_EQ(errno, ERANGE);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);

    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE, 0U),
                  0);
    for (index = 0; index < SEM_MULTIPLE_THREADS; ++index) {
        sem_probe_init(&probes[index], &sem);
        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &threads[index], NULL, sem_wait_worker,
                          &probes[index]),
                      0);
        PTE_EXPECT_EQ(wait_for_sem_value(&sem, -(index + 1)), 0);
    }
    PTE_EXPECT_EQ(PTE_API(sem_post_multiple)(
                      &sem, SEM_MULTIPLE_THREADS + 2),
                  0);
    for (index = 0; index < SEM_MULTIPLE_THREADS; ++index) {
        PTE_EXPECT_EQ(PTE_API(pthread_join)(threads[index], NULL), 0);
        PTE_EXPECT_EQ(probes[index].result, 0);
    }
    PTE_EXPECT_EQ(PTE_API(sem_getvalue)(&sem, &value), 0);
    PTE_EXPECT_EQ(value, 2);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);
    return 0;
}

static int sem_destroy_busy_and_named_stubs(void)
{
    pte_sem_t sem = NULL;
    struct sem_wait_probe probe;
    pte_pthread_t thread;

    PTE_EXPECT_EQ(PTE_API(sem_init)(
                      &sem, PTE_PTHREAD_PROCESS_PRIVATE, 0U),
                  0);
    sem_probe_init(&probe, &sem);
    probe.timed = 1;
    probe.deadline = realtime_after_us(INT64_C(1000000));
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, sem_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_sem_value(&sem, -1), 0);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), -1);
    PTE_EXPECT_EQ(errno, EBUSY);
    PTE_EXPECT_EQ(PTE_API(sem_post)(&sem), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);

    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sem_open)("unsupported", 0, (mode_t)0, 0U), -1);
    PTE_EXPECT_EQ(errno, ENOSYS);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sem_close)(NULL), -1);
    PTE_EXPECT_EQ(errno, ENOSYS);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sem_unlink)("unsupported"), -1);
    PTE_EXPECT_EQ(errno, ENOSYS);
    return 0;
}

int test_sem_suite(void)
{
    int result = sem_initial_value_trywait_and_reporting();

    if (result != 0)
        return result;
    result = sem_blocking_fifo_and_negative_reporting();
    if (result != 0)
        return result;
    result = sem_post_before_kernel_wait_is_persistent();
    if (result != 0)
        return result;
    result = sem_timedwait_and_resolution_races();
    if (result != 0)
        return result;
    result = sem_cancellation_before_and_during_wait();
    if (result != 0)
        return result;
    result = sem_canceled_grantee_transfers_token();
    if (result != 0)
        return result;
    result = sem_cancel_after_wake_transfers_token();
    if (result != 0)
        return result;
    result = sem_cancel_after_wake_returns_token();
    if (result != 0)
        return result;
    result = sem_transfer_wake_failure_preserves_cancellation();
    if (result != 0)
        return result;
    result = sem_multiple_post_and_overflow_are_atomic();
    if (result != 0)
        return result;
    return sem_destroy_busy_and_named_stubs();
}

int test_sem_race_stress(void)
{
    int iteration;

    for (iteration = 0; iteration < 10000; ++iteration) {
        int result = sem_cancel_after_wake_transfers_token();

        if (result != 0)
            return result;
    }
    return 0;
}
