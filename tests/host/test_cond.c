#include "pte_api.h"
#include "pte_backend.h"
#include "pte_backend_host_test.h"
#include "pte_internal.h"
#include "test.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>

enum {
    COND_BROADCAST_THREADS = 8,
    WAIT_LIMIT = 1000000
};

struct cond_wait_probe {
    pte_pthread_cond_t *cond;
    pte_pthread_mutex_t *mutex;
    atomic_int ready;
    atomic_int gate;
    atomic_int done;
    int timed;
    struct timespec deadline;
    int result;
    int unlock_result;
    int cleanup_unlock_result;
    int install_cleanup;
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

static int wait_for_cond_count(pte_pthread_cond_t *cond, size_t expected)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        if (pte_cond_waiter_count(cond) == expected)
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

static int wait_for_cond_resolution_pause(void)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        if (pte_host_cond_resolution_is_paused() != 0)
            return 0;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static struct timespec clock_after_us(enum pte_os_clock clock_id,
                                      int64_t delta_us)
{
    pte_os_time_us_t now = 0;
    int64_t target;
    struct timespec result;

    (void)pte_os_clock_get(clock_id, &now);
    target = (int64_t)now + delta_us;
    if (target < 0)
        target = 0;
    result.tv_sec = (time_t)(target / INT64_C(1000000));
    result.tv_nsec = (long)((target % INT64_C(1000000)) * INT64_C(1000));
    return result;
}

static void cond_cleanup_unlock(void *value)
{
    struct cond_wait_probe *probe = value;

    probe->cleanup_unlock_result =
        PTE_API(pthread_mutex_unlock)(probe->mutex);
}

static void *cond_wait_worker(void *value)
{
    struct cond_wait_probe *probe = value;
    pte_cleanup_t cleanup;

    probe->result = PTE_API(pthread_mutex_lock)(probe->mutex);
    if (probe->result != 0)
        return (void *)(intptr_t)probe->result;
    if (probe->install_cleanup != 0)
        pte_push_cleanup(&cleanup, cond_cleanup_unlock, probe);
    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    while (atomic_load_explicit(&probe->gate, memory_order_acquire) == 0)
        (void)pte_os_yield();
    if (probe->timed != 0)
        probe->result = PTE_API(pthread_cond_timedwait)(
            probe->cond, probe->mutex, &probe->deadline);
    else
        probe->result = PTE_API(pthread_cond_wait)(probe->cond,
                                                   probe->mutex);
    if (probe->install_cleanup != 0)
        (void)pte_pop_cleanup(0);
    probe->unlock_result = PTE_API(pthread_mutex_unlock)(probe->mutex);
    atomic_store_explicit(&probe->done, 1, memory_order_release);
    return (void *)(intptr_t)probe->result;
}

static void cond_probe_init(struct cond_wait_probe *probe,
                            pte_pthread_cond_t *cond,
                            pte_pthread_mutex_t *mutex)
{
    probe->cond = cond;
    probe->mutex = mutex;
    atomic_init(&probe->ready, 0);
    atomic_init(&probe->gate, 1);
    atomic_init(&probe->done, 0);
    probe->timed = 0;
    probe->deadline.tv_sec = 0;
    probe->deadline.tv_nsec = 0;
    probe->result = -1;
    probe->unlock_result = -1;
    probe->cleanup_unlock_result = -1;
    probe->install_cleanup = 0;
}

static int cond_attributes_and_initialization(void)
{
    pte_pthread_condattr_t attr = NULL;
    pte_pthread_cond_t explicit_cond = NULL;
    pte_pthread_cond_t static_cond = PTE_PTHREAD_COND_INITIALIZER;
    size_t objects_before;
    clockid_t clock_id = (clockid_t)-1;
    int pshared = -1;

    PTE_EXPECT_EQ(pte_runtime_ensure(), 0);
    PTE_EXPECT_TRUE(pte_os_thread_current() >= 0);
    objects_before = pte_host_object_count();
    PTE_EXPECT_EQ(PTE_API(pthread_condattr_init)(&attr), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_condattr_getclock)(&attr, &clock_id), 0);
    PTE_EXPECT_EQ(clock_id, CLOCK_REALTIME);
    PTE_EXPECT_EQ(PTE_API(pthread_condattr_setclock)(&attr, CLOCK_MONOTONIC),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_condattr_getclock)(&attr, &clock_id), 0);
    PTE_EXPECT_EQ(clock_id, CLOCK_MONOTONIC);
    PTE_EXPECT_EQ(PTE_API(pthread_condattr_setclock)(
                      &attr, (clockid_t)-123),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_condattr_getpshared)(&attr, &pshared), 0);
    PTE_EXPECT_EQ(pshared, PTE_PTHREAD_PROCESS_PRIVATE);
    PTE_EXPECT_EQ(PTE_API(pthread_condattr_setpshared)(
                      &attr, PTE_PTHREAD_PROCESS_SHARED),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_condattr_getpshared)(&attr, &pshared), 0);
    PTE_EXPECT_EQ(pshared, PTE_PTHREAD_PROCESS_SHARED);

    PTE_EXPECT_EQ(PTE_API(pthread_cond_init)(&explicit_cond, &attr), 0);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&explicit_cond), 0);
    PTE_EXPECT_TRUE(explicit_cond == NULL);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_signal)(&static_cond), 0);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&static_cond), 0);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    PTE_EXPECT_EQ(PTE_API(pthread_condattr_destroy)(&attr), 0);
    return 0;
}

