#include "pte_internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>


enum {
    PTE_SPIN_YIELD_INTERVAL = 64
};

static int pte_spin_object_lock(void)
{
    int result = pte_runtime_ensure();

    if (result != 0)
        return result;
    result = pte_os_mutex_lock(pte_runtime_object_mutex(), 1, NULL);
    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_spin_object_unlock(void)
{
    (void)pte_os_mutex_unlock(pte_runtime_object_mutex(), 1);
}

static int pte_spin_is_sentinel(pte_pthread_spinlock_t value)
{
    return (intptr_t)value == -1;
}

static int pte_spin_create_object(struct pte_spin **result)
{
    struct pte_spin *object = calloc(1, sizeof(*object));

    *result = NULL;
    if (object == NULL)
        return ENOMEM;
    object->magic = PTE_SPIN_MAGIC;
    atomic_init(&object->references, 1U);
    atomic_init(&object->removed, 0);
    atomic_init(&object->owner, 0);
    *result = object;
    return 0;
}

static void pte_spin_release(struct pte_spin *object)
{
    if (object != NULL &&
        atomic_fetch_sub_explicit(&object->references, 1U,
                                  memory_order_acq_rel) == 1U) {
        object->magic = 0;
        free(object);
    }
}

static int pte_spin_acquire(pte_pthread_spinlock_t *spin,
                            struct pte_spin **result)
{
    pte_pthread_spinlock_t value;
    struct pte_spin *object;
    int error;

    if (spin == NULL || result == NULL)
        return EINVAL;
    *result = NULL;
    error = pte_spin_object_lock();
    if (error != 0)
        return error;
    value = __atomic_load_n(spin, __ATOMIC_ACQUIRE);
    if (pte_spin_is_sentinel(value)) {
        struct pte_spin *candidate;
        pte_pthread_spinlock_t expected = value;

        error = pte_spin_create_object(&candidate);
        if (error != 0) {
            pte_spin_object_unlock();
            return error;
        }
        if (!__atomic_compare_exchange_n(
                spin, &expected, candidate, 0,
                __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            pte_spin_release(candidate);
            value = expected;
        } else {
            value = candidate;
        }
    }
    if (value == NULL || pte_spin_is_sentinel(value)) {
        pte_spin_object_unlock();
        return EINVAL;
    }
    object = value;
    if (object->magic != PTE_SPIN_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0) {
        pte_spin_object_unlock();
        return EINVAL;
    }
    (void)atomic_fetch_add_explicit(&object->references, 1U,
                                    memory_order_relaxed);
    pte_spin_object_unlock();
    *result = object;
    return 0;
}

static void pte_spin_relax(void)
{
#if defined(__arm__) || defined(__aarch64__)
    __asm__ volatile("yield" ::: "memory");
#else
    atomic_signal_fence(memory_order_seq_cst);
#endif
}

int PTE_API(pthread_spin_init)(pte_pthread_spinlock_t *spin, int pshared)
{
    struct pte_spin *object;
    int error;

    if (spin == NULL)
        return EINVAL;
    if (pshared == PTE_PTHREAD_PROCESS_SHARED)
        return ENOTSUP;
    if (pshared != PTE_PTHREAD_PROCESS_PRIVATE)
        return EINVAL;
    error = pte_spin_create_object(&object);
    if (error != 0)
        return error;
    error = pte_spin_object_lock();
    if (error != 0) {
        pte_spin_release(object);
        return error;
    }
    __atomic_store_n(spin, object, __ATOMIC_RELEASE);
    pte_spin_object_unlock();
    return 0;
}

int PTE_API(pthread_spin_destroy)(pte_pthread_spinlock_t *spin)
{
    pte_pthread_spinlock_t value;
    struct pte_spin *object;
    int error;

    if (spin == NULL)
        return EINVAL;
    error = pte_spin_object_lock();
    if (error != 0)
        return error;
    value = __atomic_load_n(spin, __ATOMIC_ACQUIRE);
    if (pte_spin_is_sentinel(value)) {
        __atomic_store_n(spin, NULL, __ATOMIC_RELEASE);
        pte_spin_object_unlock();
        return 0;
    }
    if (value == NULL) {
        pte_spin_object_unlock();
        return EINVAL;
    }
    object = value;
    if (object->magic != PTE_SPIN_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0) {
        pte_spin_object_unlock();
        return EINVAL;
    }
    if (atomic_load_explicit(&object->references, memory_order_acquire) != 1U ||
        atomic_load_explicit(&object->owner, memory_order_acquire) != 0) {
        pte_spin_object_unlock();
        return EBUSY;
    }
    atomic_store_explicit(&object->removed, 1, memory_order_release);
    __atomic_store_n(spin, NULL, __ATOMIC_RELEASE);
    pte_spin_object_unlock();
    pte_spin_release(object);
    return 0;
}

int PTE_API(pthread_spin_trylock)(pte_pthread_spinlock_t *spin)
{
    struct pte_spin *object;
    pte_os_uid_t current;
    int expected = 0;
    int error = pte_spin_acquire(spin, &object);

    if (error != 0)
        return error;
    current = pte_os_thread_current();
    if (current < 0) {
        pte_spin_release(object);
        return EAGAIN;
    }
    if (!atomic_compare_exchange_strong_explicit(
            &object->owner, &expected, (int)current,
            memory_order_acquire, memory_order_relaxed))
        error = EBUSY;
    pte_spin_release(object);
    return error;
}

int PTE_API(pthread_spin_lock)(pte_pthread_spinlock_t *spin)
{
    struct pte_spin *object;
    pte_os_uid_t current;
    unsigned int attempts = 0U;
    int error = pte_spin_acquire(spin, &object);

    if (error != 0)
        return error;
    current = pte_os_thread_current();
    if (current < 0) {
        pte_spin_release(object);
        return EAGAIN;
    }
    for (;;) {
        int expected = 0;

        if (atomic_compare_exchange_weak_explicit(
                &object->owner, &expected, (int)current,
                memory_order_acquire, memory_order_relaxed)) {
            error = 0;
            break;
        }
        if ((pte_os_uid_t)expected == current) {
            error = EDEADLK;
            break;
        }
        pte_spin_relax();
        ++attempts;
        if (attempts == PTE_SPIN_YIELD_INTERVAL) {
            error = pte_os_yield() == PTE_OS_OK ? 0 : EIO;
            if (error != 0)
                break;
            attempts = 0U;
        }
    }
    pte_spin_release(object);
    return error;
}

int PTE_API(pthread_spin_unlock)(pte_pthread_spinlock_t *spin)
{
    struct pte_spin *object;
    pte_os_uid_t current;
    int expected;
    int error = pte_spin_acquire(spin, &object);

    if (error != 0)
        return error;
    current = pte_os_thread_current();
    if (current < 0) {
        pte_spin_release(object);
        return EAGAIN;
    }
    expected = (int)current;
    if (!atomic_compare_exchange_strong_explicit(
            &object->owner, &expected, 0,
            memory_order_release, memory_order_relaxed))
        error = EPERM;
    pte_spin_release(object);
    return error;
}
