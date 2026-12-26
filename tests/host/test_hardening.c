/* Host regressions for the defects found by tests/vita/hardening. */
#include "pte_backend.h"
#include "pte_backend_host_test.h"
#include "pte_internal.h"
#include "test.h"

#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timeb.h>

enum {
    WAIT_LIMIT = 1000000,
    HANDOFF_CYCLES = 3000,
    FOREIGN_CYCLES = 2000
};

int test_once_exceptions(void);

static int wait_until_set(atomic_int *value)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        if (atomic_load_explicit(value, memory_order_acquire) != 0)
            return 0;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static int wait_until(int (*condition)(void))
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        if (condition() != 0)
            return 0;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static int wait_for_parked(const void *address, size_t expected)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        if (pte_lot_waiter_count(address) == expected)
            return 0;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static struct timespec realtime_after_us(uint64_t microseconds)
{
    pte_os_time_us_t now = 0;
    struct timespec result;

    (void)pte_os_clock_get(PTE_OS_CLOCK_REALTIME, &now);
    now += microseconds;
    result.tv_sec = (time_t)(now / UINT64_C(1000000));
    result.tv_nsec = (long)(now % UINT64_C(1000000)) * 1000L;
    return result;
}

struct cond_probe {
    pte_pthread_mutex_t mutex;
    pte_pthread_cond_t *cond;
    int result;
};

static void *cond_waiter(void *argument)
{
    struct cond_probe *probe = argument;

    probe->result = PTE_API(pthread_mutex_lock)(&probe->mutex);
    if (probe->result == 0)
        probe->result = PTE_API(pthread_cond_wait)(probe->cond,
                                                   &probe->mutex);
    if (probe->result == 0)
        probe->result = PTE_API(pthread_mutex_unlock)(&probe->mutex);
    return NULL;
}

/* A woken waiter that has not run yet is no longer blocked: it neither pins
 * the mutex binding nor makes the condition variable busy. */
static int cond_woken_waiter_does_not_count_as_blocked(void)
{
    pte_pthread_cond_t cond = NULL;
    pte_pthread_mutex_t other = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct cond_probe probe;
    struct timespec deadline;
    pte_pthread_t thread;
    size_t objects_before;

    (void)PTE_API(pthread_self)();
    objects_before = pte_host_object_count();
    PTE_EXPECT_EQ(PTE_API(pthread_cond_init)(&cond, NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_init)(&probe.mutex, NULL), 0);
    probe.cond = &cond;
    probe.result = -1;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, NULL, cond_waiter, &probe),
                  0);
    while (pte_cond_waiter_count(&cond) != 1U)
        (void)pte_os_yield();
    pte_host_pause_next_cond_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_cond_signal)(&cond), 0);
    PTE_EXPECT_EQ(wait_until(pte_host_cond_resolution_is_paused), 0);

    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&other), 0);
    deadline = realtime_after_us(1000U);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_timedwait)(&cond, &other, &deadline),
                  ETIMEDOUT);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&other), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&cond), 0);
    PTE_EXPECT_TRUE(cond == NULL);

    pte_host_release_cond_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&probe.mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&other), 0);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    return 0;
}

static void *sem_waiter(void *argument)
{
    return (void *)(intptr_t)PTE_API(sem_wait)(argument);
}

static int sem_destroy_succeeds_while_a_released_waiter_returns(void)
{
    pte_sem_t sem = NULL;
    pte_pthread_t thread;
    void *result = NULL;
    size_t objects_before = pte_host_object_count();
    int value = 0;

    PTE_EXPECT_EQ(PTE_API(sem_init)(&sem, 0, 0U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, NULL, sem_waiter, &sem),
                  0);
    while (value != -1) {
        PTE_EXPECT_EQ(PTE_API(sem_getvalue)(&sem, &value), 0);
        (void)pte_os_yield();
    }
    pte_host_pause_next_sem_resolution();
    PTE_EXPECT_EQ(PTE_API(sem_post)(&sem), 0);
    PTE_EXPECT_EQ(wait_until(pte_host_sem_resolution_is_paused), 0);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&sem), 0);
    pte_host_release_sem_resolution();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ((intptr_t)result, 0);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    return 0;
}

struct handoff {
    atomic_int turn;
    void *object;
    int result;
};

/* Both parties hold one reference; whoever drops the last one destroys. */
struct shared_object {
    pte_pthread_mutex_t mutex;
    int references;
};

