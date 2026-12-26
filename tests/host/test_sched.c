#include "pte_api.h"
#include "pte_backend.h"
#include "pte_backend_host_test.h"
#include "pte_internal.h"
#include "test.h"

#include <errno.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>

enum {
    WAIT_LIMIT = 1000000
};

struct sched_gate {
    atomic_int ready;
    atomic_int release;
};

struct delay_probe {
    atomic_int ready;
    struct timespec interval;
    int result;
};

struct disabled_delay_probe {
    atomic_int ready;
    atomic_int delay_completed;
    struct timespec interval;
    int delay_result;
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

static void sched_gate_init(struct sched_gate *gate)
{
    atomic_init(&gate->ready, 0);
    atomic_init(&gate->release, 0);
}

static void *sched_gate_start(void *value)
{
    struct sched_gate *gate = value;

    atomic_store_explicit(&gate->ready, 1, memory_order_release);
    while (atomic_load_explicit(&gate->release, memory_order_acquire) == 0)
        (void)pte_os_yield();
    return NULL;
}

static void *delay_start(void *value)
{
    struct delay_probe *probe = value;

    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    probe->result = PTE_API(pthread_delay_np)(&probe->interval);
    return (void *)(intptr_t)probe->result;
}

static void *disabled_delay_start(void *value)
{
    struct disabled_delay_probe *probe = value;

    if (PTE_API(pthread_setcancelstate)(
            PTE_PTHREAD_CANCEL_DISABLE, NULL) != 0)
        return (void *)(intptr_t)EIO;
    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    probe->delay_result = PTE_API(pthread_delay_np)(&probe->interval);
    atomic_store_explicit(&probe->delay_completed, 1, memory_order_release);
    if (PTE_API(pthread_setcancelstate)(
            PTE_PTHREAD_CANCEL_ENABLE, NULL) != 0)
        return (void *)(intptr_t)EIO;
    PTE_API(pthread_testcancel)();
    return (void *)(intptr_t)probe->delay_result;
}

static int backend_thread_info(pte_pthread_t thread,
                               struct pte_os_thread_info *info)
{
    struct pte_thread *record = NULL;
    int result = pte_registry_lookup(thread, &record);

    if (result != 0)
        return result;
    result = pte_os_thread_get_info(record->os_thread, info);
    pte_thread_record_release(record);
    return result == PTE_OS_OK ? 0 : pte_map_thread_error(result);
}

static int priority_ranges_validate_policy(void)
{
    PTE_EXPECT_EQ(PTE_API(sched_get_priority_min)(PTE_SCHED_OTHER),
                  PTE_PTHREAD_PRIORITY_MIN);
    PTE_EXPECT_EQ(PTE_API(sched_get_priority_max)(PTE_SCHED_OTHER),
                  PTE_PTHREAD_PRIORITY_MAX);

    PTE_EXPECT_EQ(PTE_API(sched_get_priority_min)(PTE_SCHED_FIFO),
                  PTE_PTHREAD_PRIORITY_MIN);
    PTE_EXPECT_EQ(PTE_API(sched_get_priority_max)(PTE_SCHED_RR),
                  PTE_PTHREAD_PRIORITY_MAX);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sched_get_priority_max)(99), -1);
    PTE_EXPECT_EQ(errno, EINVAL);
    return 0;
}

static int scheduling_round_trip_and_native_mapping(void)
{
    struct sched_gate gate;
    struct pte_os_thread_info info;
    struct pte_sched_param param;
    pte_pthread_t thread;
    int policy = -1;

    sched_gate_init(&gate);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, sched_gate_start, &gate),
                  0);
    PTE_EXPECT_EQ(wait_for_atomic(&gate.ready, 1), 0);
    PTE_EXPECT_EQ(backend_thread_info(thread, &info), 0);
    PTE_EXPECT_EQ(info.priority, 159);
    PTE_EXPECT_EQ(PTE_API(pthread_getschedparam)(thread, &policy, &param), 0);
    PTE_EXPECT_EQ(policy, PTE_SCHED_OTHER);
    PTE_EXPECT_EQ(param.sched_priority, PTE_PTHREAD_PRIORITY_DEFAULT);

    param.sched_priority = PTE_PTHREAD_PRIORITY_MIN;
    PTE_EXPECT_EQ(PTE_API(pthread_setschedparam)(
                      thread, PTE_SCHED_OTHER, &param),
                  0);
    PTE_EXPECT_EQ(backend_thread_info(thread, &info), 0);
    PTE_EXPECT_EQ(info.priority, 191);
    PTE_EXPECT_EQ(PTE_API(pthread_getschedparam)(thread, &policy, &param), 0);
    PTE_EXPECT_EQ(param.sched_priority, PTE_PTHREAD_PRIORITY_MIN);

    param.sched_priority = PTE_PTHREAD_PRIORITY_MAX;
    PTE_EXPECT_EQ(PTE_API(pthread_setschedparam)(
                      thread, PTE_SCHED_OTHER, &param),
                  0);
    PTE_EXPECT_EQ(backend_thread_info(thread, &info), 0);
    PTE_EXPECT_EQ(info.priority, 128);
    PTE_EXPECT_EQ(PTE_API(pthread_getschedparam)(thread, &policy, &param), 0);
    PTE_EXPECT_EQ(param.sched_priority, PTE_PTHREAD_PRIORITY_MAX);

    param.sched_priority = PTE_PTHREAD_PRIORITY_MIN - 1;
    PTE_EXPECT_EQ(PTE_API(pthread_setschedparam)(
                      thread, PTE_SCHED_OTHER, &param),
                  EINVAL);
    param.sched_priority = PTE_PTHREAD_PRIORITY_DEFAULT;
    PTE_EXPECT_EQ(PTE_API(pthread_setschedparam)(
                      thread, PTE_SCHED_FIFO, &param),
                  ENOTSUP);
    PTE_EXPECT_EQ(PTE_API(pthread_setschedparam)(thread, 99, &param), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_setschedparam)(
                      thread, PTE_SCHED_OTHER, NULL),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_getschedparam)(thread, NULL, &param), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_getschedparam)(thread, &policy, NULL), EINVAL);

    atomic_store_explicit(&gate.release, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_getschedparam)(thread, &policy, &param),
                  ESRCH);
    return 0;
}

