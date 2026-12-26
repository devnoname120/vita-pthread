#include "pte_internal.h"

#include <errno.h>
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

/*
 * The state holds the value in its low bits.  While threads are queued the
 * value is zero and the waiters bit is set; the bit only changes under the
 * lock.  Everything else is one compare-and-swap on the state.
 */
enum {
    PTE_SEM_WAITERS = 0x10000,
    PTE_SEM_VALUE_MASK = 0xffff,
    PTE_SEM_SPINS = 200
};

static int pte_sem_fail(int error)
{
    errno = error;
    return -1;
}

static int pte_sem_create_object(unsigned int value,
                                 struct pte_sem **result)
{
    struct pte_sem *object = calloc(1, sizeof(*object));

    *result = NULL;
    if (object == NULL)
        return ENOMEM;
    object->magic = PTE_SEM_MAGIC;
    atomic_init(&object->references, 1U);
    atomic_init(&object->removed, 0);
    atomic_init(&object->state, value);
    *result = object;
    return 0;
}

/* The last thread to leave frees the object, which may be after its destroy
 * call returned: the thread a sem_post releases may destroy the semaphore
 * while that sem_post is still on its way out. */
static void pte_sem_release(struct pte_sem *object)
{
    if (atomic_fetch_sub_explicit(&object->references, 1U,
                                  memory_order_acq_rel) == 1U) {
        object->magic = 0;
        free(object);
    }
}

static int pte_sem_acquire(pte_sem_t *sem, struct pte_sem **result)
{
    struct pte_sem *object;

    if (sem == NULL || result == NULL)
        return EINVAL;
    *result = NULL;
    object = __atomic_load_n(sem, __ATOMIC_ACQUIRE);
    if (object == NULL || object->magic != PTE_SEM_MAGIC ||
        atomic_load_explicit(&object->removed, memory_order_acquire) != 0)
        return EINVAL;
    (void)atomic_fetch_add_explicit(&object->references, 1U,
                                    memory_order_relaxed);
    *result = object;
    return 0;
}

/* Takes a token if there is one. */
static int pte_sem_take(struct pte_sem *sem)
{
    unsigned int state =
        atomic_load_explicit(&sem->state, memory_order_relaxed);

    while ((state & (unsigned int)PTE_SEM_VALUE_MASK) != 0U) {
        if (atomic_compare_exchange_weak_explicit(
                &sem->state, &state, state - 1U, memory_order_acquire,
                memory_order_relaxed))
            return 1;
    }
    return 0;
}

/* Like the above, but gives a thread on another core a moment to post. */
static int pte_sem_take_soon(struct pte_sem *sem)
{
    int patient = pte_park_may_spin(&sem->spin_skips);
    struct pte_spin spin = {0U, 0U};
    int spins = 0;

    for (;;) {
        unsigned int state =
            atomic_load_explicit(&sem->state, memory_order_relaxed);

        if ((state & (unsigned int)PTE_SEM_VALUE_MASK) != 0U &&
            pte_sem_take(sem) != 0)
            return 1;
        if ((state & (unsigned int)PTE_SEM_WAITERS) != 0U)
            return 0;
        if (patient != 0) {
            if (pte_park_keep_spinning(&spin, &sem->spin_skips) == 0)
                return 0;
        } else {
            if (++spins == PTE_SEM_SPINS)
                return 0;
            pte_cpu_relax();
        }
    }
}

/* Adds tokens unless threads are queued, which returns EBUSY. */
static int pte_sem_add(struct pte_sem *sem, unsigned int count)
{
    unsigned int state =
        atomic_load_explicit(&sem->state, memory_order_relaxed);

    do {
        if ((state & (unsigned int)PTE_SEM_WAITERS) != 0U)
            return EBUSY;
        if (count > (unsigned int)PTE_SEM_VALUE_MAX - state)
            return ERANGE;
    } while (!atomic_compare_exchange_weak_explicit(
        &sem->state, &state, state + count, memory_order_release,
        memory_order_relaxed));
    return 0;
}

