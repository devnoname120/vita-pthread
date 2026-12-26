/* Kernel UID exhaustion: every primitive must return all of its objects. */
#include "hardening.h"

#include <errno.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdlib.h>

enum {
    PTE_THREAD_CYCLES = 10000,
    PTE_CANCEL_CYCLES = 2000,
    PTE_OBJECT_CYCLES = 10000,
    PTE_HANDOFF_CYCLES = 5000,
    PTE_EXHAUSTION_THREADS = 1200
};

static void *pte_return_argument(void *argument)
{
    return argument;
}

static atomic_uint pte_finished;

static void *pte_count_finished(void *argument)
{
    atomic_fetch_add_explicit(&pte_finished, 1U, memory_order_release);
    return argument;
}

static int pte_wait_finished(unsigned int expected)
{
    unsigned int step;

    for (step = 0U; step < 5000U; ++step) {
        if (atomic_load_explicit(&pte_finished, memory_order_acquire) >=
            expected)
            return 0;
        pte_sleep_us(1000U);
    }
    return ETIMEDOUT;
}

static int pte_test_thread_join(void)
{
    int baseline;
    int cycle;

    (void)pthread_self();
    baseline = pte_kernel_objects();
    for (cycle = 0; cycle < PTE_THREAD_CYCLES; ++cycle) {
        pthread_t thread;
        void *result = NULL;
        int error = pthread_create(&thread, NULL, pte_return_argument,
                                   (void *)(intptr_t)(cycle + 1));

        if (error != 0)
            pte_log("  create failed at cycle %d\n", cycle);
        PTE_CHECK_EQ(error, 0);
        PTE_CHECK_EQ(pthread_join(thread, &result), 0);
        PTE_CHECK_EQ((intptr_t)result, cycle + 1);
    }
    PTE_CHECK_EQ(pte_kernel_objects(), baseline);
    return 0;
}

static int pte_test_thread_detach(void)
{
    pthread_attr_t attr;
    int baseline;
    int cycle;

    (void)pthread_self();
    baseline = pte_kernel_objects();
    atomic_store(&pte_finished, 0U);
    PTE_CHECK_EQ(pthread_attr_init(&attr), 0);
    PTE_CHECK_EQ(pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED),
                 0);
    for (cycle = 0; cycle < PTE_THREAD_CYCLES; ++cycle) {
        pthread_t thread;
        int detach_after = cycle & 1;

        PTE_CHECK_EQ(pthread_create(&thread, detach_after ? NULL : &attr,
                                    pte_count_finished, NULL),
                     0);
        if (detach_after)
            PTE_CHECK_EQ(pthread_detach(thread), 0);
        if ((cycle & 31) == 31)
            PTE_CHECK_EQ(pte_wait_finished((unsigned int)cycle + 1U), 0);
    }
    PTE_CHECK_EQ(pte_wait_finished(PTE_THREAD_CYCLES), 0);
    PTE_CHECK_EQ(pthread_attr_destroy(&attr), 0);
    PTE_CHECK_EQ(pte_kernel_objects_settle(baseline, 2000U), baseline);
    return 0;
}

static void *pte_wait_forever(void *argument)
{
    (void)sem_wait(argument);
    return NULL;
}

static int pte_test_thread_cancel(void)
{
    sem_t blocker;
    int baseline;
    int cycle;

    (void)pthread_self();
    baseline = pte_kernel_objects();
    PTE_CHECK_EQ(sem_init(&blocker, 0, 0U), 0);
    for (cycle = 0; cycle < PTE_CANCEL_CYCLES; ++cycle) {
        pthread_t thread;
        void *result = NULL;

        PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_wait_forever,
                                    &blocker),
                     0);
        PTE_CHECK_EQ(pthread_cancel(thread), 0);
        PTE_CHECK_EQ(pthread_join(thread, &result), 0);
        PTE_CHECK_TRUE(result == PTHREAD_CANCELED);
    }
    PTE_CHECK_EQ(sem_destroy(&blocker), 0);
    PTE_CHECK_EQ(pte_kernel_objects(), baseline);
    return 0;
}