static int drop_reference(struct shared_object *shared)
{
    int last;

    if (PTE_API(pthread_mutex_lock)(&shared->mutex) != 0)
        return 1;
    last = --shared->references == 0;
    if (PTE_API(pthread_mutex_unlock)(&shared->mutex) != 0)
        return 2;
    if (last != 0) {
        if (PTE_API(pthread_mutex_destroy)(&shared->mutex) != 0)
            return 3;
        free(shared);
    }
    return 0;
}

static int cross_barrier(pte_pthread_barrier_t *barrier)
{
    int result = PTE_API(pthread_barrier_wait)(barrier);

    if (result == PTE_PTHREAD_BARRIER_SERIAL_THREAD)
        result = PTE_API(pthread_barrier_destroy)(barrier);
    return result;
}

static int run_handoff(struct handoff *handoff, int side, int cycle)
{
    int turn = cycle * 2 + 1;

    if (side == 0) {
        atomic_store_explicit(&handoff->turn, turn, memory_order_release);
    } else {
        while (atomic_load_explicit(&handoff->turn, memory_order_acquire) <
               turn)
            continue;
    }
    return 0;
}

static void *mutex_handoff_peer(void *argument)
{
    struct handoff *handoff = argument;
    int cycle;

    for (cycle = 0; cycle < HANDOFF_CYCLES && handoff->result == 0; ++cycle) {
        (void)run_handoff(handoff, 1, cycle);
        handoff->result = drop_reference(handoff->object);
        atomic_store_explicit(&handoff->turn, cycle * 2 + 2,
                              memory_order_release);
    }
    return NULL;
}

static void *barrier_handoff_peer(void *argument)
{
    struct handoff *handoff = argument;
    int cycle;

    for (cycle = 0; cycle < HANDOFF_CYCLES && handoff->result == 0; ++cycle) {
        (void)run_handoff(handoff, 1, cycle);
        handoff->result = cross_barrier(handoff->object);
        atomic_store_explicit(&handoff->turn, cycle * 2 + 2,
                              memory_order_release);
    }
    return NULL;
}

static int objects_may_be_destroyed_by_the_last_user(int barrier)
{
    struct handoff handoff;
    pte_pthread_t thread;
    size_t objects_before = pte_host_object_count();
    int cycle;

    atomic_init(&handoff.turn, 0);
    handoff.result = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL,
                      barrier != 0 ? barrier_handoff_peer
                                   : mutex_handoff_peer,
                      &handoff),
                  0);
    for (cycle = 0; cycle < HANDOFF_CYCLES; ++cycle) {
        pte_pthread_barrier_t crossing = NULL;

        if (barrier != 0) {
            PTE_EXPECT_EQ(PTE_API(pthread_barrier_init)(&crossing, NULL, 2U),
                          0);
            handoff.object = &crossing;
            (void)run_handoff(&handoff, 0, cycle);
            PTE_EXPECT_EQ(cross_barrier(&crossing), 0);
        } else {
            struct shared_object *shared = malloc(sizeof(*shared));

            PTE_EXPECT_TRUE(shared != NULL);
            PTE_EXPECT_EQ(PTE_API(pthread_mutex_init)(&shared->mutex, NULL),
                          0);
            shared->references = 2;
            handoff.object = shared;
            (void)run_handoff(&handoff, 0, cycle);
            PTE_EXPECT_EQ(drop_reference(shared), 0);
        }
        while (atomic_load_explicit(&handoff.turn, memory_order_acquire) !=
               cycle * 2 + 2)
            continue;
        PTE_EXPECT_EQ(handoff.result, 0);
    }
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    return 0;
}

struct timed_probe {
    pte_pthread_mutex_t *mutex;
    struct timespec deadline;
    atomic_int done;
    int result;
};

static void *timed_locker(void *argument)
{
    struct timed_probe *probe = argument;

    probe->result = PTE_API(pthread_mutex_timedlock)(probe->mutex,
                                                     &probe->deadline);
    if (probe->result == 0)
        probe->result = PTE_API(pthread_mutex_unlock)(probe->mutex);
    atomic_store_explicit(&probe->done, 1, memory_order_release);
    return NULL;
}

