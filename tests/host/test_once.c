#include "pte_backend.h"
#include "pte_backend_host_test.h"
#include "pte_internal.h"
#include "test.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>


enum {
    ONCE_THREADS = 64,
    ONCE_RETRY_WAITERS = 8,
    WAIT_LIMIT = 1000000
};

enum once_mode {
    ONCE_MODE_SUCCESS,
    ONCE_MODE_EXIT_FIRST,
    ONCE_MODE_CANCEL_FIRST,
    ONCE_MODE_BLOCK_SUCCESS
};

struct once_worker {
    pte_pthread_once_t *control;
    void (*initializer)(void);
    atomic_int entered;
    atomic_int returned;
    atomic_int after_cancel;
    int test_cancel_after_return;
    int result;
};

static atomic_int once_mode_value;
static atomic_int once_attempts;
static atomic_int once_successes;
static atomic_int once_initializer_ready;
static atomic_int once_initializer_gate;
static atomic_int once_a_ready;
static atomic_int once_a_gate;
static atomic_int once_a_count;
static atomic_int once_b_count;

static void reset_once_context(enum once_mode mode)
{
    atomic_store_explicit(&once_mode_value, mode, memory_order_release);
    atomic_store_explicit(&once_attempts, 0, memory_order_release);
    atomic_store_explicit(&once_successes, 0, memory_order_release);
    atomic_store_explicit(&once_initializer_ready, 0, memory_order_release);
    atomic_store_explicit(&once_initializer_gate, 0, memory_order_release);
}

static int wait_for_atomic(atomic_int *value, int expected)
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

static int wait_for_once_count(pte_pthread_once_t *control,
                               size_t expected)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        if (pte_once_waiter_count(control) == expected)
            return 0;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static void once_test_initializer(void)
{
    int attempt = atomic_fetch_add_explicit(&once_attempts, 1,
                                            memory_order_acq_rel);
    int mode = atomic_load_explicit(&once_mode_value,
                                    memory_order_acquire);

    if (mode == ONCE_MODE_EXIT_FIRST && attempt == 0)
        PTE_API(pthread_exit)((void *)(uintptr_t)0x51A7U);
    if (mode == ONCE_MODE_CANCEL_FIRST && attempt == 0) {
        atomic_store_explicit(&once_initializer_ready, 1,
                              memory_order_release);
        while (atomic_load_explicit(&once_initializer_gate,
                                    memory_order_acquire) == 0)
            (void)pte_os_yield();
        PTE_API(pthread_testcancel)();
    }
    if (mode == ONCE_MODE_BLOCK_SUCCESS) {
        atomic_store_explicit(&once_initializer_ready, 1,
                              memory_order_release);
        while (atomic_load_explicit(&once_initializer_gate,
                                    memory_order_acquire) == 0)
            (void)pte_os_yield();
    }
    (void)atomic_fetch_add_explicit(&once_successes, 1,
                                    memory_order_acq_rel);
}

static void once_a_initializer(void)
{
    atomic_store_explicit(&once_a_ready, 1, memory_order_release);
    while (atomic_load_explicit(&once_a_gate, memory_order_acquire) == 0)
        (void)pte_os_yield();
    (void)atomic_fetch_add_explicit(&once_a_count, 1,
                                    memory_order_acq_rel);
}

static void once_b_initializer(void)
{
    (void)atomic_fetch_add_explicit(&once_b_count, 1,
                                    memory_order_acq_rel);
}

static void once_worker_init(struct once_worker *worker,
                             pte_pthread_once_t *control,
                             void (*initializer)(void))
{
    worker->control = control;
    worker->initializer = initializer;
    atomic_init(&worker->entered, 0);
    atomic_init(&worker->returned, 0);
    atomic_init(&worker->after_cancel, 0);
    worker->test_cancel_after_return = 0;
    worker->result = -1;
}

static void *once_worker_start(void *value)
{
    struct once_worker *worker = value;

    atomic_store_explicit(&worker->entered, 1, memory_order_release);
    worker->result = PTE_API(pthread_once)(worker->control,
                                           worker->initializer);
    atomic_store_explicit(&worker->returned, 1, memory_order_release);
    if (worker->test_cancel_after_return != 0)
        PTE_API(pthread_testcancel)();
    atomic_store_explicit(&worker->after_cancel, 1, memory_order_release);
    return NULL;
}

