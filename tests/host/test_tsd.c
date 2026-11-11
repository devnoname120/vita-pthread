#include "pte_backend.h"
#include "pte_internal.h"
#include "test.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>


enum {
    TSD_MAX_WORKER_KEYS = 3,
    WAIT_LIMIT = 1000000
};

enum tsd_worker_mode {
    TSD_WORKER_RETURN,
    TSD_WORKER_EXIT,
    TSD_WORKER_CANCEL,
    TSD_WORKER_WAIT_RETURN
};

struct tsd_probe {
    pte_pthread_key_t key;
    atomic_int calls;
    atomic_int saw_null;
    atomic_int set_errors;
    int reinstall_until;
};

struct tsd_worker {
    pte_pthread_key_t keys[TSD_MAX_WORKER_KEYS];
    void *values[TSD_MAX_WORKER_KEYS];
    int key_count;
    enum tsd_worker_mode mode;
    atomic_int ready;
    atomic_int gate;
    int set_result;
    int get_mismatch;
};

static pte_pthread_key_t created_keys[PTE_PTHREAD_KEYS_MAX];
static size_t created_key_count;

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

static int create_key(pte_pthread_key_t *key,
                      void (*destructor)(void *))
{
    int result = PTE_API(pthread_key_create)(key, destructor);

    if (result == 0) {
        if (created_key_count >= PTE_PTHREAD_KEYS_MAX)
            return EOVERFLOW;
        created_keys[created_key_count++] = *key;
    }
    return result;
}

static void tsd_destructor(void *value)
{
    struct tsd_probe *probe = value;
    int call;

    if (PTE_API(pthread_getspecific)(probe->key) == NULL)
        (void)atomic_fetch_add_explicit(&probe->saw_null, 1,
                                        memory_order_relaxed);
    call = atomic_fetch_add_explicit(&probe->calls, 1,
                                     memory_order_acq_rel) + 1;
    if (call < probe->reinstall_until &&
        PTE_API(pthread_setspecific)(probe->key, probe) != 0) {
        (void)atomic_fetch_add_explicit(&probe->set_errors, 1,
                                        memory_order_relaxed);
    }
}

static void tsd_probe_init(struct tsd_probe *probe,
                           pte_pthread_key_t key,
                           int reinstall_until)
{
    probe->key = key;
    atomic_init(&probe->calls, 0);
    atomic_init(&probe->saw_null, 0);
    atomic_init(&probe->set_errors, 0);
    probe->reinstall_until = reinstall_until;
}

static void tsd_worker_init(struct tsd_worker *worker,
                            enum tsd_worker_mode mode)
{
    int index;

    for (index = 0; index < TSD_MAX_WORKER_KEYS; ++index) {
        worker->keys[index] = NULL;
        worker->values[index] = NULL;
    }
    worker->key_count = 0;
    worker->mode = mode;
    atomic_init(&worker->ready, 0);
    atomic_init(&worker->gate, 0);
    worker->set_result = 0;
    worker->get_mismatch = 0;
}

static void *tsd_worker_start(void *value)
{
    struct tsd_worker *worker = value;
    int index;

    for (index = 0; index < worker->key_count; ++index) {
        int result = PTE_API(pthread_setspecific)(worker->keys[index],
                                                  worker->values[index]);

        if (result != 0 && worker->set_result == 0)
            worker->set_result = result;
        if (result == 0 &&
            PTE_API(pthread_getspecific)(worker->keys[index]) !=
                worker->values[index])
            worker->get_mismatch = 1;
    }
    atomic_store_explicit(&worker->ready, 1, memory_order_release);
    if (worker->mode == TSD_WORKER_CANCEL ||
        worker->mode == TSD_WORKER_WAIT_RETURN) {
        while (atomic_load_explicit(&worker->gate,
                                    memory_order_acquire) == 0)
            (void)pte_os_yield();
    }
    if (worker->mode == TSD_WORKER_CANCEL)
        PTE_API(pthread_testcancel)();
    if (worker->mode == TSD_WORKER_EXIT)
        PTE_API(pthread_exit)((void *)(uintptr_t)0x75D0U);
    return NULL;
}