static int timed_waits_cover_the_whole_time_range(void)
{
    const struct timespec expired = {1, 0};
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct timed_probe probe;
    pte_pthread_t thread;

    /* Available: the deadline is irrelevant, however old. */
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_timedlock)(&mutex, &expired), 0);

    probe.mutex = &mutex;
    probe.deadline.tv_sec = -1;
    probe.deadline.tv_nsec = 0;
    atomic_init(&probe.done, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, NULL, timed_locker,
                                          &probe),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, ETIMEDOUT);
    /* A waiter that gave up leaves no trace in the handle. */
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&mutex), 0);
    PTE_EXPECT_TRUE(mutex == PTE_PTHREAD_MUTEX_INITIALIZER);

    /* Beyond the clock's range: wait, do not fail the conversion. */
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&mutex), 0);
    probe.deadline.tv_sec = (time_t)INT64_MAX;
    atomic_store(&probe.done, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, NULL, timed_locker,
                                          &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_parked(&mutex, 1U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), EBUSY);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&mutex), 0);
    PTE_EXPECT_EQ(wait_until_set(&probe.done), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    return 0;
}

struct requeue_probe {
    pte_pthread_mutex_t mutex;
    pte_pthread_cond_t cond;
    struct timespec deadline;
    atomic_int finished;
    int result;
};

static void requeue_cleanup(void *argument)
{
    struct requeue_probe *probe = argument;

    atomic_fetch_add_explicit(&probe->finished, 1, memory_order_release);
    if (PTE_API(pthread_mutex_unlock)(&probe->mutex) != 0)
        probe->result = EPERM;
}

static void *requeue_waiter(void *argument)
{
    struct requeue_probe *probe = argument;
    pte_cleanup_t cleanup;
    int result = PTE_API(pthread_mutex_lock)(&probe->mutex);

    if (result != 0)
        return (void *)(intptr_t)result;
    pte_push_cleanup(&cleanup, requeue_cleanup, probe);
    result = PTE_API(pthread_cond_timedwait)(&probe->cond, &probe->mutex,
                                             &probe->deadline);
    (void)pte_pop_cleanup(1);
    return (void *)(intptr_t)result;
}

static int wait_for_cond_waiters(pte_pthread_cond_t *cond, size_t expected)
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

/* Signaling under the mutex queues the waiter for the mutex.  It then has the
 * signal: a deadline that passes meanwhile does not matter any more. */
static int cond_signal_survives_a_deadline_during_the_relock(void)
{
    struct requeue_probe probe = {PTE_PTHREAD_MUTEX_INITIALIZER,
                                  PTE_PTHREAD_COND_INITIALIZER, {0, 0}, 0, 0};
    pte_pthread_t thread;
    void *result;

    probe.deadline = realtime_after_us(200000U);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, NULL, requeue_waiter,
                                          &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_cond_waiters(&probe.cond, 1U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&probe.mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_signal)(&probe.cond), 0);
    PTE_EXPECT_EQ(pte_cond_waiter_count(&probe.cond), 0U);
    PTE_EXPECT_EQ(pte_lot_waiter_count(&probe.mutex), 1U);
    PTE_EXPECT_EQ(pte_os_delay_us(300000U), PTE_OS_OK);
    PTE_EXPECT_EQ(pte_lot_waiter_count(&probe.mutex), 1U);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&probe.mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_TRUE(result == NULL);
    PTE_EXPECT_TRUE(probe.mutex == PTE_PTHREAD_MUTEX_INITIALIZER);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&probe.cond), 0);
    return 0;
}

/* A waiter canceled after it was queued for the mutex passes the signal on,
 * and still reacquires the mutex before its cleanup handlers run. */
static int cond_cancel_during_the_relock_passes_the_signal_on(void)
{
    struct requeue_probe probe = {PTE_PTHREAD_MUTEX_INITIALIZER,
                                  PTE_PTHREAD_COND_INITIALIZER, {0, 0}, 0, 0};
    pte_pthread_t threads[2];
    void *result;
    int index;

    probe.deadline = realtime_after_us(20000000U);
    for (index = 0; index < 2; ++index) {
        PTE_EXPECT_EQ(PTE_API(pthread_create)(&threads[index], NULL,
                                              requeue_waiter, &probe),
                      0);
        PTE_EXPECT_EQ(wait_for_cond_waiters(&probe.cond, (size_t)index + 1U),
                      0);
    }
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&probe.mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_signal)(&probe.cond), 0);
    PTE_EXPECT_EQ(pte_lot_waiter_count(&probe.mutex), 1U);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(threads[0]), 0);
    PTE_EXPECT_EQ(wait_for_cond_waiters(&probe.cond, 0U), 0);
    PTE_EXPECT_EQ(wait_for_parked(&probe.mutex, 2U), 0);
    PTE_EXPECT_EQ(atomic_load(&probe.finished), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&probe.mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(threads[0], &result), 0);
    PTE_EXPECT_TRUE(result == PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(threads[1], &result), 0);
    PTE_EXPECT_TRUE(result == NULL);
    PTE_EXPECT_EQ(atomic_load(&probe.finished), 2);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_TRUE(probe.mutex == PTE_PTHREAD_MUTEX_INITIALIZER);
    PTE_EXPECT_EQ(PTE_API(pthread_cond_destroy)(&probe.cond), 0);
    return 0;
}

