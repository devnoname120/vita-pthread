#include "pte_internal.h"

#include <errno.h>
#include <stdatomic.h>

enum pte_runtime_state {
    PTE_RUNTIME_UNINITIALIZED,
    PTE_RUNTIME_INITIALIZING,
    PTE_RUNTIME_INITIALIZED
};

/*
 * libstdc++ and libgcc refer to pthread functions weakly, and a weak reference
 * does not pull anything out of an archive: the linker leaves the call out.
 * They take pthread_cancel() as the sign that threads exist and then rely on
 * all the others.  So every program that uses this library gets all of them.
 * One function per source file is enough.
 */
#define PTE_ANCHOR(name) (void (*)(void))PTE_API(name)
__attribute__((used)) static void (*const pte_anchors[])(void) = {
    PTE_ANCHOR(pthread_cancel),
    PTE_ANCHOR(pthread_cond_wait),
    PTE_ANCHOR(pthread_create),
    PTE_ANCHOR(pthread_key_create),
    PTE_ANCHOR(pthread_mutex_lock),
    PTE_ANCHOR(pthread_once),
    PTE_ANCHOR(pthread_rwlock_rdlock),
    PTE_ANCHOR(sched_yield),
};

static atomic_int pte_runtime_state = PTE_RUNTIME_UNINITIALIZED;
static pte_os_uid_t pte_registry_mutex;
static pte_os_uid_t pte_key_mutex;

static int pte_runtime_create_mutex(pte_os_uid_t *result, const char *name)
{
    pte_os_uid_t mutex = pte_os_mutex_create(name, 0, 0);

    if (mutex < 0)
        return pte_map_mutex_error(mutex, 0);
    *result = mutex;
    return 0;
}

static int pte_runtime_initialize(void)
{
    int result;

    result = pte_runtime_create_mutex(&pte_registry_mutex, "pte-registry");
    if (result != 0)
        return result;
    result = pte_runtime_create_mutex(&pte_key_mutex, "pte-keys");
    if (result != 0) {
        (void)pte_os_mutex_delete(pte_registry_mutex);
        pte_registry_mutex = 0;
    }
    return result;
}

int pte_runtime_ensure(void)
{
    for (;;) {
        int state = atomic_load_explicit(&pte_runtime_state,
                                         memory_order_acquire);

        if (state == PTE_RUNTIME_INITIALIZED)
            return 0;
        if (state == PTE_RUNTIME_UNINITIALIZED) {
            int expected = PTE_RUNTIME_UNINITIALIZED;

            if (atomic_compare_exchange_strong_explicit(
                    &pte_runtime_state, &expected,
                    PTE_RUNTIME_INITIALIZING,
                    memory_order_acq_rel, memory_order_acquire)) {
                int result = pte_runtime_initialize();

                atomic_store_explicit(
                    &pte_runtime_state,
                    result == 0 ? PTE_RUNTIME_INITIALIZED
                                : PTE_RUNTIME_UNINITIALIZED,
                    memory_order_release);
                return result;
            }
            continue;
        }

        if (pte_os_yield() != PTE_OS_OK)
            return EAGAIN;
    }
}

pte_os_uid_t pte_runtime_registry_mutex(void)
{
    return pte_registry_mutex;
}

pte_os_uid_t pte_runtime_key_mutex(void)
{
    return pte_key_mutex;
}
