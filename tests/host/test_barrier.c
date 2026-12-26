#include "pte_backend.h"
#include "pte_backend_host_test.h"
#include "pte_internal.h"
#include "test.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>


enum {
    BARRIER_GENERATIONS = 1000,
    WAIT_LIMIT = 1000000
};

struct barrier_stress {
    pte_pthread_barrier_t *barrier;
    unsigned int participants;
    unsigned int generations;
    atomic_uint *arrivals;
    atomic_uint *completions;
    atomic_uint *serials;
    atomic_int *violations;
    int result;
};

struct barrier_wait_probe {
    pte_pthread_barrier_t *barrier;
    atomic_int ready;
    atomic_int passed;
    atomic_int after_cancel;
    int test_cancel_after_wait;
    int result;
};

static int wait_for_barrier_count(pte_pthread_barrier_t *barrier,
                                  size_t expected)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        if (pte_barrier_waiter_count(barrier) == expected)
            return 0;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static void *barrier_stress_worker(void *value)
{
    struct barrier_stress *stress = value;
    unsigned int generation;

    stress->result = 0;
    for (generation = 0; generation < stress->generations; ++generation) {
        int result;

        (void)atomic_fetch_add_explicit(&stress->arrivals[generation], 1U,
                                        memory_order_acq_rel);
        result = PTE_API(pthread_barrier_wait)(stress->barrier);
        if (result == PTE_PTHREAD_BARRIER_SERIAL_THREAD) {
            (void)atomic_fetch_add_explicit(&stress->serials[generation], 1U,
                                            memory_order_relaxed);
        } else if (result != 0) {
            stress->result = result;
            return NULL;
        }
        if (atomic_load_explicit(&stress->arrivals[generation],
                                 memory_order_acquire) !=
            stress->participants) {
            (void)atomic_fetch_add_explicit(stress->violations, 1,
                                            memory_order_relaxed);
        }
        (void)atomic_fetch_add_explicit(&stress->completions[generation], 1U,
                                        memory_order_release);
        if (generation != 0U &&
            atomic_load_explicit(&stress->completions[generation - 1U],
                                 memory_order_acquire) !=
                stress->participants) {
            (void)atomic_fetch_add_explicit(stress->violations, 1,
                                            memory_order_relaxed);
        }
    }
    return NULL;
}

static void *barrier_wait_worker(void *value)
{
    struct barrier_wait_probe *probe = value;

    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    probe->result = PTE_API(pthread_barrier_wait)(probe->barrier);
    atomic_store_explicit(&probe->passed, 1, memory_order_release);
    if (probe->test_cancel_after_wait != 0)
        PTE_API(pthread_testcancel)();
    atomic_store_explicit(&probe->after_cancel, 1, memory_order_release);
    return NULL;
}

static int barrier_attributes_and_lifecycle(void)
{
    pte_pthread_barrierattr_t attr = NULL;
    pte_pthread_barrier_t barrier = NULL;
    size_t objects_before;
    int pshared = -1;
    int iteration;

    PTE_EXPECT_EQ(pte_runtime_ensure(), 0);
    PTE_EXPECT_TRUE(pte_thread_current_record() != NULL);
    objects_before = pte_host_object_count();
    PTE_EXPECT_EQ(PTE_API(pthread_barrierattr_init)(&attr), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_barrierattr_getpshared)(&attr, &pshared),
                  0);
    PTE_EXPECT_EQ(pshared, PTE_PTHREAD_PROCESS_PRIVATE);
    PTE_EXPECT_EQ(PTE_API(pthread_barrierattr_setpshared)(
                      &attr, PTE_PTHREAD_PROCESS_SHARED),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_barrierattr_getpshared)(&attr, &pshared), 0);
    PTE_EXPECT_EQ(pshared, PTE_PTHREAD_PROCESS_SHARED);
    PTE_EXPECT_EQ(PTE_API(pthread_barrierattr_setpshared)(&attr, 42), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_barrier_init)(&barrier, &attr, 0U), EINVAL);
    PTE_EXPECT_TRUE(barrier == NULL);
    PTE_EXPECT_EQ(PTE_API(pthread_barrier_init)(&barrier, &attr, 1U), 0);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    for (iteration = 0; iteration < 100; ++iteration) {
        PTE_EXPECT_EQ(PTE_API(pthread_barrier_wait)(&barrier),
                      PTE_PTHREAD_BARRIER_SERIAL_THREAD);
    }
    PTE_EXPECT_EQ(PTE_API(pthread_barrier_destroy)(&barrier), 0);
    PTE_EXPECT_TRUE(barrier == NULL);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    PTE_EXPECT_EQ(PTE_API(pthread_barrier_destroy)(&barrier), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_barrierattr_destroy)(&attr), 0);
    return 0;
}