/* Threads may overtake a sleeping waiter, but not forever: this one has to get
 * the mutex although it is only ever free for an instant. */
static int mutex_waiter_is_not_starved(void)
{
    pte_pthread_mutex_t mutex = PTE_PTHREAD_MUTEX_INITIALIZER;
    struct timed_probe probe;
    pte_pthread_t thread;
    int round;

    probe.mutex = &mutex;
    probe.deadline = realtime_after_us(20000000U);
    probe.result = -1;
    atomic_init(&probe.done, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, NULL, timed_locker,
                                          &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_parked(&mutex, 1U), 0);
    for (round = 0; round < 10000 &&
                    atomic_load_explicit(&probe.done,
                                         memory_order_acquire) == 0;
         ++round) {
        PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&mutex), 0);
        PTE_EXPECT_EQ(PTE_API(pthread_mutex_lock)(&mutex), 0);
        PTE_EXPECT_EQ(pte_os_delay_us(500U), PTE_OS_OK);
    }
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&mutex), 0);
    PTE_EXPECT_TRUE(round < 10000);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_TRUE(mutex == PTE_PTHREAD_MUTEX_INITIALIZER);
    return 0;
}

static int recursive_mutex_reports_its_depth_limit(void)
{
    pte_pthread_mutex_t mutex = PTE_PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
    int depth = 0;
    int result;

    while ((result = PTE_API(pthread_mutex_lock)(&mutex)) == 0)
        ++depth;
    PTE_EXPECT_EQ(result, EAGAIN);
    PTE_EXPECT_EQ(depth, 4096);
    while (depth-- != 0)
        PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&mutex), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_unlock)(&mutex), EPERM);
    PTE_EXPECT_EQ(PTE_API(pthread_mutex_destroy)(&mutex), 0);
    return 0;
}

struct rwlock_probe {
    pte_pthread_rwlock_t *rwlock;
    struct timespec deadline;
    int write;
    atomic_int acquired;
    atomic_int release;
    int result;
};

static void *rwlock_locker(void *argument)
{
    struct rwlock_probe *probe = argument;

    probe->result =
        probe->write != 0
            ? PTE_API(pthread_rwlock_timedwrlock)(probe->rwlock,
                                                  &probe->deadline)
            : PTE_API(pthread_rwlock_timedrdlock)(probe->rwlock,
                                                  &probe->deadline);
    if (probe->result != 0)
        return NULL;
    atomic_store_explicit(&probe->acquired, 1, memory_order_release);
    (void)wait_until_set(&probe->release);
    probe->result = PTE_API(pthread_rwlock_unlock)(probe->rwlock);
    return NULL;
}

/* A writer that gives up must admit the readers that queued behind it. */
static int rwlock_timed_out_writer_releases_queued_readers(void)
{
    pte_pthread_rwlock_t rwlock = PTE_PTHREAD_RWLOCK_INITIALIZER;
    struct rwlock_probe writer;
    struct rwlock_probe reader;
    pte_pthread_t writer_thread;
    pte_pthread_t reader_thread;

    memset(&writer, 0, sizeof(writer));
    writer.rwlock = &rwlock;
    writer.write = 1;
    writer.deadline = realtime_after_us(150000U);
    reader = writer;
    reader.write = 0;
    reader.deadline = realtime_after_us(20000000U);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_rdlock)(&rwlock), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&writer_thread, NULL,
                                          rwlock_locker, &writer),
                  0);
    PTE_EXPECT_EQ(wait_for_parked(&rwlock, 1U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&reader_thread, NULL,
                                          rwlock_locker, &reader),
                  0);
    PTE_EXPECT_EQ(wait_for_parked(&rwlock, 2U), 0);
    /* This thread already reads, so it may read again past the writer. */
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_rdlock)(&rwlock), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), 0);

    PTE_EXPECT_EQ(PTE_API(pthread_join)(writer_thread, NULL), 0);
    PTE_EXPECT_EQ(writer.result, ETIMEDOUT);
    PTE_EXPECT_EQ(wait_until_set(&reader.acquired), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), EPERM);
    atomic_store_explicit(&reader.release, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(reader_thread, NULL), 0);
    PTE_EXPECT_EQ(reader.result, 0);
    PTE_EXPECT_TRUE(rwlock == PTE_PTHREAD_RWLOCK_INITIALIZER);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_destroy)(&rwlock), 0);
    return 0;
}