static int affinity_round_trip_and_validation(void)
{
    struct sched_gate gate;
    struct pte_os_thread_info info;
    pte_cpu_set_t mask;
    pte_pthread_t thread;

    sched_gate_init(&gate);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, sched_gate_start, &gate),
                  0);
    PTE_EXPECT_EQ(wait_for_atomic(&gate.ready, 1), 0);

    mask = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_getaffinity_np)(
                      thread, sizeof(mask), &mask),
                  0);
    PTE_EXPECT_EQ(mask, 7);

    mask = 1;
    PTE_EXPECT_EQ(PTE_API(pthread_setaffinity_np)(
                      thread, sizeof(mask) - 1U, &mask),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_setaffinity_np)(
                      thread, sizeof(mask), NULL),
                  EINVAL);
    mask = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_setaffinity_np)(
                      thread, sizeof(mask), &mask),
                  EINVAL);
    mask = 16;
    PTE_EXPECT_EQ(PTE_API(pthread_setaffinity_np)(
                      thread, sizeof(mask), &mask),
                  EINVAL);

    /* Core 3 is for the kernel to grant or refuse. */
    mask = 8;
    PTE_EXPECT_EQ(PTE_API(pthread_setaffinity_np)(
                      thread, sizeof(mask), &mask),
                  EINVAL);
    pte_host_allow_system_core(1);
    PTE_EXPECT_EQ(PTE_API(pthread_setaffinity_np)(
                      thread, sizeof(mask), &mask),
                  0);
    mask = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_getaffinity_np)(
                      thread, sizeof(mask), &mask),
                  0);
    PTE_EXPECT_EQ(mask, 8);
    mask = 15;
    PTE_EXPECT_EQ(PTE_API(pthread_setaffinity_np)(
                      thread, sizeof(mask), &mask),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_getaffinity_np)(
                      thread, sizeof(mask), &mask),
                  0);
    PTE_EXPECT_EQ(mask, 15);
    PTE_EXPECT_EQ(PTE_API(pthread_num_processors_np)(), 3);
    pte_host_allow_system_core(0);

    mask = 1;
    PTE_EXPECT_EQ(PTE_API(pthread_setaffinity_np)(
                      thread, sizeof(mask), &mask),
                  0);
    PTE_EXPECT_EQ(backend_thread_info(thread, &info), 0);
    PTE_EXPECT_EQ(info.affinity, 1);
    mask = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_getaffinity_np)(
                      thread, sizeof(mask) - 1U, &mask),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_getaffinity_np)(
                      thread, sizeof(mask), NULL),
                  EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_getaffinity_np)(
                      thread, sizeof(mask), &mask),
                  0);
    PTE_EXPECT_EQ(mask, 1);

    mask = 7;
    PTE_EXPECT_EQ(PTE_API(pthread_setaffinity_np)(
                      thread, sizeof(mask), &mask),
                  0);
    mask = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_getaffinity_np)(
                      thread, sizeof(mask), &mask),
                  0);
    PTE_EXPECT_EQ(mask, 7);
    PTE_EXPECT_EQ(PTE_API(pthread_num_processors_np)(), 3);

    atomic_store_explicit(&gate.release, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_getaffinity_np)(
                      thread, sizeof(mask), &mask),
                  ESRCH);
    return 0;
}

