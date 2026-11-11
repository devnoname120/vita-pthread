#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>

#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

enum {
    PTE_VITA_WAIT_SPINS = 2000000,
    PTE_VITA_WATCHDOG_STEPS = 600,
    PTE_VITA_WATCHDOG_DELAY_US = 100000,
    PTE_VITA_LIFECYCLE_ROUNDS = 64,
    PTE_VITA_ONCE_THREADS = 8,
    PTE_VITA_ONCE_ROUNDS = 100,
    PTE_VITA_BARRIER_THREADS = 4,
    PTE_VITA_BARRIER_ROUNDS = 100
};

static atomic_int pte_watchdog_done;
static atomic_uint pte_phase;

static int pte_fail(const char *expression, long long actual,
                    long long expected, int line)
{
    (void)sceClibPrintf(
        "FAIL phase=%u line=%d %s actual=%lld expected=%lld\n",
        atomic_load_explicit(&pte_phase, memory_order_acquire),
        line, expression, actual, expected);
    return 1;
}

#define PTE_CHECK_EQ(actual_expression, expected_expression)                  \
    do {                                                                      \
        long long actual_value = (long long)(actual_expression);              \
        long long expected_value = (long long)(expected_expression);          \
        if (actual_value != expected_value)                                   \
            return pte_fail(#actual_expression, actual_value,                 \
                            expected_value, __LINE__);                         \
    } while (0)

#define PTE_CHECK_TRUE(expression)                                            \
    do {                                                                      \
        if (!(expression))                                                    \
            return pte_fail(#expression, 0, 1, __LINE__);                    \
    } while (0)

static void pte_begin_phase(unsigned int phase, const char *name)
{
    atomic_store_explicit(&pte_phase, phase, memory_order_release);
    (void)sceClibPrintf("PHASE %u %s\n", phase, name);
}

static int pte_wait_for_atomic(atomic_int *value, int expected)
{
    int attempt;

    for (attempt = 0; attempt < PTE_VITA_WAIT_SPINS; ++attempt) {
        if (atomic_load_explicit(value, memory_order_acquire) == expected)
            return 0;
        if (sched_yield() != 0)
            return errno == 0 ? EIO : errno;
    }
    return ETIMEDOUT;
}

static int pte_deadline_after_ms(struct timespec *deadline, long milliseconds)
{
    long nanoseconds;

    if (deadline == NULL || milliseconds < 0)
        return EINVAL;
    if (clock_gettime(CLOCK_REALTIME, deadline) != 0)
        return errno == 0 ? EIO : errno;
    nanoseconds = deadline->tv_nsec + milliseconds * 1000000L;
    deadline->tv_sec += nanoseconds / 1000000000L;
    deadline->tv_nsec = nanoseconds % 1000000000L;
    return 0;
}

static int pte_watchdog_entry(size_t arg_size, void *argument_block)
{
    int step;

    (void)arg_size;
    (void)argument_block;
    for (step = 0; step < PTE_VITA_WATCHDOG_STEPS; ++step) {
        if (atomic_load_explicit(&pte_watchdog_done,
                                 memory_order_acquire) != 0)
            return 0;
        (void)sceKernelDelayThread(PTE_VITA_WATCHDOG_DELAY_US);
    }
    (void)sceClibPrintf(
        "WATCHDOG phase=%u\n",
        atomic_load_explicit(&pte_phase, memory_order_acquire));
    (void)sceKernelExitProcess(1);
    return 1;
}

struct pte_lifecycle_context {
    atomic_int completed;
    uintptr_t result;
};

static void *pte_lifecycle_worker(void *argument)
{
    struct pte_lifecycle_context *context = argument;
    uintptr_t result = context->result;

    atomic_fetch_add_explicit(&context->completed, 1, memory_order_release);
    return (void *)result;
}

static int pte_test_lifecycle(void)
{
    struct pte_lifecycle_context context;
    pthread_attr_t attr;
    int round;

    atomic_init(&context.completed, 0);
    for (round = 0; round < PTE_VITA_LIFECYCLE_ROUNDS; ++round) {
        pthread_t thread;
        void *result = NULL;

        context.result = (uintptr_t)(round + 1);
        PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_lifecycle_worker,
                                    &context),
                     0);
        PTE_CHECK_EQ(pthread_join(thread, &result), 0);
        PTE_CHECK_EQ((uintptr_t)result, context.result);
    }
    PTE_CHECK_EQ(atomic_load_explicit(&context.completed,
                                      memory_order_acquire),
                 PTE_VITA_LIFECYCLE_ROUNDS);

    atomic_store_explicit(&context.completed, 0, memory_order_release);
    context.result = 0U;
    PTE_CHECK_EQ(pthread_attr_init(&attr), 0);
    PTE_CHECK_EQ(pthread_attr_setdetachstate(
                     &attr, PTHREAD_CREATE_DETACHED),
                 0);
    {
        pthread_t thread;

        PTE_CHECK_EQ(pthread_create(&thread, &attr, pte_lifecycle_worker,
                                    &context),
                     0);
    }
    PTE_CHECK_EQ(pthread_attr_destroy(&attr), 0);
    PTE_CHECK_EQ(pte_wait_for_atomic(&context.completed, 1), 0);
    return 0;
}

