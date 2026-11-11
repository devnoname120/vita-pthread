#include "pte_api.h"
#include "pte_backend.h"
#include "pte_internal.h"

#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

enum {
    STRESS_LIFECYCLE_CYCLES = 50000,
    STRESS_LIFECYCLE_BATCH = 64,
    STRESS_COND_RACES = 100000,
    STRESS_COND_WORKERS = 8,
    STRESS_SEM_RACES = 100000,
    STRESS_SEM_WORKERS = 8,
    STRESS_ONCE_RETRIES = 10000,
    STRESS_BARRIER_GENERATIONS = 10000,
    STRESS_BARRIER_WORKERS = 8,
    STRESS_RWLOCK_READERS = 8,
    STRESS_REGISTRY_REUSES = 20000,
    STRESS_STALE_RING = 64,
    STRESS_WORKER_STARTING = 0,
    STRESS_WORKER_WAITING = 1,
    STRESS_WORKER_ACTIVE = 2,
    STRESS_WORKER_STOPPED = 3
};

struct stress_watchdog {
    const char *name;
    uint64_t seed;
    unsigned int timeout_seconds;
    atomic_int finished;
    atomic_uint_fast64_t progress;
    pthread_t thread;
};

struct stress_case {
    const char *name;
    uint64_t seed;
    uint64_t random_state;
    struct stress_watchdog *watchdog;
};

typedef int (*stress_case_fn)(struct stress_case *test_case);

static uint64_t stress_clock_ms(void)
{
    struct timespec value;

    if (clock_gettime(CLOCK_MONOTONIC, &value) != 0)
        return 0U;
    return (uint64_t)value.tv_sec * UINT64_C(1000) +
           (uint64_t)value.tv_nsec / UINT64_C(1000000);
}

static void *stress_watchdog_start_routine(void *value)
{
    struct stress_watchdog *watchdog = value;
    struct timespec delay = {0, 50000000L};
    uint64_t start = stress_clock_ms();
    uint64_t timeout_ms =
        (uint64_t)watchdog->timeout_seconds * UINT64_C(1000);

    for (;;) {
        uint64_t now;

        if (atomic_load_explicit(&watchdog->finished,
                                 memory_order_acquire) != 0)
            return NULL;
        (void)nanosleep(&delay, NULL);
        now = stress_clock_ms();
        if (now != 0U && start != 0U && now - start >= timeout_ms) {
            (void)fprintf(stderr,
                          "stress watchdog: case=%s seed=0x%016" PRIx64
                          " progress=%" PRIuFAST64 " timeout=%u\n",
                          watchdog->name, watchdog->seed,
                          atomic_load_explicit(&watchdog->progress,
                                               memory_order_acquire),
                          watchdog->timeout_seconds);
            (void)fflush(stderr);
            _Exit(124);
        }
    }
}

static int stress_watchdog_start(struct stress_watchdog *watchdog,
                                 const char *name, uint64_t seed,
                                 unsigned int timeout_seconds)
{
    watchdog->name = name;
    watchdog->seed = seed;
    watchdog->timeout_seconds = timeout_seconds;
    atomic_init(&watchdog->finished, 0);
    atomic_init(&watchdog->progress, 0U);
    return pthread_create(&watchdog->thread, NULL,
                          stress_watchdog_start_routine, watchdog);
}

static int stress_watchdog_stop(struct stress_watchdog *watchdog)
{
    atomic_store_explicit(&watchdog->finished, 1, memory_order_release);
    return pthread_join(watchdog->thread, NULL);
}

static void stress_progress(struct stress_case *test_case,
                            uint64_t progress)
{
    atomic_store_explicit(&test_case->watchdog->progress, progress,
                          memory_order_release);
}

static int stress_fail(struct stress_case *test_case, int line,
                       const char *expression, long long actual,
                       long long expected)
{
    (void)fprintf(stderr,
                  "stress failure: case=%s seed=0x%016" PRIx64
                  " progress=%" PRIuFAST64 " line=%d %s=%lld expected=%lld\n",
                  test_case->name, test_case->seed,
                  atomic_load_explicit(&test_case->watchdog->progress,
                                       memory_order_acquire),
                  line, expression, actual, expected);
    return EIO;
}

#define STRESS_EXPECT_EQ(test_case, actual, expected)                         \
    do {                                                                      \
        long long stress_actual_ = (long long)(actual);                       \
        long long stress_expected_ = (long long)(expected);                   \
        if (stress_actual_ != stress_expected_)                               \
            return stress_fail((test_case), __LINE__, #actual,                \
                               stress_actual_, stress_expected_);             \
    } while (0)