/* Only the blocking calls report a deadlock; the others just find it busy. */
static int rwlock_try_calls_report_busy_to_the_holder(void)
{
    pte_pthread_rwlock_t rwlock = PTE_PTHREAD_RWLOCK_INITIALIZER;

    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_wrlock)(&rwlock), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_trywrlock)(&rwlock), EBUSY);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_tryrdlock)(&rwlock), EBUSY);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_wrlock)(&rwlock), EDEADLK);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_rdlock)(&rwlock), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_trywrlock)(&rwlock), EBUSY);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_destroy)(&rwlock), 0);
    return 0;
}

static int rwlock_tracks_many_holds_per_thread(void)
{
    enum { LOCKS = PTE_READ_HOLDS_INLINE * 3 };
    pte_pthread_rwlock_t locks[LOCKS];
    int round;
    int index;

    for (round = 0; round < 3; ++round) {
        for (index = 0; index < LOCKS; ++index) {
            PTE_EXPECT_EQ(PTE_API(pthread_rwlock_init)(&locks[index], NULL),
                          0);
            PTE_EXPECT_EQ(PTE_API(pthread_rwlock_rdlock)(&locks[index]), 0);
        }
        for (index = 0; index < LOCKS; ++index) {
            PTE_EXPECT_EQ(PTE_API(pthread_rwlock_wrlock)(&locks[index]),
                          EDEADLK);
            PTE_EXPECT_EQ(PTE_API(pthread_rwlock_rdlock)(&locks[index]), 0);
            PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&locks[index]), 0);
        }
        for (index = LOCKS - 1; index >= 0; --index) {
            PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&locks[index]), 0);
            PTE_EXPECT_EQ(PTE_API(pthread_rwlock_destroy)(&locks[index]), 0);
        }
    }
    /* Reinitializing a lock this thread still held drops the old hold. */
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_init)(&locks[0], NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_rdlock)(&locks[0]), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_init)(&locks[0], NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_rdlock)(&locks[0]), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&locks[0]), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_destroy)(&locks[0]), 0);
    return 0;
}

static pte_pthread_key_t visible_keys[3];
static intptr_t visible_seen;
static int visible_self;

static void visible_destructor(void *value)
{
    int own = (int)(intptr_t)value - 1;
    int other;

    visible_self += PTE_API(pthread_getspecific)(visible_keys[own]) != NULL;
    for (other = 0; other < 3; ++other) {
        if (other != own)
            visible_seen += (intptr_t)PTE_API(pthread_getspecific)(
                visible_keys[other]);
    }
}

static void *visible_worker(void *argument)
{
    int index;

    (void)argument;
    for (index = 0; index < 3; ++index)
        (void)PTE_API(pthread_setspecific)(visible_keys[index],
                                           (void *)(intptr_t)(index + 1));
    return NULL;
}

/* Keys 1 and 2 have destructors; key 3 has none and must stay readable. */
static int tsd_destructors_see_the_other_values(void)
{
    pte_pthread_t thread;

    visible_seen = 0;
    visible_self = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_key_create)(&visible_keys[0],
                                              visible_destructor),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_key_create)(&visible_keys[1],
                                              visible_destructor),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_key_create)(&visible_keys[2], NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, NULL, visible_worker,
                                          NULL),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(visible_self, 0);
    /* Twice key 3, plus whichever of keys 1 and 2 was destroyed second. */
    PTE_EXPECT_TRUE(visible_seen == 3 + 3 + 1 || visible_seen == 3 + 3 + 2);
    PTE_EXPECT_EQ(PTE_API(pthread_key_delete)(visible_keys[0]), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_key_delete)(visible_keys[1]), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_key_delete)(visible_keys[2]), 0);
    return 0;
}

