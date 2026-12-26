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
    object->magic = PTE_COND_MAGIC;
    atomic_init(&object->references, 1U);
    atomic_init(&object->removed, 0);
    object->clock_id = clock_id == CLOCK_MONOTONIC
                           ? PTE_OS_CLOCK_MONOTONIC
                           : PTE_OS_CLOCK_REALTIME;
    *result = object;
    return 0;
}

/* The last thread to leave frees the object, which may be after its destroy
 * call returned: a woken waiter can destroy a condition variable while the
 * thread that signaled it is still on its way out. */
static void pte_cond_release(struct pte_cond *object)
{
    if (atomic_fetch_sub_explicit(&object->references, 1U,
                                  memory_order_acq_rel) == 1U) {
        object->magic = 0;
        free(object);
    }
}

static void pte_cond_retain(struct pte_cond *cond)
{
    (void)atomic_fetch_add_explicit(&cond->references, 1U,
                                    memory_order_relaxed);
}

/* Finds the object, or NULL if the condition still is a static initializer. */
static int pte_cond_find(const pte_pthread_cond_t *cond,
                         struct pte_cond **result)
{
    pte_pthread_cond_t value;

    *result = NULL;
    if (cond == NULL)
        return EINVAL;
    value = __atomic_load_n(cond, __ATOMIC_ACQUIRE);
    if (value == PTE_PTHREAD_COND_INITIALIZER)
        return 0;
    if (value == NULL || value->magic != PTE_COND_MAGIC ||
        atomic_load_explicit(&value->removed, memory_order_relaxed) != 0)
        return EINVAL;
    *result = value;
    return 0;
}

static int pte_cond_acquire(pte_pthread_cond_t *cond,
                            struct pte_cond **result)
{
    int error = pte_cond_find(cond, result);

    if (error != 0)
        return error;
    if (*result == NULL) {
        pte_pthread_cond_t value = PTE_PTHREAD_COND_INITIALIZER;
        struct pte_cond *candidate;

        error = pte_cond_create_object(CLOCK_REALTIME, &candidate);
        if (error != 0)
            return error;
        if (!__atomic_compare_exchange_n(cond, &value, candidate, 0,
                                         __ATOMIC_ACQ_REL,
                                         __ATOMIC_ACQUIRE)) {
            pte_cond_release(candidate);
            error = pte_cond_find(cond, &candidate);
            if (error == 0 && candidate == NULL)
                error = EINVAL;
            if (error != 0)
                return error;
        }
        *result = candidate;
    }
    pte_cond_retain(*result);
    return 0;
}

/*
 * A waiter counts itself before it releases its mutex.  Whoever signals after
 * locking that mutex therefore sees it, and signaling with nobody there, the
 * common case, needs no kernel lock.
 */
static int pte_cond_has_waiters(struct pte_cond *cond)
{
    return atomic_load_explicit(&cond->waiter_count,
                                memory_order_acquire) != 0U;
}

/*
 * Wakes the thread that has waited longest, if any.  Called with the queue
 * locked.
 *
 * Whoever signals usually holds the mutex, and a thread woken now would only
 * block on it.  So it moves on to the mutex's queue asleep, and the unlock
 * wakes it.
 *
 * A thread stops being blocked when it is chosen, not when it gets to run, so
 * the count and the mutex binding must not outlive that moment: the next
 * waiter may legally bring another mutex.
 */
static int pte_cond_wake_one(struct pte_cond *cond,
                             const struct pte_thread *current,
                             struct pte_wakes *wakes)
{
    struct pte_waiter *waiter = pte_wait_queue_pop(&cond->waiters);
    pte_pthread_mutex_t *mutex = cond->bound_mutex;

    if (waiter == NULL)
        return 0;
    if (atomic_fetch_sub_explicit(&cond->waiter_count, 1U,
                                  memory_order_relaxed) == 1U)
        cond->bound_mutex = NULL;
    if (current == NULL ||
        pte_mutex_adopt_waiter(mutex, current, waiter) == 0)
        pte_park_grant(waiter, 0, wakes);
    return 1;
}

static void pte_cond_remove(struct pte_cond *cond, struct pte_waiter *waiter)
{
    pte_wait_queue_remove(&cond->waiters, waiter);
    if (atomic_fetch_sub_explicit(&cond->waiter_count, 1U,
                                  memory_order_relaxed) == 1U)
        cond->bound_mutex = NULL;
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
    if (pte_pshared_is_valid(pshared) == 0)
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
    error = pte_cond_create_object(attributes->clock_id, &object);
    if (error != 0)
        return error;
    __atomic_store_n(cond, object, __ATOMIC_RELEASE);
    return 0;
}

