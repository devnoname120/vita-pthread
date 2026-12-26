#include "pte_backend.h"
#include "pte_backend_host_test.h"
#include "pte_internal.h"
#include "test.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>


enum {
    RW_READER_THREADS = 4,
    SPIN_THREADS = 4,
    SPIN_ITERATIONS = 20000,
    WAIT_LIMIT = 1000000
};

enum rw_operation {
    RW_READ,
    RW_WRITE,
    RW_TIMED_READ,
    RW_TIMED_WRITE,
    RW_UNLOCK_ONLY
};

struct rw_probe {
    pte_pthread_rwlock_t *rwlock;
    enum rw_operation operation;
    struct timespec deadline;
    atomic_int ready;
    atomic_int entered;
    atomic_int release;
    atomic_int done;
    atomic_int *readers;
    atomic_int *writers;
    atomic_int *peak_readers;
    atomic_int *violations;
    int result;
    int unlock_result;
};

struct rw_churn_probe {
    pte_pthread_rwlock_t *rwlock;
    atomic_int *start;
    atomic_int *stop;
    atomic_int passes;
    int result;
};

struct spin_counter_probe {
    pte_pthread_spinlock_t *spin;
    int *counter;
    int iterations;
    int result;
};

struct spin_probe {
    pte_pthread_spinlock_t *spin;
    atomic_int ready;
    atomic_int acquired;
    int unlock_only;
    int result;
    int unlock_result;
};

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

static int wait_for_positive(atomic_int *value)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        if (atomic_load_explicit(value, memory_order_acquire) > 0)
            return 0;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static int wait_for_write_waiters(pte_pthread_rwlock_t *rwlock,
                                  unsigned expected)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        if (pte_lot_waiter_count(rwlock) == expected)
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

static void update_peak(atomic_int *peak, int value)
{
    int observed = atomic_load_explicit(peak, memory_order_relaxed);

    while (observed < value &&
           !atomic_compare_exchange_weak_explicit(
               peak, &observed, value, memory_order_relaxed,
               memory_order_relaxed)) {
    }
}

static void rw_probe_init(struct rw_probe *probe,
                          pte_pthread_rwlock_t *rwlock,
                          enum rw_operation operation)
{
    probe->rwlock = rwlock;
    probe->operation = operation;
    probe->deadline.tv_sec = 0;
    probe->deadline.tv_nsec = 0;
    atomic_init(&probe->ready, 0);
    atomic_init(&probe->entered, 0);
    atomic_init(&probe->release, 0);
    atomic_init(&probe->done, 0);
    probe->readers = NULL;
    probe->writers = NULL;
    probe->peak_readers = NULL;
    probe->violations = NULL;
    probe->result = -1;
    probe->unlock_result = -1;
}

static void *rw_worker(void *value)
{
    struct rw_probe *probe = value;

    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    if (probe->operation == RW_READ)
        probe->result = PTE_API(pthread_rwlock_rdlock)(probe->rwlock);
    else if (probe->operation == RW_WRITE)
        probe->result = PTE_API(pthread_rwlock_wrlock)(probe->rwlock);
    else if (probe->operation == RW_TIMED_READ)
        probe->result = PTE_API(pthread_rwlock_timedrdlock)(
            probe->rwlock, &probe->deadline);
    else if (probe->operation == RW_TIMED_WRITE)
        probe->result = PTE_API(pthread_rwlock_timedwrlock)(
            probe->rwlock, &probe->deadline);
    else
        probe->result = PTE_API(pthread_rwlock_unlock)(probe->rwlock);

    if (probe->result == 0 && probe->operation != RW_UNLOCK_ONLY) {
        if (probe->operation == RW_READ ||
            probe->operation == RW_TIMED_READ) {
            int readers = atomic_fetch_add_explicit(
                              probe->readers, 1, memory_order_acq_rel) +
                          1;

            update_peak(probe->peak_readers, readers);
            if (atomic_load_explicit(probe->writers,
                                     memory_order_acquire) != 0)
                (void)atomic_fetch_add_explicit(
                    probe->violations, 1, memory_order_relaxed);
        } else {
            if (atomic_fetch_add_explicit(
                    probe->writers, 1, memory_order_acq_rel) != 0 ||
                atomic_load_explicit(probe->readers,
                                     memory_order_acquire) != 0)
                (void)atomic_fetch_add_explicit(
                    probe->violations, 1, memory_order_relaxed);
        }
        atomic_store_explicit(&probe->entered, 1, memory_order_release);
        while (atomic_load_explicit(&probe->release,
                                    memory_order_acquire) == 0)
            (void)pte_os_yield();
        if (probe->operation == RW_READ ||
            probe->operation == RW_TIMED_READ)
            (void)atomic_fetch_sub_explicit(
                probe->readers, 1, memory_order_acq_rel);
        else
            (void)atomic_fetch_sub_explicit(
                probe->writers, 1, memory_order_acq_rel);
        probe->unlock_result = PTE_API(pthread_rwlock_unlock)(
            probe->rwlock);
    }
    atomic_store_explicit(&probe->done, 1, memory_order_release);
    return NULL;
}

