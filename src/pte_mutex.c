#include "pte_internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

static uint64_t pte_mutex_ownership(pte_os_uid_t owner, uint32_t depth)
{
    return ((uint64_t)(uint32_t)owner << 32) | (uint64_t)depth;
}

static pte_os_uid_t pte_mutex_owner(uint64_t ownership)
{
    return (pte_os_uid_t)(uint32_t)(ownership >> 32);
}

static uint32_t pte_mutex_depth(uint64_t ownership)
{
    return (uint32_t)ownership;
}

static int pte_mutex_object_lock(void)
{
    int result = pte_runtime_ensure();

    if (result != 0)
        return result;
    result = pte_os_mutex_lock(pte_runtime_object_mutex(), 1, NULL);
    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_mutex_object_unlock(void)
{
    (void)pte_os_mutex_unlock(pte_runtime_object_mutex(), 1);
}

static int pte_mutexattr_validate(const pte_pthread_mutexattr_t *attr,
                                  struct pte_mutex_attr **result)
{
    struct pte_mutex_attr *object;

    if (attr == NULL || *attr == NULL)
        return EINVAL;
    object = *attr;
    if (object->magic != PTE_MUTEX_ATTR_MAGIC)
        return EINVAL;
    if (result != NULL)
        *result = object;
    return 0;
}

static int pte_mutex_type_from_sentinel(pte_pthread_mutex_t value,
                                        int *type)
{
    intptr_t sentinel = (intptr_t)value;

    if (sentinel == -1)
        *type = PTE_PTHREAD_MUTEX_NORMAL;
    else if (sentinel == -2)
        *type = PTE_PTHREAD_MUTEX_RECURSIVE;
    else if (sentinel == -3)
        *type = PTE_PTHREAD_MUTEX_ERRORCHECK;
    else
        return 0;
    return 1;
}

static int pte_mutex_create_object(int type, struct pte_mutex **result)
{
    struct pte_mutex *object;
    unsigned attr = 0;

    *result = NULL;
    object = calloc(1, sizeof(*object));
    if (object == NULL)
        return ENOMEM;
    if (type == PTE_PTHREAD_MUTEX_RECURSIVE)
        attr = PTE_OS_MUTEX_RECURSIVE;
    object->native = pte_os_mutex_create("pthread-mutex", attr, 0);
    if (object->native < 0) {
        int error = pte_map_mutex_error(object->native, 0);

        free(object);
        return error != 0 ? error : EIO;
    }
    object->magic = PTE_MUTEX_MAGIC;
    atomic_init(&object->references, 1U);
    atomic_init(&object->removed, 0);
    atomic_init(&object->ownership, 0U);
    object->type = type;
    *result = object;
    return 0;
}

static void pte_mutex_discard_object(struct pte_mutex *object)
{
    (void)pte_os_mutex_delete(object->native);
    object->magic = 0;
    free(object);
}

void pte_mutex_release(struct pte_mutex *object)
{
    if (object != NULL &&
        atomic_fetch_sub_explicit(&object->references, 1U,
                                  memory_order_acq_rel) == 1U) {
        object->magic = 0;
        free(object);
    }
}

int pte_mutex_acquire(pte_pthread_mutex_t *mutex,
                      struct pte_mutex **result)
{
    pte_pthread_mutex_t value;
    struct pte_mutex *object;
    int error;
    int type;

    if (mutex == NULL || result == NULL)
        return EINVAL;
    *result = NULL;
    error = pte_mutex_object_lock();
    if (error != 0)
        return error;
    value = __atomic_load_n(mutex, __ATOMIC_ACQUIRE);
    if (pte_mutex_type_from_sentinel(value, &type) != 0) {
        struct pte_mutex *candidate;
        pte_pthread_mutex_t expected = value;

        error = pte_mutex_create_object(type, &candidate);
        if (error != 0) {
            pte_mutex_object_unlock();
            return error;
        }
        if (!__atomic_compare_exchange_n(
                mutex, &expected, candidate, 0,
                __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            pte_mutex_discard_object(candidate);
            value = expected;
        } else {
            value = candidate;
        }
    }
    if (value == NULL || pte_mutex_type_from_sentinel(value, &type) != 0) {
        pte_mutex_object_unlock();
        return EINVAL;
    }
    object = value;
    if (object->magic != PTE_MUTEX_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0) {
        pte_mutex_object_unlock();
        return EINVAL;
    }
    (void)atomic_fetch_add_explicit(&object->references, 1U,
                                    memory_order_relaxed);
    pte_mutex_object_unlock();
    *result = object;
    return 0;
}

static int pte_mutex_record_lock(struct pte_mutex *object,
                                 uint32_t *timeout, int try_only)
{
    pte_os_uid_t current = pte_os_thread_current();
    uint64_t ownership;
    int result;

    if (current < 0)
        return EAGAIN;
    ownership = atomic_load_explicit(&object->ownership,
                                     memory_order_acquire);
    if (pte_mutex_depth(ownership) != 0U &&
        pte_mutex_owner(ownership) == current &&
        object->type != PTE_PTHREAD_MUTEX_RECURSIVE)
        return try_only != 0 ? EBUSY : EDEADLK;

    if (try_only != 0)
        result = pte_os_mutex_try_lock(object->native, 1);
    else
        result = pte_os_mutex_lock(object->native, 1, timeout);
    if (result != PTE_OS_OK)
        return pte_map_mutex_error(result, try_only);

    ownership = atomic_load_explicit(&object->ownership,
                                     memory_order_acquire);
    if (pte_mutex_depth(ownership) != 0U &&
        pte_mutex_owner(ownership) == current) {
        uint32_t depth = pte_mutex_depth(ownership);

        atomic_store_explicit(
            &object->ownership, pte_mutex_ownership(current, depth + 1U),
            memory_order_release);
    } else {
        atomic_store_explicit(&object->ownership,
                              pte_mutex_ownership(current, 1U),
                              memory_order_release);
    }
    return 0;
}

static int pte_mutex_check_self_deadlock(struct pte_mutex *object)
{
    pte_os_uid_t current = pte_os_thread_current();
    uint64_t ownership;

    if (current < 0)
        return EAGAIN;
    ownership = atomic_load_explicit(&object->ownership,
                                     memory_order_acquire);
    if (pte_mutex_depth(ownership) != 0U &&
        pte_mutex_owner(ownership) == current &&
        object->type != PTE_PTHREAD_MUTEX_RECURSIVE)
        return EDEADLK;
    return 0;
}

static int pte_mutex_record_unlock(struct pte_mutex *object)
{
    pte_os_uid_t current = pte_os_thread_current();
    uint64_t ownership;
    uint64_t desired;
    int result;

    if (current < 0)
        return EAGAIN;
    ownership = atomic_load_explicit(&object->ownership,
                                     memory_order_acquire);
    if (pte_mutex_depth(ownership) == 0U ||
        pte_mutex_owner(ownership) != current)
        return EPERM;
    result = pte_os_mutex_unlock(object->native, 1);
    if (result != PTE_OS_OK)
        return pte_map_mutex_error(result, 0);

    desired = pte_mutex_depth(ownership) == 1U
                  ? 0U
                  : pte_mutex_ownership(
                        current, pte_mutex_depth(ownership) - 1U);
    (void)atomic_compare_exchange_strong_explicit(
        &object->ownership, &ownership, desired,
        memory_order_release, memory_order_acquire);
    return 0;
}

int PTE_API(pthread_mutexattr_init)(pte_pthread_mutexattr_t *attr)
{
    struct pte_mutex_attr *object;

    if (attr == NULL)
        return EINVAL;
    object = malloc(sizeof(*object));
    if (object == NULL)
        return ENOMEM;
    object->magic = PTE_MUTEX_ATTR_MAGIC;
    object->type = PTE_PTHREAD_MUTEX_NORMAL;
    object->pshared = PTE_PTHREAD_PROCESS_PRIVATE;
    *attr = object;
    return 0;
}

int PTE_API(pthread_mutexattr_destroy)(pte_pthread_mutexattr_t *attr)
{
    struct pte_mutex_attr *object;
    int error = pte_mutexattr_validate(attr, &object);

    if (error != 0)
        return error;
    object->magic = 0;
    free(object);
    *attr = NULL;
    return 0;
}

int PTE_API(pthread_mutexattr_getpshared)(
    const pte_pthread_mutexattr_t *attr, int *pshared)
{
    struct pte_mutex_attr *object;
    int error;

    if (pshared == NULL)
        return EINVAL;
    error = pte_mutexattr_validate(attr, &object);
    if (error != 0)
        return error;
    *pshared = object->pshared;
    return 0;
}

int PTE_API(pthread_mutexattr_setpshared)(pte_pthread_mutexattr_t *attr,
                                          int pshared)
{
    struct pte_mutex_attr *object;
    int error = pte_mutexattr_validate(attr, &object);

    if (error != 0)
        return error;
    if (pshared == PTE_PTHREAD_PROCESS_SHARED)
        return ENOTSUP;
    if (pshared != PTE_PTHREAD_PROCESS_PRIVATE)
        return EINVAL;
    object->pshared = pshared;
    return 0;
}

int PTE_API(pthread_mutexattr_gettype)(const pte_pthread_mutexattr_t *attr,
                                       int *type)
{
    struct pte_mutex_attr *object;
    int error;

    if (type == NULL)
        return EINVAL;
    error = pte_mutexattr_validate(attr, &object);
    if (error != 0)
        return error;
    *type = object->type;
    return 0;
}

int PTE_API(pthread_mutexattr_settype)(pte_pthread_mutexattr_t *attr,
                                       int type)
{
    struct pte_mutex_attr *object;
    int error = pte_mutexattr_validate(attr, &object);

    if (error != 0)
        return error;
    if (type != PTE_PTHREAD_MUTEX_NORMAL &&
        type != PTE_PTHREAD_MUTEX_RECURSIVE &&
        type != PTE_PTHREAD_MUTEX_ERRORCHECK)
        return EINVAL;
    object->type = type;
    return 0;
}

int PTE_API(pthread_mutexattr_getkind_np)(
    const pte_pthread_mutexattr_t *attr, int *kind)
{
    return PTE_API(pthread_mutexattr_gettype)(attr, kind);
}

int PTE_API(pthread_mutexattr_setkind_np)(pte_pthread_mutexattr_t *attr,
                                          int kind)
{
    return PTE_API(pthread_mutexattr_settype)(attr, kind);
}

int PTE_API(pthread_mutex_init)(pte_pthread_mutex_t *mutex,
                                const pte_pthread_mutexattr_t *attr)
{
    struct pte_mutex_attr defaults;
    struct pte_mutex_attr *attributes = &defaults;
    struct pte_mutex *object;
    int error;

    if (mutex == NULL)
        return EINVAL;
    defaults.magic = PTE_MUTEX_ATTR_MAGIC;
    defaults.type = PTE_PTHREAD_MUTEX_NORMAL;
    defaults.pshared = PTE_PTHREAD_PROCESS_PRIVATE;
    if (attr != NULL) {
        error = pte_mutexattr_validate(attr, &attributes);
        if (error != 0)
            return error;
    }
    if (attributes->pshared != PTE_PTHREAD_PROCESS_PRIVATE)
        return ENOTSUP;
    error = pte_mutex_create_object(attributes->type, &object);
    if (error != 0)
        return error;
    error = pte_mutex_object_lock();
    if (error != 0) {
        pte_mutex_discard_object(object);
        return error;
    }
    __atomic_store_n(mutex, object, __ATOMIC_RELEASE);
    pte_mutex_object_unlock();
    return 0;
}

int PTE_API(pthread_mutex_destroy)(pte_pthread_mutex_t *mutex)
{
    pte_pthread_mutex_t value;
    struct pte_mutex *object;
    struct pte_os_mutex_info info;
    int error;
    int type;

    if (mutex == NULL)
        return EINVAL;
    error = pte_mutex_object_lock();
    if (error != 0)
        return error;
    value = __atomic_load_n(mutex, __ATOMIC_ACQUIRE);
    if (pte_mutex_type_from_sentinel(value, &type) != 0) {
        __atomic_store_n(mutex, NULL, __ATOMIC_RELEASE);
        pte_mutex_object_unlock();
        return 0;
    }
    if (value == NULL) {
        pte_mutex_object_unlock();
        return EINVAL;
    }
    object = value;
    if (object->magic != PTE_MUTEX_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0) {
        pte_mutex_object_unlock();
        return EINVAL;
    }
    if (atomic_load_explicit(&object->references, memory_order_acquire) != 1U) {
        pte_mutex_object_unlock();
        return EBUSY;
    }
    error = pte_os_mutex_get_info(object->native, &info);
    if (error != PTE_OS_OK) {
        pte_mutex_object_unlock();
        return pte_map_mutex_error(error, 0);
    }
    if (info.lock_count != 0 || info.waiters != 0U) {
        pte_mutex_object_unlock();
        return EBUSY;
    }
    error = pte_os_mutex_delete(object->native);
    if (error != PTE_OS_OK) {
        pte_mutex_object_unlock();
        return pte_map_mutex_error(error, 0);
    }
    atomic_store_explicit(&object->removed, 1, memory_order_release);
    __atomic_store_n(mutex, NULL, __ATOMIC_RELEASE);
    pte_mutex_object_unlock();
    pte_mutex_release(object);
    return 0;
}

int PTE_API(pthread_mutex_lock)(pte_pthread_mutex_t *mutex)
{
    struct pte_mutex *object;
    int error = pte_mutex_acquire(mutex, &object);

    if (error != 0)
        return error;
    error = pte_mutex_record_lock(object, NULL, 0);
    pte_mutex_release(object);
    return error;
}

int PTE_API(pthread_mutex_trylock)(pte_pthread_mutex_t *mutex)
{
    struct pte_mutex *object;
    int error = pte_mutex_acquire(mutex, &object);

    if (error != 0)
        return error;
    error = pte_mutex_record_lock(object, NULL, 1);
    pte_mutex_release(object);
    return error;
}

int PTE_API(pthread_mutex_timedlock)(pte_pthread_mutex_t *mutex,
                                     const struct timespec *absolute)
{
    struct pte_mutex *object;
    int error;

    if (pte_timespec_validate(absolute) != 0)
        return EINVAL;
    error = pte_mutex_acquire(mutex, &object);

    if (error != 0)
        return error;
    error = pte_mutex_check_self_deadlock(object);
    if (error != 0) {
        pte_mutex_release(object);
        return error;
    }
    for (;;) {
        uint64_t remaining;
        uint32_t timeout;

        error = pte_deadline_remaining(PTE_OS_CLOCK_REALTIME, absolute,
                                       &remaining);
        if (error != 0)
            break;
        timeout = pte_wait_chunk(remaining);
        error = pte_mutex_record_lock(object, &timeout, 0);
        if (error != ETIMEDOUT)
            break;
    }
    pte_mutex_release(object);
    return error;
}

int PTE_API(pthread_mutex_unlock)(pte_pthread_mutex_t *mutex)
{
    struct pte_mutex *object;
    int error = pte_mutex_acquire(mutex, &object);

    if (error != 0)
        return error;
    error = pte_mutex_record_unlock(object);
    pte_mutex_release(object);
    return error;
}

int pte_mutex_wait_validate(pte_pthread_mutex_t *mutex,
                            struct pte_mutex **result)
{
    struct pte_mutex *object;
    pte_os_uid_t current;
    uint64_t ownership;
    int error;

    if (result == NULL)
        return EINVAL;
    *result = NULL;
    error = pte_mutex_acquire(mutex, &object);
    if (error != 0)
        return error;
    current = pte_os_thread_current();
    if (current < 0) {
        pte_mutex_release(object);
        return EAGAIN;
    }
    ownership = atomic_load_explicit(&object->ownership,
                                     memory_order_acquire);
    if (pte_mutex_depth(ownership) == 0U ||
        pte_mutex_owner(ownership) != current) {
        pte_mutex_release(object);
        return EPERM;
    }
    if (pte_mutex_depth(ownership) != 1U) {
        pte_mutex_release(object);
        return EINVAL;
    }
    *result = object;
    return 0;
}

int pte_mutex_wait_unlock(struct pte_mutex *object)
{
    if (object == NULL || object->magic != PTE_MUTEX_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0)
        return EINVAL;
    return pte_mutex_record_unlock(object);
}

int pte_mutex_wait_release(pte_pthread_mutex_t *mutex,
                           struct pte_mutex **result)
{
    struct pte_mutex *object;
    int error = pte_mutex_wait_validate(mutex, &object);

    if (error != 0)
        return error;
    error = pte_mutex_wait_unlock(object);
    if (error != 0) {
        pte_mutex_release(object);
        return error;
    }
    *result = object;
    return 0;
}

int pte_mutex_wait_reacquire(struct pte_mutex *object)
{
    if (object == NULL || object->magic != PTE_MUTEX_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0)
        return EINVAL;
    return pte_mutex_record_lock(object, NULL, 0);
}