static int run_barrier_generations(unsigned int participants)
{
    pte_pthread_barrier_t barrier = NULL;
    struct barrier_stress *workers = NULL;
    pte_pthread_t *threads = NULL;
    atomic_uint *arrivals = NULL;
    atomic_uint *completions = NULL;
    atomic_uint *serials = NULL;
    atomic_int violations;
    unsigned int generation;
    unsigned int index;
    int result = 0;

    workers = calloc(participants, sizeof(*workers));
    threads = calloc(participants, sizeof(*threads));
    arrivals = calloc(BARRIER_GENERATIONS, sizeof(*arrivals));
    completions = calloc(BARRIER_GENERATIONS, sizeof(*completions));
    serials = calloc(BARRIER_GENERATIONS, sizeof(*serials));
    if (workers == NULL || threads == NULL || arrivals == NULL ||
        completions == NULL || serials == NULL) {
        result = ENOMEM;
        goto done;
    }
    atomic_init(&violations, 0);
    for (generation = 0; generation < BARRIER_GENERATIONS; ++generation) {
        atomic_init(&arrivals[generation], 0U);
        atomic_init(&completions[generation], 0U);
        atomic_init(&serials[generation], 0U);
    }
    result = PTE_API(pthread_barrier_init)(
        &barrier, NULL, participants);
    if (result != 0)
        goto done;
    for (index = 0; index < participants; ++index) {
        workers[index].barrier = &barrier;
        workers[index].participants = participants;
        workers[index].generations = BARRIER_GENERATIONS;
        workers[index].arrivals = arrivals;
        workers[index].completions = completions;
        workers[index].serials = serials;
        workers[index].violations = &violations;
        workers[index].result = -1;
        result = PTE_API(pthread_create)(
            &threads[index], NULL, barrier_stress_worker, &workers[index]);
        if (result != 0)
            goto join_created;
    }

join_created:
    for (index = 0; index < participants; ++index) {
        if (threads[index] == 0U)
            continue;
        {
            int join_result = PTE_API(pthread_join)(threads[index], NULL);

            if (result == 0 && join_result != 0)
                result = join_result;
        }
        if (result == 0 && workers[index].result != 0)
            result = workers[index].result;
    }
    if (result == 0) {
        for (generation = 0; generation < BARRIER_GENERATIONS;
             ++generation) {
            if (atomic_load_explicit(&arrivals[generation],
                                     memory_order_acquire) != participants ||
                atomic_load_explicit(&completions[generation],
                                     memory_order_acquire) != participants ||
                atomic_load_explicit(&serials[generation],
                                     memory_order_acquire) != 1U) {
                result = EPROTO;
                break;
            }
        }
    }
    if (result == 0 &&
        atomic_load_explicit(&violations, memory_order_acquire) != 0)
        result = EPROTO;
    if (barrier != NULL) {
        int destroy_result = PTE_API(pthread_barrier_destroy)(&barrier);

        if (result == 0 && destroy_result != 0)
            result = destroy_result;
    }

done:
    free(serials);
    free(completions);
    free(arrivals);
    free(threads);
    free(workers);
    return result;
}

static int barrier_many_generations(void)
{
    static const unsigned int participants[] = {2U, 3U, 8U, 32U};
    size_t index;

    for (index = 0; index < sizeof(participants) / sizeof(participants[0]);
         ++index) {
        int result = run_barrier_generations(participants[index]);

        if (result != 0)
            return result;
    }
    return 0;
}