#define STRESS_EXPECT_TRUE(test_case, expression)                             \
    do {                                                                      \
        if (!(expression))                                                    \
            return stress_fail((test_case), __LINE__, #expression, 0, 1);    \
    } while (0)

static uint64_t stress_random_next(struct stress_case *test_case)
{
    uint64_t value = test_case->random_state;

    value ^= value << 13U;
    value ^= value >> 7U;
    value ^= value << 17U;
    test_case->random_state = value;
    return value;
}

static int stress_schedule_yields(uint64_t schedule)
{
    unsigned int count = (unsigned int)(schedule & UINT64_C(3));

    while (count-- != 0U) {
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return 0;
}

static int stress_deadline_after(uint64_t delta_us, uint64_t *deadline)
{
    pte_os_time_us_t now;
    int result;

    if (deadline == NULL)
        return EINVAL;
    result = pte_os_clock_get(PTE_OS_CLOCK_MONOTONIC, &now);
    if (result != PTE_OS_OK)
        return EIO;
    if (now > UINT64_MAX - delta_us)
        return EOVERFLOW;
    *deadline = now + delta_us;
    return 0;
}

static int stress_deadline_expired(uint64_t deadline)
{
    pte_os_time_us_t now;

    if (pte_os_clock_get(PTE_OS_CLOCK_MONOTONIC, &now) != PTE_OS_OK)
        return 1;
    return now >= deadline;
}

static int stress_wait_atomic_int(struct stress_case *test_case,
                                  atomic_int *value, int expected,
                                  uint64_t timeout_us)
{
    uint64_t deadline;
    int result = stress_deadline_after(timeout_us, &deadline);

    if (result != 0)
        return result;
    for (;;) {
        if (atomic_load_explicit(value, memory_order_acquire) == expected)
            return 0;
        if (stress_deadline_expired(deadline) != 0)
            return ETIMEDOUT;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
        stress_progress(test_case,
                        atomic_load_explicit(&test_case->watchdog->progress,
                                             memory_order_relaxed));
    }
}

static int stress_wait_atomic_uint(struct stress_case *test_case,
                                   atomic_uint *value, unsigned int expected,
                                   uint64_t timeout_us)
{
    uint64_t deadline;
    int result = stress_deadline_after(timeout_us, &deadline);

    if (result != 0)
        return result;
    for (;;) {
        if (atomic_load_explicit(value, memory_order_acquire) == expected)
            return 0;
        if (stress_deadline_expired(deadline) != 0)
            return ETIMEDOUT;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
        stress_progress(test_case,
                        atomic_load_explicit(&test_case->watchdog->progress,
                                             memory_order_relaxed));
    }
}

static int stress_wait_atomic_uint_at_least(
    struct stress_case *test_case, atomic_uint *value, unsigned int expected,
    uint64_t timeout_us)
{
    uint64_t deadline;
    int result = stress_deadline_after(timeout_us, &deadline);

    if (result != 0)
        return result;
    for (;;) {
        if (atomic_load_explicit(value, memory_order_acquire) >= expected)
            return 0;
        if (stress_deadline_expired(deadline) != 0)
            return ETIMEDOUT;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
        stress_progress(test_case,
                        atomic_load_explicit(&test_case->watchdog->progress,
                                             memory_order_relaxed));
    }
}

static int stress_wait_live_count(struct stress_case *test_case,
                                  size_t expected, uint64_t timeout_us)
{
    uint64_t deadline;
    int result = stress_deadline_after(timeout_us, &deadline);

    if (result != 0)
        return result;
    for (;;) {
        size_t live = pte_registry_live_count();

        if (live == expected)
            return 0;
        if (live < expected)
            return EIO;
        if (stress_deadline_expired(deadline) != 0)
            return ETIMEDOUT;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
        stress_progress(test_case,
                        atomic_load_explicit(&test_case->watchdog->progress,
                                             memory_order_relaxed));
    }
}

static void stress_record_error(atomic_int *error, int result)
{
    int expected = 0;

    (void)atomic_compare_exchange_strong_explicit(
        error, &expected, result, memory_order_acq_rel,
        memory_order_acquire);
}

struct lifecycle_worker {
    atomic_int *completed;
    uintptr_t result;
};

static void *stress_lifecycle_worker(void *value)
{
    struct lifecycle_worker *worker = value;
    uintptr_t result = worker->result;

    atomic_fetch_add_explicit(worker->completed, 1, memory_order_release);
    return (void *)result;
}

static int stress_lifecycle(struct stress_case *test_case)
{
    pte_pthread_attr_t detached_attr;
    size_t live_before;
    unsigned int completed_cycles = 0U;

    STRESS_EXPECT_TRUE(test_case, PTE_API(pthread_self)() != 0U);
    live_before = pte_registry_live_count();
    STRESS_EXPECT_TRUE(test_case, live_before != 0U);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_attr_init)(&detached_attr), 0);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_attr_setdetachstate)(
                         &detached_attr, PTE_PTHREAD_CREATE_DETACHED),
                     0);
    while (completed_cycles < STRESS_LIFECYCLE_CYCLES) {
        struct lifecycle_worker workers[STRESS_LIFECYCLE_BATCH];
        pte_pthread_t threads[STRESS_LIFECYCLE_BATCH];
        unsigned int modes[STRESS_LIFECYCLE_BATCH];
        atomic_int completed;
        unsigned int remaining =
            (unsigned int)STRESS_LIFECYCLE_CYCLES - completed_cycles;
        unsigned int count = remaining < STRESS_LIFECYCLE_BATCH
                                 ? remaining
                                 : STRESS_LIFECYCLE_BATCH;
        unsigned int index;

        atomic_init(&completed, 0);
        for (index = 0U; index < count; ++index) {
            pte_pthread_attr_t *attr = NULL;
            uint64_t random = stress_random_next(test_case);

            modes[index] = (unsigned int)(random % UINT64_C(3));
            workers[index].completed = &completed;
            workers[index].result =
                (uintptr_t)(completed_cycles + index + 1U);
            if (modes[index] == 2U)
                attr = &detached_attr;
            STRESS_EXPECT_EQ(test_case,
                             PTE_API(pthread_create)(
                                 &threads[index], attr,
                                 stress_lifecycle_worker, &workers[index]),
                             0);
            if (modes[index] == 1U)
                STRESS_EXPECT_EQ(test_case,
                                 PTE_API(pthread_detach)(threads[index]), 0);
            STRESS_EXPECT_EQ(test_case,
                             stress_schedule_yields(random >> 8U), 0);
        }
        for (index = 0U; index < count; ++index) {
            if (modes[index] == 0U) {
                void *result = NULL;

                STRESS_EXPECT_EQ(test_case,
                                 PTE_API(pthread_join)(threads[index],
                                                       &result),
                                 0);
                STRESS_EXPECT_EQ(test_case, (uintptr_t)result,
                                 workers[index].result);
            }
        }
        STRESS_EXPECT_EQ(test_case,
                         stress_wait_atomic_int(test_case, &completed,
                                                (int)count,
                                                UINT64_C(10000000)),
                         0);
        completed_cycles += count;
        stress_progress(test_case, completed_cycles);
    }
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_attr_destroy)(&detached_attr), 0);
    STRESS_EXPECT_EQ(test_case,
                     stress_wait_live_count(test_case, live_before,
                                            UINT64_C(30000000)),
                     0);
    return 0;
}

