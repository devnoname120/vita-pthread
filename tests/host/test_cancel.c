#include "pte_api.h"
#include "pte_backend.h"
#include "pte_backend_host_test.h"
#include "pte_internal.h"
#include "test.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>

enum {
    WAIT_LIMIT = 1000000,
    CANCEL_RACE_ITERATIONS = 2000
};

struct wake_probe {
    struct pte_waiter waiter;
    atomic_int ready;
    atomic_int done;
    int result;
};

struct cancel_probe {
    atomic_int ready;
    atomic_int go;
    atomic_int phase;
    int first_status;
    int second_status;
};

struct cleanup_log {
    atomic_int count;
    int entries[4];
};

struct cleanup_entry {
    struct cleanup_log *log;
    int value;
};

struct cleanup_probe {
    atomic_int ready;
    atomic_int go;
    struct cleanup_log log;
    int cancel;
    int explicit_exit;
};

struct gate_probe {
    atomic_int ready;
    atomic_int go;
};

struct join_cancel_probe {
    pte_pthread_t target;
    int result;
};

struct race_target_probe {
    atomic_int ready;
    atomic_int go;
};

struct race_cancel_probe {
    pte_pthread_t target;
    atomic_int ready;
    atomic_int go;
    int result;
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

static int wait_for_event_pause(void)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        if (pte_host_event_wait_is_paused())
            return 0;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static int wait_for_join_claim(pte_pthread_t token, int expected)
{
    int attempt;

    for (attempt = 0; attempt < WAIT_LIMIT; ++attempt) {
        struct pte_thread *record = NULL;
        int result = pte_registry_lookup(token, &record);

        if (result != 0)
            return result;
        result = pte_os_mutex_lock(record->state_mutex, 1, NULL);
        if (result != PTE_OS_OK) {
            pte_thread_record_release(record);
            return EIO;
        }
        result = record->join_claimed;
        (void)pte_os_mutex_unlock(record->state_mutex, 1);
        pte_thread_record_release(record);
        if (result == expected)
            return 0;
        if (pte_os_yield() != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

static void *park_after_pause(void *value)
{
    struct wake_probe *probe = value;
    struct pte_thread *self = pte_thread_current_record();

    probe->result = pte_park_prepare(&probe->waiter, self, probe);
    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    if (probe->result == 0)
        probe->result = pte_park_wait(&probe->waiter, PTE_OS_CLOCK_MONOTONIC,
                                      NULL, 0);
    atomic_store_explicit(&probe->done, 1, memory_order_release);
    return NULL;
}

static void *cancel_at_testpoint(void *value)
{
    struct cancel_probe *probe = value;

    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    while (atomic_load_explicit(&probe->go, memory_order_acquire) == 0)
        (void)pte_os_yield();
    PTE_API(pthread_testcancel)();
    atomic_store_explicit(&probe->phase, 99, memory_order_release);
    return NULL;
}

static void *disabled_cancel_at_testpoint(void *value)
{
    struct cancel_probe *probe = value;

    probe->first_status = PTE_API(pthread_setcancelstate)(
        PTE_PTHREAD_CANCEL_DISABLE, NULL);
    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    while (atomic_load_explicit(&probe->go, memory_order_acquire) == 0)
        (void)pte_os_yield();
    PTE_API(pthread_testcancel)();
    atomic_store_explicit(&probe->phase, 1, memory_order_release);
    probe->second_status = PTE_API(pthread_setcancelstate)(
        PTE_PTHREAD_CANCEL_ENABLE, NULL);
    atomic_store_explicit(&probe->phase, 2, memory_order_release);
    PTE_API(pthread_testcancel)();
    atomic_store_explicit(&probe->phase, 99, memory_order_release);
    return NULL;
}

static void record_cleanup(void *value)
{
    struct cleanup_entry *entry = value;
    int index = atomic_fetch_add_explicit(&entry->log->count, 1,
                                          memory_order_acq_rel);

    if (index >= 0 && index < 4)
        entry->log->entries[index] = entry->value;
}

static void *exercise_cleanup_stack(void *value)
{
    struct cleanup_probe *probe = value;
    struct cleanup_entry first = {&probe->log, 1};
    struct cleanup_entry second = {&probe->log, 2};
    pte_cleanup_t first_cleanup;
    pte_cleanup_t second_cleanup;

    pte_push_cleanup(&first_cleanup, record_cleanup, &first);
    pte_push_cleanup(&second_cleanup, record_cleanup, &second);
    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    while (atomic_load_explicit(&probe->go, memory_order_acquire) == 0)
        (void)pte_os_yield();
    if (probe->cancel != 0)
        PTE_API(pthread_testcancel)();
    if (probe->explicit_exit != 0)
        PTE_API(pthread_exit)(NULL);
    (void)pte_pop_cleanup(0);
    (void)pte_pop_cleanup(0);
    return NULL;
}

static void *wait_on_gate(void *value)
{
    struct gate_probe *probe = value;

    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    while (atomic_load_explicit(&probe->go, memory_order_acquire) == 0)
        (void)pte_os_yield();
    return value;
}

static void *join_for_cancellation(void *value)
{
    struct join_cancel_probe *probe = value;

    probe->result = PTE_API(pthread_join)(probe->target, NULL);
    return (void *)(intptr_t)probe->result;
}

static void *race_target(void *value)
{
    struct race_target_probe *probe = value;

    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    while (atomic_load_explicit(&probe->go, memory_order_acquire) == 0)
        (void)pte_os_yield();
    PTE_API(pthread_testcancel)();
    return probe;
}

static void *race_canceller(void *value)
{
    struct race_cancel_probe *probe = value;

    atomic_store_explicit(&probe->ready, 1, memory_order_release);
    while (atomic_load_explicit(&probe->go, memory_order_acquire) == 0)
        (void)pte_os_yield();
    probe->result = PTE_API(pthread_cancel)(probe->target);
    return (void *)(intptr_t)probe->result;
}

static int wake_posted_before_backend_wait_is_preserved(void)
{
    struct wake_probe probe;
    pte_pthread_t thread;

    atomic_init(&probe.ready, 0);
    atomic_init(&probe.done, 0);
    probe.result = -1;
    pte_host_pause_next_event_wait();
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, park_after_pause, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&probe.ready, 1), 0);
    PTE_EXPECT_EQ(wait_for_event_pause(), 0);
    PTE_EXPECT_EQ(pte_park_wake(&probe.waiter, 73), 0);
    pte_host_release_event_wait();
    PTE_EXPECT_EQ(wait_for_value(&probe.done, 1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(probe.result, 73);
    return 0;
}

static int pending_and_disabled_cancellation_behave_deferred(void)
{
    struct cancel_probe pending;
    struct cancel_probe disabled;
    pte_pthread_t thread;
    void *result = NULL;

    atomic_init(&pending.ready, 0);
    atomic_init(&pending.go, 0);
    atomic_init(&pending.phase, 0);
    pending.first_status = 0;
    pending.second_status = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, cancel_at_testpoint, &pending),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&pending.ready, 1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
    atomic_store_explicit(&pending.go, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(atomic_load_explicit(&pending.phase,
                                       memory_order_acquire),
                  0);

    atomic_init(&disabled.ready, 0);
    atomic_init(&disabled.go, 0);
    atomic_init(&disabled.phase, 0);
    disabled.first_status = -1;
    disabled.second_status = -1;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, disabled_cancel_at_testpoint, &disabled),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&disabled.ready, 1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
    atomic_store_explicit(&disabled.go, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(disabled.first_status, 0);
    PTE_EXPECT_EQ(disabled.second_status, 0);
    PTE_EXPECT_EQ(atomic_load_explicit(&disabled.phase,
                                       memory_order_acquire),
                  2);
    return 0;
}

static int cleanup_handlers_run_lifo_only_when_required(void)
{
    struct cleanup_probe probe;
    pte_pthread_t thread;
    void *result = NULL;

    atomic_init(&probe.ready, 0);
    atomic_init(&probe.go, 0);
    atomic_init(&probe.log.count, 0);
    probe.cancel = 0;
    probe.explicit_exit = 1;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, exercise_cleanup_stack, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&probe.ready, 1), 0);
    atomic_store_explicit(&probe.go, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.log.count,
                                       memory_order_acquire),
                  2);
    PTE_EXPECT_EQ(probe.log.entries[0], 2);
    PTE_EXPECT_EQ(probe.log.entries[1], 1);

    atomic_init(&probe.ready, 0);
    atomic_init(&probe.go, 0);
    atomic_store_explicit(&probe.log.count, 0, memory_order_release);
    probe.cancel = 1;
    probe.explicit_exit = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, exercise_cleanup_stack, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&probe.ready, 1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
    atomic_store_explicit(&probe.go, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.log.count,
                                       memory_order_acquire),
                  2);
    PTE_EXPECT_EQ(probe.log.entries[0], 2);
    PTE_EXPECT_EQ(probe.log.entries[1], 1);

