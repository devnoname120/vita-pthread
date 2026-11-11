#include "pte_internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

#ifdef PTE_HOST_TEST
static atomic_int pte_cond_resolution_armed;
static atomic_int pte_cond_resolution_paused;
static atomic_int pte_cond_resolution_released;

void pte_host_pause_next_cond_resolution(void)
{
    atomic_store_explicit(&pte_cond_resolution_released, 0,
                          memory_order_relaxed);
    atomic_store_explicit(&pte_cond_resolution_paused, 0,
                          memory_order_relaxed);
    atomic_store_explicit(&pte_cond_resolution_armed, 1,
                          memory_order_release);
}

int pte_host_cond_resolution_is_paused(void)
{
    return atomic_load_explicit(&pte_cond_resolution_paused,
                                memory_order_acquire);
}

void pte_host_release_cond_resolution(void)
{
    atomic_store_explicit(&pte_cond_resolution_released, 1,
                          memory_order_release);
}

static void pte_cond_test_pause_resolution(void)
{
    int armed = 1;

    if (!atomic_compare_exchange_strong_explicit(
            &pte_cond_resolution_armed, &armed, 0,
            memory_order_acq_rel, memory_order_acquire))
        return;
    atomic_store_explicit(&pte_cond_resolution_paused, 1,
                          memory_order_release);
    while (atomic_load_explicit(&pte_cond_resolution_released,
                                memory_order_acquire) == 0)
        (void)pte_os_yield();
    atomic_store_explicit(&pte_cond_resolution_paused, 0,
                          memory_order_release);
    atomic_store_explicit(&pte_cond_resolution_released, 0,
                          memory_order_relaxed);
}
#endif

