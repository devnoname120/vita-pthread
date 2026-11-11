#include "pte_internal.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>

static int pte_rwlock_object_lock(void)
{
    int result = pte_runtime_ensure();

    if (result != 0)
        return result;
    result = pte_os_mutex_lock(pte_runtime_object_mutex(), 1, NULL);
    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_rwlock_object_unlock(void)
{
    (void)pte_os_mutex_unlock(pte_runtime_object_mutex(), 1);
}

static int pte_rwlock_readers_lock(struct pte_rwlock *rwlock)
{
    int result = pte_os_mutex_lock(rwlock->readers_mutex, 1, NULL);

    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_rwlock_readers_unlock(struct pte_rwlock *rwlock)
{
    (void)pte_os_mutex_unlock(rwlock->readers_mutex, 1);
}

static int pte_rwlockattr_validate(const pte_pthread_rwlockattr_t *attr,
                                   struct pte_rwlock_attr **result)
{
    struct pte_rwlock_attr *object;

    if (attr == NULL || *attr == NULL)
        return EINVAL;
    object = *attr;
    if (object->magic != PTE_RWLOCK_ATTR_MAGIC)
        return EINVAL;
    if (result != NULL)
        *result = object;
    return 0;
}

static int pte_rwlock_is_sentinel(pte_pthread_rwlock_t value)
{
    return (intptr_t)value == -1;
}

static int pte_rwlock_create_object(struct pte_rwlock **result)
{
    struct pte_rwlock *object = calloc(1, sizeof(*object));

    *result = NULL;
    if (object == NULL)
        return ENOMEM;
    object->native = pte_os_rwlock_create("pthread-rwlock", 0);
    if (object->native < 0) {
        int error = pte_map_rwlock_error(object->native, 0);

        free(object);
        return error != 0 ? error : EIO;
    }
    object->readers_mutex = pte_os_mutex_create("pthread-rwlock-readers",
                                                 0, 0);
    if (object->readers_mutex < 0) {
        int error = pte_map_mutex_error(object->readers_mutex, 0);

        (void)pte_os_rwlock_delete(object->native);
        free(object);
        return error != 0 ? error : EIO;
    }
    object->magic = PTE_RWLOCK_MAGIC;
    atomic_init(&object->references, 1U);
    atomic_init(&object->removed, 0);
    atomic_init(&object->write_owner, 0);
    atomic_init(&object->write_depth, 0U);
    *result = object;
    return 0;
}

static void pte_rwlock_discard_object(struct pte_rwlock *object)
{
    (void)pte_os_mutex_delete(object->readers_mutex);
    (void)pte_os_rwlock_delete(object->native);
    object->magic = 0;
    free(object);
}

static void pte_rwlock_release(struct pte_rwlock *object)
{
    if (object != NULL &&
        atomic_fetch_sub_explicit(&object->references, 1U,
                                  memory_order_acq_rel) == 1U) {
        object->magic = 0;
        free(object);
    }
}

static int pte_rwlock_acquire(pte_pthread_rwlock_t *rwlock,
                              struct pte_rwlock **result)
{
    pte_pthread_rwlock_t value;
    struct pte_rwlock *object;
    int error;

    if (rwlock == NULL || result == NULL)
        return EINVAL;
    *result = NULL;
    error = pte_rwlock_object_lock();
    if (error != 0)
        return error;
    value = __atomic_load_n(rwlock, __ATOMIC_ACQUIRE);
    if (pte_rwlock_is_sentinel(value)) {
        struct pte_rwlock *candidate;
        pte_pthread_rwlock_t expected = value;

        error = pte_rwlock_create_object(&candidate);
        if (error != 0) {
            pte_rwlock_object_unlock();
            return error;
        }
        if (!__atomic_compare_exchange_n(
                rwlock, &expected, candidate, 0,
                __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            pte_rwlock_discard_object(candidate);
            value = expected;
        } else {
            value = candidate;
        }
    }
    if (value == NULL || pte_rwlock_is_sentinel(value)) {
        pte_rwlock_object_unlock();
        return EINVAL;
    }
    object = value;
    if (object->magic != PTE_RWLOCK_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0) {
        pte_rwlock_object_unlock();
        return EINVAL;
    }
    (void)atomic_fetch_add_explicit(&object->references, 1U,
                                    memory_order_relaxed);
    pte_rwlock_object_unlock();
    *result = object;
    return 0;
}

static struct pte_rwlock_reader *pte_rwlock_find_reader(
    struct pte_rwlock *rwlock, pte_os_uid_t thread,
    struct pte_rwlock_reader **previous)
{
    struct pte_rwlock_reader *prior = NULL;
    struct pte_rwlock_reader *reader = rwlock->readers;

    while (reader != NULL) {
        if (reader->thread == thread)
            break;
        prior = reader;
        reader = reader->next;
    }
    if (previous != NULL)
        *previous = prior;
    return reader;
}

static int pte_rwlock_current_is_reader(struct pte_rwlock *rwlock,
                                        pte_os_uid_t current,
                                        int *is_reader)
{
    int error = pte_rwlock_readers_lock(rwlock);

    if (error != 0)
        return error;
    *is_reader = pte_rwlock_find_reader(rwlock, current, NULL) != NULL;
    pte_rwlock_readers_unlock(rwlock);
    return 0;
}

static int pte_rwlock_record_recursive_reader(struct pte_rwlock *rwlock,
                                              pte_os_uid_t current,
                                              int *acquired)
{
    struct pte_rwlock_reader *reader;
    int error = pte_rwlock_readers_lock(rwlock);

    if (error != 0)
        return error;
    reader = pte_rwlock_find_reader(rwlock, current, NULL);
    if (reader == NULL) {
        *acquired = 0;
    } else if (reader->depth == UINT_MAX) {
        pte_rwlock_readers_unlock(rwlock);
        return EAGAIN;
    } else {
        ++reader->depth;
        *acquired = 1;
    }
    pte_rwlock_readers_unlock(rwlock);
    return 0;
}

static int pte_rwlock_record_reader(struct pte_rwlock *rwlock,
                                    pte_os_uid_t current)
{
    struct pte_rwlock_reader *candidate = malloc(sizeof(*candidate));
    struct pte_rwlock_reader *reader;
    int error;

    if (candidate == NULL) {
        (void)pte_os_rwlock_read_unlock(rwlock->native);
        return ENOMEM;
    }
    candidate->next = NULL;
    candidate->thread = current;
    candidate->depth = 1U;
    error = pte_rwlock_readers_lock(rwlock);
    if (error != 0) {
        free(candidate);
        (void)pte_os_rwlock_read_unlock(rwlock->native);
        return error;
    }
    reader = pte_rwlock_find_reader(rwlock, current, NULL);
    if (reader != NULL) {
        ++reader->depth;
        free(candidate);
    } else {
        candidate->next = rwlock->readers;
        rwlock->readers = candidate;
    }
    pte_rwlock_readers_unlock(rwlock);
    return 0;
}

static int pte_rwlock_record_reader_unlock(struct pte_rwlock *rwlock,
                                           pte_os_uid_t current)
{
    struct pte_rwlock_reader *previous;
    struct pte_rwlock_reader *reader;
    int error = pte_rwlock_readers_lock(rwlock);

    if (error != 0)
        return error;
    reader = pte_rwlock_find_reader(rwlock, current, &previous);
    if (reader == NULL) {
        pte_rwlock_readers_unlock(rwlock);
        return EPERM;
    }
    if (reader->depth > 1U) {
        --reader->depth;
        pte_rwlock_readers_unlock(rwlock);
        return 0;
    }
    error = pte_os_rwlock_read_unlock(rwlock->native);
    if (error != PTE_OS_OK) {
        pte_rwlock_readers_unlock(rwlock);
        return pte_map_rwlock_error(error, 0);
    }
    --reader->depth;
    if (reader->depth == 0U) {
        if (previous == NULL)
            rwlock->readers = reader->next;
        else
            previous->next = reader->next;
        free(reader);
    }
    pte_rwlock_readers_unlock(rwlock);
    return 0;
}

static int pte_rwlock_check_self(struct pte_rwlock *rwlock,
                                 pte_os_uid_t current, int write)
{
    int is_reader;
    int error;

    if ((pte_os_uid_t)atomic_load_explicit(
            &rwlock->write_owner, memory_order_acquire) == current)
        return EDEADLK;
    if (write == 0)
        return 0;
    error = pte_rwlock_current_is_reader(rwlock, current, &is_reader);
    if (error != 0)
        return error;
    return is_reader != 0 ? EDEADLK : 0;
}

static int pte_rwlock_record_lock(struct pte_rwlock *rwlock,
                                  pte_os_uid_t current, int write,
                                  int try_only, uint32_t *timeout)
{
    int result;

    if (write != 0) {
        if (try_only != 0)
            result = pte_os_rwlock_try_write_lock(rwlock->native);
        else
            result = pte_os_rwlock_write_lock(rwlock->native, timeout);
    } else {
        if (try_only != 0)
            result = pte_os_rwlock_try_read_lock(rwlock->native);
        else
            result = pte_os_rwlock_read_lock(rwlock->native, timeout);
    }
    if (result != PTE_OS_OK)
        return pte_map_rwlock_error(result, try_only);
    if (write != 0) {
        atomic_store_explicit(&rwlock->write_depth, 1U,
                              memory_order_relaxed);
        atomic_store_explicit(&rwlock->write_owner, (int)current,
                              memory_order_release);
        return 0;
    }
    return pte_rwlock_record_reader(rwlock, current);
}

static int pte_rwlock_lock_common(pte_pthread_rwlock_t *rwlock_handle,
                                  int write, int try_only,
                                  const struct timespec *absolute)
{
    struct pte_rwlock *rwlock;
    pte_os_uid_t current;
    int error = pte_rwlock_acquire(rwlock_handle, &rwlock);

    if (error != 0)
        return error;
    current = pte_os_thread_current();
    if (current < 0) {
        pte_rwlock_release(rwlock);
        return EAGAIN;
    }
    error = pte_rwlock_check_self(rwlock, current, write);
    if (error != 0) {
        pte_rwlock_release(rwlock);
        return error;
    }
    if (write == 0) {
        int recursive;

        error = pte_rwlock_record_recursive_reader(rwlock, current,
                                                   &recursive);
        if (error != 0 || recursive != 0) {
            pte_rwlock_release(rwlock);
            return error;
        }
    }
    if (absolute == NULL) {
        error = pte_rwlock_record_lock(rwlock, current, write,
                                       try_only, NULL);
    } else {
        error = pte_rwlock_record_lock(rwlock, current, write, 1, NULL);
        if (error == EBUSY) {
            for (;;) {
                uint64_t remaining;
                uint32_t timeout;

                error = pte_deadline_remaining(PTE_OS_CLOCK_REALTIME,
                                               absolute, &remaining);
                if (error != 0)
                    break;
                timeout = pte_wait_chunk(remaining);
                error = pte_rwlock_record_lock(rwlock, current, write,
                                               0, &timeout);
                if (error != ETIMEDOUT)
                    break;
            }
        }
    }
    pte_rwlock_release(rwlock);
    return error;
}

int PTE_API(pthread_rwlockattr_init)(pte_pthread_rwlockattr_t *attr)
{
    struct pte_rwlock_attr *object;

    if (attr == NULL)
        return EINVAL;
    object = malloc(sizeof(*object));
    if (object == NULL)
        return ENOMEM;
    object->magic = PTE_RWLOCK_ATTR_MAGIC;
    object->pshared = PTE_PTHREAD_PROCESS_PRIVATE;
    *attr = object;
    return 0;
}

int PTE_API(pthread_rwlockattr_destroy)(pte_pthread_rwlockattr_t *attr)
{
    struct pte_rwlock_attr *object;
    int error = pte_rwlockattr_validate(attr, &object);

    if (error != 0)
        return error;
    object->magic = 0;
    free(object);
    *attr = NULL;
    return 0;
}

int PTE_API(pthread_rwlockattr_getpshared)(
    const pte_pthread_rwlockattr_t *attr, int *pshared)
{
    struct pte_rwlock_attr *object;
    int error;

    if (pshared == NULL)
        return EINVAL;
    error = pte_rwlockattr_validate(attr, &object);
    if (error != 0)
        return error;
    *pshared = object->pshared;
    return 0;
}

int PTE_API(pthread_rwlockattr_setpshared)(
    pte_pthread_rwlockattr_t *attr, int pshared)
{
    struct pte_rwlock_attr *object;
    int error = pte_rwlockattr_validate(attr, &object);

    if (error != 0)
        return error;
    if (pshared == PTE_PTHREAD_PROCESS_SHARED)
        return ENOTSUP;
    if (pshared != PTE_PTHREAD_PROCESS_PRIVATE)
        return EINVAL;
    object->pshared = pshared;
    return 0;
}

int PTE_API(pthread_rwlock_init)(pte_pthread_rwlock_t *rwlock,
                                 const pte_pthread_rwlockattr_t *attr)
{
    struct pte_rwlock_attr *attributes;
    struct pte_rwlock *object;
    int error;

    if (rwlock == NULL)
        return EINVAL;
    if (attr != NULL) {
        error = pte_rwlockattr_validate(attr, &attributes);
        if (error != 0)
            return error;
        if (attributes->pshared != PTE_PTHREAD_PROCESS_PRIVATE)
            return ENOTSUP;
    }
    error = pte_rwlock_create_object(&object);
    if (error != 0)
        return error;
    error = pte_rwlock_object_lock();
    if (error != 0) {
        pte_rwlock_discard_object(object);
        return error;
    }
    __atomic_store_n(rwlock, object, __ATOMIC_RELEASE);
    pte_rwlock_object_unlock();
    return 0;
}

int PTE_API(pthread_rwlock_destroy)(pte_pthread_rwlock_t *rwlock)
{
    pte_pthread_rwlock_t value;
    struct pte_rwlock *object;
    struct pte_os_rwlock_info info;
    int error;

    if (rwlock == NULL)
        return EINVAL;
    error = pte_rwlock_object_lock();
    if (error != 0)
        return error;
    value = __atomic_load_n(rwlock, __ATOMIC_ACQUIRE);
    if (pte_rwlock_is_sentinel(value)) {
        __atomic_store_n(rwlock, NULL, __ATOMIC_RELEASE);
        pte_rwlock_object_unlock();
        return 0;
    }
    if (value == NULL) {
        pte_rwlock_object_unlock();
        return EINVAL;
    }
    object = value;
    if (object->magic != PTE_RWLOCK_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0) {
        pte_rwlock_object_unlock();
        return EINVAL;
    }
    if (atomic_load_explicit(&object->references, memory_order_acquire) != 1U) {
        pte_rwlock_object_unlock();
        return EBUSY;
    }
    error = pte_os_rwlock_get_info(object->native, &info);
    if (error != PTE_OS_OK) {
        pte_rwlock_object_unlock();
        return pte_map_rwlock_error(error, 0);
    }
    if (info.lock_count != 0 || info.read_waiters != 0U ||
        info.write_waiters != 0U || object->readers != NULL ||
        atomic_load_explicit(&object->write_depth,
                             memory_order_acquire) != 0U) {
        pte_rwlock_object_unlock();
        return EBUSY;
    }
    error = pte_os_mutex_delete(object->readers_mutex);
    if (error != PTE_OS_OK) {
        pte_rwlock_object_unlock();
        return pte_map_mutex_error(error, 0);
    }
    error = pte_os_rwlock_delete(object->native);
    if (error != PTE_OS_OK) {
        pte_rwlock_object_unlock();
        return pte_map_rwlock_error(error, 0);
    }
    atomic_store_explicit(&object->removed, 1, memory_order_release);
    __atomic_store_n(rwlock, NULL, __ATOMIC_RELEASE);
    pte_rwlock_object_unlock();
    pte_rwlock_release(object);
    return 0;
}

int PTE_API(pthread_rwlock_rdlock)(pte_pthread_rwlock_t *rwlock)
{
    return pte_rwlock_lock_common(rwlock, 0, 0, NULL);
}

int PTE_API(pthread_rwlock_tryrdlock)(pte_pthread_rwlock_t *rwlock)
{
    return pte_rwlock_lock_common(rwlock, 0, 1, NULL);
}

int PTE_API(pthread_rwlock_timedrdlock)(
    pte_pthread_rwlock_t *rwlock, const struct timespec *absolute)
{
    if (pte_timespec_validate(absolute) != 0)
        return EINVAL;
    return pte_rwlock_lock_common(rwlock, 0, 0, absolute);
}

int PTE_API(pthread_rwlock_wrlock)(pte_pthread_rwlock_t *rwlock)
{
    return pte_rwlock_lock_common(rwlock, 1, 0, NULL);
}

int PTE_API(pthread_rwlock_trywrlock)(pte_pthread_rwlock_t *rwlock)
{
    return pte_rwlock_lock_common(rwlock, 1, 1, NULL);
}

int PTE_API(pthread_rwlock_timedwrlock)(
    pte_pthread_rwlock_t *rwlock, const struct timespec *absolute)
{
    if (pte_timespec_validate(absolute) != 0)
        return EINVAL;
    return pte_rwlock_lock_common(rwlock, 1, 0, absolute);
}

int PTE_API(pthread_rwlock_unlock)(pte_pthread_rwlock_t *rwlock_handle)
{
    struct pte_rwlock *rwlock;
    pte_os_uid_t current;
    pte_os_uid_t owner;
    int error = pte_rwlock_acquire(rwlock_handle, &rwlock);

    if (error != 0)
        return error;
    current = pte_os_thread_current();
    if (current < 0) {
        pte_rwlock_release(rwlock);
        return EAGAIN;
    }
    owner = (pte_os_uid_t)atomic_load_explicit(
        &rwlock->write_owner, memory_order_acquire);
    if (owner == current) {
        if (atomic_load_explicit(&rwlock->write_depth,
                                 memory_order_acquire) != 1U) {
            pte_rwlock_release(rwlock);
            return EPERM;
        }
        atomic_store_explicit(&rwlock->write_depth, 0U,
                              memory_order_release);
        atomic_store_explicit(&rwlock->write_owner, 0,
                              memory_order_release);
        error = pte_os_rwlock_write_unlock(rwlock->native);
        if (error != PTE_OS_OK) {
            atomic_store_explicit(&rwlock->write_depth, 1U,
                                  memory_order_relaxed);
            atomic_store_explicit(&rwlock->write_owner, (int)current,
                                  memory_order_release);
            pte_rwlock_release(rwlock);
            return pte_map_rwlock_error(error, 0);
        }
        pte_rwlock_release(rwlock);
        return 0;
    }
    if (owner != 0) {
        pte_rwlock_release(rwlock);
        return EPERM;
    }
    error = pte_rwlock_record_reader_unlock(rwlock, current);
    pte_rwlock_release(rwlock);
    return error;
}