/* Queues the thread, or returns nonzero if it could take a token instead. */
static int pte_sem_enqueue(struct pte_sem *sem, struct pte_waiter *waiter)
{
    unsigned int empty = 0U;

    pte_tiny_lock(&sem->lock);
    while (sem->queued_count == 0U &&
           !atomic_compare_exchange_strong_explicit(
               &sem->state, &empty, (unsigned int)PTE_SEM_WAITERS,
               memory_order_relaxed, memory_order_relaxed)) {
        if (pte_sem_take(sem) != 0) {
            pte_tiny_unlock(&sem->lock);
            return 1;
        }
        empty = 0U;
    }
    pte_wait_queue_append(&sem->waiters, waiter);
    ++sem->queued_count;
    pte_tiny_unlock(&sem->lock);
    return 0;
}

/* Called under the lock. */
static void pte_sem_grant(struct pte_sem *sem, struct pte_wakes *wakes)
{
    struct pte_waiter *waiter = pte_wait_queue_pop(&sem->waiters);

    if (--sem->queued_count == 0U)
        atomic_store_explicit(&sem->state, 0U, memory_order_relaxed);
    pte_park_grant(waiter, 0, wakes);
}

/*
 * Resolves a wait that timed out or was canceled.  A token that was granted
 * meanwhile is kept after a timeout, and passed on after a cancellation.
 * Returns whether this thread ends up with a token.
 */
static int pte_sem_abandon(struct pte_sem *sem, struct pte_waiter *waiter,
                           int pass_on)
{
    struct pte_wakes wakes;
    int granted;
    int keep;

    wakes.count = 0U;
    pte_tiny_lock(&sem->lock);
    granted = pte_park_granted(waiter);
    keep = granted;
    if (granted == 0) {
        pte_wait_queue_remove(&sem->waiters, waiter);
        if (--sem->queued_count == 0U)
            atomic_store_explicit(&sem->state, 0U, memory_order_relaxed);
    } else if (pass_on != 0) {
        keep = 0;
        if (sem->queued_count != 0U)
            pte_sem_grant(sem, &wakes);
        else if (pte_sem_add(sem, 1U) != 0)
            keep = 1;
    }
    pte_tiny_unlock(&sem->lock);
    pte_park_send(&wakes);
    if (granted != 0)
        pte_park_settle(waiter);
    return keep;
}

static int pte_sem_wait_common(pte_sem_t *sem_handle,
                               const struct timespec *absolute,
                               int cancel_mode)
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
    if (pte_sem_take(sem) != 0) {
        pte_sem_release(sem);
        return 0;
    }
    current = pte_thread_current_record();
    if (current == NULL) {
        pte_sem_release(sem);
        return pte_sem_fail(EAGAIN);
    }
    (void)pte_park_prepare(&waiter, current, sem);
    if (pte_sem_take_soon(sem) != 0 || pte_sem_enqueue(sem, &waiter) != 0) {
        pte_sem_release(sem);
        return 0;
    }

    wait_result = pte_park_wait(&waiter, PTE_OS_CLOCK_REALTIME, absolute,
                                cancel_mode);
#ifdef PTE_HOST_TEST
    pte_sem_test_pause_resolution();
#endif
    cancel_wait = cancel_mode != PTE_PARK_CANCEL_IGNORE &&
                  (wait_result == ECANCELED ||
                   pte_cancel_pending_enabled(current) != 0);
    if ((wait_result != 0 || cancel_wait != 0) &&
        pte_sem_abandon(sem, &waiter, cancel_wait) != 0) {
        cancel_wait = 0;
        wait_result = 0;
    }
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
    /* Any value will do; see pte_pshared_is_valid. */
    (void)pshared;
    if (value > (unsigned int)PTE_SEM_VALUE_MAX)
        return pte_sem_fail(EINVAL);
    error = pte_sem_create_object(value, &object);
    if (error != 0)
        return pte_sem_fail(error);
    __atomic_store_n(sem, object, __ATOMIC_RELEASE);
    return 0;
}

