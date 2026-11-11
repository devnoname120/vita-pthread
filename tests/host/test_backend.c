#include "pte_backend.h"
#include "test.h"

#include <stdatomic.h>
#include <string.h>

struct mutex_probe {
    pte_os_uid_t mutex;
    atomic_int entered;
};

static int mutex_probe_entry(size_t args, void *argp)
{
    struct mutex_probe *probe;

    PTE_EXPECT_EQ(args, sizeof(probe));
    memcpy(&probe, argp, sizeof(probe));
    PTE_EXPECT_EQ(pte_os_mutex_lock(probe->mutex, 1, NULL), PTE_OS_OK);
    atomic_store_explicit(&probe->entered, 1, memory_order_release);
    PTE_EXPECT_EQ(pte_os_mutex_unlock(probe->mutex, 1), PTE_OS_OK);
    return 19;
}

static int backend_mutex_excludes_other_thread(void)
{
    struct mutex_probe probe;
    struct mutex_probe *probe_pointer = &probe;
    pte_os_uid_t thread;
    int status = 0;

    probe.mutex = pte_os_mutex_create("test-mutex", 0, 0);
    PTE_EXPECT_TRUE(probe.mutex > 0);
    atomic_init(&probe.entered, 0);

    PTE_EXPECT_EQ(pte_os_mutex_lock(probe.mutex, 1, NULL), PTE_OS_OK);
    thread = pte_os_thread_create("mutex-probe", mutex_probe_entry,
                                  160, 64 * 1024, 0, 0);
    PTE_EXPECT_TRUE(thread > 0);
    PTE_EXPECT_EQ(pte_os_thread_start(thread, sizeof(probe_pointer),
                                      &probe_pointer), PTE_OS_OK);
    PTE_EXPECT_EQ(pte_os_delay_us(2000), PTE_OS_OK);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.entered, memory_order_acquire), 0);
    PTE_EXPECT_EQ(pte_os_mutex_unlock(probe.mutex, 1), PTE_OS_OK);
    PTE_EXPECT_EQ(pte_os_thread_wait(thread, &status, NULL), PTE_OS_OK);
    PTE_EXPECT_EQ(status, 19);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.entered, memory_order_acquire), 1);
    PTE_EXPECT_EQ(pte_os_thread_delete(thread), PTE_OS_OK);
    PTE_EXPECT_EQ(pte_os_mutex_delete(probe.mutex), PTE_OS_OK);
    return 0;
}

static int backend_event_preserves_preposted_bits(void)
{
    pte_os_uid_t event = pte_os_event_create("prepost", 0);
    uint32_t result = 0;
    uint32_t timeout = 100000;

    PTE_EXPECT_TRUE(event > 0);
    PTE_EXPECT_EQ(pte_os_event_set(event, 0x01), PTE_OS_OK);
    PTE_EXPECT_EQ(pte_os_event_wait(event, 0x01,
                                    PTE_OS_WAIT_OR | PTE_OS_WAIT_CLEAR_PATTERN,
                                    &result, &timeout), PTE_OS_OK);
    PTE_EXPECT_EQ(result & 0x01, 0x01);
    PTE_EXPECT_EQ(pte_os_event_poll(event, 0x01, PTE_OS_WAIT_OR, &result),
                  PTE_OS_ERROR_BUSY);
    PTE_EXPECT_EQ(pte_os_event_delete(event), PTE_OS_OK);
    return 0;
}

static int backend_event_wait_clears_only_requested_bits(void)
{
    pte_os_uid_t event = pte_os_event_create("clear-pattern", 0x03);
    uint32_t result = 0;

    PTE_EXPECT_TRUE(event > 0);
    PTE_EXPECT_EQ(pte_os_event_poll(event, 0x01,
                                    PTE_OS_WAIT_OR | PTE_OS_WAIT_CLEAR_PATTERN,
                                    &result), PTE_OS_OK);
    PTE_EXPECT_EQ(result, 0x03);
    PTE_EXPECT_EQ(pte_os_event_poll(event, 0x02, PTE_OS_WAIT_OR, &result),
                  PTE_OS_OK);
    PTE_EXPECT_EQ(result, 0x02);
    PTE_EXPECT_EQ(pte_os_event_delete(event), PTE_OS_OK);
    return 0;
}