static int tsd_basic_lifecycle(void)
{
    pte_pthread_key_t key = NULL;
    int first = 11;
    int second = 22;

    PTE_EXPECT_EQ(PTE_API(pthread_key_create)(NULL, NULL), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_key_delete)(NULL), EINVAL);
    PTE_EXPECT_EQ(PTE_API(pthread_setspecific)(NULL, &first), EINVAL);
    PTE_EXPECT_TRUE(PTE_API(pthread_getspecific)(NULL) == NULL);
    PTE_EXPECT_EQ(create_key(&key, NULL), 0);
    PTE_EXPECT_TRUE(PTE_API(pthread_getspecific)(key) == NULL);
    PTE_EXPECT_EQ(PTE_API(pthread_setspecific)(key, &first), 0);
    PTE_EXPECT_TRUE(PTE_API(pthread_getspecific)(key) == &first);
    PTE_EXPECT_EQ(PTE_API(pthread_setspecific)(key, &second), 0);
    PTE_EXPECT_TRUE(PTE_API(pthread_getspecific)(key) == &second);
    PTE_EXPECT_EQ(PTE_API(pthread_setspecific)(key, NULL), 0);
    PTE_EXPECT_TRUE(PTE_API(pthread_getspecific)(key) == NULL);
    PTE_EXPECT_EQ(PTE_API(pthread_key_delete)(key), 0);
    PTE_EXPECT_EQ(PTE_API(pthread_setspecific)(key, &first), EINVAL);
    PTE_EXPECT_TRUE(PTE_API(pthread_getspecific)(key) == NULL);
    PTE_EXPECT_EQ(PTE_API(pthread_key_delete)(key), EINVAL);
    return 0;
}

static int tsd_key_delete_does_not_run_destructor(void)
{
    pte_pthread_key_t key = NULL;
    struct tsd_probe probe;
    struct tsd_worker worker;
    pte_pthread_t thread;

    PTE_EXPECT_EQ(create_key(&key, tsd_destructor), 0);
    tsd_probe_init(&probe, key, 1);
    tsd_worker_init(&worker, TSD_WORKER_WAIT_RETURN);
    worker.keys[0] = key;
    worker.values[0] = &probe;
    worker.key_count = 1;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, tsd_worker_start, &worker),
                  0);
    PTE_EXPECT_EQ(wait_for_atomic(&worker.ready, 1), 0);
    PTE_EXPECT_EQ(worker.set_result, 0);
    PTE_EXPECT_EQ(worker.get_mismatch, 0);
    PTE_EXPECT_EQ(PTE_API(pthread_key_delete)(key), 0);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.calls,
                                      memory_order_acquire),
                  0);
    atomic_store_explicit(&worker.gate, 1, memory_order_release);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.calls,
                                      memory_order_acquire),
                  0);
    return 0;
}

static int run_destructor_mode(pte_pthread_key_t key,
                               enum tsd_worker_mode mode)
{
    struct tsd_probe probe;
    struct tsd_worker worker;
    pte_pthread_t thread;
    void *result = NULL;

    tsd_probe_init(&probe, key, 1);
    tsd_worker_init(&worker, mode);
    worker.keys[0] = key;
    worker.values[0] = &probe;
    worker.key_count = 1;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, tsd_worker_start, &worker),
                  0);
    PTE_EXPECT_EQ(wait_for_atomic(&worker.ready, 1), 0);
    if (mode == TSD_WORKER_CANCEL) {
        PTE_EXPECT_EQ(PTE_API(pthread_cancel)(thread), 0);
        atomic_store_explicit(&worker.gate, 1, memory_order_release);
    }
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, &result), 0);
    if (mode == TSD_WORKER_EXIT)
        PTE_EXPECT_EQ((uintptr_t)result, (uintptr_t)0x75D0U);
    else if (mode == TSD_WORKER_CANCEL)
        PTE_EXPECT_EQ((uintptr_t)result,
                      (uintptr_t)PTE_PTHREAD_CANCELED);
    else
        PTE_EXPECT_TRUE(result == NULL);
    PTE_EXPECT_EQ(worker.set_result, 0);
    PTE_EXPECT_EQ(worker.get_mismatch, 0);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.calls,
                                      memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.saw_null,
                                      memory_order_acquire),
                  1);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.set_errors,
                                      memory_order_acquire),
                  0);
    return 0;
}

static int tsd_destructors_on_all_exit_paths(void)
{
    pte_pthread_key_t key = NULL;
    int result;

    PTE_EXPECT_EQ(create_key(&key, tsd_destructor), 0);
    result = run_destructor_mode(key, TSD_WORKER_RETURN);
    if (result != 0)
        return result;
    result = run_destructor_mode(key, TSD_WORKER_EXIT);
    if (result != 0)
        return result;
    result = run_destructor_mode(key, TSD_WORKER_CANCEL);
    if (result != 0)
        return result;
    return PTE_API(pthread_key_delete)(key);
}

