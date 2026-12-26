/* Strict-priority scheduling: inversion, livelock, and priority mapping. */
#include "hardening.h"

#include <errno.h>
#include <sched.h>
#include <stdatomic.h>
#include <string.h>

#include <psp2/kernel/threadmgr.h>

static int pte_create_with_priority(pthread_t *thread, int priority,
                                    void *(*entry)(void *), void *argument)
{
    pthread_attr_t attr;
    struct sched_param param;
    int result = pthread_attr_init(&attr);

    if (result != 0)
        return result;
    param.sched_priority = priority;
    result = pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    if (result == 0)
        result = pthread_attr_setschedparam(&attr, &param);
    if (result == 0)
        result = pthread_create(thread, &attr, entry, argument);
    (void)pthread_attr_destroy(&attr);
    return result;
}

static void pte_burn_us(uint32_t microseconds)
{
    uint64_t until = pte_now_us() + microseconds;

    while (pte_now_us() < until)
        __asm__ volatile("yield");
}

struct pte_priority_probe {
    atomic_int ready;
    atomic_int release;
    SceUID uid;
};

static void *pte_priority_worker(void *argument)
{
    struct pte_priority_probe *probe = argument;

    probe->uid = sceKernelGetThreadId();
    atomic_store(&probe->ready, 1);
    while (atomic_load(&probe->release) == 0)
        pte_sleep_us(500U);
    return NULL;
}

/* A larger pthread priority must be a smaller (more urgent) SCE priority. */
static int pte_test_mapping(void)
{
    static const int priorities[] = {PTHREAD_PRIORITY_MIN, 150, 160, 170,
                                     PTHREAD_PRIORITY_MAX};
    struct pte_priority_probe probe;
    pthread_t thread;
    int previous = 1000;
    size_t index;

    memset(&probe, 0, sizeof(probe));
    PTE_CHECK_EQ(pte_create_with_priority(&thread, 150, pte_priority_worker,
                                          &probe),
                 0);
    while (atomic_load(&probe.ready) == 0)
        pte_sleep_us(500U);
    for (index = 0; index < 5U; ++index) {
        SceKernelThreadInfo info;
        struct sched_param param;
        int policy = -1;

        param.sched_priority = priorities[index];
        PTE_CHECK_EQ(pthread_setschedparam(thread, SCHED_OTHER, &param), 0);
        param.sched_priority = -1;
        PTE_CHECK_EQ(pthread_getschedparam(thread, &policy, &param), 0);
        PTE_CHECK_EQ(param.sched_priority, priorities[index]);
        info.size = sizeof(info);
        PTE_CHECK_TRUE(sceKernelGetThreadInfo(probe.uid, &info) >= 0);
        PTE_CHECK_EQ(info.currentPriority, 319 - priorities[index]);
        PTE_CHECK_TRUE(info.currentPriority < previous);
        previous = info.currentPriority;
    }
    {
        struct sched_param param;

        param.sched_priority = PTHREAD_PRIORITY_MIN - 1;
        PTE_CHECK_EQ(pthread_setschedparam(thread, SCHED_OTHER, &param),
                     EINVAL);
        param.sched_priority = PTHREAD_PRIORITY_MAX + 1;
        PTE_CHECK_EQ(pthread_setschedparam(thread, SCHED_OTHER, &param),
                     EINVAL);
    }
    atomic_store(&probe.release, 1);
    PTE_CHECK_EQ(pthread_join(thread, NULL), 0);
    return 0;
}

struct pte_spin_inversion {
    pthread_spinlock_t spin;
    atomic_int held;
    uint32_t hold_us;
    uint64_t acquired_us;
};

static void *pte_spin_holder(void *argument)
{
    struct pte_spin_inversion *context = argument;

    PTE_WORKER_CHECK(pte_pin_self(0) == 0);
    PTE_WORKER_CHECK(pthread_spin_lock(&context->spin) == 0);
    atomic_store(&context->held, 1);
    pte_burn_us(context->hold_us);
    PTE_WORKER_CHECK(pthread_spin_unlock(&context->spin) == 0);
    return NULL;
}

