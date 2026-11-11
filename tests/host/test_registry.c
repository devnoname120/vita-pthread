#include "pte_api.h"
#include "pte_internal.h"
#include "test.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

enum {
    INIT_WORKERS = 8
};

struct init_probe {
    atomic_int ready;
    atomic_int go;
    pte_os_uid_t registry_mutex[INIT_WORKERS];
    pte_os_uid_t key_mutex[INIT_WORKERS];
    pte_os_uid_t once_mutex[INIT_WORKERS];
};

struct init_argument {
    struct init_probe *probe;
    int index;
};

static int init_worker(size_t size, void *data)
{
    struct init_argument argument;

    PTE_EXPECT_EQ(size, sizeof(argument));
    memcpy(&argument, data, sizeof(argument));
    atomic_fetch_add_explicit(&argument.probe->ready, 1, memory_order_acq_rel);
    while (atomic_load_explicit(&argument.probe->go, memory_order_acquire) == 0)
        PTE_EXPECT_EQ(pte_os_yield(), PTE_OS_OK);
    PTE_EXPECT_EQ(pte_runtime_ensure(), 0);
    argument.probe->registry_mutex[argument.index] =
        pte_runtime_registry_mutex();
    argument.probe->key_mutex[argument.index] = pte_runtime_key_mutex();
    argument.probe->once_mutex[argument.index] = pte_runtime_once_mutex();
    return 0;
}

static int concurrent_initialization_creates_one_runtime(void)
{
    struct init_probe probe;
    pte_os_uid_t threads[INIT_WORKERS];
    int i;

    memset(&probe, 0, sizeof(probe));
    atomic_init(&probe.ready, 0);
    atomic_init(&probe.go, 0);

    for (i = 0; i < INIT_WORKERS; ++i) {
        struct init_argument argument = {&probe, i};

        threads[i] = pte_os_thread_create("runtime-init", init_worker,
                                          160, 64 * 1024, 0, 0);
        PTE_EXPECT_TRUE(threads[i] > 0);
        PTE_EXPECT_EQ(pte_os_thread_start(threads[i], sizeof(argument),
                                          &argument), PTE_OS_OK);
    }

    while (atomic_load_explicit(&probe.ready, memory_order_acquire) !=
           INIT_WORKERS)
        PTE_EXPECT_EQ(pte_os_yield(), PTE_OS_OK);
    atomic_store_explicit(&probe.go, 1, memory_order_release);

    for (i = 0; i < INIT_WORKERS; ++i) {
        PTE_EXPECT_EQ(pte_os_thread_wait(threads[i], NULL, NULL), PTE_OS_OK);
        PTE_EXPECT_EQ(pte_os_thread_delete(threads[i]), PTE_OS_OK);
    }

    PTE_EXPECT_TRUE(probe.registry_mutex[0] > 0);
    PTE_EXPECT_TRUE(probe.key_mutex[0] > 0);
    PTE_EXPECT_TRUE(probe.once_mutex[0] > 0);
    for (i = 1; i < INIT_WORKERS; ++i) {
        PTE_EXPECT_EQ(probe.registry_mutex[i], probe.registry_mutex[0]);
        PTE_EXPECT_EQ(probe.key_mutex[i], probe.key_mutex[0]);
        PTE_EXPECT_EQ(probe.once_mutex[i], probe.once_mutex[0]);
    }
    return 0;
}

static int live_records_receive_distinct_nonzero_tokens(void)
{
    struct pte_thread *first = pte_thread_record_create(1001, 1);
    struct pte_thread *second = pte_thread_record_create(1002, 1);
    pte_pthread_t first_token = 0;
    pte_pthread_t second_token = 0;

    PTE_EXPECT_TRUE(first != NULL);
    PTE_EXPECT_TRUE(second != NULL);
    PTE_EXPECT_EQ(pte_registry_publish(first, &first_token), 0);
    PTE_EXPECT_EQ(pte_registry_publish(second, &second_token), 0);
    PTE_EXPECT_TRUE(first_token != 0);
    PTE_EXPECT_TRUE(second_token != 0);
    PTE_EXPECT_TRUE(first_token != second_token);

    pte_thread_record_release(first);
    pte_thread_record_release(second);
    PTE_EXPECT_EQ(pte_registry_reap_token(first_token), 0);
    PTE_EXPECT_EQ(pte_registry_reap_token(second_token), 0);
    return 0;
}

static int stale_tokens_fail_after_slot_reuse(void)
{
    struct pte_thread *first = pte_thread_record_create(2001, 1);
    struct pte_thread *lookup = NULL;
    struct pte_thread *second;
    pte_pthread_t first_token = 0;
    pte_pthread_t second_token = 0;

    PTE_EXPECT_TRUE(first != NULL);
    PTE_EXPECT_EQ(pte_registry_publish(first, &first_token), 0);
    pte_thread_record_release(first);
    PTE_EXPECT_EQ(pte_registry_lookup(first_token, &lookup), 0);
    PTE_EXPECT_TRUE(lookup != NULL);
    PTE_EXPECT_EQ(pte_registry_reap_token(first_token), 0);
    PTE_EXPECT_EQ(pte_registry_lookup(first_token, &first), ESRCH);
    PTE_EXPECT_TRUE(atomic_load_explicit(&lookup->removed,
                                         memory_order_acquire) != 0);

    second = pte_thread_record_create(2002, 1);
    PTE_EXPECT_TRUE(second != NULL);
    PTE_EXPECT_EQ(pte_registry_publish(second, &second_token), 0);
    PTE_EXPECT_EQ(first_token & UINT32_C(0x3ff),
                  second_token & UINT32_C(0x3ff));
    PTE_EXPECT_TRUE(first_token != second_token);

    pte_thread_record_release(lookup);
    pte_thread_record_release(second);
    PTE_EXPECT_EQ(pte_registry_reap_token(second_token), 0);
    return 0;
}

static int current_thread_is_adopted_once(void)
{
    size_t before = pte_registry_live_count();
    pte_pthread_t first = PTE_API(pthread_self)();
    pte_pthread_t second = PTE_API(pthread_self)();

    PTE_EXPECT_TRUE(first != 0);
    PTE_EXPECT_EQ(second, first);
    PTE_EXPECT_EQ(pte_registry_live_count(), before + 1);
    return 0;
}

int test_registry_suite(void)
{
    int result;

    result = concurrent_initialization_creates_one_runtime();
    if (result != 0)
        return result;
    result = live_records_receive_distinct_nonzero_tokens();
    if (result != 0)
        return result;
    result = stale_tokens_fail_after_slot_reuse();
    if (result != 0)
        return result;
    return current_thread_is_adopted_once();
}