static int tsd_destructor_reinstall_is_bounded(void)
{
    pte_pthread_key_t key = NULL;
    struct tsd_probe probe;
    struct tsd_worker worker;
    pte_pthread_t thread;

    PTE_EXPECT_EQ(create_key(&key, tsd_destructor), 0);
    tsd_probe_init(&probe, key, PTE_PTHREAD_DESTRUCTOR_ITERATIONS + 1);
    tsd_worker_init(&worker, TSD_WORKER_RETURN);
    worker.keys[0] = key;
    worker.values[0] = &probe;
    worker.key_count = 1;
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, tsd_worker_start, &worker),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.calls,
                                      memory_order_acquire),
                  PTE_PTHREAD_DESTRUCTOR_ITERATIONS);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.saw_null,
                                      memory_order_acquire),
                  PTE_PTHREAD_DESTRUCTOR_ITERATIONS);
    PTE_EXPECT_EQ(atomic_load_explicit(&probe.set_errors,
                                      memory_order_acquire),
                  0);
    return PTE_API(pthread_key_delete)(key);
}

static int tsd_multiple_key_traversal(void)
{
    pte_pthread_key_t keys[TSD_MAX_WORKER_KEYS];
    struct tsd_probe probes[TSD_MAX_WORKER_KEYS];
    struct tsd_worker worker;
    pte_pthread_t thread;
    int index;

    tsd_worker_init(&worker, TSD_WORKER_RETURN);
    for (index = 0; index < TSD_MAX_WORKER_KEYS; ++index) {
        keys[index] = NULL;
        PTE_EXPECT_EQ(create_key(&keys[index], tsd_destructor), 0);
        tsd_probe_init(&probes[index], keys[index], 1);
        worker.keys[index] = keys[index];
        worker.values[index] = &probes[index];
        ++worker.key_count;
    }
    PTE_EXPECT_EQ(PTE_API(pthread_create)(
                      &thread, NULL, tsd_worker_start, &worker),
                  0);
    PTE_EXPECT_EQ(PTE_API(pthread_join)(thread, NULL), 0);
    for (index = 0; index < TSD_MAX_WORKER_KEYS; ++index) {
        PTE_EXPECT_EQ(atomic_load_explicit(&probes[index].calls,
                                          memory_order_acquire),
                      1);
        PTE_EXPECT_EQ(atomic_load_explicit(&probes[index].saw_null,
                                          memory_order_acquire),
                      1);
        PTE_EXPECT_EQ(PTE_API(pthread_key_delete)(keys[index]), 0);
    }
    return 0;
}

static int tsd_bounded_nonrecycled_exhaustion(void)
{
    pte_pthread_key_t key = NULL;
    size_t expected_remaining = PTE_PTHREAD_KEYS_MAX - created_key_count;
    size_t index;
    size_t other;

    for (index = 0; index < expected_remaining; ++index)
        PTE_EXPECT_EQ(create_key(&key, NULL), 0);
    PTE_EXPECT_EQ(created_key_count, (size_t)PTE_PTHREAD_KEYS_MAX);
    PTE_EXPECT_EQ(PTE_API(pthread_key_create)(&key, NULL), EAGAIN);
    for (index = 0; index < created_key_count; ++index) {
        PTE_EXPECT_TRUE(created_keys[index] != NULL);
        for (other = index + 1U; other < created_key_count; ++other)
            PTE_EXPECT_TRUE(created_keys[index] != created_keys[other]);
    }
    for (index = 0; index < created_key_count; ++index) {
        int result = PTE_API(pthread_key_delete)(created_keys[index]);

        if (result != 0 && result != EINVAL)
            return result;
    }
    PTE_EXPECT_EQ(PTE_API(pthread_key_create)(&key, NULL), EAGAIN);
    return 0;
}

int test_tsd_suite(void)
{
    int result = tsd_basic_lifecycle();

    if (result != 0)
        return result;
    result = tsd_key_delete_does_not_run_destructor();
    if (result != 0)
        return result;
    result = tsd_destructors_on_all_exit_paths();
    if (result != 0)
        return result;
    result = tsd_destructor_reinstall_is_bounded();
    if (result != 0)
        return result;
    result = tsd_multiple_key_traversal();
    if (result != 0)
        return result;
    return tsd_bounded_nonrecycled_exhaustion();
}