static int pte_cond_object_lock(void)
{
    int result = pte_runtime_ensure();

    if (result != 0)
        return result;
    result = pte_os_mutex_lock(pte_runtime_object_mutex(), 1, NULL);
    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_cond_object_unlock(void)
{
    (void)pte_os_mutex_unlock(pte_runtime_object_mutex(), 1);
}

static int pte_cond_lock(struct pte_cond *cond)
{
    int result = pte_os_mutex_lock(cond->queue_mutex, 1, NULL);

    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_cond_unlock(struct pte_cond *cond)
{
    (void)pte_os_mutex_unlock(cond->queue_mutex, 1);
}

static int pte_condattr_validate(const pte_pthread_condattr_t *attr,
                                 struct pte_cond_attr **result)
{
    struct pte_cond_attr *object;

    if (attr == NULL || *attr == NULL)
        return EINVAL;
    object = *attr;
    if (object->magic != PTE_COND_ATTR_MAGIC)
        return EINVAL;
    if (result != NULL)
        *result = object;
    return 0;
}

static int pte_cond_create_object(clockid_t clock_id,
                                  struct pte_cond **result)
{
    struct pte_cond *object = calloc(1, sizeof(*object));

    *result = NULL;
    if (object == NULL)
        return ENOMEM;
    object->queue_mutex = pte_os_mutex_create("pthread-cond", 0, 0);
    if (object->queue_mutex < 0) {
        int error = pte_map_mutex_error(object->queue_mutex, 0);

        free(object);
        return error != 0 ? error : EIO;
    }
    object->magic = PTE_COND_MAGIC;
    atomic_init(&object->references, 1U);
    atomic_init(&object->removed, 0);
    object->clock_id = clock_id == CLOCK_MONOTONIC
                           ? PTE_OS_CLOCK_MONOTONIC
                           : PTE_OS_CLOCK_REALTIME;
    *result = object;
    return 0;
}

static void pte_cond_discard_object(struct pte_cond *object)
{
    (void)pte_os_mutex_delete(object->queue_mutex);
    object->magic = 0;
    free(object);
}

static void pte_cond_release(struct pte_cond *object)
{
    if (object != NULL &&
        atomic_fetch_sub_explicit(&object->references, 1U,
                                  memory_order_acq_rel) == 1U) {
        object->magic = 0;
        free(object);
    }
}

static int pte_cond_acquire(pte_pthread_cond_t *cond,
                            struct pte_cond **result)
{
    pte_pthread_cond_t value;
    struct pte_cond *object;
    int error;

    if (cond == NULL || result == NULL)
        return EINVAL;
    *result = NULL;
    error = pte_cond_object_lock();
    if (error != 0)
        return error;
    value = __atomic_load_n(cond, __ATOMIC_ACQUIRE);
    if (value == PTE_PTHREAD_COND_INITIALIZER) {
        struct pte_cond *candidate;
        pte_pthread_cond_t expected = value;

        error = pte_cond_create_object(CLOCK_REALTIME, &candidate);
        if (error != 0) {
            pte_cond_object_unlock();
            return error;
        }
        if (!__atomic_compare_exchange_n(
                cond, &expected, candidate, 0,
                __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            pte_cond_discard_object(candidate);
            value = expected;
        } else {
            value = candidate;
        }
    }
    if (value == NULL || value == PTE_PTHREAD_COND_INITIALIZER) {
        pte_cond_object_unlock();
        return EINVAL;
    }
    object = value;
    if (object->magic != PTE_COND_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0) {
        pte_cond_object_unlock();
        return EINVAL;
    }
    (void)atomic_fetch_add_explicit(&object->references, 1U,
                                    memory_order_relaxed);
    pte_cond_object_unlock();
    *result = object;
    return 0;
}

int PTE_API(pthread_condattr_init)(pte_pthread_condattr_t *attr)
{
    struct pte_cond_attr *object;

    if (attr == NULL)
        return EINVAL;
    object = malloc(sizeof(*object));
    if (object == NULL)
        return ENOMEM;
    object->magic = PTE_COND_ATTR_MAGIC;
    object->pshared = PTE_PTHREAD_PROCESS_PRIVATE;
    object->clock_id = CLOCK_REALTIME;
    *attr = object;
    return 0;
}

int PTE_API(pthread_condattr_destroy)(pte_pthread_condattr_t *attr)
{
    struct pte_cond_attr *object;
    int error = pte_condattr_validate(attr, &object);

    if (error != 0)
        return error;
    object->magic = 0;
    free(object);
    *attr = NULL;
    return 0;
}

int PTE_API(pthread_condattr_getpshared)(
    const pte_pthread_condattr_t *attr, int *pshared)
{
    struct pte_cond_attr *object;
    int error;

    if (pshared == NULL)
        return EINVAL;
    error = pte_condattr_validate(attr, &object);
    if (error != 0)
        return error;
    *pshared = object->pshared;
    return 0;
}

int PTE_API(pthread_condattr_setpshared)(pte_pthread_condattr_t *attr,
                                         int pshared)
{
    struct pte_cond_attr *object;
    int error = pte_condattr_validate(attr, &object);

    if (error != 0)
        return error;
    if (pshared == PTE_PTHREAD_PROCESS_SHARED)
        return ENOTSUP;
    if (pshared != PTE_PTHREAD_PROCESS_PRIVATE)
        return EINVAL;
    object->pshared = pshared;
    return 0;
}

int PTE_API(pthread_condattr_getclock)(const pte_pthread_condattr_t *attr,
                                       clockid_t *clock_id)
{
    struct pte_cond_attr *object;
    int error;

    if (clock_id == NULL)
        return EINVAL;
    error = pte_condattr_validate(attr, &object);
    if (error != 0)
        return error;
    *clock_id = object->clock_id;
    return 0;
}

int PTE_API(pthread_condattr_setclock)(pte_pthread_condattr_t *attr,
                                       clockid_t clock_id)
{
    struct pte_cond_attr *object;
    int error = pte_condattr_validate(attr, &object);

    if (error != 0)
        return error;
    if (clock_id != CLOCK_REALTIME && clock_id != CLOCK_MONOTONIC)
        return EINVAL;
    object->clock_id = clock_id;
    return 0;
}

int PTE_API(pthread_cond_init)(pte_pthread_cond_t *cond,
                               const pte_pthread_condattr_t *attr)
{
    struct pte_cond_attr defaults;
    struct pte_cond_attr *attributes = &defaults;
    struct pte_cond *object;
    int error;

    if (cond == NULL)
        return EINVAL;
    defaults.magic = PTE_COND_ATTR_MAGIC;
    defaults.pshared = PTE_PTHREAD_PROCESS_PRIVATE;
    defaults.clock_id = CLOCK_REALTIME;
    if (attr != NULL) {
        error = pte_condattr_validate(attr, &attributes);
        if (error != 0)
            return error;
    }
    if (attributes->pshared != PTE_PTHREAD_PROCESS_PRIVATE)
        return ENOTSUP;
    error = pte_cond_create_object(attributes->clock_id, &object);
    if (error != 0)
        return error;
    error = pte_cond_object_lock();
    if (error != 0) {
        pte_cond_discard_object(object);
        return error;
    }
    __atomic_store_n(cond, object, __ATOMIC_RELEASE);
    pte_cond_object_unlock();
    return 0;
}

int PTE_API(pthread_cond_destroy)(pte_pthread_cond_t *cond)
{
    pte_pthread_cond_t value;
    struct pte_cond *object;
    int error;

    if (cond == NULL)
        return EINVAL;
    error = pte_cond_object_lock();
    if (error != 0)
        return error;
    value = __atomic_load_n(cond, __ATOMIC_ACQUIRE);
    if (value == PTE_PTHREAD_COND_INITIALIZER) {
        __atomic_store_n(cond, NULL, __ATOMIC_RELEASE);
        pte_cond_object_unlock();
        return 0;
    }
    if (value == NULL) {
        pte_cond_object_unlock();
        return EINVAL;
    }
    object = value;
    if (object->magic != PTE_COND_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0) {
        pte_cond_object_unlock();
        return EINVAL;
    }
    if (atomic_load_explicit(&object->references, memory_order_acquire) != 1U) {
        pte_cond_object_unlock();
        return EBUSY;
    }
    error = pte_cond_lock(object);
    if (error != 0) {
        pte_cond_object_unlock();
        return error;
    }
    if (object->waiter_count != 0U) {
        pte_cond_unlock(object);
        pte_cond_object_unlock();
        return EBUSY;
    }
    pte_cond_unlock(object);
    error = pte_os_mutex_delete(object->queue_mutex);
    if (error != PTE_OS_OK) {
        pte_cond_object_unlock();
        return pte_map_mutex_error(error, 0);
    }
    atomic_store_explicit(&object->removed, 1, memory_order_release);
    __atomic_store_n(cond, NULL, __ATOMIC_RELEASE);
    pte_cond_object_unlock();
    pte_cond_release(object);
    return 0;
}

static int pte_cond_wait_common(pte_pthread_cond_t *cond_handle,
                                pte_pthread_mutex_t *mutex_handle,
                                const struct timespec *absolute)
{
    struct pte_cond *cond;
    struct pte_mutex *mutex;
    struct pte_thread *current;
    struct pte_waiter waiter;
    struct pte_waiter *transfer = NULL;
    int cancel_wait;
    int wait_result;
    int result;

    result = pte_cond_acquire(cond_handle, &cond);
    if (result != 0)
        return result;
    result = pte_mutex_wait_validate(mutex_handle, &mutex);
    if (result != 0) {
        pte_cond_release(cond);
        return result;
    }
    current = pte_thread_current_record();
    if (current == NULL) {
        pte_mutex_release(mutex);
        pte_cond_release(cond);
        return EAGAIN;
    }
    result = pte_cond_lock(cond);
    if (result != 0) {
        pte_mutex_release(mutex);
        pte_cond_release(cond);
        return result;
    }
    if (cond->bound_mutex != NULL && cond->bound_mutex != mutex) {
        pte_cond_unlock(cond);
        pte_mutex_release(mutex);
        pte_cond_release(cond);
        return EINVAL;
    }
    result = pte_park_prepare(&waiter, current, cond);
    if (result != 0) {
        pte_cond_unlock(cond);
        pte_mutex_release(mutex);
        pte_cond_release(cond);
        return result;
    }
    if (cond->waiter_count == 0U)
        cond->bound_mutex = mutex;
    pte_wait_queue_append(&cond->waiters, &waiter);
    ++cond->waiter_count;
    result = pte_mutex_wait_unlock(mutex);
    if (result != 0) {
        pte_wait_queue_remove(&cond->waiters, &waiter);
        --cond->waiter_count;
        if (cond->waiter_count == 0U)
            cond->bound_mutex = NULL;
        pte_cond_unlock(cond);
        pte_mutex_release(mutex);
        pte_cond_release(cond);
        return result;
    }
    pte_cond_unlock(cond);

    wait_result = pte_park_wait(&waiter, cond->clock_id, absolute,
                                PTE_PARK_CANCEL_RETURN);
#ifdef PTE_HOST_TEST
    pte_cond_test_pause_resolution();
#endif
    result = pte_cond_lock(cond);
    if (result != 0) {
        int reacquire = pte_mutex_wait_reacquire(mutex);

        pte_mutex_release(mutex);
        pte_cond_release(cond);
        return reacquire != 0 ? reacquire : result;
    }
    cancel_wait = wait_result == ECANCELED ||
                  pte_cancel_pending_enabled(current) != 0;
    if (waiter.state == PTE_WAITER_QUEUED) {
        pte_wait_queue_remove(&cond->waiters, &waiter);
    } else if (cancel_wait != 0 && waiter.state == PTE_WAITER_GRANTED) {
        transfer = pte_wait_queue_pop(&cond->waiters);
        if (transfer != NULL)
            (void)pte_park_wake(transfer, 0);
    }
    if (waiter.state == PTE_WAITER_GRANTED && cancel_wait == 0)
        wait_result = waiter.result;
    --cond->waiter_count;
    if (cond->waiter_count == 0U)
        cond->bound_mutex = NULL;
    pte_cond_unlock(cond);

    result = pte_mutex_wait_reacquire(mutex);
    pte_mutex_release(mutex);
    pte_cond_release(cond);
    if (result != 0)
        return result;
    if (cancel_wait != 0) {
        PTE_API(pthread_testcancel)();
        return ECANCELED;
    }
    return wait_result;
}

int PTE_API(pthread_cond_wait)(pte_pthread_cond_t *cond,
                               pte_pthread_mutex_t *mutex)
{
    return pte_cond_wait_common(cond, mutex, NULL);
}

int PTE_API(pthread_cond_timedwait)(pte_pthread_cond_t *cond,
                                    pte_pthread_mutex_t *mutex,
                                    const struct timespec *absolute)
{
    if (pte_timespec_validate(absolute) != 0)
        return EINVAL;
    return pte_cond_wait_common(cond, mutex, absolute);
}

int PTE_API(pthread_cond_signal)(pte_pthread_cond_t *cond_handle)
{
    struct pte_cond *cond;
    struct pte_waiter *waiter;
    int result = pte_cond_acquire(cond_handle, &cond);

    if (result != 0)
        return result;
    result = pte_cond_lock(cond);
    if (result != 0) {
        pte_cond_release(cond);
        return result;
    }
    waiter = pte_wait_queue_pop(&cond->waiters);
    if (waiter != NULL)
        result = pte_park_wake(waiter, 0);
    pte_cond_unlock(cond);
    pte_cond_release(cond);
    return result;
}

int PTE_API(pthread_cond_broadcast)(pte_pthread_cond_t *cond_handle)
{
    struct pte_cond *cond;
    int result = pte_cond_acquire(cond_handle, &cond);

    if (result != 0)
        return result;
    result = pte_cond_lock(cond);
    if (result != 0) {
        pte_cond_release(cond);
        return result;
    }
    for (;;) {
        struct pte_waiter *waiter = pte_wait_queue_pop(&cond->waiters);
        int wake_result;

        if (waiter == NULL)
            break;
        wake_result = pte_park_wake(waiter, 0);
        if (result == 0 && wake_result != 0)
            result = wake_result;
    }
    pte_cond_unlock(cond);
    pte_cond_release(cond);
    return result;
}

size_t pte_cond_waiter_count(pte_pthread_cond_t *cond_handle)
{
    struct pte_cond *cond;
    size_t count = 0;

    if (pte_cond_acquire(cond_handle, &cond) != 0)
        return 0;
    if (pte_cond_lock(cond) == 0) {
        count = cond->waiter_count;
        pte_cond_unlock(cond);
    }
    pte_cond_release(cond);
    return count;
}