struct condition_context;

struct condition_worker {
    struct condition_context *context;
    atomic_int state;
};

struct condition_context {
    pte_pthread_mutex_t mutex;
    pte_pthread_cond_t condition;
    int permits;
    atomic_int stop;
    atomic_uint consumed;
    atomic_int error;
    struct condition_worker workers[STRESS_COND_WORKERS];
    pte_pthread_t threads[STRESS_COND_WORKERS];
};

static void stress_unlock_mutex(void *value)
{
    pte_pthread_mutex_t *mutex = value;

    (void)PTE_API(pthread_mutex_unlock)(mutex);
}

static void *stress_condition_worker(void *value)
{
    struct condition_worker *worker = value;
    struct condition_context *context = worker->context;

    for (;;) {
        pte_cleanup_t cleanup;
        int result = PTE_API(pthread_mutex_lock)(&context->mutex);

        if (result != 0) {
            stress_record_error(&context->error, result);
            return (void *)(intptr_t)result;
        }
        pte_push_cleanup(&cleanup, stress_unlock_mutex, &context->mutex);
        atomic_store_explicit(&worker->state, STRESS_WORKER_WAITING,
                              memory_order_release);
        while (context->permits == 0 &&
               atomic_load_explicit(&context->stop,
                                    memory_order_acquire) == 0 &&
               result == 0) {
            result = PTE_API(pthread_cond_wait)(
                &context->condition, &context->mutex);
        }
        atomic_store_explicit(&worker->state, STRESS_WORKER_ACTIVE,
                              memory_order_release);
        if (result == 0 &&
            atomic_load_explicit(&context->stop,
                                 memory_order_acquire) == 0) {
            if (context->permits <= 0) {
                result = EIO;
            } else {
                --context->permits;
                atomic_fetch_add_explicit(&context->consumed, 1U,
                                          memory_order_release);
            }
        }
        (void)pte_pop_cleanup(1);
        if (result != 0) {
            stress_record_error(&context->error, result);
            return (void *)(intptr_t)result;
        }
        if (atomic_load_explicit(&context->stop,
                                 memory_order_acquire) != 0) {
            atomic_store_explicit(&worker->state, STRESS_WORKER_STOPPED,
                                  memory_order_release);
            return NULL;
        }
    }
}

static int stress_condition_start_worker(struct condition_context *context,
                                         unsigned int index)
{
    context->workers[index].context = context;
    atomic_store_explicit(&context->workers[index].state,
                          STRESS_WORKER_STARTING, memory_order_release);
    return PTE_API(pthread_create)(&context->threads[index], NULL,
                                   stress_condition_worker,
                                   &context->workers[index]);
}