    atomic_init(&probe.ready, 0);
    atomic_init(&probe.go, 0);
    atomic_store_explicit(&probe.log.count, 0, memory_order_release);
    probe.cancel = 0;
    probe.explicit_exit = 0;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, exercise_cleanup_stack, &probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&probe.ready, 1), 0);
    atomic_store_explicit(&probe.go, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.log.count,
                                       memory_order_acquire),
                  0);
    return 0;
}

static int asynchronous_cancellation_is_rejected_without_state_change(void)
{
    int old_type = -1;

    PTE_EXPECT_EQ(PTE_API(pthread_setcanceltype)(
                      PTE_PTHREAD_CANCEL_ASYNCHRONOUS, &old_type),
                  ENOTSUP);
    PTE_EXPECT_EQ(PTE_API(pthread_setcanceltype)(
                      PTE_PTHREAD_CANCEL_DEFERRED, &old_type),
                  0);
    PTE_EXPECT_EQ(old_type, PTE_PTHREAD_CANCEL_DEFERRED);
    return 0;
}

static int cancelling_joiner_releases_join_claim(void)
{
    struct gate_probe target_probe;
    struct join_cancel_probe join_probe;
    pte_pthread_t target;
    pte_pthread_t joiner;
    void *result = NULL;

    atomic_init(&target_probe.ready, 0);
    atomic_init(&target_probe.go, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &target, NULL, wait_on_gate, &target_probe),
                  0);
    PTE_EXPECT_EQ(wait_for_value(&target_probe.ready, 1), 0);
    join_probe.target = target;
    join_probe.result = -1;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &joiner, NULL, join_for_cancellation, &join_probe),
                  0);
    PTE_EXPECT_EQ(wait_for_join_claim(target, 1), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_cancel)(joiner), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(joiner, &result), 0);
    PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)PTE_PTHREAD_CANCELED);
    PTE_EXPECT_EQ(wait_for_join_claim(target, 0), 0);
    atomic_store_explicit(&target_probe.go, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(target, NULL), 0);
    return 0;
}