static int once_concurrent_and_repeated_calls(void)
{
    pte_pthread_once_t control = PTE_PTHREAD_ONCE_INIT;
    struct once_worker workers[ONCE_THREADS];
    pte_pthread_t threads[ONCE_THREADS];
    int index;

    reset_once_context(ONCE_MODE_SUCCESS);
    for (index = 0; index < ONCE_THREADS; ++index) {
        once_worker_init(&workers[index], &control, once_test_initializer);
        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &threads[index], NULL, once_worker_start,
                          &workers[index]),
                      0);
    }
    for (index = 0; index < ONCE_THREADS; ++index) {
        PTE_EXPECT_EQ(PTE_API(pthread_join)(threads[index], NULL), 0);
        PTE_EXPECT_EQ(workers[index].result, 0);
        PTE_EXPECT_EQ(atomic_load_explicit(
                          &workers[index].returned, memory_order_acquire),
                      1);
    }
    PTE_EXPECT_EQ(atomic_load_explicit(&once_attempts, memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(atomic_load_explicit(&once_successes, memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(__atomic_load_n(&control.state, __ATOMIC_ACQUIRE), 2);
    PTE_EXPECT_EQ(__atomic_load_n(&control.done, __ATOMIC_ACQUIRE), 1);
    PTE_EXPECT_TRUE(control.semaphore == NULL);
    PTE_EXPECT_EQ(control.numSemaphoreUsers, 0);
    for (index = 0; index < 100; ++index)
        PTE_EXPECT_EQ(PTE_API(pthread_once)(&control,
                                            once_test_initializer),
                      0);
    PTE_EXPECT_EQ(atomic_load_explicit(&once_attempts, memory_order_acquire),
                  1);
    return 0;
}

static int once_retries_after_initializer_exit(void)
{
    pte_pthread_once_t control = PTE_PTHREAD_ONCE_INIT;
    struct once_worker first;
    struct once_worker retry[ONCE_RETRY_WAITERS];
    pte_pthread_t first_thread;
    pte_pthread_t retry_threads[ONCE_RETRY_WAITERS];
    void *result = NULL;
    int index;

    reset_once_context(ONCE_MODE_EXIT_FIRST);
    once_worker_init(&first, &control, once_test_initializer);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &first_thread, NULL, once_worker_start, &first),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(first_thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)0x51A7U);
    PTE_EXPECT_EQ(__atomic_load_n(&control.state, __ATOMIC_ACQUIRE), 0);
    PTE_EXPECT_EQ(__atomic_load_n(&control.done, __ATOMIC_ACQUIRE), 0);
    PTE_EXPECT_EQ(pte_once_waiter_count(&control), 0U);

    for (index = 0; index < ONCE_RETRY_WAITERS; ++index) {
        once_worker_init(&retry[index], &control, once_test_initializer);
        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &retry_threads[index], NULL, once_worker_start,
                          &retry[index]),
                      0);
    }
    for (index = 0; index < ONCE_RETRY_WAITERS; ++index) {
        PTE_EXPECT_EQ(PTE_API(pthread_join)(retry_threads[index], NULL), 0);
        PTE_EXPECT_EQ(retry[index].result, 0);
    }
    PTE_EXPECT_EQ(atomic_load_explicit(&once_attempts, memory_order_acquire),
                  2);
    PTE_EXPECT_EQ(atomic_load_explicit(&once_successes, memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(__atomic_load_n(&control.state, __ATOMIC_ACQUIRE), 2);
    PTE_EXPECT_EQ(__atomic_load_n(&control.done, __ATOMIC_ACQUIRE), 1);
    return 0;
}

static int once_retries_after_initializer_cancellation(void)
{
    pte_pthread_once_t control = PTE_PTHREAD_ONCE_INIT;
    struct once_worker initializer;
    struct once_worker waiters[ONCE_RETRY_WAITERS];
    pte_pthread_t initializer_thread;
    pte_pthread_t waiter_threads[ONCE_RETRY_WAITERS];
    void *result = NULL;
    int index;

    reset_once_context(ONCE_MODE_CANCEL_FIRST);
    once_worker_init(&initializer, &control, once_test_initializer);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &initializer_thread, NULL, once_worker_start,
                      &initializer),
                  0);
    PTE_EXPECT_EQ(wait_for_atomic(&once_initializer_ready, 1), 0);
    for (index = 0; index < ONCE_RETRY_WAITERS; ++index) {
        once_worker_init(&waiters[index], &control, once_test_initializer);
        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &waiter_threads[index], NULL, once_worker_start,
                          &waiters[index]),
                      0);
    }
    PTE_EXPECT_EQ(wait_for_once_count(&control, ONCE_RETRY_WAITERS), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(initializer_thread), 0);
    atomic_store_explicit(&once_initializer_gate, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(initializer_thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    for (index = 0; index < ONCE_RETRY_WAITERS; ++index) {
        PTE_EXPECT_EQ(PTE_API(pthread_join)(waiter_threads[index], NULL), 0);
        PTE_EXPECT_EQ(waiters[index].result, 0);
    }
    PTE_EXPECT_EQ(atomic_load_explicit(&once_attempts, memory_order_acquire),
                  2);
    PTE_EXPECT_EQ(atomic_load_explicit(&once_successes, memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(__atomic_load_n(&control.state, __ATOMIC_ACQUIRE), 2);
    PTE_EXPECT_EQ(__atomic_load_n(&control.done, __ATOMIC_ACQUIRE), 1);
    PTE_EXPECT_EQ(pte_once_waiter_count(&control), 0U);
    return 0;
}

static int once_wait_is_not_a_cancellation_point(void)
{
    pte_pthread_once_t control = PTE_PTHREAD_ONCE_INIT;
    struct once_worker initializer;
    struct once_worker waiter;
    pte_pthread_t initializer_thread;
    pte_pthread_t waiter_thread;
    void *result = NULL;

    reset_once_context(ONCE_MODE_BLOCK_SUCCESS);
    once_worker_init(&initializer, &control, once_test_initializer);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &initializer_thread, NULL, once_worker_start,
                      &initializer),
                  0);
    PTE_EXPECT_EQ(wait_for_atomic(&once_initializer_ready, 1), 0);
    once_worker_init(&waiter, &control, once_test_initializer);
    waiter.test_cancel_after_return = 1;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &waiter_thread, NULL, once_worker_start, &waiter),
                  0);
    PTE_EXPECT_EQ(wait_for_once_count(&control, 1U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(waiter_thread), 0);
    atomic_store_explicit(&once_initializer_gate, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(initializer_thread, NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(waiter_thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(waiter.result, 0);
    PTE_EXPECT_EQ(atomic_load_explicit(&waiter.returned,
                                      memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(atomic_load_explicit(&waiter.after_cancel,
                                      memory_order_acquire),
                  0);
    PTE_EXPECT_EQ(atomic_load_explicit(&once_successes,
                                      memory_order_acquire),
                  1);
    return 0;
}

static int once_retries_transient_wake_failure(void)
{
    pte_pthread_once_t control = PTE_PTHREAD_ONCE_INIT;
    struct once_worker initializer;
    struct once_worker waiter;
    pte_pthread_t initializer_thread;
    pte_pthread_t waiter_thread;

    reset_once_context(ONCE_MODE_BLOCK_SUCCESS);
    once_worker_init(&initializer, &control, once_test_initializer);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &initializer_thread, NULL, once_worker_start,
                      &initializer),
                  0);
    PTE_EXPECT_EQ(wait_for_atomic(&once_initializer_ready, 1), 0);
    once_worker_init(&waiter, &control, once_test_initializer);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &waiter_thread, NULL, once_worker_start, &waiter),
                  0);
    PTE_EXPECT_EQ(wait_for_once_count(&control, 1U), 0);
    PTE_EXPECT_EQ(pte_host_wait_for_sleepers(1), 0);
    pte_host_fail_next_event_set(PTE_OS_ERROR_GENERIC);
    atomic_store_explicit(&once_initializer_gate, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(initializer_thread, NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(waiter_thread, NULL), 0);
    PTE_EXPECT_EQ(pte_host_event_set_failure_is_armed(), 0);
    PTE_EXPECT_EQ(initializer.result, 0);
    PTE_EXPECT_EQ(waiter.result, 0);
    PTE_EXPECT_EQ(atomic_load_explicit(&once_successes,
                                      memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(__atomic_load_n(&control.state, __ATOMIC_ACQUIRE), 2);
    PTE_EXPECT_EQ(pte_once_waiter_count(&control), 0U);
    return 0;
}

static int once_independent_controls(void)
{
    pte_pthread_once_t first = PTE_PTHREAD_ONCE_INIT;
    pte_pthread_once_t second = PTE_PTHREAD_ONCE_INIT;
    struct once_worker first_worker;
    struct once_worker second_workers[ONCE_RETRY_WAITERS];
    pte_pthread_t first_thread;
    pte_pthread_t second_threads[ONCE_RETRY_WAITERS];
    int index;

    atomic_store_explicit(&once_a_ready, 0, memory_order_release);
    atomic_store_explicit(&once_a_gate, 0, memory_order_release);
    atomic_store_explicit(&once_a_count, 0, memory_order_release);
    atomic_store_explicit(&once_b_count, 0, memory_order_release);
    once_worker_init(&first_worker, &first, once_a_initializer);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &first_thread, NULL, once_worker_start,
                      &first_worker),
                  0);
    PTE_EXPECT_EQ(wait_for_atomic(&once_a_ready, 1), 0);
    for (index = 0; index < ONCE_RETRY_WAITERS; ++index) {
        once_worker_init(&second_workers[index], &second,
                         once_b_initializer);
        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &second_threads[index], NULL, once_worker_start,
                          &second_workers[index]),
                      0);
    }
    for (index = 0; index < ONCE_RETRY_WAITERS; ++index) {
        PTE_EXPECT_EQ(PTE_API(pthread_join)(second_threads[index], NULL), 0);
        PTE_EXPECT_EQ(second_workers[index].result, 0);
    }
    PTE_EXPECT_EQ(atomic_load_explicit(&once_b_count,
                                      memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(atomic_load_explicit(&once_a_count,
                                      memory_order_acquire),
                  0);
    PTE_EXPECT_EQ(__atomic_load_n(&second.state, __ATOMIC_ACQUIRE), 2);
    PTE_EXPECT_EQ(__atomic_load_n(&first.state, __ATOMIC_ACQUIRE), 1);
    atomic_store_explicit(&once_a_gate, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(first_thread, NULL), 0);
    PTE_EXPECT_EQ(first_worker.result, 0);
    PTE_EXPECT_EQ(atomic_load_explicit(&once_a_count,
                                      memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(__atomic_load_n(&first.state, __ATOMIC_ACQUIRE), 2);
    return 0;
}

static int once_argument_validation(void)
{
    pte_pthread_once_t control = PTE_PTHREAD_ONCE_INIT;
    pte_pthread_once_t invalid = PTE_PTHREAD_ONCE_INIT;

    PTE_EXPECT_EQ(PTE_API(pthread_once)(NULL, once_test_initializer), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_once)(&control, NULL), EINVAL);
    invalid.state = 99;
    PTE_EXPECT_EQ(PTE_API(pthread_once)(&invalid, once_test_initializer),
                  EINVAL);
    return 0;
}

int test_once_suite(void)
{
    int result = once_argument_validation();

    if (result != 0)
        return result;
    result = once_concurrent_and_repeated_calls();
    if (result != 0)
        return result;
    result = once_retries_after_initializer_exit();
    if (result != 0)
        return result;
    result = once_retries_after_initializer_cancellation();
    if (result != 0)
        return result;
    result = once_retries_transient_wake_failure();
    if (result != 0)
        return result;
    result = once_wait_is_not_a_cancellation_point();
    if (result != 0)
        return result;
    return once_independent_controls();
}