static void *rw_churn_worker(void *value)
{
    struct rw_churn_probe *probe = value;

    while (atomic_load_explicit(probe->start, memory_order_acquire) == 0)
        (void)pte_os_yield();
    probe->result = 0;
    while (atomic_load_explicit(probe->stop, memory_order_acquire) == 0) {
        int result = PTE_API(pthread_rwlock_rdlock)(probe->rwlock);

        if (result != 0) {
            probe->result = result;
            break;
        }
        (void)atomic_fetch_add_explicit(&probe->passes, 1,
                                        memory_order_relaxed);
        result = PTE_API(pthread_rwlock_unlock)(probe->rwlock);
        if (result != 0) {
            probe->result = result;
            break;
        }
    }
    return NULL;
}

static void *spin_counter_worker(void *value)
{
    struct spin_counter_probe *probe = value;
    int iteration;

    probe->result = 0;
    for (iteration = 0; iteration < probe->iterations; ++iteration) {
        int result = PTE_API(pthread_spin_lock)(probe->spin);

        if (result != 0) {
            probe->result = result;
            return NULL;
        }
        ++*probe->counter;
        result = PTE_API(pthread_spin_unlock)(probe->spin);
        if (result != 0) {
            probe->result = result;
            return NULL;
        }
    }
    return NULL;
}

static void *spin_worker(void *value)
{
    struct spin_probe *probe = value;

    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    if (probe->unlock_only != 0) {
        probe->result = PTE_API(pthread_spin_unlock)(probe->spin);
        return NULL;
    }
    probe->result = PTE_API(pthread_spin_lock)(probe->spin);
    if (probe->result == 0) {
        atomic_store_explicit(&probe->acquired, 1, memory_order_release);
        probe->unlock_result = PTE_API(pthread_spin_unlock)(probe->spin);
    }
    return NULL;
}

static int rwlock_attributes_and_initialization(void)
{
    pte_pthread_rwlockattr_t attr = NULL;
    pte_pthread_rwlock_t explicit_lock = NULL;
    pte_pthread_rwlock_t static_lock = PTE_PTHREAD_RWLOCK_INITIALIZER;
    pte_pthread_rwlock_t untouched = PTE_PTHREAD_RWLOCK_INITIALIZER;
    size_t objects_before;
    int pshared = -1;

    PTE_EXPECT_EQ(pte_runtime_ensure(), 0);
    PTE_EXPECT_TRUE(PTE_API(pthread_self)() != 0U);
    objects_before = pte_host_object_count();
    PTE_EXPECT_EQ(PTE_API(pthread_rwlockattr_init)(&attr), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlockattr_getpshared)(&attr, &pshared), 0);
    PTE_EXPECT_EQ(pshared, PTE_PTHREAD_PROCESS_PRIVATE);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlockattr_setpshared)(
                      &attr, PTE_PTHREAD_PROCESS_SHARED),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlockattr_getpshared)(&attr, &pshared), 0);
    PTE_EXPECT_EQ(pshared, PTE_PTHREAD_PROCESS_SHARED);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlockattr_setpshared)(&attr, 42), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_init)(&explicit_lock, &attr), 0);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_destroy)(&explicit_lock), 0);
    PTE_EXPECT_TRUE(explicit_lock == NULL);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);

    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_rdlock)(&static_lock), 0);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&static_lock), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_destroy)(&static_lock), 0);
    PTE_EXPECT_TRUE(static_lock == NULL);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_destroy)(&untouched), 0);
    PTE_EXPECT_TRUE(untouched == NULL);
    PTE_EXPECT_EQ(pte_host_object_count(), objects_before);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlockattr_destroy)(&attr), 0);
    return 0;
}