struct pte_cancel_context {
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    atomic_int ready;
};

static void pte_cleanup_unlock(void *argument)
{
    pthread_mutex_t *mutex = argument;

    (void)pthread_mutex_unlock(mutex);
}

static void *pte_cancel_worker(void *argument)
{
    struct pte_cancel_context *context = argument;
    int result = pthread_mutex_lock(&context->mutex);

    if (result != 0)
        return (void *)(intptr_t)result;
    pthread_cleanup_push(pte_cleanup_unlock, &context->mutex);
    atomic_store_explicit(&context->ready, 1, memory_order_release);
    while (result == 0)
        result = pthread_cond_wait(&context->condition, &context->mutex);
    pthread_cleanup_pop(1);
    return (void *)(intptr_t)result;
}

static int pte_test_cancellation(void)
{
    struct pte_cancel_context context;
    pthread_t thread;
    void *result = NULL;

    context.mutex = PTHREAD_MUTEX_INITIALIZER;
    context.condition = PTHREAD_COND_INITIALIZER;
    atomic_init(&context.ready, 0);
    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_cancel_worker,
                                &context),
                 0);
    PTE_CHECK_EQ(pte_wait_for_atomic(&context.ready, 1), 0);
    PTE_CHECK_EQ(pthread_cancel(thread), 0);
    PTE_CHECK_EQ(pthread_join(thread, &result), 0);
    PTE_CHECK_TRUE(result == PTHREAD_CANCELED);
    PTE_CHECK_EQ(pthread_mutex_trylock(&context.mutex), 0);
    PTE_CHECK_EQ(pthread_mutex_unlock(&context.mutex), 0);
    PTE_CHECK_EQ(pthread_cond_destroy(&context.condition), 0);
    PTE_CHECK_EQ(pthread_mutex_destroy(&context.mutex), 0);
    return 0;
}

struct pte_condition_context {
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    atomic_int ready;
    int predicate;
};

static void *pte_condition_worker(void *argument)
{
    struct pte_condition_context *context = argument;
    int result = pthread_mutex_lock(&context->mutex);

    if (result != 0)
        return (void *)(intptr_t)result;
    atomic_store_explicit(&context->ready, 1, memory_order_release);
    while (context->predicate == 0 && result == 0)
        result = pthread_cond_wait(&context->condition, &context->mutex);
    if (pthread_mutex_unlock(&context->mutex) != 0 && result == 0)
        result = EIO;
    return (void *)(intptr_t)result;
}