/* pthread_create must report EAGAIN and recover; it must never bring down the
 * process or consume a slot for the failed attempt. */
static int pte_test_thread_exhaustion(void)
{
    static pthread_t threads[PTE_EXHAUSTION_THREADS];
    sem_t blocker;
    int baseline;
    int round;

    (void)pthread_self();
    baseline = pte_kernel_objects();
    for (round = 0; round < 3; ++round) {
        int created = 0;
        int error = 0;
        int index;

        PTE_CHECK_EQ(sem_init(&blocker, 0, 0U), 0);
        while (created < PTE_EXHAUSTION_THREADS) {
            error = pthread_create(&threads[created], NULL, pte_wait_forever,
                                   &blocker);
            if (error != 0)
                break;
            ++created;
        }
        pte_log("  round %d: %d live threads, error %d\n", round, created,
                error);
        PTE_CHECK_EQ(error, EAGAIN);
        PTE_CHECK_RANGE(created, PTHREAD_THREADS_MAX, PTE_EXHAUSTION_THREADS);
        for (index = 0; index < created; ++index)
            PTE_CHECK_EQ(sem_post(&blocker), 0);
        for (index = 0; index < created; ++index)
            PTE_CHECK_EQ(pthread_join(threads[index], NULL), 0);
        PTE_CHECK_EQ(sem_destroy(&blocker), 0);
        PTE_CHECK_EQ(pte_kernel_objects(), baseline);
    }
    return 0;
}

static int pte_test_mutex(void)
{
    static const int kinds[] = {PTHREAD_MUTEX_NORMAL, PTHREAD_MUTEX_RECURSIVE,
                                PTHREAD_MUTEX_ERRORCHECK};
    pthread_mutexattr_t attr;
    int baseline;
    int cycle;

    (void)pthread_self();
    baseline = pte_kernel_objects();
    for (cycle = 0; cycle < PTE_OBJECT_CYCLES; ++cycle) {
        pthread_mutex_t mutex;
        pthread_mutex_t lazy = PTHREAD_MUTEX_INITIALIZER;

        PTE_CHECK_EQ(pthread_mutexattr_init(&attr), 0);
        PTE_CHECK_EQ(pthread_mutexattr_settype(&attr, kinds[cycle % 3]), 0);
        PTE_CHECK_EQ(pthread_mutex_init(&mutex, &attr), 0);
        PTE_CHECK_EQ(pthread_mutexattr_destroy(&attr), 0);
        PTE_CHECK_EQ(pthread_mutex_lock(&mutex), 0);
        PTE_CHECK_EQ(pthread_mutex_unlock(&mutex), 0);
        PTE_CHECK_EQ(pthread_mutex_destroy(&mutex), 0);
        PTE_CHECK_EQ(pthread_mutex_lock(&lazy), 0);
        PTE_CHECK_EQ(pthread_mutex_unlock(&lazy), 0);
        PTE_CHECK_EQ(pthread_mutex_destroy(&lazy), 0);
    }
    PTE_CHECK_EQ(pte_kernel_objects(), baseline);
    return 0;
}