static void *pte_spin_waiter(void *argument)
{
    struct pte_spin_inversion *context = argument;
    uint64_t started;

    PTE_WORKER_CHECK(pte_pin_self(0) == 0);
    while (atomic_load(&context->held) == 0)
        pte_sleep_us(100U);
    started = pte_now_us();
    PTE_WORKER_CHECK(pthread_spin_lock(&context->spin) == 0);
    context->acquired_us = pte_now_us() - started;
    PTE_WORKER_CHECK(pthread_spin_unlock(&context->spin) == 0);
    return NULL;
}

/* A high-priority spinner on the holder's core must let the holder run. */
static int pte_test_spin(void)
{
    static const uint32_t holds[] = {1000U, 20000U, 100000U};
    size_t index;

    for (index = 0; index < 3U; ++index) {
        struct pte_spin_inversion context;
        pthread_t holder;
        pthread_t waiter;
        void *result;

        memset(&context, 0, sizeof(context));
        context.hold_us = holds[index];
        PTE_CHECK_EQ(pthread_spin_init(&context.spin,
                                       PTHREAD_PROCESS_PRIVATE),
                     0);
        PTE_CHECK_EQ(pte_create_with_priority(&holder, PTHREAD_PRIORITY_MIN,
                                              pte_spin_holder, &context),
                     0);
        PTE_CHECK_EQ(pte_create_with_priority(&waiter, PTHREAD_PRIORITY_MAX,
                                              pte_spin_waiter, &context),
                     0);
        PTE_CHECK_EQ(pthread_join(holder, &result), 0);
        PTE_CHECK_TRUE(result == NULL);
        PTE_CHECK_EQ(pthread_join(waiter, &result), 0);
        PTE_CHECK_TRUE(result == NULL);
        pte_log("  held %u us: acquired after %u us\n",
                (unsigned int)holds[index],
                (unsigned int)context.acquired_us);
        PTE_CHECK_RANGE(context.acquired_us, 0, holds[index] + 20000U);
        PTE_CHECK_EQ(pthread_spin_destroy(&context.spin), 0);
    }
    return 0;
}

struct pte_inversion {
    atomic_int stop;
    atomic_int hog;
    pthread_mutex_t low_mutex;
    uint64_t worst_us;
    unsigned int low_steps;
};

static void *pte_low_priority_user(void *argument)
{
    struct pte_inversion *context = argument;
    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
    pthread_rwlock_t rwlock = PTHREAD_RWLOCK_INITIALIZER;

    PTE_WORKER_CHECK(pte_pin_self(0) == 0);
    while (atomic_load(&context->stop) == 0) {
        PTE_WORKER_CHECK(pthread_mutex_lock(&context->low_mutex) == 0);
        PTE_WORKER_CHECK(pthread_mutex_unlock(&context->low_mutex) == 0);
        PTE_WORKER_CHECK(pthread_cond_signal(&cond) == 0);
        PTE_WORKER_CHECK(pthread_rwlock_rdlock(&rwlock) == 0);
        PTE_WORKER_CHECK(pthread_rwlock_unlock(&rwlock) == 0);
        ++context->low_steps;
    }
    PTE_WORKER_CHECK(pthread_cond_destroy(&cond) == 0);
    PTE_WORKER_CHECK(pthread_rwlock_destroy(&rwlock) == 0);
    return NULL;
}

static void *pte_core_hog(void *argument)
{
    struct pte_inversion *context = argument;

    PTE_WORKER_CHECK(pte_pin_self(0) == 0);
    while (atomic_load(&context->stop) == 0) {
        pte_burn_us(20000U);
        pte_sleep_us(700U);
    }
    return NULL;
}

static void *pte_unrelated_user(void *argument)
{
    struct pte_inversion *context = argument;
    pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
    pthread_key_t key;
    uint64_t until = pte_now_us() + 3000000U;

    PTE_WORKER_CHECK(pte_pin_self(1) == 0);
    PTE_WORKER_CHECK(pthread_key_create(&key, NULL) == 0);
    while (pte_now_us() < until) {
        uint64_t started = pte_now_us();
        uint64_t elapsed;

        PTE_WORKER_CHECK(pthread_mutex_lock(&mutex) == 0);
        PTE_WORKER_CHECK(pthread_cond_signal(&cond) == 0);
        PTE_WORKER_CHECK(pthread_setspecific(key, &mutex) == 0);
        PTE_WORKER_CHECK(pthread_mutex_unlock(&mutex) == 0);
        elapsed = pte_now_us() - started;
        if (elapsed > context->worst_us)
            context->worst_us = elapsed;
    }
    PTE_WORKER_CHECK(pthread_key_delete(key) == 0);
    PTE_WORKER_CHECK(pthread_cond_destroy(&cond) == 0);
    PTE_WORKER_CHECK(pthread_mutex_destroy(&mutex) == 0);
    return NULL;
}