static int stress_condition(struct stress_case *test_case)
{
    struct condition_context context;
    unsigned int signals = 0U;
    unsigned int operation;
    unsigned int index;

    context.mutex = NULL;
    context.condition = NULL;
    context.permits = 0;
    atomic_init(&context.stop, 0);
    atomic_init(&context.consumed, 0U);
    atomic_init(&context.error, 0);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_mutex_init)(&context.mutex, NULL), 0);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_cond_init)(&context.condition, NULL), 0);
    for (index = 0U; index < STRESS_COND_WORKERS; ++index) {
        atomic_init(&context.workers[index].state,
                    STRESS_WORKER_STARTING);
        STRESS_EXPECT_EQ(test_case,
                         stress_condition_start_worker(&context, index), 0);
    }

    for (operation = 0U; operation < STRESS_COND_RACES; ++operation) {
        uint64_t random = stress_random_next(test_case);

        if ((random & UINT64_C(0xff)) == 0U) {
            void *result = NULL;

            index = (unsigned int)((random >> 8U) %
                                   STRESS_COND_WORKERS);
            STRESS_EXPECT_EQ(test_case,
                             stress_wait_atomic_int(
                                 test_case,
                                 &context.workers[index].state,
                                 STRESS_WORKER_WAITING,
                                 UINT64_C(10000000)),
                             0);
            STRESS_EXPECT_EQ(test_case,
                             PTE_API(pthread_cancel)(
                                 context.threads[index]),
                             0);
            STRESS_EXPECT_EQ(test_case,
                             PTE_API(pthread_join)(
                                 context.threads[index], &result),
                             0);
            STRESS_EXPECT_EQ(test_case, (uintptr_t)result,
                             (uintptr_t)PTE_PTHREAD_CANCELED);
            STRESS_EXPECT_EQ(test_case,
                             stress_condition_start_worker(&context, index),
                             0);
        } else {
            STRESS_EXPECT_EQ(test_case,
                             PTE_API(pthread_mutex_lock)(&context.mutex), 0);
            ++context.permits;
            STRESS_EXPECT_EQ(test_case,
                             PTE_API(pthread_cond_signal)(
                                 &context.condition),
                             0);
            STRESS_EXPECT_EQ(test_case,
                             PTE_API(pthread_mutex_unlock)(&context.mutex),
                             0);
            ++signals;
        }
        STRESS_EXPECT_EQ(test_case,
                         stress_schedule_yields(random >> 32U), 0);
        if ((operation & 0xffU) == 0U)
            STRESS_EXPECT_EQ(test_case,
                             atomic_load_explicit(&context.error,
                                                  memory_order_acquire),
                             0);
        stress_progress(test_case, operation + 1U);
    }

    STRESS_EXPECT_EQ(test_case,
                     stress_wait_atomic_uint(test_case, &context.consumed,
                                             signals,
                                             UINT64_C(30000000)),
                     0);
    atomic_store_explicit(&context.stop, 1, memory_order_release);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_mutex_lock)(&context.mutex), 0);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_cond_broadcast)(&context.condition), 0);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_mutex_unlock)(&context.mutex), 0);
    for (index = 0U; index < STRESS_COND_WORKERS; ++index) {
        void *result = NULL;

        STRESS_EXPECT_EQ(test_case,
                         PTE_API(pthread_join)(context.threads[index],
                                               &result),
                         0);
        STRESS_EXPECT_EQ(test_case, (intptr_t)result, 0);
    }
    STRESS_EXPECT_EQ(test_case,
                     atomic_load_explicit(&context.error,
                                          memory_order_acquire),
                     0);
    STRESS_EXPECT_EQ(test_case, context.permits, 0);
    STRESS_EXPECT_EQ(test_case,
                     atomic_load_explicit(&context.consumed,
                                          memory_order_acquire),
                     signals);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_cond_destroy)(&context.condition), 0);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_mutex_destroy)(&context.mutex), 0);
    return 0;
}

struct semaphore_context;

struct semaphore_worker {
    struct semaphore_context *context;
    atomic_int state;
};

struct semaphore_context {
    pte_sem_t semaphore;
    atomic_int stop;
    atomic_uint acquired;
    atomic_int error;
    struct semaphore_worker workers[STRESS_SEM_WORKERS];
    pte_pthread_t threads[STRESS_SEM_WORKERS];
};

static void *stress_semaphore_worker(void *value)
{
    struct semaphore_worker *worker = value;
    struct semaphore_context *context = worker->context;

    for (;;) {
        int result;

        atomic_store_explicit(&worker->state, STRESS_WORKER_WAITING,
                              memory_order_release);
        result = PTE_API(sem_wait)(&context->semaphore);
        atomic_store_explicit(&worker->state, STRESS_WORKER_ACTIVE,
                              memory_order_release);
        if (result != 0) {
            result = errno == 0 ? EIO : errno;
            stress_record_error(&context->error, result);
            return (void *)(intptr_t)result;
        }
        if (atomic_load_explicit(&context->stop,
                                 memory_order_acquire) != 0) {
            atomic_store_explicit(&worker->state, STRESS_WORKER_STOPPED,
                                  memory_order_release);
            return NULL;
        }
        atomic_fetch_add_explicit(&context->acquired, 1U,
                                  memory_order_release);
    }
}

static int stress_semaphore_start_worker(struct semaphore_context *context,
                                         unsigned int index)
{
    context->workers[index].context = context;
    atomic_store_explicit(&context->workers[index].state,
                          STRESS_WORKER_STARTING, memory_order_release);
    return PTE_API(pthread_create)(&context->threads[index], NULL,
                                   stress_semaphore_worker,
                                   &context->workers[index]);
}

