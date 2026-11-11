#include "pte_internal.h"

#include <errno.h>
#include <stdlib.h>

static struct pte_barrier *pte_barrier_objects;

static int pte_barrier_object_lock(void)
{
    int result = pte_runtime_ensure();

    if (result != 0)
        return result;
    result = pte_os_mutex_lock(pte_runtime_object_mutex(), 1, NULL);
    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_barrier_object_unlock(void)
{
    (void)pte_os_mutex_unlock(pte_runtime_object_mutex(), 1);
}

static struct pte_barrier *pte_barrier_find_object_locked(
    pte_pthread_barrier_t value)
{
    struct pte_barrier *object = pte_barrier_objects;

    while (object != NULL) {
        if (object == value)
            return object;
        object = object->object_next;
    }
    return NULL;
}

static void pte_barrier_register_object_locked(struct pte_barrier *object)
{
    object->object_next = pte_barrier_objects;
    pte_barrier_objects = object;
}

static void pte_barrier_unregister_object_locked(struct pte_barrier *object)
{
    struct pte_barrier **link = &pte_barrier_objects;

    while (*link != NULL) {
        if (*link == object) {
            *link = object->object_next;
            object->object_next = NULL;
            return;
        }
        link = &(*link)->object_next;
    }
}

static int pte_barrier_lock(struct pte_barrier *barrier)
{
    int result = pte_os_mutex_lock(barrier->mutex, 1, NULL);

    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_barrier_unlock(struct pte_barrier *barrier)
{
    (void)pte_os_mutex_unlock(barrier->mutex, 1);
}

static int pte_barrierattr_validate(
    const pte_pthread_barrierattr_t *attr,
    struct pte_barrier_attr **result)
{
    struct pte_barrier_attr *object;

    if (attr == NULL || *attr == NULL)
        return EINVAL;
    object = *attr;
    if (object->magic != PTE_BARRIER_ATTR_MAGIC)
        return EINVAL;
    if (result != NULL)
        *result = object;
    return 0;
}

static int pte_barrier_create_object(unsigned int count,
                                     struct pte_barrier **result)
{
    struct pte_barrier *object = calloc(1, sizeof(*object));

    *result = NULL;
    if (object == NULL)
        return ENOMEM;
    object->mutex = pte_os_mutex_create("pthread-barrier", 0, 0);
    if (object->mutex < 0) {
        int error = pte_map_mutex_error(object->mutex, 0);

        free(object);
        return error != 0 ? error : EIO;
    }
    object->magic = PTE_BARRIER_MAGIC;
    atomic_init(&object->references, 1U);
    atomic_init(&object->removed, 0);
    object->threshold = count;
    *result = object;
    return 0;
}

static void pte_barrier_discard_object(struct pte_barrier *object)
{
    (void)pte_os_mutex_delete(object->mutex);
    object->magic = 0;
    free(object);
}

static void pte_barrier_release(struct pte_barrier *object)
{
    if (object != NULL &&
        atomic_fetch_sub_explicit(&object->references, 1U,
                                  memory_order_acq_rel) == 1U) {
        object->magic = 0;
        free(object);
    }
}

static int pte_barrier_acquire(pte_pthread_barrier_t *barrier,
                               struct pte_barrier **result)
{
    pte_pthread_barrier_t value;
    struct pte_barrier *object;
    int error;

    if (barrier == NULL || result == NULL)
        return EINVAL;
    *result = NULL;
    error = pte_barrier_object_lock();
    if (error != 0)
        return error;
    value = __atomic_load_n(barrier, __ATOMIC_ACQUIRE);
    object = pte_barrier_find_object_locked(value);
    if (object == NULL || object->magic != PTE_BARRIER_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0) {
        pte_barrier_object_unlock();
        return EINVAL;
    }
    (void)atomic_fetch_add_explicit(&object->references, 1U,
                                    memory_order_relaxed);
    pte_barrier_object_unlock();
    *result = object;
    return 0;
}

static int pte_barrier_wake_all_locked(struct pte_barrier *barrier)
{
    struct pte_waiter *waiter;
    int first_error = 0;

    while ((waiter = pte_wait_queue_pop(&barrier->waiters)) != NULL) {
        int error;

        --barrier->waiter_count;
        error = pte_park_wake(waiter, 0);
        if (error != 0)
            error = pte_park_wake(waiter, 0);
        if (first_error == 0 && error != 0)
            first_error = error;
    }
    return first_error;
}

int PTE_API(pthread_barrierattr_init)(pte_pthread_barrierattr_t *attr)
{
    struct pte_barrier_attr *object;

    if (attr == NULL)
        return EINVAL;
    object = malloc(sizeof(*object));
    if (object == NULL)
        return ENOMEM;
    object->magic = PTE_BARRIER_ATTR_MAGIC;
    object->pshared = PTE_PTHREAD_PROCESS_PRIVATE;
    *attr = object;
    return 0;
}

int PTE_API(pthread_barrierattr_destroy)(pte_pthread_barrierattr_t *attr)
{
    struct pte_barrier_attr *object;
    int error = pte_barrierattr_validate(attr, &object);

    if (error != 0)
        return error;
    object->magic = 0;
    free(object);
    *attr = NULL;
    return 0;
}

int PTE_API(pthread_barrierattr_getpshared)(
    const pte_pthread_barrierattr_t *attr, int *pshared)
{
    struct pte_barrier_attr *object;
    int error;

    if (pshared == NULL)
        return EINVAL;
    error = pte_barrierattr_validate(attr, &object);
    if (error != 0)
        return error;
    *pshared = object->pshared;
    return 0;
}

int PTE_API(pthread_barrierattr_setpshared)(
    pte_pthread_barrierattr_t *attr, int pshared)
{
    struct pte_barrier_attr *object;
    int error = pte_barrierattr_validate(attr, &object);

    if (error != 0)
        return error;
    if (pshared == PTE_PTHREAD_PROCESS_SHARED)
        return ENOTSUP;
    if (pshared != PTE_PTHREAD_PROCESS_PRIVATE)
        return EINVAL;
    object->pshared = pshared;
    return 0;
}

int PTE_API(pthread_barrier_init)(pte_pthread_barrier_t *barrier,
                                  const pte_pthread_barrierattr_t *attr,
                                  unsigned int count)
{
    struct pte_barrier_attr *attributes;
    struct pte_barrier *object;
    int error;

    if (barrier == NULL || count == 0U)
        return EINVAL;
    if (attr != NULL) {
        error = pte_barrierattr_validate(attr, &attributes);
        if (error != 0)
            return error;
        if (attributes->pshared != PTE_PTHREAD_PROCESS_PRIVATE)
            return ENOTSUP;
    }
    error = pte_barrier_create_object(count, &object);
    if (error != 0)
        return error;
    error = pte_barrier_object_lock();
    if (error != 0) {
        pte_barrier_discard_object(object);
        return error;
    }
    if (pte_barrier_find_object_locked(
            __atomic_load_n(barrier, __ATOMIC_ACQUIRE)) != NULL) {
        pte_barrier_object_unlock();
        pte_barrier_discard_object(object);
        return EBUSY;
    }
    pte_barrier_register_object_locked(object);
    __atomic_store_n(barrier, object, __ATOMIC_RELEASE);
    pte_barrier_object_unlock();
    return 0;
}

int PTE_API(pthread_barrier_destroy)(pte_pthread_barrier_t *barrier)
{
    pte_pthread_barrier_t value;
    struct pte_barrier *object;
    int error;

    if (barrier == NULL)
        return EINVAL;
    error = pte_barrier_object_lock();
    if (error != 0)
        return error;
    value = __atomic_load_n(barrier, __ATOMIC_ACQUIRE);
    object = pte_barrier_find_object_locked(value);
    if (object == NULL || object->magic != PTE_BARRIER_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0) {
        pte_barrier_object_unlock();
        return EINVAL;
    }
    if (atomic_load_explicit(&object->references, memory_order_acquire) != 1U) {
        pte_barrier_object_unlock();
        return EBUSY;
    }
    error = pte_barrier_lock(object);
    if (error != 0) {
        pte_barrier_object_unlock();
        return error;
    }
    if (object->waiter_count != 0U || object->arrived != 0U) {
        pte_barrier_unlock(object);
        pte_barrier_object_unlock();
        return EBUSY;
    }
    pte_barrier_unlock(object);
    error = pte_os_mutex_delete(object->mutex);
    if (error != PTE_OS_OK) {
        pte_barrier_object_unlock();
        return pte_map_mutex_error(error, 0);
    }
    pte_barrier_unregister_object_locked(object);
    atomic_store_explicit(&object->removed, 1, memory_order_release);
    __atomic_store_n(barrier, NULL, __ATOMIC_RELEASE);
    pte_barrier_object_unlock();
    pte_barrier_release(object);
    return 0;
}

int PTE_API(pthread_barrier_wait)(pte_pthread_barrier_t *barrier_handle)
{
    struct pte_barrier *barrier;
    struct pte_thread *current;
    struct pte_waiter waiter;
    uint64_t generation;
    int wait_result;
    int error = pte_barrier_acquire(barrier_handle, &barrier);

    if (error != 0)
        return error;
    current = pte_thread_current_record();
    if (current == NULL) {
        pte_barrier_release(barrier);
        return EAGAIN;
    }
    error = pte_barrier_lock(barrier);
    if (error != 0) {
        pte_barrier_release(barrier);
        return error;
    }
    generation = barrier->generation;
    if (barrier->arrived + 1U == barrier->threshold) {
        barrier->arrived = 0U;
        ++barrier->generation;
        error = pte_barrier_wake_all_locked(barrier);
        pte_barrier_unlock(barrier);
        pte_barrier_release(barrier);
        return error == 0 ? PTE_PTHREAD_BARRIER_SERIAL_THREAD : error;
    }
    error = pte_park_prepare(&waiter, current, barrier);
    if (error != 0) {
        pte_barrier_unlock(barrier);
        pte_barrier_release(barrier);
        return error;
    }
    ++barrier->arrived;
    ++barrier->waiter_count;
    pte_wait_queue_append(&barrier->waiters, &waiter);
    pte_barrier_unlock(barrier);

    wait_result = pte_park_wait(&waiter, PTE_OS_CLOCK_MONOTONIC, NULL,
                                PTE_PARK_CANCEL_IGNORE);
    error = pte_barrier_lock(barrier);
    if (error == 0) {
        if (waiter.state == PTE_WAITER_QUEUED) {
            pte_wait_queue_remove(&barrier->waiters, &waiter);
            --barrier->waiter_count;
            if (barrier->generation == generation &&
                barrier->arrived != 0U)
                --barrier->arrived;
        } else if (waiter.state == PTE_WAITER_GRANTED) {
            wait_result = waiter.result;
        }
        pte_barrier_unlock(barrier);
    }
    pte_barrier_release(barrier);
    return error != 0 ? error : wait_result;
}

size_t pte_barrier_waiter_count(pte_pthread_barrier_t *barrier_handle)
{
    struct pte_barrier *barrier;
    size_t count = 0;

    if (pte_barrier_acquire(barrier_handle, &barrier) != 0)
        return 0;
    if (pte_barrier_lock(barrier) == 0) {
        count = barrier->waiter_count;
        pte_barrier_unlock(barrier);
    }
    pte_barrier_release(barrier);
    return count;
}