static int tsd_keys_are_recycled_without_stale_values(void)
{
    pte_pthread_key_t previous = NULL;
    int cycle;

    for (cycle = 0; cycle < PTE_PTHREAD_KEYS_MAX * 8; ++cycle) {
        pte_pthread_key_t key;

        PTE_EXPECT_EQ(PTE_API(pthread_key_create)(&key, NULL), 0);
        PTE_EXPECT_TRUE(PTE_API(pthread_getspecific)(key) == NULL);
        PTE_EXPECT_EQ(PTE_API(pthread_setspecific)(key, &key), 0);
        PTE_EXPECT_TRUE(PTE_API(pthread_getspecific)(key) == &key);
        PTE_EXPECT_EQ(PTE_API(pthread_key_delete)(key), 0);
        PTE_EXPECT_TRUE(PTE_API(pthread_getspecific)(key) == NULL);
        PTE_EXPECT_EQ(PTE_API(pthread_setspecific)(key, &key), EINVAL);
        PTE_EXPECT_EQ(PTE_API(pthread_key_delete)(key), EINVAL);
        PTE_EXPECT_TRUE(key != previous);
        previous = key;
    }
    return 0;
}

void *vemutls_get_address(void *variable);
void vemutls_register_common(void *variable, size_t size,
                             size_t align, void *initial);

static int emutls_initial = 1234;
static struct pte_emutls_object emutls_word = {
    sizeof(int), sizeof(int), 0U, &emutls_initial};
static struct pte_emutls_object emutls_wide = {200U, 64U, 0U, NULL};
static struct pte_emutls_object emutls_many[40];

static void *emutls_worker(void *argument)
{
    int *word = vemutls_get_address(&emutls_word);
    unsigned char *wide = vemutls_get_address(&emutls_wide);
    size_t index;
    int step;

    if (*word != 1234 || wide[0] != 0U || wide[199] != 0U ||
        (uintptr_t)wide % 64U != 0U)
        return (void *)1;
    for (step = 0; step < 50; ++step) {
        *word = (int)(intptr_t)argument + step;
        memset(wide, step, 200U);
        (void)pte_os_yield();
        if (vemutls_get_address(&emutls_word) != word ||
            vemutls_get_address(&emutls_wide) != wide ||
            *word != (int)(intptr_t)argument + step || wide[199] != step)
            return (void *)2;
    }
    for (index = 0; index < 40U; ++index)
        *(size_t *)vemutls_get_address(&emutls_many[index]) = index;
    for (index = 0; index < 40U; ++index) {
        if (*(size_t *)vemutls_get_address(&emutls_many[index]) != index)
            return (void *)3;
    }
    return NULL;
}

static int emutls_gives_each_thread_its_own_copy(void)
{
    struct pte_emutls_object common = {sizeof(char), 1U, 0U, NULL};
    pte_pthread_t threads[6];
    size_t index;

    for (index = 0; index < 40U; ++index) {
        emutls_many[index].size = sizeof(size_t);
        emutls_many[index].align = sizeof(size_t);
    }
    *(int *)vemutls_get_address(&emutls_word) = 7;
    for (index = 0; index < 6U; ++index)
        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &threads[index], NULL, emutls_worker,
                          (void *)(intptr_t)(index * 1000U)),
                      0);
    for (index = 0; index < 6U; ++index) {
        void *result = NULL;

        PTE_EXPECT_EQ(PTE_API(pthread_join)(threads[index], &result), 0);
        PTE_EXPECT_EQ((intptr_t)result, 0);
    }
    PTE_EXPECT_EQ(*(int *)vemutls_get_address(&emutls_word), 7);

    vemutls_register_common(&common, sizeof(int), sizeof(int),
                            &emutls_initial);
    PTE_EXPECT_EQ(common.size, sizeof(int));
    PTE_EXPECT_EQ(common.align, sizeof(int));
    PTE_EXPECT_EQ(*(int *)vemutls_get_address(&common), 1234);
    return 0;
}

static int foreign_entry(size_t size, void *argument)
{
    atomic_int *count;

    if (size != sizeof(count))
        return 1;
    memcpy(&count, argument, sizeof(count));
    if (PTE_API(pthread_self)() == 0U)
        return 2;
    (void)atomic_fetch_add_explicit(count, 1, memory_order_relaxed);
    return 0;
}