static int stress_semaphore(struct stress_case *test_case)
{
    struct semaphore_context context;
    unsigned int posts = 0U;
    unsigned int operation;
    unsigned int index;
    int value = -1;

    context.semaphore = NULL;
    atomic_init(&context.stop, 0);
    atomic_init(&context.acquired, 0U);
    atomic_init(&context.error, 0);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(sem_init)(&context.semaphore, 0, 0U), 0);
    for (index = 0U; index < STRESS_SEM_WORKERS; ++index) {
        atomic_init(&context.workers[index].state,
                    STRESS_WORKER_STARTING);
        STRESS_EXPECT_EQ(test_case,
                         stress_semaphore_start_worker(&context, index), 0);
    }

    for (operation = 0U; operation < STRESS_SEM_RACES; ++operation) {
        uint64_t random = stress_random_next(test_case);

        if ((random & UINT64_C(0xff)) == 0U) {
            void *result = NULL;

            index = (unsigned int)((random >> 8U) %
                                   STRESS_SEM_WORKERS);
            STRESS_EXPECT_EQ(test_case,
                             stress_wait_atomic_int(
                                 test_case,
                                 &context.workers[index].state,
                                 STRESS_WORKER_WAITING,
                                 UINT64_C(10000000)),
                             0);
            STRESS_EXPECT_EQ(test_case,
                             PTE_API(pthread_cancel)(
                                 context.threads[index]),
                             0);
            STRESS_EXPECT_EQ(test_case,
                             PTE_API(pthread_join)(
                                 context.threads[index], &result),
                             0);
            STRESS_EXPECT_EQ(test_case, (uintptr_t)result,
                             (uintptr_t)PTE_PTHREAD_CANCELED);
            STRESS_EXPECT_EQ(test_case,
                             stress_semaphore_start_worker(&context, index),
                             0);
        } else {
            STRESS_EXPECT_EQ(test_case,
                             PTE_API(sem_post)(&context.semaphore), 0);
            ++posts;
        }
        STRESS_EXPECT_EQ(test_case,
                         stress_schedule_yields(random >> 32U), 0);
        if ((operation & 0xffU) == 0U)
            STRESS_EXPECT_EQ(test_case,
                             atomic_load_explicit(&context.error,
                                                  memory_order_acquire),
                             0);
        stress_progress(test_case, operation + 1U);
    }

    STRESS_EXPECT_EQ(test_case,
                     stress_wait_atomic_uint(test_case, &context.acquired,
                                             posts,
                                             UINT64_C(30000000)),
                     0);
    atomic_store_explicit(&context.stop, 1, memory_order_release);
    for (index = 0U; index < STRESS_SEM_WORKERS; ++index)
        STRESS_EXPECT_EQ(test_case,
                         PTE_API(sem_post)(&context.semaphore), 0);
    for (index = 0U; index < STRESS_SEM_WORKERS; ++index) {
        void *result = NULL;

        STRESS_EXPECT_EQ(test_case,
                         PTE_API(pthread_join)(context.threads[index],
                                               &result),
                         0);
        STRESS_EXPECT_EQ(test_case, (intptr_t)result, 0);
    }
    STRESS_EXPECT_EQ(test_case,
                     atomic_load_explicit(&context.error,
                                          memory_order_acquire),
                     0);
    STRESS_EXPECT_EQ(test_case,
                     atomic_load_explicit(&context.acquired,
                                          memory_order_acquire),
                     posts);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(sem_getvalue)(&context.semaphore, &value), 0);
    STRESS_EXPECT_EQ(test_case, value, 0);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(sem_destroy)(&context.semaphore), 0);
    return 0;
}

enum stress_once_mode {
    STRESS_ONCE_SUCCESS,
    STRESS_ONCE_EXIT,
    STRESS_ONCE_CANCEL
};

struct once_worker {
    pte_pthread_once_t *control;
    int result;
};

static atomic_int stress_once_mode_value;
static atomic_int stress_once_attempts;
static atomic_int stress_once_successes;
static atomic_int stress_once_ready;
static atomic_int stress_once_gate;

static void stress_once_initializer(void)
{
    int mode = atomic_load_explicit(&stress_once_mode_value,
                                    memory_order_acquire);

    atomic_fetch_add_explicit(&stress_once_attempts, 1,
                              memory_order_acq_rel);
    if (mode == STRESS_ONCE_EXIT)
        PTE_API(pthread_exit)((void *)(uintptr_t)0x51A7U);
    if (mode == STRESS_ONCE_CANCEL) {
        atomic_store_explicit(&stress_once_ready, 1,
                              memory_order_release);
        while (atomic_load_explicit(&stress_once_gate,
                                    memory_order_acquire) == 0)
            (void)pte_os_yield();
        PTE_API(pthread_testcancel)();
    }
    atomic_fetch_add_explicit(&stress_once_successes, 1,
                              memory_order_acq_rel);
}

static void *stress_once_worker(void *value)
{
    struct once_worker *worker = value;

    worker->result = PTE_API(pthread_once)(worker->control,
                                           stress_once_initializer);
    return (void *)(intptr_t)worker->result;
}