int PTE_API(sem_destroy)(pte_sem_t *sem)
{
    struct pte_sem *object;
    int error = pte_sem_acquire(sem, &object);

    if (error != 0)
        return pte_sem_fail(error);
    pte_tiny_lock(&object->lock);
    if (object->queued_count != 0U) {
        error = EBUSY;
    } else if (atomic_exchange_explicit(&object->removed, 1,
                                        memory_order_acq_rel) != 0) {
        error = EINVAL;
    } else {
        __atomic_store_n(sem, NULL, __ATOMIC_RELEASE);
    }
    pte_tiny_unlock(&object->lock);
    if (error == 0)
        pte_sem_release(object);
    pte_sem_release(object);
    return error == 0 ? 0 : pte_sem_fail(error);
}

int PTE_API(sem_trywait)(pte_sem_t *sem_handle)
{
    struct pte_sem *sem;
    int result = pte_sem_acquire(sem_handle, &sem);

    if (result != 0)
        return pte_sem_fail(result);
    if (pte_sem_take(sem) == 0)
        result = EAGAIN;
    pte_sem_release(sem);
    return result == 0 ? 0 : pte_sem_fail(result);
}

int PTE_API(sem_wait)(pte_sem_t *sem)
{
    return pte_sem_wait_common(sem, NULL, PTE_PARK_CANCEL_RETURN);
}

/* As in the SDK: a cancellation point on entry, but not while it waits. */
int PTE_API(sem_wait_nocancel)(pte_sem_t *sem)
{
    return pte_sem_wait_common(sem, NULL, PTE_PARK_CANCEL_IGNORE);
}

int PTE_API(sem_timedwait)(pte_sem_t *sem,
                           const struct timespec *absolute)
{
    /* VitaSDK documents NULL as no deadline at all. */
    if (absolute != NULL && pte_timespec_validate(absolute) != 0)
        return pte_sem_fail(EINVAL);
    return pte_sem_wait_common(sem, absolute, PTE_PARK_CANCEL_RETURN);
}

int PTE_API(sem_post_multiple)(pte_sem_t *sem_handle, int count)
{
    struct pte_sem *sem;
    int result;

    if (count <= 0)
        return pte_sem_fail(EINVAL);
    result = pte_sem_acquire(sem_handle, &sem);
    if (result != 0)
        return pte_sem_fail(result);
    while ((result = pte_sem_add(sem, (unsigned int)count)) == EBUSY) {
        struct pte_wakes wakes;
        size_t remaining = (size_t)count;

        wakes.count = 0U;
        pte_tiny_lock(&sem->lock);
        if (sem->queued_count == 0U) {
            /* The last waiter left meanwhile. */
            pte_tiny_unlock(&sem->lock);
            continue;
        }
        if (remaining >
            sem->queued_count + (size_t)PTE_SEM_VALUE_MAX) {
            pte_tiny_unlock(&sem->lock);
            result = ERANGE;
            break;
        }
        while (remaining != 0U && sem->queued_count != 0U) {
            pte_sem_grant(sem, &wakes);
            --remaining;
        }
        /* Nobody is queued any more, but others may already post again. */
        result = remaining == 0U
                     ? 0
                     : pte_sem_add(sem, (unsigned int)remaining);
        pte_tiny_unlock(&sem->lock);
        pte_park_send(&wakes);
        break;
    }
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
    pte_tiny_lock(&sem->lock);
    if (sem->queued_count != 0U)
        *value = -(int)sem->queued_count;
    else
        *value = (int)atomic_load_explicit(&sem->state,
                                           memory_order_relaxed);
    pte_tiny_unlock(&sem->lock);
    pte_sem_release(sem);
    return 0;
}