/* Raw threads that end without pthread_exit must not accumulate. */
static int foreign_records_are_reclaimed(void)
{
    size_t objects_before;
    size_t records_before;
    atomic_int count;
    atomic_int *count_pointer = &count;
    int cycle;

    (void)PTE_API(pthread_self)();
    objects_before = pte_host_object_count();
    records_before = pte_registry_live_count();
    atomic_init(&count, 0);
    for (cycle = 0; cycle < FOREIGN_CYCLES; ++cycle) {
        pte_os_uid_t thread = pte_os_thread_create(
            "foreign", foreign_entry, 160, 64U * 1024U, 0U, 0);
        int status = -1;

        PTE_EXPECT_TRUE(thread > 0);
        PTE_EXPECT_EQ(pte_os_thread_start(thread, sizeof(count_pointer),
                                          &count_pointer),
                      PTE_OS_OK);
        PTE_EXPECT_EQ(pte_os_thread_wait(thread, &status, NULL), PTE_OS_OK);
        PTE_EXPECT_EQ(status, 0);
        PTE_EXPECT_EQ(pte_os_thread_delete(thread), PTE_OS_OK);
    }
    PTE_EXPECT_EQ(atomic_load(&count), FOREIGN_CYCLES);
    PTE_EXPECT_TRUE(pte_registry_live_count() - records_before <= 40U);
    PTE_EXPECT_TRUE(pte_host_object_count() - objects_before <= 80U);
    return 0;
}

static pte_pthread_t published_token;

static void *published_token_worker(void *argument)
{
    (void)argument;
    return (void *)(intptr_t)(PTE_API(pthread_self)() == published_token);
}

static int create_publishes_the_token_before_the_thread_runs(void)
{
    int cycle;

    for (cycle = 0; cycle < 500; ++cycle) {
        void *result = NULL;

        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &published_token, NULL, published_token_worker,
                          NULL),
                      0);
        PTE_EXPECT_EQ(PTE_API(pthread_join)(published_token, &result), 0);
        PTE_EXPECT_EQ((intptr_t)result, 1);
    }
    pte_host_fail_next_thread_start(PTE_OS_ERROR_NO_MEMORY);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&published_token, NULL,
                                          published_token_worker, NULL),
                  EAGAIN);
    PTE_EXPECT_EQ(published_token, 0U);
    /* The per-process thread limit arrives as an error of its own. */
    pte_host_fail_next_thread_start(PTE_OS_ERROR_GENERIC);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&published_token, NULL,
                                          published_token_worker, NULL),
                  EAGAIN);
    return 0;
}

static void *report_stack_size(void *arg)
{
    struct pte_os_thread_info info;

    (void)arg;
    if (pte_os_thread_get_info(pte_os_thread_current(), &info) != PTE_OS_OK)
        return NULL;
    return (void *)(uintptr_t)info.stack_size;
}

static int stack_size_with(const pte_pthread_attr_t *attr, size_t expected)
{
    pte_pthread_t thread;
    void *result = NULL;

    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, attr, report_stack_size,
                                          NULL),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, expected);
    return 0;
}

static int default_stack_size_follows_the_sdk_variable(void)
{
    const size_t minimum = (size_t)PTE_PTHREAD_STACK_MIN;
    const size_t chosen = (size_t)1024U * 1024U;
    pte_pthread_attr_t attr;
    int result = stack_size_with(NULL, minimum);

    PTE_EXPECT_EQ(PTE_API(pthread_attr_init)(&attr), 0);
    PTE_API(_pthread_stack_default_user) = (unsigned int)chosen;
    if (result == 0)
        result = stack_size_with(NULL, chosen);
    /* As in the SDK, only without attributes. */
    if (result == 0)
        result = stack_size_with(&attr, minimum);
    PTE_API(_pthread_stack_default_user) = 1U;
    if (result == 0)
        result = stack_size_with(NULL, minimum);
    PTE_API(_pthread_stack_default_user) = 0U;
    PTE_EXPECT_EQ(PTE_API(pthread_attr_destroy)(&attr), 0);
    return result;
}

struct nocancel_wait {
    pte_sem_t sem;
    atomic_int started;
    atomic_int returned;
};

static void *nocancel_waiter(void *arg)
{
    struct nocancel_wait *wait = arg;

    atomic_store(&wait->started, 1);
    if (PTE_API(sem_wait_nocancel)(&wait->sem) == 0)
        atomic_store(&wait->returned, 1);
    PTE_API(pthread_testcancel)();
    return NULL;
}