static int pte_test_other_objects(void)
{
    int baseline;
    int cycle;

    (void)pthread_self();
    baseline = pte_kernel_objects();
    for (cycle = 0; cycle < PTE_OBJECT_CYCLES; ++cycle) {
        pthread_cond_t cond;
        pthread_cond_t lazy_cond = PTHREAD_COND_INITIALIZER;
        pthread_rwlock_t rwlock;
        pthread_rwlock_t lazy_rwlock = PTHREAD_RWLOCK_INITIALIZER;
        pthread_barrier_t barrier;
        pthread_spinlock_t spin;
        sem_t sem;

        PTE_CHECK_EQ(pthread_cond_init(&cond, NULL), 0);
        PTE_CHECK_EQ(pthread_cond_signal(&cond), 0);
        PTE_CHECK_EQ(pthread_cond_destroy(&cond), 0);
        PTE_CHECK_EQ(pthread_cond_broadcast(&lazy_cond), 0);
        PTE_CHECK_EQ(pthread_cond_destroy(&lazy_cond), 0);
        PTE_CHECK_EQ(pthread_rwlock_init(&rwlock, NULL), 0);
        PTE_CHECK_EQ(pthread_rwlock_rdlock(&rwlock), 0);
        PTE_CHECK_EQ(pthread_rwlock_unlock(&rwlock), 0);
        PTE_CHECK_EQ(pthread_rwlock_destroy(&rwlock), 0);
        PTE_CHECK_EQ(pthread_rwlock_wrlock(&lazy_rwlock), 0);
        PTE_CHECK_EQ(pthread_rwlock_unlock(&lazy_rwlock), 0);
        PTE_CHECK_EQ(pthread_rwlock_destroy(&lazy_rwlock), 0);
        PTE_CHECK_EQ(pthread_barrier_init(&barrier, NULL, 1U), 0);
        PTE_CHECK_EQ(pthread_barrier_wait(&barrier),
                     PTHREAD_BARRIER_SERIAL_THREAD);
        PTE_CHECK_EQ(pthread_barrier_destroy(&barrier), 0);
        PTE_CHECK_EQ(pthread_spin_init(&spin, PTHREAD_PROCESS_PRIVATE), 0);
        PTE_CHECK_EQ(pthread_spin_lock(&spin), 0);
        PTE_CHECK_EQ(pthread_spin_unlock(&spin), 0);
        PTE_CHECK_EQ(pthread_spin_destroy(&spin), 0);
        PTE_CHECK_EQ(sem_init(&sem, 0, 1U), 0);
        PTE_CHECK_EQ(sem_wait(&sem), 0);
        PTE_CHECK_EQ(sem_post(&sem), 0);
        PTE_CHECK_EQ(sem_destroy(&sem), 0);
    }
    PTE_CHECK_EQ(pte_kernel_objects(), baseline);
    return 0;
}

static int pte_test_keys(void)
{
    int cycle;

    for (cycle = 0; cycle < PTE_OBJECT_CYCLES; ++cycle) {
        pthread_key_t key;
        int error = pthread_key_create(&key, NULL);

        if (error != 0)
            pte_log("  key_create failed at cycle %d\n", cycle);
        PTE_CHECK_EQ(error, 0);
        /* A recycled slot must not expose the previous key's value. */
        PTE_CHECK_TRUE(pthread_getspecific(key) == NULL);
        PTE_CHECK_EQ(pthread_setspecific(key, &key), 0);
        PTE_CHECK_TRUE(pthread_getspecific(key) == &key);
        PTE_CHECK_EQ(pthread_key_delete(key), 0);
    }
    return 0;
}

/*
 * Destroy-after-handoff.  POSIX lets the thread that observes the final
 * wakeup destroy the object at once, even though the waker may still be inside
 * its call.  Rejecting that leaks the object, because no caller retries.
 */
struct pte_handoff {
    sem_t *posted;
    pthread_barrier_t *barrier;
    struct pte_shared *shared;
    int stop;
    struct pte_rendezvous point;
};

struct pte_shared {
    pthread_mutex_t mutex;
    int references;
};

static void *pte_sem_poster(void *argument)
{
    struct pte_handoff *handoff = argument;

    if (pte_pin_self(1) != 0)
        return (void *)1;
    for (;;) {
        pte_rendezvous_wait(&handoff->point);
        if (handoff->stop)
            return NULL;
        if (sem_post(handoff->posted) != 0)
            return (void *)2;
        pte_rendezvous_wait(&handoff->point);
    }
}

static int pte_test_sem_handoff(void)
{
    struct pte_handoff handoff;
    pthread_t thread;
    void *result;
    int baseline;
    int cycle;
    int busy = 0;

    PTE_CHECK_EQ(pte_pin_self(0), 0);
    baseline = pte_kernel_objects();
    handoff.stop = 0;
    pte_rendezvous_init(&handoff.point, 2U);
    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_sem_poster, &handoff), 0);
    for (cycle = 0; cycle < PTE_HANDOFF_CYCLES; ++cycle) {
        sem_t sem;

        PTE_CHECK_EQ(sem_init(&sem, 0, 0U), 0);
        handoff.posted = &sem;
        pte_rendezvous_wait(&handoff.point);
        PTE_CHECK_EQ(sem_wait(&sem), 0);
        if (sem_destroy(&sem) != 0)
            ++busy;
        pte_rendezvous_wait(&handoff.point);
    }
    handoff.stop = 1;
    pte_rendezvous_wait(&handoff.point);
    PTE_CHECK_EQ(pthread_join(thread, &result), 0);
    PTE_CHECK_EQ((intptr_t)result, 0);
    PTE_CHECK_EQ(busy, 0);
    PTE_CHECK_EQ(pte_kernel_objects(), baseline);
    return 0;
}