static int stress_once(struct stress_case *test_case)
{
    unsigned int round;

    for (round = 0U; round < STRESS_ONCE_RETRIES; ++round) {
        pte_pthread_once_t control = PTE_PTHREAD_ONCE_INIT;
        struct once_worker worker = {&control, -1};
        pte_pthread_t thread;
        void *result = NULL;
        uint64_t random = stress_random_next(test_case);
        int cancel = (random & UINT64_C(0x0f)) == 0U;

        atomic_store_explicit(&stress_once_mode_value,
                              cancel != 0 ? STRESS_ONCE_CANCEL
                                          : STRESS_ONCE_EXIT,
                              memory_order_release);
        atomic_store_explicit(&stress_once_attempts, 0,
                              memory_order_release);
        atomic_store_explicit(&stress_once_successes, 0,
                              memory_order_release);
        atomic_store_explicit(&stress_once_ready, 0,
                              memory_order_release);
        atomic_store_explicit(&stress_once_gate, 0,
                              memory_order_release);
        STRESS_EXPECT_EQ(test_case,
                         PTE_API(pthread_create)(
                             &thread, NULL, stress_once_worker, &worker),
                         0);
        STRESS_EXPECT_EQ(test_case,
                         stress_schedule_yields(random >> 8U), 0);
        if (cancel != 0) {
            STRESS_EXPECT_EQ(test_case,
                             stress_wait_atomic_int(
                                 test_case, &stress_once_ready, 1,
                                 UINT64_C(10000000)),
                             0);
            STRESS_EXPECT_EQ(test_case,
                             PTE_API(pthread_cancel)(thread), 0);
            atomic_store_explicit(&stress_once_gate, 1,
                                  memory_order_release);
        }
        STRESS_EXPECT_EQ(test_case,
                         PTE_API(pthread_join)(thread, &result), 0);
        if (cancel != 0) {
            STRESS_EXPECT_EQ(test_case, (uintptr_t)result,
                             (uintptr_t)PTE_PTHREAD_CANCELED);
        } else {
            STRESS_EXPECT_EQ(test_case, (uintptr_t)result,
                             (uintptr_t)0x51A7U);
        }
        STRESS_EXPECT_EQ(test_case,
                         __atomic_load_n(&control.state,
                                         __ATOMIC_ACQUIRE),
                         0);
        STRESS_EXPECT_EQ(test_case,
                         __atomic_load_n(&control.done,
                                         __ATOMIC_ACQUIRE),
                         0);
        atomic_store_explicit(&stress_once_mode_value,
                              STRESS_ONCE_SUCCESS,
                              memory_order_release);
        STRESS_EXPECT_EQ(test_case,
                         PTE_API(pthread_once)(&control,
                                              stress_once_initializer),
                         0);
        STRESS_EXPECT_EQ(test_case,
                         PTE_API(pthread_once)(&control,
                                              stress_once_initializer),
                         0);
        STRESS_EXPECT_EQ(test_case,
                         atomic_load_explicit(&stress_once_attempts,
                                              memory_order_acquire),
                         2);
        STRESS_EXPECT_EQ(test_case,
                         atomic_load_explicit(&stress_once_successes,
                                              memory_order_acquire),
                         1);
        STRESS_EXPECT_EQ(test_case,
                         __atomic_load_n(&control.state,
                                         __ATOMIC_ACQUIRE),
                         2);
        STRESS_EXPECT_EQ(test_case,
                         __atomic_load_n(&control.done,
                                         __ATOMIC_ACQUIRE),
                         1);
        stress_progress(test_case, round + 1U);
    }
    return 0;
}

struct barrier_context {
    pte_pthread_barrier_t *barrier;
    atomic_uint *serial_count;
    atomic_int *error;
    struct stress_case *test_case;
    unsigned int worker_index;
};

static void *stress_barrier_worker(void *value)
{
    struct barrier_context *context = value;
    unsigned int generation;

    for (generation = 0U; generation < STRESS_BARRIER_GENERATIONS;
         ++generation) {
        uint64_t schedule =
            context->test_case->seed ^
            ((uint64_t)context->worker_index << 32U) ^
            ((uint64_t)generation * UINT64_C(0x9e3779b97f4a7c15));
        int result = stress_schedule_yields(schedule);

        if (result == 0)
            result = PTE_API(pthread_barrier_wait)(context->barrier);

        if (result == PTE_PTHREAD_BARRIER_SERIAL_THREAD) {
            unsigned int completed = atomic_fetch_add_explicit(
                                         context->serial_count, 1U,
                                         memory_order_acq_rel) +
                                     1U;

            stress_progress(context->test_case, completed);
        } else if (result != 0) {
            stress_record_error(context->error, result);
            return (void *)(intptr_t)result;
        }
    }
    return NULL;
}