static int cond_signal_and_presignal_semantics(void)
{
    pte_pthread_cond_t cond = PTE_PTHREAD_COND_INITIALIZER;
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct cond_wait_probe probe;
    pte_pthread_t thread;

    PTE_EXPECT_EQ(PTE_API(pthread_cond_signal)(&cond), 0);
    cond_probe_init(&probe, &cond, &mutex);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, cond_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_cond_count(&cond, 1U), 0);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.done, memory_order_acquire), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_signal)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_EQ(probe.unlock_result, 0);

    cond_probe_init(&probe, &cond, &mutex);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, cond_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_cond_count(&cond, 1U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_signal)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, 0);

    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    return 0;
}

static int cond_signal_in_pre_wait_window_is_persistent(void)
{
    pte_pthread_cond_t cond = PTE_PTHREAD_COND_INITIALIZER;
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct cond_wait_probe probe;
    pte_pthread_t thread;

    cond_probe_init(&probe, &cond, &mutex);
    pte_host_pause_next_event_wait();
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, cond_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&probe.ready, 1), 0);
    PTE_EXPECT_EQ(wait_for_cond_count(&cond, 1U), 0);
    PTE_EXPECT_EQ(wait_for_event_pause(), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_signal)(&cond), 0);
    pte_host_release_event_wait();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    return 0;
}

static int cond_broadcast_wakes_all(void)
{
    pte_pthread_cond_t cond = PTE_PTHREAD_COND_INITIALIZER;
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct cond_wait_probe probes[COND_BROADCAST_THREADS];
    pte_pthread_t threads[COND_BROADCAST_THREADS];
    int index;

    for (index = 0; index < COND_BROADCAST_THREADS; ++index) {
        cond_probe_init(&probes[index], &cond, &mutex);
        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &threads[index], NULL, cond_wait_worker,
                          &probes[index]),
                      0);
    }
    PTE_EXPECT_EQ(wait_for_cond_count(&cond, COND_BROADCAST_THREADS), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_broadcast)(&cond), 0);
    for (index = 0; index < COND_BROADCAST_THREADS; ++index) {
        PTE_EXPECT_EQ(PTE_API(pthread_join)(threads[index], NULL), 0);
        PTE_EXPECT_EQ(probes[index].result, 0);
        PTE_EXPECT_EQ(probes[index].unlock_result, 0);
    }
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    return 0;
}