int PTE_API(pthread_cond_destroy)(pte_pthread_cond_t *cond)
{
    pte_pthread_cond_t initializer = PTE_PTHREAD_COND_INITIALIZER;
    struct pte_cond *object;
    int error;

    if (cond == NULL)
        return EINVAL;
    if (__atomic_compare_exchange_n(cond, &initializer, NULL, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return 0;
    error = pte_cond_acquire(cond, &object);
    if (error != 0)
        return error;
    pte_tiny_lock(&object->lock);
    if (pte_cond_has_waiters(object) != 0) {
        error = EBUSY;
    } else if (atomic_exchange_explicit(&object->removed, 1,
                                        memory_order_acq_rel) != 0) {
        error = EINVAL;
    } else {
        __atomic_store_n(cond, NULL, __ATOMIC_RELEASE);
    }
    pte_tiny_unlock(&object->lock);
    if (error == 0)
        pte_cond_release(object);
    pte_cond_release(object);
    return error;
}

static int pte_cond_enqueue(struct pte_cond *cond, struct pte_waiter *waiter,
                            struct pte_thread *current,
                            pte_pthread_mutex_t *mutex)
{
    int result = pte_park_prepare(waiter, current, cond);

    if (result != 0)
        return result;
    pte_tiny_lock(&cond->lock);
    if (cond->bound_mutex != NULL && cond->bound_mutex != mutex) {
        pte_tiny_unlock(&cond->lock);
        return EINVAL;
    }
    cond->bound_mutex = mutex;
    pte_wait_queue_append(&cond->waiters, waiter);
    (void)atomic_fetch_add_explicit(&cond->waiter_count, 1U,
                                    memory_order_release);
    pte_tiny_unlock(&cond->lock);
    /* Cannot fail: the caller has checked that this thread holds the mutex. */
    return pte_mutex_wait_unlock(mutex);
}

/* Leaves the queue after a wait that ended without being signaled, or whose
 * signal this thread will not act upon.  Returns whether a signal came.  In
 * that case the thread may be queued for the mutex, and has to wait until its
 * turn comes. */
static int pte_cond_abandon(struct pte_cond *cond, struct pte_waiter *waiter,
                            int pass_on)
{
    struct pte_wakes wakes;
    int signaled;

    wakes.count = 0U;
    pte_tiny_lock(&cond->lock);
    signaled = waiter->moved != 0 || pte_park_granted(waiter) != 0;
    if (signaled == 0)
        pte_cond_remove(cond, waiter);
    else if (pass_on != 0)
        (void)pte_cond_wake_one(cond, NULL, &wakes);
    pte_tiny_unlock(&cond->lock);
    pte_park_send(&wakes);
    while (signaled != 0) {
        int error = pte_park_wait(waiter, PTE_OS_CLOCK_MONOTONIC, NULL,
                                  PTE_PARK_CANCEL_IGNORE);

        if (error == 0 || error == PTE_GRANT_COMPETE)
            break;
        /* Leaving now would leave a dangling entry in the mutex's queue. */
        (void)pte_os_delay_us(1U);
    }
    return signaled;
}

int pte_cond_wait_until(pte_pthread_cond_t *cond_handle,
                        pte_pthread_mutex_t *mutex,
                        const enum pte_os_clock *clock_id,
                        const struct timespec *absolute)
{
    struct pte_cond *cond;
    struct pte_thread *current;
    struct pte_waiter waiter;
    int cancel_wait;
    int wait_result;
    int result;

    result = pte_mutex_wait_validate(mutex);
    if (result != 0)
        return result;
    current = pte_thread_current_record();
    if (current == NULL)
        return EAGAIN;
    result = pte_cond_acquire(cond_handle, &cond);
    if (result != 0)
        return result;
    result = pte_cond_enqueue(cond, &waiter, current, mutex);
    if (result != 0) {
        pte_cond_release(cond);
        return result;
    }

    pte_park_spin(&waiter, &cond->spin_skips);
    wait_result = pte_park_wait(&waiter,
                                clock_id == NULL ? cond->clock_id : *clock_id,
                                absolute, PTE_PARK_CANCEL_RETURN);
    if (wait_result == PTE_GRANT_COMPETE)
        wait_result = 0;
#ifdef PTE_HOST_TEST
    pte_cond_test_pause_resolution();
#endif
    cancel_wait = wait_result == ECANCELED ||
                  pte_cancel_pending_enabled(current) != 0;
    if ((wait_result != 0 || cancel_wait != 0) &&
        pte_cond_abandon(cond, &waiter, cancel_wait) != 0)
        wait_result = 0;
    pte_cond_release(cond);

    result = pte_mutex_wait_reacquire(mutex);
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
    return pte_cond_wait_until(cond, mutex, NULL, NULL);
}

int PTE_API(pthread_cond_timedwait)(pte_pthread_cond_t *cond,
                                    pte_pthread_mutex_t *mutex,
                                    const struct timespec *absolute)
{
    if (pte_timespec_validate(absolute) != 0)
        return EINVAL;
    return pte_cond_wait_until(cond, mutex, NULL, absolute);
}

static int pte_cond_wake(pte_pthread_cond_t *cond_handle, int all)
{
    const struct pte_thread *current;
    struct pte_wakes wakes;
    struct pte_cond *cond;
    int result = pte_cond_find(cond_handle, &cond);

    if (result != 0)
        return result;
    /* Nobody has ever waited on a condition without an object. */
    if (cond == NULL || pte_cond_has_waiters(cond) == 0)
        return 0;
    pte_cond_retain(cond);
    current = pte_thread_current_record();
    wakes.count = 0U;
    pte_tiny_lock(&cond->lock);
    while (pte_cond_wake_one(cond, current, &wakes) != 0 && all != 0)
        continue;
    pte_tiny_unlock(&cond->lock);
    pte_park_send(&wakes);
    pte_cond_release(cond);
    return 0;
}

int PTE_API(pthread_cond_signal)(pte_pthread_cond_t *cond)
{
    return pte_cond_wake(cond, 0);
}

int PTE_API(pthread_cond_broadcast)(pte_pthread_cond_t *cond)
{
    return pte_cond_wake(cond, 1);
}

size_t pte_cond_waiter_count(pte_pthread_cond_t *cond_handle)
{
    struct pte_cond *cond;
    size_t count;

    if (pte_cond_acquire(cond_handle, &cond) != 0)
        return 0;
    count = atomic_load_explicit(&cond->waiter_count, memory_order_acquire);
    pte_cond_release(cond);
    return count;
}