static int cancel_exit_race_never_strands_or_double_reaps(void)
{
    int iteration;

    for (iteration = 0; iteration < CANCEL_RACE_ITERATIONS; ++iteration) {
        struct race_target_probe target_probe;
        struct race_cancel_probe cancel_probe;
        pte_pthread_t target;
        pte_pthread_t canceller;
        void *target_result = NULL;
        void *cancel_result = NULL;

        atomic_init(&target_probe.ready, 0);
        atomic_init(&target_probe.go, 0);
        atomic_init(&cancel_probe.ready, 0);
        atomic_init(&cancel_probe.go, 0);
        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &target, NULL, race_target, &target_probe),
                      0);
        cancel_probe.target = target;
        cancel_probe.result = -1;
        PTE_EXPECT_EQ(PTE_API(pthread_create)(
                          &canceller, NULL, race_canceller, &cancel_probe),
                      0);
        PTE_EXPECT_EQ(wait_for_value(&target_probe.ready, 1), 0);
        PTE_EXPECT_EQ(wait_for_value(&cancel_probe.ready, 1), 0);
        atomic_store_explicit(&target_probe.go, 1, memory_order_release);
        atomic_store_explicit(&cancel_probe.go, 1, memory_order_release);
        PTE_EXPECT_EQ(PTE_API(pthread_join)(canceller, &cancel_result), 0);
        PTE_EXPECT_EQ((intptr_t)cancel_result, 0);
        PTE_EXPECT_EQ(PTE_API(pthread_join)(target, &target_result), 0);
        PTE_EXPECT_TRUE(target_result == &target_probe ||
                        target_result == PTE_PTHREAD_CANCELED);
        PTE_EXPECT_EQ(PTE_API(pthread_join)(target, NULL), ESRCH);
    }
    return 0;
}

int test_cancel_suite(void)
{
    int result = wake_posted_before_backend_wait_is_preserved();

    if (result != 0)
        return result;
    result = pending_and_disabled_cancellation_behave_deferred();
    if (result != 0)
        return result;
    result = cleanup_handlers_run_lifo_only_when_required();
    if (result != 0)
        return result;
    result = asynchronous_cancellation_is_rejected_without_state_change();
    if (result != 0)
        return result;
    result = cancelling_joiner_releases_join_claim();
    if (result != 0)
        return result;
    return cancel_exit_race_never_strands_or_double_reaps();
}