static int barrier_destroy_busy_and_cancellation_ignored(void)
{
    pte_pthread_barrier_t barrier = NULL;
    struct barrier_wait_probe probe;
    pte_pthread_t thread;
    void *thread_result = NULL;
    int result;

    PTE_EXPECT_EQ(PTE_API(pthread_barrier_init)(&barrier, NULL, 2U), 0);
    probe.barrier = &barrier;
    atomic_init(&probe.ready, 0);
    atomic_init(&probe.passed, 0);
    atomic_init(&probe.after_cancel, 0);
    probe.test_cancel_after_wait = 1;
    probe.result = EINVAL;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, barrier_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_barrier_count(&barrier, 1U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_barrier_destroy)(&barrier), EBUSY);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
    result = PTE_API(pthread_barrier_wait)(&barrier);
    PTE_EXPECT_TRUE(result == 0 ||
                    result == PTE_PTHREAD_BARRIER_SERIAL_THREAD);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &thread_result), 0);
    PTE_EXPECT_EQ((uintptr_t)thread_result,
                  (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.passed, memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(atomic_load_explicit(
                      &probe.after_cancel, memory_order_acquire),
                  0);
    PTE_EXPECT_TRUE(probe.result == 0 ||
                    probe.result == PTE_PTHREAD_BARRIER_SERIAL_THREAD);
    PTE_EXPECT_EQ(PTE_API(pthread_barrier_destroy)(&barrier), 0);
    return 0;
}

static int barrier_reinitialization_is_busy_and_preserves_waiters(void)
{
    pte_pthread_barrier_t barrier = NULL;
    pte_pthread_barrier_t original;
    struct barrier_wait_probe probe;
    pte_pthread_t thread;
    int result;

    PTE_EXPECT_EQ(PTE_API(pthread_barrier_init)(&barrier, NULL, 2U), 0);
    original = barrier;
    probe.barrier = &barrier;
    atomic_init(&probe.ready, 0);
    atomic_init(&probe.passed, 0);
    atomic_init(&probe.after_cancel, 0);
    probe.test_cancel_after_wait = 0;
    probe.result = EINVAL;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, barrier_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_barrier_count(&barrier, 1U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_barrier_init)(&barrier, NULL, 2U), EBUSY);
    PTE_EXPECT_TRUE(barrier == original);
    result = PTE_API(pthread_barrier_wait)(&barrier);
    PTE_EXPECT_TRUE(result == 0 ||
                    result == PTE_PTHREAD_BARRIER_SERIAL_THREAD);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_TRUE(probe.result == 0 ||
                    probe.result == PTE_PTHREAD_BARRIER_SERIAL_THREAD);
    PTE_EXPECT_EQ(PTE_API(pthread_barrier_destroy)(&barrier), 0);
    return 0;
}

static int barrier_retries_transient_wake_failure(void)
{
    pte_pthread_barrier_t barrier = NULL;
    struct barrier_wait_probe probe;
    pte_pthread_t thread;
    int result;

    PTE_EXPECT_EQ(PTE_API(pthread_barrier_init)(&barrier, NULL, 2U), 0);
    probe.barrier = &barrier;
    atomic_init(&probe.ready, 0);
    atomic_init(&probe.passed, 0);
    atomic_init(&probe.after_cancel, 0);
    probe.test_cancel_after_wait = 0;
    probe.result = EINVAL;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, barrier_wait_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_barrier_count(&barrier, 1U), 0);
    PTE_EXPECT_EQ(pte_host_wait_for_sleepers(1), 0);
    pte_host_fail_next_event_set(PTE_OS_ERROR_GENERIC);
    result = PTE_API(pthread_barrier_wait)(&barrier);
    PTE_EXPECT_TRUE(result == 0 ||
                    result == PTE_PTHREAD_BARRIER_SERIAL_THREAD);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(pte_host_event_set_failure_is_armed(), 0);
    PTE_EXPECT_TRUE(probe.result == 0 ||
                    probe.result == PTE_PTHREAD_BARRIER_SERIAL_THREAD);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.passed, memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(PTE_API(pthread_barrier_destroy)(&barrier), 0);
    return 0;
}

int test_barrier_suite(void)
{
    int result = barrier_attributes_and_lifecycle();

    if (result != 0)
        return result;
    result = barrier_many_generations();
    if (result != 0)
        return result;
    result = barrier_retries_transient_wake_failure();
    if (result != 0)
        return result;
    result = barrier_reinitialization_is_busy_and_preserves_waiters();
    if (result != 0)
        return result;
    return barrier_destroy_busy_and_cancellation_ignored();
}