static int pte_drop_reference(struct pte_shared *shared)
{
    int last;

    if (pthread_mutex_lock(&shared->mutex) != 0)
        return 1;
    last = --shared->references == 0;
    if (pthread_mutex_unlock(&shared->mutex) != 0)
        return 2;
    if (last) {
        if (pthread_mutex_destroy(&shared->mutex) != 0)
            return 3;
        free(shared);
    }
    return 0;
}

static void *pte_reference_dropper(void *argument)
{
    struct pte_handoff *handoff = argument;

    if (pte_pin_self(1) != 0)
        return (void *)1;
    for (;;) {
        int error;

        pte_rendezvous_wait(&handoff->point);
        if (handoff->stop)
            return NULL;
        error = pte_drop_reference(handoff->shared);
        if (error != 0)
            return (void *)(intptr_t)(error + 1);
        pte_rendezvous_wait(&handoff->point);
    }
}

/* The reference-count example from the POSIX pthread_mutex_destroy rationale. */
static int pte_test_mutex_handoff(void)
{
    struct pte_handoff handoff;
    pthread_t thread;
    void *result;
    int baseline;
    int cycle;

    PTE_CHECK_EQ(pte_pin_self(0), 0);
    baseline = pte_kernel_objects();
    handoff.stop = 0;
    pte_rendezvous_init(&handoff.point, 2U);
    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_reference_dropper,
                                &handoff),
                 0);
    for (cycle = 0; cycle < PTE_HANDOFF_CYCLES; ++cycle) {
        struct pte_shared *shared = malloc(sizeof(*shared));

        PTE_CHECK_TRUE(shared != NULL);
        PTE_CHECK_EQ(pthread_mutex_init(&shared->mutex, NULL), 0);
        shared->references = 2;
        handoff.shared = shared;
        pte_rendezvous_wait(&handoff.point);
        PTE_CHECK_EQ(pte_drop_reference(shared), 0);
        pte_rendezvous_wait(&handoff.point);
    }
    handoff.stop = 1;
    pte_rendezvous_wait(&handoff.point);
    PTE_CHECK_EQ(pthread_join(thread, &result), 0);
    PTE_CHECK_EQ((intptr_t)result, 0);
    PTE_CHECK_EQ(pte_kernel_objects(), baseline);
    return 0;
}

static void *pte_barrier_peer(void *argument)
{
    struct pte_handoff *handoff = argument;

    if (pte_pin_self(1) != 0)
        return (void *)1;
    for (;;) {
        int result;

        pte_rendezvous_wait(&handoff->point);
        if (handoff->stop)
            return NULL;
        result = pthread_barrier_wait(handoff->barrier);
        if (result == PTHREAD_BARRIER_SERIAL_THREAD)
            result = pthread_barrier_destroy(handoff->barrier);
        if (result != 0)
            return (void *)(intptr_t)result;
        pte_rendezvous_wait(&handoff->point);
    }
}

