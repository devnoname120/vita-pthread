#include "pte_internal.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>

#ifdef PTE_HOST_TEST
static atomic_int pte_sem_resolution_armed;
static atomic_int pte_sem_resolution_paused;
static atomic_int pte_sem_resolution_released;

void pte_host_pause_next_sem_resolution(void)
{
    atomic_store_explicit(&pte_sem_resolution_released, 0,
                          memory_order_relaxed);
    atomic_store_explicit(&pte_sem_resolution_paused, 0,
                          memory_order_relaxed);
    atomic_store_explicit(&pte_sem_resolution_armed, 1,
                          memory_order_release);
}

int pte_host_sem_resolution_is_paused(void)
{
    return atomic_load_explicit(&pte_sem_resolution_paused,
                                memory_order_acquire);
}

void pte_host_release_sem_resolution(void)
{
    atomic_store_explicit(&pte_sem_resolution_released, 1,
                          memory_order_release);
}

static void pte_sem_test_pause_resolution(void)
{
    int armed = 1;

    if (!atomic_compare_exchange_strong_explicit(
            &pte_sem_resolution_armed, &armed, 0,
            memory_order_acq_rel, memory_order_acquire))
        return;
    atomic_store_explicit(&pte_sem_resolution_paused, 1,
                          memory_order_release);
    while (atomic_load_explicit(&pte_sem_resolution_released,
                                memory_order_acquire) == 0)
        (void)pte_os_yield();
    atomic_store_explicit(&pte_sem_resolution_paused, 0,
                          memory_order_release);
    atomic_store_explicit(&pte_sem_resolution_released, 0,
                          memory_order_relaxed);
}
#endif

static int pte_sem_fail(int error)
{
    errno = error;
    return -1;
}

