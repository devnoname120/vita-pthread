#include "pte_internal.h"

#include <errno.h>
#include <stdlib.h>

static struct pte_barrier *pte_barrier_objects;

static struct pte_tiny_lock pte_barrier_objects_lock;

static void pte_barrier_object_lock(void)
{
    pte_tiny_lock(&pte_barrier_objects_lock);
}

static void pte_barrier_object_unlock(void)
{
    pte_tiny_unlock(&pte_barrier_objects_lock);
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
    object->magic = PTE_BARRIER_MAGIC;
    atomic_init(&object->references, 1U);
    atomic_init(&object->removed, 0);
    object->threshold = count;
    *result = object;
    return 0;
}

/* The last thread to leave frees the object, which may be after its destroy
 * call returned: one participant may destroy the barrier as soon as its own
 * wait returns, while the others are still on their way out. */
static void pte_barrier_release(struct pte_barrier *object)
{
    if (atomic_fetch_sub_explicit(&object->references, 1U,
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

    if (barrier == NULL || result == NULL)
        return EINVAL;
    *result = NULL;
    pte_barrier_object_lock();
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
    if (pte_pshared_is_valid(pshared) == 0)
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
    }
    error = pte_barrier_create_object(count, &object);
    if (error != 0)
        return error;
    pte_barrier_object_lock();
    if (pte_barrier_find_object_locked(
            __atomic_load_n(barrier, __ATOMIC_ACQUIRE)) != NULL) {
        pte_barrier_object_unlock();
        pte_barrier_release(object);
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

    if (barrier == NULL)
        return EINVAL;
    pte_barrier_object_lock();
    value = __atomic_load_n(barrier, __ATOMIC_ACQUIRE);
    object = pte_barrier_find_object_locked(value);
    if (object == NULL || object->magic != PTE_BARRIER_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0) {
        pte_barrier_object_unlock();
        return EINVAL;
    }
    pte_tiny_lock(&object->lock);
    if (object->arrived != 0U) {
        pte_tiny_unlock(&object->lock);
        pte_barrier_object_unlock();
        return EBUSY;
    }
    pte_tiny_unlock(&object->lock);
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
    int result = pte_barrier_acquire(barrier_handle, &barrier);

    if (result != 0)
        return result;
    current = pte_thread_current_record();
    if (current == NULL) {
        pte_barrier_release(barrier);
        return EAGAIN;
    }
    (void)pte_park_prepare(&waiter, current, barrier);
    pte_tiny_lock(&barrier->lock);
    if (++barrier->arrived == barrier->threshold) {
        struct pte_waiter *released;
        struct pte_wakes wakes;

        wakes.count = 0U;
        barrier->arrived = 0U;
        while ((released = pte_wait_queue_pop(&barrier->waiters)) != NULL)
            pte_park_grant(released, 0, &wakes);
        pte_tiny_unlock(&barrier->lock);
        pte_park_send(&wakes);
        result = PTE_PTHREAD_BARRIER_SERIAL_THREAD;
    } else {
        pte_wait_queue_append(&barrier->waiters, &waiter);
        pte_tiny_unlock(&barrier->lock);
        pte_park_spin(&waiter, &barrier->spin_skips);
        result = pte_park_wait(&waiter, PTE_OS_CLOCK_MONOTONIC, NULL,
                               PTE_PARK_CANCEL_IGNORE);
        if (result != 0) {
            /* Only a failing kernel call can end the wait early. */
            pte_tiny_lock(&barrier->lock);
            if (pte_park_granted(&waiter) == 0) {
                pte_wait_queue_remove(&barrier->waiters, &waiter);
                --barrier->arrived;
            } else {
                result = 0;
            }
            pte_tiny_unlock(&barrier->lock);
        }
    }
    pte_barrier_release(barrier);
    return result;
}

size_t pte_barrier_waiter_count(pte_pthread_barrier_t *barrier_handle)
{
    struct pte_barrier *barrier;
    size_t count;

    if (pte_barrier_acquire(barrier_handle, &barrier) != 0)
        return 0;
    pte_tiny_lock(&barrier->lock);
    count = barrier->arrived;
    pte_tiny_unlock(&barrier->lock);
    pte_barrier_release(barrier);
    return count;
}