static int stress_barrier(struct stress_case *test_case)
{
    pte_pthread_barrier_t barrier;
    struct barrier_context contexts[STRESS_BARRIER_WORKERS];
    pte_pthread_t threads[STRESS_BARRIER_WORKERS];
    atomic_uint serial_count;
    atomic_int error;
    unsigned int index;

    barrier = NULL;
    atomic_init(&serial_count, 0U);
    atomic_init(&error, 0);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_barrier_init)(
                         &barrier, NULL, STRESS_BARRIER_WORKERS),
                     0);
    for (index = 0U; index < STRESS_BARRIER_WORKERS; ++index) {
        contexts[index].barrier = &barrier;
        contexts[index].serial_count = &serial_count;
        contexts[index].error = &error;
        contexts[index].test_case = test_case;
        contexts[index].worker_index = index;
        STRESS_EXPECT_EQ(test_case,
                         PTE_API(pthread_create)(
                             &threads[index], NULL,
                             stress_barrier_worker, &contexts[index]),
                         0);
    }
    for (index = 0U; index < STRESS_BARRIER_WORKERS; ++index) {
        void *result = NULL;

        STRESS_EXPECT_EQ(test_case,
                         PTE_API(pthread_join)(threads[index], &result), 0);
        STRESS_EXPECT_EQ(test_case, (intptr_t)result, 0);
    }
    STRESS_EXPECT_EQ(test_case,
                     atomic_load_explicit(&error, memory_order_acquire), 0);
    STRESS_EXPECT_EQ(test_case,
                     atomic_load_explicit(&serial_count,
                                          memory_order_acquire),
                     STRESS_BARRIER_GENERATIONS);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_barrier_destroy)(&barrier), 0);
    return 0;
}

struct rwlock_context {
    pte_pthread_rwlock_t rwlock;
    atomic_int stop;
    atomic_uint readers_ready;
    atomic_uint read_operations;
    atomic_int writer_done;
    atomic_int error;
    int value;
    struct stress_case *test_case;
};

static void *stress_rwlock_reader(void *value)
{
    struct rwlock_context *context = value;

    atomic_fetch_add_explicit(&context->readers_ready, 1U,
                              memory_order_release);
    while (atomic_load_explicit(&context->stop,
                                memory_order_acquire) == 0) {
        int observed;
        int result = PTE_API(pthread_rwlock_rdlock)(&context->rwlock);

        if (result != 0) {
            stress_record_error(&context->error, result);
            return (void *)(intptr_t)result;
        }
        observed = context->value;
        (void)observed;
        result = PTE_API(pthread_rwlock_unlock)(&context->rwlock);
        if (result != 0) {
            stress_record_error(&context->error, result);
            return (void *)(intptr_t)result;
        }
        {
            unsigned int completed = atomic_fetch_add_explicit(
                                         &context->read_operations, 1U,
                                         memory_order_acq_rel) +
                                     1U;

            if ((completed & 0x3ffU) == 0U)
                stress_progress(context->test_case, completed);
        }
    }
    return NULL;
}

static void *stress_rwlock_writer(void *value)
{
    struct rwlock_context *context = value;
    int result = PTE_API(pthread_rwlock_wrlock)(&context->rwlock);

    if (result == 0) {
        ++context->value;
        result = PTE_API(pthread_rwlock_unlock)(&context->rwlock);
    }
    if (result != 0)
        stress_record_error(&context->error, result);
    atomic_store_explicit(&context->writer_done, 1,
                          memory_order_release);
    return (void *)(intptr_t)result;
}

static int stress_rwlock(struct stress_case *test_case)
{
    struct rwlock_context context;
    pte_pthread_t readers[STRESS_RWLOCK_READERS];
    pte_pthread_t writer;
    unsigned int index;

    context.rwlock = NULL;
    atomic_init(&context.stop, 0);
    atomic_init(&context.readers_ready, 0U);
    atomic_init(&context.read_operations, 0U);
    atomic_init(&context.writer_done, 0);
    atomic_init(&context.error, 0);
    context.value = 0;
    context.test_case = test_case;
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_rwlock_init)(&context.rwlock, NULL), 0);
    for (index = 0U; index < STRESS_RWLOCK_READERS; ++index)
        STRESS_EXPECT_EQ(test_case,
                         PTE_API(pthread_create)(
                             &readers[index], NULL,
                             stress_rwlock_reader, &context),
                         0);
    STRESS_EXPECT_EQ(test_case,
                     stress_wait_atomic_uint(
                         test_case, &context.readers_ready,
                         STRESS_RWLOCK_READERS, UINT64_C(10000000)),
                     0);
    STRESS_EXPECT_EQ(test_case,
                     stress_wait_atomic_uint_at_least(
                         test_case, &context.read_operations, 10000U,
                         UINT64_C(30000000)),
                     0);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_create)(
                         &writer, NULL, stress_rwlock_writer, &context),
                     0);
    STRESS_EXPECT_EQ(test_case,
                     stress_wait_atomic_int(
                         test_case, &context.writer_done, 1,
                         UINT64_C(10000000)),
                     0);
    atomic_store_explicit(&context.stop, 1, memory_order_release);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_join)(writer, NULL), 0);
    for (index = 0U; index < STRESS_RWLOCK_READERS; ++index)
        STRESS_EXPECT_EQ(test_case,
                         PTE_API(pthread_join)(readers[index], NULL), 0);
    STRESS_EXPECT_EQ(test_case,
                     atomic_load_explicit(&context.error,
                                          memory_order_acquire),
                     0);
    STRESS_EXPECT_EQ(test_case, context.value, 1);
    STRESS_EXPECT_TRUE(test_case,
                       atomic_load_explicit(&context.read_operations,
                                            memory_order_acquire) >= 10000U);
    STRESS_EXPECT_EQ(test_case,
                     PTE_API(pthread_rwlock_destroy)(&context.rwlock), 0);
    return 0;
}