static int pte_test_condition(void)
{
    struct pte_condition_context context;
    struct timespec deadline;
    pthread_t thread;
    void *result = NULL;

    context.mutex = PTHREAD_MUTEX_INITIALIZER;
    context.condition = PTHREAD_COND_INITIALIZER;
    atomic_init(&context.ready, 0);
    context.predicate = 0;
    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_condition_worker,
                                &context),
                 0);
    PTE_CHECK_EQ(pte_wait_for_atomic(&context.ready, 1), 0);
    PTE_CHECK_EQ(pthread_mutex_lock(&context.mutex), 0);
    context.predicate = 1;
    PTE_CHECK_EQ(pthread_cond_signal(&context.condition), 0);
    PTE_CHECK_EQ(pthread_mutex_unlock(&context.mutex), 0);
    PTE_CHECK_EQ(pthread_join(thread, &result), 0);
    PTE_CHECK_EQ((intptr_t)result, 0);

    PTE_CHECK_EQ(pthread_mutex_lock(&context.mutex), 0);
    PTE_CHECK_EQ(pte_deadline_after_ms(&deadline, 20), 0);
    PTE_CHECK_EQ(pthread_cond_timedwait(&context.condition,
                                        &context.mutex, &deadline),
                 ETIMEDOUT);
    PTE_CHECK_EQ(pthread_mutex_unlock(&context.mutex), 0);
    PTE_CHECK_EQ(pthread_cond_destroy(&context.condition), 0);
    PTE_CHECK_EQ(pthread_mutex_destroy(&context.mutex), 0);
    return 0;
}

struct pte_semaphore_context {
    sem_t semaphore;
    atomic_int ready;
    atomic_int completed;
};

static void *pte_semaphore_worker(void *argument)
{
    struct pte_semaphore_context *context = argument;
    int result;

    atomic_store_explicit(&context->ready, 1, memory_order_release);
    result = sem_wait(&context->semaphore);
    if (result == 0)
        atomic_store_explicit(&context->completed, 1,
                              memory_order_release);
    return (void *)(intptr_t)result;
}

static int pte_test_semaphore(void)
{
    struct pte_semaphore_context context;
    struct timespec deadline;
    pthread_t thread;
    void *result = NULL;
    int value = -1;

    atomic_init(&context.ready, 0);
    atomic_init(&context.completed, 0);
    PTE_CHECK_EQ(sem_init(&context.semaphore, 0, 0), 0);
    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_semaphore_worker,
                                &context),
                 0);
    PTE_CHECK_EQ(pte_wait_for_atomic(&context.ready, 1), 0);
    PTE_CHECK_EQ(sem_post(&context.semaphore), 0);
    PTE_CHECK_EQ(pthread_join(thread, &result), 0);
    PTE_CHECK_EQ((intptr_t)result, 0);
    PTE_CHECK_EQ(atomic_load_explicit(&context.completed,
                                      memory_order_acquire),
                 1);
    PTE_CHECK_EQ(sem_getvalue(&context.semaphore, &value), 0);
    PTE_CHECK_EQ(value, 0);

    PTE_CHECK_EQ(pte_deadline_after_ms(&deadline, 20), 0);
    errno = 0;
    PTE_CHECK_EQ(sem_timedwait(&context.semaphore, &deadline), -1);
    PTE_CHECK_EQ(errno, ETIMEDOUT);
    PTE_CHECK_EQ(sem_destroy(&context.semaphore), 0);
    return 0;
}

static pthread_once_t pte_once_control = PTHREAD_ONCE_INIT;
static atomic_int pte_once_count;

static void pte_once_initializer(void)
{
    atomic_fetch_add_explicit(&pte_once_count, 1, memory_order_release);
    (void)sched_yield();
}

static void *pte_once_worker(void *argument)
{
    int round;

    (void)argument;
    for (round = 0; round < PTE_VITA_ONCE_ROUNDS; ++round) {
        int result = pthread_once(&pte_once_control,
                                  pte_once_initializer);

        if (result != 0)
            return (void *)(intptr_t)result;
    }
    return NULL;
}

static pthread_key_t pte_tsd_key;
static atomic_int pte_tsd_destructor_count;