static int pte_test_barrier_handoff(void)
{
    struct pte_handoff handoff;
    pthread_t thread;
    void *result;
    int baseline;
    int cycle;

    PTE_CHECK_EQ(pte_pin_self(0), 0);
    baseline = pte_kernel_objects();
    handoff.stop = 0;
    pte_rendezvous_init(&handoff.point, 2U);
    PTE_CHECK_EQ(pthread_create(&thread, NULL, pte_barrier_peer, &handoff),
                 0);
    for (cycle = 0; cycle < PTE_HANDOFF_CYCLES; ++cycle) {
        pthread_barrier_t barrier;
        int waited;

        PTE_CHECK_EQ(pthread_barrier_init(&barrier, NULL, 2U), 0);
        handoff.barrier = &barrier;
        pte_rendezvous_wait(&handoff.point);
        waited = pthread_barrier_wait(&barrier);
        if (waited == PTHREAD_BARRIER_SERIAL_THREAD)
            waited = pthread_barrier_destroy(&barrier);
        PTE_CHECK_EQ(waited, 0);
        pte_rendezvous_wait(&handoff.point);
    }
    handoff.stop = 1;
    pte_rendezvous_wait(&handoff.point);
    PTE_CHECK_EQ(pthread_join(thread, &result), 0);
    PTE_CHECK_EQ((intptr_t)result, 0);
    PTE_CHECK_EQ(pte_kernel_objects(), baseline);
    return 0;
}

struct pte_broadcast {
    pthread_mutex_t mutex;
    pthread_cond_t *cond;
    int waiting;
    int released;
};

static void *pte_broadcast_waiter(void *argument)
{
    struct pte_broadcast *context = argument;
    int result = pthread_mutex_lock(&context->mutex);

    ++context->waiting;
    while (result == 0 && context->released == 0)
        result = pthread_cond_wait(context->cond, &context->mutex);
    if (result == 0)
        result = pthread_mutex_unlock(&context->mutex);
    return (void *)(intptr_t)result;
}

/* The broadcast-then-destroy example from the pthread_cond_destroy rationale. */
static int pte_test_cond_handoff(void)
{
    int baseline;
    int cycle;

    (void)pthread_self();
    baseline = pte_kernel_objects();
    for (cycle = 0; cycle < 500; ++cycle) {
        struct pte_broadcast context;
        pthread_cond_t cond;
        pthread_t threads[3];
        void *result;
        int index;

        context.cond = &cond;
        context.waiting = 0;
        context.released = 0;
        PTE_CHECK_EQ(pthread_mutex_init(&context.mutex, NULL), 0);
        PTE_CHECK_EQ(pthread_cond_init(&cond, NULL), 0);
        for (index = 0; index < 3; ++index)
            PTE_CHECK_EQ(pthread_create(&threads[index], NULL,
                                        pte_broadcast_waiter, &context),
                         0);
        PTE_CHECK_EQ(pthread_mutex_lock(&context.mutex), 0);
        while (context.waiting != 3) {
            PTE_CHECK_EQ(pthread_mutex_unlock(&context.mutex), 0);
            pte_sleep_us(50U);
            PTE_CHECK_EQ(pthread_mutex_lock(&context.mutex), 0);
        }
        context.released = 1;
        PTE_CHECK_EQ(pthread_cond_broadcast(&cond), 0);
        PTE_CHECK_EQ(pthread_mutex_unlock(&context.mutex), 0);
        PTE_CHECK_EQ(pthread_cond_destroy(&cond), 0);
        for (index = 0; index < 3; ++index) {
            PTE_CHECK_EQ(pthread_join(threads[index], &result), 0);
            PTE_CHECK_EQ((intptr_t)result, 0);
        }
        PTE_CHECK_EQ(pthread_mutex_destroy(&context.mutex), 0);
    }
    PTE_CHECK_EQ(pte_kernel_objects(), baseline);
    return 0;
}

const struct pte_case pte_uid_cases[] = {
    {"uid_thread_join", pte_test_thread_join, 120U},
    {"uid_thread_detach", pte_test_thread_detach, 120U},
    {"uid_thread_cancel", pte_test_thread_cancel, 60U},
    {"uid_thread_exhaustion", pte_test_thread_exhaustion, 120U},
    {"uid_mutex", pte_test_mutex, 60U},
    {"uid_other_objects", pte_test_other_objects, 120U},
    {"uid_keys", pte_test_keys, 30U},
    {"uid_sem_handoff", pte_test_sem_handoff, 60U},
    {"uid_mutex_handoff", pte_test_mutex_handoff, 60U},
    {"uid_barrier_handoff", pte_test_barrier_handoff, 60U},
    {"uid_cond_handoff", pte_test_cond_handoff, 60U},
    {NULL, NULL, 0U},
};
