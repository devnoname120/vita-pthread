#include "pte_internal.h"

#include <errno.h>
#include <stdatomic.h>

enum pte_runtime_state {
    PTE_RUNTIME_UNINITIALIZED,
    PTE_RUNTIME_INITIALIZING,
    PTE_RUNTIME_INITIALIZED
};

static atomic_int pte_runtime_state = PTE_RUNTIME_UNINITIALIZED;
static pte_os_uid_t pte_registry_mutex;
static pte_os_uid_t pte_key_mutex;
static pte_os_uid_t pte_once_mutex;
static pte_os_uid_t pte_object_mutex;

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
    if (result != 0)
        goto delete_registry;

    result = pte_runtime_create_mutex(&pte_once_mutex, "pte-once");
    if (result != 0)
        goto delete_keys;

    result = pte_runtime_create_mutex(&pte_object_mutex, "pte-objects");
    if (result != 0)
        goto delete_once;

    return 0;

delete_once:
    (void)pte_os_mutex_delete(pte_once_mutex);
    pte_once_mutex = 0;
delete_keys:
    (void)pte_os_mutex_delete(pte_key_mutex);
    pte_key_mutex = 0;
delete_registry:
    (void)pte_os_mutex_delete(pte_registry_mutex);
    pte_registry_mutex = 0;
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

pte_os_uid_t pte_runtime_once_mutex(void)
{
    return pte_once_mutex;
}

pte_os_uid_t pte_runtime_object_mutex(void)
{
    return pte_object_mutex;
}