static void pte_tsd_destructor(void *value)
{
    int pass;

    if (value == NULL)
        return;
    pass = atomic_fetch_add_explicit(&pte_tsd_destructor_count, 1,
                                     memory_order_acq_rel) + 1;
    if (pass < 3)
        (void)pthread_setspecific(pte_tsd_key,
                                  (void *)(uintptr_t)(pass + 1));
}

static void *pte_tsd_worker(void *argument)
{
    (void)argument;
    return (void *)(intptr_t)pthread_setspecific(
        pte_tsd_key, (void *)(uintptr_t)1);
}

struct pte_barrier_context {
    pthread_barrier_t *barrier;
    atomic_int *serial_count;
};

static void *pte_barrier_worker(void *argument)
{
    struct pte_barrier_context *context = argument;
    int round;

    for (round = 0; round < PTE_VITA_BARRIER_ROUNDS; ++round) {
        int result = pthread_barrier_wait(context->barrier);

        if (result == PTHREAD_BARRIER_SERIAL_THREAD) {
            atomic_fetch_add_explicit(context->serial_count, 1,
                                      memory_order_relaxed);
        } else if (result != 0) {
            return (void *)(intptr_t)result;
        }
    }
    return NULL;
}

static int pte_test_once_tsd_barrier(void)
{
    pthread_t threads[PTE_VITA_ONCE_THREADS];
    pthread_barrier_t barrier;
    pthread_t barrier_threads[PTE_VITA_BARRIER_THREADS];
    struct pte_barrier_context barrier_context;
    atomic_int serial_count;
    void *result = NULL;
    int index;

    atomic_init(&pte_once_count, 0);
    for (index = 0; index < PTE_VITA_ONCE_THREADS; ++index)
        PTE_CHECK_EQ(pthread_create(&threads[index], NULL,
                                    pte_once_worker, NULL),
                     0);
    for (index = 0; index < PTE_VITA_ONCE_THREADS; ++index) {
        PTE_CHECK_EQ(pthread_join(threads[index], &result), 0);
        PTE_CHECK_EQ((intptr_t)result, 0);
    }
    PTE_CHECK_EQ(atomic_load_explicit(&pte_once_count,
                                      memory_order_acquire),
                 1);

    atomic_init(&pte_tsd_destructor_count, 0);
    PTE_CHECK_EQ(pthread_key_create(&pte_tsd_key,
                                    pte_tsd_destructor),
                 0);
    PTE_CHECK_EQ(pthread_create(&threads[0], NULL, pte_tsd_worker, NULL),
                 0);
    PTE_CHECK_EQ(pthread_join(threads[0], &result), 0);
    PTE_CHECK_EQ((intptr_t)result, 0);
    PTE_CHECK_EQ(atomic_load_explicit(&pte_tsd_destructor_count,
                                      memory_order_acquire),
                 3);
    PTE_CHECK_EQ(pthread_key_delete(pte_tsd_key), 0);

    atomic_init(&serial_count, 0);
    PTE_CHECK_EQ(pthread_barrier_init(
                     &barrier, NULL, PTE_VITA_BARRIER_THREADS),
                 0);
    barrier_context.barrier = &barrier;
    barrier_context.serial_count = &serial_count;
    for (index = 0; index < PTE_VITA_BARRIER_THREADS; ++index)
        PTE_CHECK_EQ(pthread_create(&barrier_threads[index], NULL,
                                    pte_barrier_worker,
                                    &barrier_context),
                     0);
    for (index = 0; index < PTE_VITA_BARRIER_THREADS; ++index) {
        PTE_CHECK_EQ(pthread_join(barrier_threads[index], &result), 0);
        PTE_CHECK_EQ((intptr_t)result, 0);
    }
    PTE_CHECK_EQ(atomic_load_explicit(&serial_count,
                                      memory_order_acquire),
                 PTE_VITA_BARRIER_ROUNDS);
    PTE_CHECK_EQ(pthread_barrier_destroy(&barrier), 0);
    return 0;
}

struct pte_schedule_context {
    atomic_int ready;
    atomic_int release;
};