static int cond_timedwait_reacquires_for_both_clocks(void)
{
    pte_pthread_condattr_t attr = NULL;
    pte_pthread_cond_t cond = PTE_PTHREAD_COND_INITIALIZER;
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct cond_wait_probe probe;
    pte_pthread_t thread;

    cond_probe_init(&probe, &cond, &mutex);
    probe.timed = 1;
    probe.deadline = clock_after_us(PTE_OS_CLOCK_REALTIME, INT64_C(20000));
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, cond_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, ETIMEDOUT);
    PTE_EXPECT_EQ(probe.unlock_result, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&cond), 0);

    PTE_EXPECT_EQ(PTE_API(pthread_condattr_init)(&attr), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_condattr_setclock)(&attr, CLOCK_MONOTONIC),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_init)(&cond, &attr), 0);
    cond_probe_init(&probe, &cond, &mutex);
    probe.timed = 1;
    probe.deadline = clock_after_us(PTE_OS_CLOCK_MONOTONIC,
                                    INT64_C(20000));
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, cond_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, ETIMEDOUT);
    PTE_EXPECT_EQ(probe.unlock_result, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_condattr_destroy)(&attr), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    return 0;
}

static int cond_cancellation_reacquires_user_mutex(void)
{
    pte_pthread_cond_t cond = PTE_PTHREAD_COND_INITIALIZER;
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct cond_wait_probe probe;
    pte_pthread_t thread;
    void *result = NULL;

    cond_probe_init(&probe, &cond, &mutex);
    probe.install_cleanup = 1;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, cond_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_cond_count(&cond, 1U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(probe.cleanup_unlock_result, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    return 0;
}

static int cond_canceled_grantee_transfers_signal(void)
{
    pte_pthread_cond_t cond = PTE_PTHREAD_COND_INITIALIZER;
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct cond_wait_probe first;
    struct cond_wait_probe second;
    pte_pthread_t first_thread;
    pte_pthread_t second_thread;
    void *result = NULL;

    cond_probe_init(&first, &cond, &mutex);
    first.install_cleanup = 1;
    cond_probe_init(&second, &cond, &mutex);
    pte_host_pause_next_event_wait();
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &first_thread, NULL, cond_wait_worker, &first),
                  0);
    PTE_EXPECT_EQ(wait_for_event_pause(), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &second_thread, NULL, cond_wait_worker, &second),
                  0);
    PTE_EXPECT_EQ(wait_for_cond_count(&cond, 2U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_signal)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(first_thread), 0);
    pte_host_release_event_wait();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(first_thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(first.cleanup_unlock_result, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(second_thread, NULL), 0);
    PTE_EXPECT_EQ(second.result, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    return 0;
}

static int cond_cancel_after_timeout_resolution_is_delivered(void)
{
    pte_pthread_cond_t cond = PTE_PTHREAD_COND_INITIALIZER;
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct cond_wait_probe probe;
    pte_pthread_t thread;
    void *result = NULL;

    cond_probe_init(&probe, &cond, &mutex);
    probe.install_cleanup = 1;
    probe.timed = 1;
    probe.deadline = clock_after_us(PTE_OS_CLOCK_REALTIME, INT64_C(20000));
    pte_host_pause_next_cond_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, cond_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_cond_resolution_pause(), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
    pte_host_release_cond_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(probe.cleanup_unlock_result, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    return 0;
}

static int cond_signal_after_backend_timeout_wins_resolution(void)
{
    pte_pthread_cond_t cond = PTE_PTHREAD_COND_INITIALIZER;
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct cond_wait_probe probe;
    pte_pthread_t thread;

    cond_probe_init(&probe, &cond, &mutex);
    probe.timed = 1;
    probe.deadline = clock_after_us(PTE_OS_CLOCK_REALTIME, INT64_C(20000));
    pte_host_pause_next_cond_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, cond_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_cond_resolution_pause(), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_signal)(&cond), 0);
    pte_host_release_cond_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_EQ(probe.unlock_result, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    return 0;
}

static int cond_cancel_after_wake_transfers_signal(void)
{
    pte_pthread_cond_t cond = PTE_PTHREAD_COND_INITIALIZER;
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct cond_wait_probe first;
    struct cond_wait_probe second;
    pte_pthread_t first_thread;
    pte_pthread_t second_thread;
    void *result = NULL;

    cond_probe_init(&first, &cond, &mutex);
    first.install_cleanup = 1;
    cond_probe_init(&second, &cond, &mutex);
    second.timed = 1;
    second.deadline = clock_after_us(PTE_OS_CLOCK_REALTIME,
                                     INT64_C(500000));
    pte_host_pause_next_cond_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &first_thread, NULL, cond_wait_worker, &first),
                  0);
    PTE_EXPECT_EQ(wait_for_cond_count(&cond, 1U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &second_thread, NULL, cond_wait_worker, &second),
                  0);
    PTE_EXPECT_EQ(wait_for_cond_count(&cond, 2U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_signal)(&cond), 0);
    PTE_EXPECT_EQ(wait_for_cond_resolution_pause(), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(first_thread), 0);
    pte_host_release_cond_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(first_thread, &result), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(second_thread, NULL), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(first.cleanup_unlock_result, 0);
    PTE_EXPECT_EQ(second.result, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    return 0;
}