static int sem_wait_nocancel_waits_through_a_cancel(void)
{
    struct nocancel_wait wait;
    pte_pthread_t thread;
    void *result = NULL;

    atomic_init(&wait.started, 0);
    atomic_init(&wait.returned, 0);
    PTE_EXPECT_EQ(PTE_API(sem_init)(&wait.sem, 0, 0U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(&thread, NULL, nocancel_waiter,
                                          &wait),
                  0);
    PTE_EXPECT_EQ(wait_until_set(&wait.started), 0);
    PTE_EXPECT_EQ(pte_os_delay_us(20000U), PTE_OS_OK);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
    PTE_EXPECT_EQ(pte_os_delay_us(20000U), PTE_OS_OK);
    PTE_EXPECT_EQ(atomic_load(&wait.returned), 0);
    PTE_EXPECT_EQ(PTE_API(sem_post)(&wait.sem), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ(atomic_load(&wait.returned), 1);
    PTE_EXPECT_TRUE(result == PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(PTE_API(sem_destroy)(&wait.sem), 0);
    return 0;
}

static int sdk_functions_are_there(void)
{
    struct timeb time;
    struct timespec now;
    pte_cpu_set_t set = 0x05;
    pte_os_time_us_t before;

    PTE_EXPECT_EQ(PTE_API(__sched_cpucount)(&set), 2);
    set = 0x18;
    PTE_EXPECT_EQ(PTE_API(__sched_cpucount)(&set), 1);
    PTE_EXPECT_EQ(pte_os_clock_get(PTE_OS_CLOCK_REALTIME, &before),
                  PTE_OS_OK);
    PTE_EXPECT_EQ(PTE_API(ftime)(&time), 0);
    now.tv_sec = (time_t)(before / 1000000U);
    PTE_EXPECT_TRUE(time.time == now.tv_sec || time.time == now.tv_sec + 1);
    PTE_EXPECT_TRUE(time.millitm < 1000U);
    PTE_EXPECT_TRUE(PTE_API(pthread_timechange_handler_np)(NULL) == NULL);
    PTE_API(pthread_terminate)();
    return stack_size_with(NULL, (size_t)PTE_PTHREAD_STACK_MIN);
}

static int schedprio_changes_only_the_priority(void)
{
    pte_pthread_t self = PTE_API(pthread_self)();
    struct pte_sched_param param = {0};
    int policy = -1;

    PTE_EXPECT_EQ(PTE_API(pthread_setschedprio)(self, 170), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_getschedparam)(self, &policy, &param), 0);
    PTE_EXPECT_EQ(policy, PTE_SCHED_OTHER);
    PTE_EXPECT_EQ(param.sched_priority, 170);
    PTE_EXPECT_EQ(PTE_API(pthread_setschedprio)(self, 5), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_setschedprio)(
                      self, PTE_PTHREAD_PRIORITY_DEFAULT),
                  0);
    return 0;
}

int test_hardening_suite(void)
{
    int result = cond_woken_waiter_does_not_count_as_blocked();

    if (result == 0)
        result = sem_destroy_succeeds_while_a_released_waiter_returns();
    if (result == 0)
        result = objects_may_be_destroyed_by_the_last_user(0);
    if (result == 0)
        result = objects_may_be_destroyed_by_the_last_user(1);
    if (result == 0)
        result = timed_waits_cover_the_whole_time_range();
    if (result == 0)
        result = cond_signal_survives_a_deadline_during_the_relock();
    if (result == 0)
        result = cond_cancel_during_the_relock_passes_the_signal_on();
    if (result == 0)
        result = mutex_waiter_is_not_starved();
    if (result == 0)
        result = recursive_mutex_reports_its_depth_limit();
    if (result == 0)
        result = rwlock_timed_out_writer_releases_queued_readers();
    if (result == 0)
        result = rwlock_try_calls_report_busy_to_the_holder();
    if (result == 0)
        result = rwlock_tracks_many_holds_per_thread();
    if (result == 0)
        result = tsd_destructors_see_the_other_values();
    if (result == 0)
        result = tsd_keys_are_recycled_without_stale_values();
    if (result == 0)
        result = emutls_gives_each_thread_its_own_copy();
    if (result == 0)
        result = foreign_records_are_reclaimed();
    if (result == 0)
        result = create_publishes_the_token_before_the_thread_runs();
    if (result == 0)
        result = schedprio_changes_only_the_priority();
    if (result == 0)
        result = default_stack_size_follows_the_sdk_variable();
    if (result == 0)
        result = sem_wait_nocancel_waits_through_a_cancel();
    if (result == 0)
        result = sdk_functions_are_there();
    if (result == 0)
        result = test_once_exceptions();
    return result;
}