static int completion_entry(size_t args, void *argp)
{
    int value;

    PTE_EXPECT_EQ(args, sizeof(value));
    memcpy(&value, argp, sizeof(value));
    return value;
}

static int backend_thread_wait_reports_completion(void)
{
    int argument = 73;
    int status = 0;
    pte_os_uid_t thread = pte_os_thread_create("completion", completion_entry,
                                               160, 64 * 1024, 0, 0);

    PTE_EXPECT_TRUE(thread > 0);
    PTE_EXPECT_EQ(pte_os_thread_start(thread, sizeof(argument), &argument), PTE_OS_OK);
    PTE_EXPECT_EQ(pte_os_thread_wait(thread, &status, NULL), PTE_OS_OK);
    PTE_EXPECT_EQ(status, argument);
    PTE_EXPECT_EQ(pte_os_thread_delete(thread), PTE_OS_OK);
    return 0;
}

struct reader_probe {
    pte_os_uid_t lock;
    atomic_int active;
    atomic_int overlap;
};

static int reader_entry(size_t args, void *argp)
{
    struct reader_probe *probe;
    int active;

    PTE_EXPECT_EQ(args, sizeof(probe));
    memcpy(&probe, argp, sizeof(probe));
    PTE_EXPECT_EQ(pte_os_rwlock_read_lock(probe->lock, NULL), PTE_OS_OK);
    active = atomic_fetch_add_explicit(&probe->active, 1, memory_order_acq_rel) + 1;
    if (active > 1)
        atomic_store_explicit(&probe->overlap, 1, memory_order_release);
    PTE_EXPECT_EQ(pte_os_delay_us(2000), PTE_OS_OK);
    atomic_fetch_sub_explicit(&probe->active, 1, memory_order_acq_rel);
    PTE_EXPECT_EQ(pte_os_rwlock_read_unlock(probe->lock), PTE_OS_OK);
    return 0;
}

static int backend_rwlock_allows_parallel_readers(void)
{
    struct reader_probe probe;
    struct reader_probe *probe_pointer = &probe;
    pte_os_uid_t threads[4];
    size_t i;

    probe.lock = pte_os_rwlock_create("readers", 0);
    PTE_EXPECT_TRUE(probe.lock > 0);
    atomic_init(&probe.active, 0);
    atomic_init(&probe.overlap, 0);

    for (i = 0; i < 4; ++i) {
        threads[i] = pte_os_thread_create("reader", reader_entry,
                                          160, 64 * 1024, 0, 0);
        PTE_EXPECT_TRUE(threads[i] > 0);
        PTE_EXPECT_EQ(pte_os_thread_start(threads[i], sizeof(probe_pointer),
                                          &probe_pointer),
                      PTE_OS_OK);
    }

    for (i = 0; i < 4; ++i) {
        PTE_EXPECT_EQ(pte_os_thread_wait(threads[i], NULL, NULL), PTE_OS_OK);
        PTE_EXPECT_EQ(pte_os_thread_delete(threads[i]), PTE_OS_OK);
    }

    PTE_EXPECT_EQ(atomic_load_explicit(&probe.overlap, memory_order_acquire), 1);
    PTE_EXPECT_EQ(pte_os_rwlock_delete(probe.lock), PTE_OS_OK);
    return 0;
}

int test_backend_suite(void)
{
    int result;

    result = backend_mutex_excludes_other_thread();
    if (result != 0)
        return result;
    result = backend_event_preserves_preposted_bits();
    if (result != 0)
        return result;
    result = backend_event_wait_clears_only_requested_bits();
    if (result != 0)
        return result;
    result = backend_thread_wait_reports_completion();
    if (result != 0)
        return result;
    return backend_rwlock_allows_parallel_readers();
}