static int cond_binding_ownership_and_destroy_validation(void)
{
    pte_pthread_cond_t cond = PTE_PTHREAD_COND_INITIALIZER;
    pte_pthread_mutex_t first_mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    pte_pthread_mutex_t second_mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    pte_pthread_mutexattr_t recursive_attr = NULL;
    pte_pthread_mutex_t recursive_mutex = NULL;
    struct cond_wait_probe first;
    struct cond_wait_probe second;
    pte_pthread_t first_thread;
    pte_pthread_t second_thread;

    PTE_EXPECT_EQ(PTE_API(pthread_cond_wait)(&cond, &first_mutex), EPERM);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_init)(&recursive_attr), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_settype)(
                      &recursive_attr, PTE_PTHREAD_MUTEX_RECURSIVE),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_init)(
                      &recursive_mutex, &recursive_attr),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&recursive_mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&recursive_mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_wait)(&cond, &recursive_mutex),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&recursive_mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&recursive_mutex), 0);

    cond_probe_init(&first, &cond, &first_mutex);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &first_thread, NULL, cond_wait_worker, &first),
                  0);
    PTE_EXPECT_EQ(wait_for_cond_count(&cond, 1U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&cond), EBUSY);

    cond_probe_init(&second, &cond, &second_mutex);
    second.timed = 1;
    second.deadline = clock_after_us(PTE_OS_CLOCK_REALTIME,
                                     INT64_C(100000));
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &second_thread, NULL, cond_wait_worker, &second),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(second_thread, NULL), 0);
    PTE_EXPECT_EQ(second.result, EINVAL);
    PTE_EXPECT_EQ(second.unlock_result, 0);

    PTE_EXPECT_EQ(PTE_API(pthread_cond_signal)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(first_thread, NULL), 0);
    PTE_EXPECT_EQ(first.result, 0);

    cond_probe_init(&second, &cond, &second_mutex);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &second_thread, NULL, cond_wait_worker, &second),
                  0);
    PTE_EXPECT_EQ(wait_for_cond_count(&cond, 1U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_signal)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(second_thread, NULL), 0);
    PTE_EXPECT_EQ(second.result, 0);

    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&cond), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&first_mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&second_mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&recursive_mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutexattr_destroy)(&recursive_attr), 0);
    return 0;
}

int test_cond_suite(void)
{
    int result = cond_attributes_and_initialization();

    if (result != 0)
        return result;
    result = cond_signal_and_presignal_semantics();
    if (result != 0)
        return result;
    result = cond_signal_in_pre_wait_window_is_persistent();
    if (result != 0)
        return result;
    result = cond_broadcast_wakes_all();
    if (result != 0)
        return result;
    result = cond_timedwait_reacquires_for_both_clocks();
    if (result != 0)
        return result;
    result = cond_cancellation_reacquires_user_mutex();
    if (result != 0)
        return result;
    result = cond_canceled_grantee_transfers_signal();
    if (result != 0)
        return result;
    result = cond_cancel_after_timeout_resolution_is_delivered();
    if (result != 0)
        return result;
    result = cond_signal_after_backend_timeout_wins_resolution();
    if (result != 0)
        return result;
    result = cond_cancel_after_wake_transfers_signal();
    if (result != 0)
        return result;
    return cond_binding_ownership_and_destroy_validation();
}