static int pte_sem_object_lock(void)
{
    int result = pte_runtime_ensure();

    if (result != 0)
        return result;
    result = pte_os_mutex_lock(pte_runtime_object_mutex(), 1, NULL);
    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_sem_object_unlock(void)
{
    (void)pte_os_mutex_unlock(pte_runtime_object_mutex(), 1);
}

static int pte_sem_lock(struct pte_sem *sem)
{
    int result = pte_os_mutex_lock(sem->queue_mutex, 1, NULL);

    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_sem_unlock(struct pte_sem *sem)
{
    (void)pte_os_mutex_unlock(sem->queue_mutex, 1);
}

static int pte_sem_create_object(unsigned int value,
                                 struct pte_sem **result)
{
    struct pte_sem *object = calloc(1, sizeof(*object));

    *result = NULL;
    if (object == NULL)
        return ENOMEM;
    object->queue_mutex = pte_os_mutex_create("pthread-sem", 0, 0);
    if (object->queue_mutex < 0) {
        int error = pte_map_mutex_error(object->queue_mutex, 0);

        free(object);
        return error != 0 ? error : EIO;
    }
    object->magic = PTE_SEM_MAGIC;
    atomic_init(&object->references, 1U);
    atomic_init(&object->removed, 0);
    object->value = value;
    *result = object;
    return 0;
}

static void pte_sem_discard_object(struct pte_sem *object)
{
    (void)pte_os_mutex_delete(object->queue_mutex);
    object->magic = 0;
    free(object);
}

static void pte_sem_release(struct pte_sem *object)
{
    if (object != NULL &&
        atomic_fetch_sub_explicit(&object->references, 1U,
                                  memory_order_acq_rel) == 1U) {
        object->magic = 0;
        free(object);
    }
}

static int pte_sem_acquire(pte_sem_t *sem, struct pte_sem **result)
{
    struct pte_sem *object;
    int error;

    if (sem == NULL || result == NULL)
        return EINVAL;
    *result = NULL;
    error = pte_sem_object_lock();
    if (error != 0)
        return error;
    object = __atomic_load_n(sem, __ATOMIC_ACQUIRE);
    if (object == NULL || object->magic != PTE_SEM_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0) {
        pte_sem_object_unlock();
        return EINVAL;
    }
    (void)atomic_fetch_add_explicit(&object->references, 1U,
                                    memory_order_relaxed);
    pte_sem_object_unlock();
    *result = object;
    return 0;
}

static int pte_sem_grant_next_locked(struct pte_sem *sem)
{
    struct pte_waiter *waiter = pte_wait_queue_pop(&sem->waiters);

    if (waiter == NULL)
        return 0;
    --sem->queued_count;
    return pte_park_wake(waiter, 0);
}

static int pte_sem_wait_common(pte_sem_t *sem_handle,
                               const struct timespec *absolute)
{
    struct pte_sem *sem;
    struct pte_thread *current;
    struct pte_waiter waiter;
    int cancel_wait;
    int wait_result;
    int result;

    PTE_API(pthread_testcancel)();
    result = pte_sem_acquire(sem_handle, &sem);
    if (result != 0)
        return pte_sem_fail(result);
    current = pte_thread_current_record();
    if (current == NULL) {
        pte_sem_release(sem);
        return pte_sem_fail(EAGAIN);
    }
    result = pte_sem_lock(sem);
    if (result != 0) {
        pte_sem_release(sem);
        return pte_sem_fail(result);
    }
    if (pte_cancel_pending_enabled(current) != 0) {
        pte_sem_unlock(sem);
        pte_sem_release(sem);
        PTE_API(pthread_testcancel)();
        return pte_sem_fail(ECANCELED);
    }
    if (sem->value != 0U) {
        --sem->value;
        pte_sem_unlock(sem);
        pte_sem_release(sem);
        return 0;
    }
    result = pte_park_prepare(&waiter, current, sem);
    if (result != 0) {
        pte_sem_unlock(sem);
        pte_sem_release(sem);
        return pte_sem_fail(result);
    }
    pte_wait_queue_append(&sem->waiters, &waiter);
    ++sem->queued_count;
    pte_sem_unlock(sem);

    wait_result = pte_park_wait(&waiter, PTE_OS_CLOCK_REALTIME, absolute,
                                PTE_PARK_CANCEL_RETURN);
#ifdef PTE_HOST_TEST
    pte_sem_test_pause_resolution();
#endif
    result = pte_sem_lock(sem);
    if (result != 0) {
        pte_sem_release(sem);
        return pte_sem_fail(result);
    }
    cancel_wait = wait_result == ECANCELED ||
                  pte_cancel_pending_enabled(current) != 0;
    if (waiter.state == PTE_WAITER_QUEUED) {
        pte_wait_queue_remove(&sem->waiters, &waiter);
        --sem->queued_count;
    } else if (waiter.state == PTE_WAITER_GRANTED) {
        if (cancel_wait != 0) {
            if (sem->queued_count != 0U) {
                (void)pte_sem_grant_next_locked(sem);
            } else if (sem->value < (unsigned int)PTE_SEM_VALUE_MAX) {
                ++sem->value;
            } else {
                cancel_wait = 0;
            }
        }
        if (cancel_wait == 0)
            wait_result = waiter.result;
    }
    pte_sem_unlock(sem);
    pte_sem_release(sem);
    if (cancel_wait != 0) {
        PTE_API(pthread_testcancel)();
        return pte_sem_fail(ECANCELED);
    }
    if (wait_result != 0)
        return pte_sem_fail(wait_result);
    return 0;
}

int PTE_API(sem_init)(pte_sem_t *sem, int pshared, unsigned int value)
{
    struct pte_sem *object;
    int error;

    if (sem == NULL)
        return pte_sem_fail(EINVAL);
    if (pshared == PTE_PTHREAD_PROCESS_SHARED)
        return pte_sem_fail(ENOTSUP);
    if (pshared != PTE_PTHREAD_PROCESS_PRIVATE ||
        value > (unsigned int)PTE_SEM_VALUE_MAX)
        return pte_sem_fail(EINVAL);
    error = pte_sem_create_object(value, &object);
    if (error != 0)
        return pte_sem_fail(error);
    error = pte_sem_object_lock();
    if (error != 0) {
        pte_sem_discard_object(object);
        return pte_sem_fail(error);
    }
    __atomic_store_n(sem, object, __ATOMIC_RELEASE);
    pte_sem_object_unlock();
    return 0;
}

int PTE_API(sem_destroy)(pte_sem_t *sem)
{
    struct pte_sem *object;
    int error;

    if (sem == NULL)
        return pte_sem_fail(EINVAL);
    error = pte_sem_object_lock();
    if (error != 0)
        return pte_sem_fail(error);
    object = __atomic_load_n(sem, __ATOMIC_ACQUIRE);
    if (object == NULL || object->magic != PTE_SEM_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0) {
        pte_sem_object_unlock();
        return pte_sem_fail(EINVAL);
    }
    if (atomic_load_explicit(&object->references, memory_order_acquire) != 1U) {
        pte_sem_object_unlock();
        return pte_sem_fail(EBUSY);
    }
    error = pte_sem_lock(object);
    if (error != 0) {
        pte_sem_object_unlock();
        return pte_sem_fail(error);
    }
    if (object->queued_count != 0U) {
        pte_sem_unlock(object);
        pte_sem_object_unlock();
        return pte_sem_fail(EBUSY);
    }
    pte_sem_unlock(object);
    error = pte_os_mutex_delete(object->queue_mutex);
    if (error != PTE_OS_OK) {
        pte_sem_object_unlock();
        return pte_sem_fail(pte_map_mutex_error(error, 0));
    }
    atomic_store_explicit(&object->removed, 1, memory_order_release);
    __atomic_store_n(sem, NULL, __ATOMIC_RELEASE);
    pte_sem_object_unlock();
    pte_sem_release(object);
    return 0;
}

int PTE_API(sem_trywait)(pte_sem_t *sem_handle)
{
    struct pte_sem *sem;
    int result = pte_sem_acquire(sem_handle, &sem);

    if (result != 0)
        return pte_sem_fail(result);
    result = pte_sem_lock(sem);
    if (result == 0) {
        if (sem->value == 0U)
            result = EAGAIN;
        else
            --sem->value;
        pte_sem_unlock(sem);
    }
    pte_sem_release(sem);
    return result == 0 ? 0 : pte_sem_fail(result);
}

int PTE_API(sem_wait)(pte_sem_t *sem)
{
    return pte_sem_wait_common(sem, NULL);
}

int PTE_API(sem_timedwait)(pte_sem_t *sem,
                           const struct timespec *absolute)
{
    if (pte_timespec_validate(absolute) != 0)
        return pte_sem_fail(EINVAL);
    return pte_sem_wait_common(sem, absolute);
}

int PTE_API(sem_post_multiple)(pte_sem_t *sem_handle, int count)
{
    struct pte_sem *sem;
    size_t grants;
    unsigned int remainder;
    int result;

    if (count <= 0)
        return pte_sem_fail(EINVAL);
    result = pte_sem_acquire(sem_handle, &sem);
    if (result != 0)
        return pte_sem_fail(result);
    result = pte_sem_lock(sem);
    if (result != 0) {
        pte_sem_release(sem);
        return pte_sem_fail(result);
    }
    grants = sem->queued_count < (size_t)count
                 ? sem->queued_count
                 : (size_t)count;
    remainder = (unsigned int)((size_t)count - grants);
    if (remainder > (unsigned int)PTE_SEM_VALUE_MAX - sem->value) {
        pte_sem_unlock(sem);
        pte_sem_release(sem);
        return pte_sem_fail(ERANGE);
    }
    while (grants != 0U) {
        result = pte_sem_grant_next_locked(sem);
        if (result != 0)
            break;
        --grants;
    }
    if (result == 0)
        sem->value += remainder;
    pte_sem_unlock(sem);
    pte_sem_release(sem);
    return result == 0 ? 0 : pte_sem_fail(result);
}

int PTE_API(sem_post)(pte_sem_t *sem)
{
    return PTE_API(sem_post_multiple)(sem, 1);
}

int PTE_API(sem_getvalue)(pte_sem_t *sem_handle, int *value)
{
    struct pte_sem *sem;
    int result;

    if (value == NULL)
        return pte_sem_fail(EINVAL);
    result = pte_sem_acquire(sem_handle, &sem);
    if (result != 0)
        return pte_sem_fail(result);
    result = pte_sem_lock(sem);
    if (result == 0) {
        if (sem->queued_count != 0U) {
            size_t count = sem->queued_count;

            if (count > (size_t)INT_MAX)
                count = (size_t)INT_MAX;
            *value = -(int)count;
        } else {
            *value = (int)sem->value;
        }
        pte_sem_unlock(sem);
    }
    pte_sem_release(sem);
    return result == 0 ? 0 : pte_sem_fail(result);
}

int PTE_API(sem_open)(const char *name, int oflag, mode_t mode,
                      unsigned int value)
{
    (void)name;
    (void)oflag;
    (void)mode;
    (void)value;
    return pte_sem_fail(ENOSYS);
}

int PTE_API(sem_close)(pte_sem_t *sem)
{
    (void)sem;
    return pte_sem_fail(ENOSYS);
}

int PTE_API(sem_unlink)(const char *name)
{
    (void)name;
    return pte_sem_fail(ENOSYS);
}