/*
 * The library's own locks must not couple unrelated threads.  A low-priority
 * thread preempted inside a pthread call on core 0 must not stall a thread on
 * core 1 that uses different objects.
 */
static int pte_test_internal_inversion(void)
{
    struct pte_inversion context;
    pthread_t low;
    pthread_t hog;
    pthread_t unrelated;
    void *result;

    memset(&context, 0, sizeof(context));
    PTE_CHECK_EQ(pthread_mutex_init(&context.low_mutex, NULL), 0);
    PTE_CHECK_EQ(pte_create_with_priority(&low, PTHREAD_PRIORITY_MIN,
                                          pte_low_priority_user, &context),
                 0);
    PTE_CHECK_EQ(pte_create_with_priority(&hog, 170, pte_core_hog, &context),
                 0);
    PTE_CHECK_EQ(pte_create_with_priority(&unrelated, 180,
                                          pte_unrelated_user, &context),
                 0);
    PTE_CHECK_EQ(pthread_join(unrelated, &result), 0);
    atomic_store(&context.stop, 1);
    PTE_CHECK_TRUE(result == NULL);
    PTE_CHECK_EQ(pthread_join(hog, &result), 0);
    PTE_CHECK_TRUE(result == NULL);
    PTE_CHECK_EQ(pthread_join(low, &result), 0);
    PTE_CHECK_TRUE(result == NULL);
    pte_log("  worst unrelated latency %u us, low-priority steps %u\n",
            (unsigned int)context.worst_us, context.low_steps);
    PTE_CHECK_RANGE(context.worst_us, 0, 10000);
    PTE_CHECK_EQ(pthread_mutex_destroy(&context.low_mutex), 0);
    return 0;
}

struct pte_yielder {
    atomic_int stop;
    atomic_uint steps[2];
};

struct pte_yield_worker {
    struct pte_yielder *context;
    int index;
};

static void *pte_yielding_worker(void *argument)
{
    struct pte_yield_worker *worker = argument;

    PTE_WORKER_CHECK(pte_pin_self(0) == 0);
    while (atomic_load(&worker->context->stop) == 0) {
        atomic_fetch_add(&worker->context->steps[worker->index], 1U);
        PTE_WORKER_CHECK(sched_yield() == 0);
    }
    return NULL;
}

/* Yielding must also reach a lower-priority thread on the same core. */
static int pte_test_yield(void)
{
    struct pte_yielder context;
    struct pte_yield_worker workers[2];
    pthread_t threads[2];
    unsigned int high;
    unsigned int low;

    memset(&context, 0, sizeof(context));
    workers[0].context = &context;
    workers[0].index = 0;
    workers[1].context = &context;
    workers[1].index = 1;
    PTE_CHECK_EQ(pte_create_with_priority(&threads[0], PTHREAD_PRIORITY_MAX,
                                          pte_yielding_worker, &workers[0]),
                 0);
    PTE_CHECK_EQ(pte_create_with_priority(&threads[1], PTHREAD_PRIORITY_MIN,
                                          pte_yielding_worker, &workers[1]),
                 0);
    pte_sleep_us(500000U);
    atomic_store(&context.stop, 1);
    PTE_CHECK_EQ(pthread_join(threads[0], NULL), 0);
    PTE_CHECK_EQ(pthread_join(threads[1], NULL), 0);
    high = atomic_load(&context.steps[0]);
    low = atomic_load(&context.steps[1]);
    pte_log("  steps: high %u, low %u\n", high, low);
    PTE_CHECK_RANGE(low, 100, 100000000);
    PTE_CHECK_RANGE(high, 100, 100000000);
    return 0;
}

const struct pte_case pte_sched_cases[] = {
    {"sched_mapping", pte_test_mapping, 10U},
    {"sched_spin_inversion", pte_test_spin, 30U},
    {"sched_internal_inversion", pte_test_internal_inversion, 30U},
    {"sched_yield", pte_test_yield, 10U},
    {NULL, NULL, 0U},
};