static int yield_and_relative_delay(void)
{
    struct timespec interval;
    pte_os_time_us_t before;
    pte_os_time_us_t after;

    pte_host_reset_yield_count();
    PTE_EXPECT_EQ(PTE_API(sched_yield)(), 0);
    PTE_EXPECT_TRUE(pte_host_yield_count() > 0U);

    PTE_EXPECT_EQ(PTE_API(pthread_delay_np)(NULL), EINVAL);
    interval.tv_sec = -1;
    interval.tv_nsec = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_delay_np)(&interval), EINVAL);
    interval.tv_sec = 0;
    interval.tv_nsec = 1000000000L;
    PTE_EXPECT_EQ(PTE_API(pthread_delay_np)(&interval), EINVAL);
    interval.tv_sec = 0;
    interval.tv_nsec = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_delay_np)(&interval), 0);

    interval.tv_sec = 0;
    interval.tv_nsec = 2000000L;
    PTE_EXPECT_EQ(pte_os_clock_get(PTE_OS_CLOCK_MONOTONIC, &before),
                  PTE_OS_OK);
    PTE_EXPECT_EQ(PTE_API(pthread_delay_np)(&interval), 0);
    PTE_EXPECT_EQ(pte_os_clock_get(PTE_OS_CLOCK_MONOTONIC, &after),
                  PTE_OS_OK);
    PTE_EXPECT_TRUE(after >= before + UINT64_C(1000));
    return 0;
}

static int delay_is_a_cancellation_point(void)
{
    struct delay_probe probe;
    pte_pthread_t thread;
    void *result = NULL;

    atomic_init(&probe.ready, 0);
    probe.interval.tv_sec = 5;
    probe.interval.tv_nsec = 0;
    probe.result = 0;
    pte_host_pause_next_event_wait();
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, delay_start, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_atomic(&probe.ready, 1), 0);
    PTE_EXPECT_EQ(wait_for_event_pause(), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
    pte_host_release_event_wait();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result,
                  (uintptr_t)PTE_PTHREAD_CANCELED);
    return 0;
}

static int disabled_delay_preserves_pending_cancellation(void)
{
    struct disabled_delay_probe probe;
    pte_pthread_t thread;
    void *result = NULL;

    atomic_init(&probe.ready, 0);
    atomic_init(&probe.delay_completed, 0);
    probe.interval.tv_sec = 0;
    probe.interval.tv_nsec = 5000000L;
    probe.delay_result = EIO;
    pte_host_pause_next_event_wait();
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, disabled_delay_start, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_atomic(&probe.ready, 1), 0);
    PTE_EXPECT_EQ(wait_for_event_pause(), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
    pte_host_release_event_wait();
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result,
                  (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.delay_completed,
                                      memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(probe.delay_result, 0);
    return 0;
}

static int compatibility_stubs_and_concurrency(void)
{
    struct sched_gate gate;
    pte_pthread_t thread;

    PTE_EXPECT_EQ(PTE_API(pthread_getconcurrency)(), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_setconcurrency)(-1), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_setconcurrency)(4), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_getconcurrency)(), 4);
    PTE_EXPECT_EQ(PTE_API(pthread_setconcurrency)(0), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_getconcurrency)(), 0);

    PTE_EXPECT_EQ(PTE_API(pthread_atfork)(NULL, NULL, NULL), ENOSYS);

    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sched_getscheduler)(0), PTE_SCHED_OTHER);
    PTE_EXPECT_EQ(PTE_API(sched_setscheduler)(0, PTE_SCHED_OTHER),
                  PTE_SCHED_OTHER);
    PTE_EXPECT_EQ(PTE_API(sched_setscheduler)(0, PTE_SCHED_FIFO), -1);
    PTE_EXPECT_EQ(errno, ENOSYS);
    errno = 0;
    PTE_EXPECT_EQ(PTE_API(sched_getscheduler)(-5), -1);
    PTE_EXPECT_EQ(errno, ESRCH);

    sched_gate_init(&gate);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, sched_gate_start, &gate),
                  0);
    PTE_EXPECT_EQ(wait_for_atomic(&gate.ready, 1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_kill)(thread, 0), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_kill)(thread, 1), EINVAL);
    atomic_store_explicit(&gate.release, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_kill)(thread, 0), ESRCH);
    return 0;
}

int test_sched_suite(void)
{
    int result = priority_ranges_validate_policy();

    if (result != 0)
        return result;
    result = scheduling_round_trip_and_native_mapping();
    if (result != 0)
        return result;
    result = affinity_round_trip_and_validation();
    if (result != 0)
        return result;
    result = yield_and_relative_delay();
    if (result != 0)
        return result;
    result = delay_is_a_cancellation_point();
    if (result != 0)
        return result;
    result = disabled_delay_preserves_pending_cancellation();
    if (result != 0)
        return result;
    return compatibility_stubs_and_concurrency();
}