static void *pte_schedule_worker(void *argument)
{
    struct pte_schedule_context *context = argument;

    atomic_store_explicit(&context->ready, 1, memory_order_release);
    while (atomic_load_explicit(&context->release,
                                memory_order_acquire) == 0)
        (void)sched_yield();
    return NULL;
}

static int pte_test_scheduling(void)
{
    struct pte_schedule_context context;
    struct sched_param parameter;
    cpu_set_t requested;
    cpu_set_t observed;
    pthread_t thread;
    int policy = -1;

    atomic_init(&context.ready, 0);
    atomic_init(&context.release, 0);
    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_schedule_worker,
                                &context),
                 0);
    PTE_CHECK_EQ(pte_wait_for_atomic(&context.ready, 1), 0);
    CPU_ZERO(&requested);
    CPU_SET(0, &requested);
    PTE_CHECK_EQ(pthread_setaffinity_np(thread, sizeof(requested),
                                        &requested),
                 0);
    CPU_ZERO(&observed);
    PTE_CHECK_EQ(pthread_getaffinity_np(thread, sizeof(observed),
                                        &observed),
                 0);
    PTE_CHECK_TRUE(CPU_EQUAL(&requested, &observed));
    parameter.sched_priority = PTHREAD_PRIORITY_DEFAULT;
    PTE_CHECK_EQ(pthread_setschedparam(thread, SCHED_OTHER, &parameter), 0);
    parameter.sched_priority = 0;
    PTE_CHECK_EQ(pthread_getschedparam(thread, &policy, &parameter), 0);
    PTE_CHECK_EQ(policy, SCHED_OTHER);
    PTE_CHECK_EQ(parameter.sched_priority, PTHREAD_PRIORITY_DEFAULT);
    PTE_CHECK_EQ(pthread_num_processors_np(), 3);
    atomic_store_explicit(&context.release, 1, memory_order_release);
    PTE_CHECK_EQ(pthread_join(thread, NULL), 0);
    return 0;
}

static int pte_run_tests(void)
{
    int result;

    pte_begin_phase(1U, "lifecycle");
    result = pte_test_lifecycle();
    if (result != 0)
        return result;
    pte_begin_phase(2U, "cancellation");
    result = pte_test_cancellation();
    if (result != 0)
        return result;
    pte_begin_phase(3U, "condition");
    result = pte_test_condition();
    if (result != 0)
        return result;
    pte_begin_phase(4U, "semaphore");
    result = pte_test_semaphore();
    if (result != 0)
        return result;
    pte_begin_phase(5U, "once-tsd-barrier");
    result = pte_test_once_tsd_barrier();
    if (result != 0)
        return result;
    pte_begin_phase(6U, "scheduling-affinity");
    return pte_test_scheduling();
}

int main(void)
{
    SceUID watchdog;
    int watchdog_status = 0;
    int result;

    atomic_init(&pte_watchdog_done, 0);
    atomic_init(&pte_phase, 0U);
    watchdog = sceKernelCreateThread(
        "pte-watchdog", pte_watchdog_entry, 128, 64U * 1024U, 0U,
        SCE_KERNEL_THREAD_CPU_AFFINITY_MASK_DEFAULT, NULL);
    if (watchdog < 0) {
        (void)sceClibPrintf("FAIL watchdog-create=%d\n", watchdog);
        return 1;
    }
    result = sceKernelStartThread(watchdog, 0U, NULL);
    if (result < 0) {
        (void)sceClibPrintf("FAIL watchdog-start=%d\n", result);
        (void)sceKernelDeleteThread(watchdog);
        return 1;
    }

    result = pte_run_tests();
    atomic_store_explicit(&pte_watchdog_done, 1, memory_order_release);
    (void)sceKernelWaitThreadEnd(watchdog, &watchdog_status, NULL);
    (void)sceKernelDeleteThread(watchdog);
    if (result == 0)
        (void)sceClibPrintf("PASS phases=6\n");
    return result;
}