static int rwlock_parallel_readers_and_exclusive_writer(void)
{
    pte_pthread_rwlock_t rwlock = PTE_PTHREAD_RWLOCK_INITIALIZER;
    struct rw_probe readers_probe[2];
    struct rw_probe writer_probe;
    pte_pthread_t readers_thread[2];
    pte_pthread_t writer_thread;
    atomic_int readers;
    atomic_int writers;
    atomic_int peak_readers;
    atomic_int violations;
    int index;

    atomic_init(&readers, 0);
    atomic_init(&writers, 0);
    atomic_init(&peak_readers, 0);
    atomic_init(&violations, 0);
    for (index = 0; index < 2; ++index) {
        rw_probe_init(&readers_probe[index], &rwlock, RW_READ);
        readers_probe[index].readers = &readers;
        readers_probe[index].writers = &writers;
        readers_probe[index].peak_readers = &peak_readers;
        readers_probe[index].violations = &violations;
        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &readers_thread[index], NULL, rw_worker,
                          &readers_probe[index]),
                      0);
        PTE_EXPECT_EQ(wait_for_atomic(&readers_probe[index].entered, 1), 0);
    }
    PTE_EXPECT_TRUE(atomic_load_explicit(
                        &peak_readers, memory_order_acquire) >= 2);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_trywrlock)(&rwlock), EBUSY);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_tryrdlock)(&rwlock), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), 0);

    rw_probe_init(&writer_probe, &rwlock, RW_WRITE);
    writer_probe.readers = &readers;
    writer_probe.writers = &writers;
    writer_probe.peak_readers = &peak_readers;
    writer_probe.violations = &violations;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &writer_thread, NULL, rw_worker, &writer_probe),
                  0);
    PTE_EXPECT_EQ(wait_for_atomic(&writer_probe.ready, 1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_destroy)(&rwlock), EBUSY);
    for (index = 0; index < 1000; ++index) {
        PTE_EXPECT_EQ(atomic_load_explicit(
                          &writer_probe.entered, memory_order_acquire),
                      0);
        (void)pte_os_yield();
    }
    for (index = 0; index < 2; ++index)
        atomic_store_explicit(&readers_probe[index].release, 1,
                              memory_order_release);
    for (index = 0; index < 2; ++index) {
        PTE_EXPECT_EQ(PTE_API(pthread_join)(readers_thread[index], NULL), 0);
        PTE_EXPECT_EQ(readers_probe[index].result, 0);
        PTE_EXPECT_EQ(readers_probe[index].unlock_result, 0);
    }
    PTE_EXPECT_EQ(wait_for_atomic(&writer_probe.entered, 1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_tryrdlock)(&rwlock), EBUSY);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_trywrlock)(&rwlock), EBUSY);
    atomic_store_explicit(&writer_probe.release, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(writer_thread, NULL), 0);
    PTE_EXPECT_EQ(writer_probe.result, 0);
    PTE_EXPECT_EQ(writer_probe.unlock_result, 0);
    PTE_EXPECT_EQ(atomic_load_explicit(&violations, memory_order_acquire), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_destroy)(&rwlock), 0);
    return 0;
}

static int rwlock_timed_and_ownership_errors(void)
{
    pte_pthread_rwlock_t rwlock = PTE_PTHREAD_RWLOCK_INITIALIZER;
    struct rw_probe probe;
    pte_pthread_t thread;
    atomic_int readers;
    atomic_int writers;
    atomic_int peak_readers;
    atomic_int violations;
    struct timespec invalid = {0, 1000000000L};
    struct timespec expired;

    atomic_init(&readers, 0);
    atomic_init(&writers, 0);
    atomic_init(&peak_readers, 0);
    atomic_init(&violations, 0);

    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_wrlock)(&rwlock), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_wrlock)(&rwlock), EDEADLK);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_rdlock)(&rwlock), EDEADLK);
    rw_probe_init(&probe, &rwlock, RW_TIMED_READ);
    probe.deadline = realtime_after_us(INT64_C(20000));
    probe.readers = &readers;
    probe.writers = &writers;
    probe.peak_readers = &peak_readers;
    probe.violations = &violations;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, rw_worker, &probe),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, ETIMEDOUT);

    rw_probe_init(&probe, &rwlock, RW_UNLOCK_ONLY);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, rw_worker, &probe),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    /* Another thread can end the write lock. */
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), EPERM);

    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_rdlock)(&rwlock), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_wrlock)(&rwlock), EDEADLK);
    rw_probe_init(&probe, &rwlock, RW_UNLOCK_ONLY);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, rw_worker, &probe),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, EPERM);
    rw_probe_init(&probe, &rwlock, RW_TIMED_WRITE);
    probe.deadline = realtime_after_us(INT64_C(20000));
    probe.readers = &readers;
    probe.writers = &writers;
    probe.peak_readers = &peak_readers;
    probe.violations = &violations;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, rw_worker, &probe),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, ETIMEDOUT);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), 0);

    expired = realtime_after_us(-INT64_C(1000));
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_timedrdlock)(
                      &rwlock, &expired),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_timedwrlock)(
                      &rwlock, &expired),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), 0);

    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_timedrdlock)(&rwlock, &invalid),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_timedwrlock)(&rwlock, &invalid),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), EPERM);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_destroy)(&rwlock), 0);
    return 0;
}