static int stress_registry(struct stress_case *test_case)
{
    pte_pthread_t stale[STRESS_STALE_RING] = {0};
    size_t live_before = pte_registry_live_count();
    uint32_t expected_slot = UINT32_MAX;
    unsigned int iteration;

    for (iteration = 0U; iteration < STRESS_REGISTRY_REUSES; ++iteration) {
        struct pte_thread *record = pte_thread_record_create(
            (pte_os_uid_t)(100000U + iteration), 1);
        struct pte_thread *lookup = NULL;
        pte_pthread_t token = 0U;
        unsigned int index;
        uint32_t slot;

        STRESS_EXPECT_TRUE(test_case, record != NULL);
        STRESS_EXPECT_EQ(test_case,
                         pte_registry_publish(record, &token), 0);
        pte_thread_record_release(record);
        slot = token & UINT32_C(0x3ff);
        if (expected_slot == UINT32_MAX)
            expected_slot = slot;
        STRESS_EXPECT_EQ(test_case, slot, expected_slot);
        for (index = 0U; index < STRESS_STALE_RING; ++index) {
            if (stale[index] != 0U)
                STRESS_EXPECT_EQ(test_case,
                                 pte_registry_lookup(stale[index],
                                                     &lookup),
                                 ESRCH);
        }
        STRESS_EXPECT_EQ(test_case,
                         pte_registry_lookup(token, &lookup), 0);
        STRESS_EXPECT_TRUE(test_case, lookup != NULL);
        pte_thread_record_release(lookup);
        lookup = NULL;
        STRESS_EXPECT_EQ(test_case, pte_registry_reap_token(token), 0);
        STRESS_EXPECT_EQ(test_case,
                         pte_registry_lookup(token, &lookup), ESRCH);
        STRESS_EXPECT_EQ(test_case,
                         PTE_API(pthread_cancel)(token), ESRCH);
        stale[iteration % STRESS_STALE_RING] = token;
        stress_progress(test_case, iteration + 1U);
    }
    STRESS_EXPECT_EQ(test_case, pte_registry_live_count(), live_before);
    return 0;
}

static int stress_run_case(const char *name, uint64_t seed,
                           unsigned int timeout_seconds,
                           stress_case_fn run)
{
    struct stress_watchdog watchdog;
    struct stress_case test_case;
    int result;

    if (seed == 0U)
        seed = UINT64_C(0x9e3779b97f4a7c15);
    test_case.name = name;
    test_case.seed = seed;
    test_case.random_state = seed;
    test_case.watchdog = &watchdog;
    (void)fprintf(stderr, "stress start: case=%s seed=0x%016" PRIx64 "\n",
                  name, seed);
    result = stress_watchdog_start(&watchdog, name, seed, timeout_seconds);
    if (result != 0) {
        (void)fprintf(stderr,
                      "stress watchdog start failed: case=%s result=%d\n",
                      name, result);
        return result;
    }
    result = run(&test_case);
    {
        int stop_result = stress_watchdog_stop(&watchdog);

        if (result == 0 && stop_result != 0)
            result = stop_result;
    }
    if (result == 0) {
        (void)fprintf(stderr,
                      "stress pass: case=%s seed=0x%016" PRIx64
                      " progress=%" PRIuFAST64 "\n",
                      name, seed,
                      atomic_load_explicit(&watchdog.progress,
                                           memory_order_acquire));
    }
    return result;
}

static uint64_t stress_base_seed(void)
{
    const char *value = getenv("PTE_STRESS_SEED");
    char *end = NULL;
    unsigned long long parsed;

    if (value == NULL || *value == '\0')
        return UINT64_C(0x6a09e667f3bcc909);
    errno = 0;
    parsed = strtoull(value, &end, 0);
    if (errno != 0 || end == value || *end != '\0' || parsed == 0ULL) {
        (void)fprintf(stderr,
                      "invalid PTE_STRESS_SEED: %s\n", value);
        return 0U;
    }
    return (uint64_t)parsed;
}

int test_stress_suite(void)
{
    uint64_t base = stress_base_seed();
    int result;

    if (base == 0U)
        return EINVAL;
    result = stress_run_case(
        "lifecycle", base ^ UINT64_C(0x243f6a8885a308d3), 300U,
        stress_lifecycle);
    if (result != 0)
        return result;
    result = stress_run_case(
        "condition", base ^ UINT64_C(0x13198a2e03707344), 300U,
        stress_condition);
    if (result != 0)
        return result;
    result = stress_run_case(
        "semaphore", base ^ UINT64_C(0xa4093822299f31d0), 300U,
        stress_semaphore);
    if (result != 0)
        return result;
    result = stress_run_case(
        "once", base ^ UINT64_C(0x082efa98ec4e6c89), 300U,
        stress_once);
    if (result != 0)
        return result;
    result = stress_run_case(
        "barrier", base ^ UINT64_C(0x452821e638d01377), 180U,
        stress_barrier);
    if (result != 0)
        return result;
    result = stress_run_case(
        "rwlock", base ^ UINT64_C(0xbe5466cf34e90c6c), 60U,
        stress_rwlock);
    if (result != 0)
        return result;
    return stress_run_case(
        "registry", base ^ UINT64_C(0xc0ac29b7c97c50dd), 120U,
        stress_registry);
}