static int rwlock_recursive_reader_does_not_deadlock_writer_queue(void)
{
    pte_pthread_rwlock_t rwlock = PTE_PTHREAD_RWLOCK_INITIALIZER;
    struct rw_probe writer;
    pte_pthread_t thread;
    atomic_int readers;
    atomic_int writers;
    atomic_int peak_readers;
    atomic_int violations;

    atomic_init(&readers, 0);
    atomic_init(&writers, 0);
    atomic_init(&peak_readers, 0);
    atomic_init(&violations, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_rdlock)(&rwlock), 0);
    rw_probe_init(&writer, &rwlock, RW_WRITE);
    writer.readers = &readers;
    writer.writers = &writers;
    writer.peak_readers = &peak_readers;
    writer.violations = &violations;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, rw_worker, &writer),
                  0);
    PTE_EXPECT_EQ(wait_for_write_waiters(&rwlock, 1U), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_tryrdlock)(&rwlock), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), 0);
    PTE_EXPECT_EQ(atomic_load_explicit(
                      &writer.entered, memory_order_acquire),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_unlock)(&rwlock), 0);
    PTE_EXPECT_EQ(wait_for_atomic(&writer.entered, 1), 0);
    atomic_store_explicit(&writer.release, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(writer.result, 0);
    PTE_EXPECT_EQ(writer.unlock_result, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_destroy)(&rwlock), 0);
    return 0;
}

static int rwlock_writer_progress(void)
{
    pte_pthread_rwlock_t rwlock = PTE_PTHREAD_RWLOCK_INITIALIZER;
    struct rw_churn_probe churn[RW_READER_THREADS];
    struct rw_probe writer;
    pte_pthread_t reader_threads[RW_READER_THREADS];
    pte_pthread_t writer_thread;
    atomic_int start;
    atomic_int stop;
    atomic_int readers;
    atomic_int writers;
    atomic_int peak_readers;
    atomic_int violations;
    int index;

    atomic_init(&start, 0);
    atomic_init(&stop, 0);
    atomic_init(&readers, 0);
    atomic_init(&writers, 0);
    atomic_init(&peak_readers, 0);
    atomic_init(&violations, 0);
    for (index = 0; index < RW_READER_THREADS; ++index) {
        churn[index].rwlock = &rwlock;
        churn[index].start = &start;
        churn[index].stop = &stop;
        atomic_init(&churn[index].passes, 0);
        churn[index].result = -1;
        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &reader_threads[index], NULL, rw_churn_worker,
                          &churn[index]),
                      0);
    }
    atomic_store_explicit(&start, 1, memory_order_release);
    for (index = 0; index < RW_READER_THREADS; ++index)
        PTE_EXPECT_EQ(wait_for_positive(&churn[index].passes), 0);

    rw_probe_init(&writer, &rwlock, RW_WRITE);
    writer.readers = &readers;
    writer.writers = &writers;
    writer.peak_readers = &peak_readers;
    writer.violations = &violations;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &writer_thread, NULL, rw_worker, &writer),
                  0);
    PTE_EXPECT_EQ(wait_for_atomic(&writer.entered, 1), 0);
    atomic_store_explicit(&writer.release, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(writer_thread, NULL), 0);
    PTE_EXPECT_EQ(writer.result, 0);
    PTE_EXPECT_EQ(writer.unlock_result, 0);

    atomic_store_explicit(&stop, 1, memory_order_release);
    for (index = 0; index < RW_READER_THREADS; ++index) {
        PTE_EXPECT_EQ(PTE_API(pthread_join)(reader_threads[index], NULL), 0);
        PTE_EXPECT_EQ(churn[index].result, 0);
    }
    PTE_EXPECT_EQ(PTE_API(pthread_rwlock_destroy)(&rwlock), 0);
    return 0;
}

static int spin_initialization_ownership_and_yield(void)
{
    pte_pthread_spinlock_t spin = NULL;
    pte_pthread_spinlock_t static_spin = PTE_PTHREAD_SPINLOCK_INITIALIZER;
    pte_pthread_spinlock_t untouched = PTE_PTHREAD_SPINLOCK_INITIALIZER;
    struct spin_probe probe;
    pte_pthread_t thread;
    int attempt;

    PTE_EXPECT_EQ(PTE_API(pthread_spin_init)(
                      &spin, PTE_PTHREAD_PROCESS_SHARED),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_destroy)(&spin), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_init)(&spin, 42), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_init)(
                      &spin, PTE_PTHREAD_PROCESS_PRIVATE),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_lock)(&spin), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_trylock)(&spin), EBUSY);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_lock)(&spin), EDEADLK);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_destroy)(&spin), EBUSY);

    probe.spin = &spin;
    atomic_init(&probe.ready, 0);
    atomic_init(&probe.acquired, 0);
    probe.unlock_only = 1;
    probe.result = -1;
    probe.unlock_result = -1;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, spin_worker, &probe),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_TRUE(spin == PTE_PTHREAD_SPINLOCK_INITIALIZER);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_unlock)(&spin), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_destroy)(&spin), 0);
    PTE_EXPECT_TRUE(spin == NULL);

    PTE_EXPECT_EQ(PTE_API(pthread_spin_trylock)(&static_spin), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_unlock)(&static_spin), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_destroy)(&static_spin), 0);
    PTE_EXPECT_TRUE(static_spin == NULL);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_destroy)(&untouched), 0);
    PTE_EXPECT_TRUE(untouched == NULL);

    static_spin = PTE_PTHREAD_SPINLOCK_INITIALIZER;
    PTE_EXPECT_EQ(PTE_API(pthread_spin_lock)(&static_spin), 0);
    probe.spin = &static_spin;
    atomic_init(&probe.ready, 0);
    atomic_init(&probe.acquired, 0);
    probe.unlock_only = 0;
    probe.result = -1;
    probe.unlock_result = -1;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, spin_worker, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_atomic(&probe.ready, 1), 0);
    pte_host_reset_yield_count();
    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        const struct timespec pause = {0, 10000L};

        if (pte_host_yield_count() != 0U)
            break;
        (void)nanosleep(&pause, NULL);
    }
    PTE_EXPECT_TRUE(pte_host_yield_count() != 0U);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_unlock)(&static_spin), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, 0);
    PTE_EXPECT_EQ(probe.unlock_result, 0);
    PTE_EXPECT_EQ(atomic_load_explicit(
                      &probe.acquired, memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_destroy)(&static_spin), 0);
    return 0;
}

static int spin_contention_counter(void)
{
    pte_pthread_spinlock_t spin = PTE_PTHREAD_SPINLOCK_INITIALIZER;
    struct spin_counter_probe probes[SPIN_THREADS];
    pte_pthread_t threads[SPIN_THREADS];
    int counter = 0;
    int index;

    for (index = 0; index < SPIN_THREADS; ++index) {
        probes[index].spin = &spin;
        probes[index].counter = &counter;
        probes[index].iterations = SPIN_ITERATIONS;
        probes[index].result = -1;
        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &threads[index], NULL, spin_counter_worker,
                          &probes[index]),
                      0);
    }
    for (index = 0; index < SPIN_THREADS; ++index) {
        PTE_EXPECT_EQ(PTE_API(pthread_join)(threads[index], NULL), 0);
        PTE_EXPECT_EQ(probes[index].result, 0);
    }
    PTE_EXPECT_EQ(counter, SPIN_THREADS * SPIN_ITERATIONS);
    PTE_EXPECT_EQ(PTE_API(pthread_spin_destroy)(&spin), 0);
    return 0;
}

int test_rwlock_suite(void)
{
    int result = rwlock_attributes_and_initialization();

    if (result != 0)
        return result;
    result = rwlock_parallel_readers_and_exclusive_writer();
    if (result != 0)
        return result;
    result = rwlock_timed_and_ownership_errors();
    if (result != 0)
        return result;
    result = rwlock_recursive_reader_does_not_deadlock_writer_queue();
    if (result != 0)
        return result;
    result = rwlock_writer_progress();
    if (result != 0)
        return result;
    result = spin_initialization_ownership_and_yield();
    if (result != 0)
        return result;
    return spin_contention_counter();
}
