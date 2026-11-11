#include "pte_internal.h"

#include <errno.h>
#include <limits.h>

#if UINTPTR_MAX == UINT32_MAX
_Static_assert(sizeof(pte_pthread_once_t) == 16U,
               "pthread_once_t ABI size changed");
_Static_assert(offsetof(pte_pthread_once_t, state) == 0U,
               "pthread_once_t state offset changed");
_Static_assert(offsetof(pte_pthread_once_t, semaphore) == 4U,
               "pthread_once_t semaphore offset changed");
_Static_assert(offsetof(pte_pthread_once_t, numSemaphoreUsers) == 8U,
               "pthread_once_t user count offset changed");
_Static_assert(offsetof(pte_pthread_once_t, done) == 12U,
               "pthread_once_t done offset changed");
#endif


enum pte_once_state {
    PTE_ONCE_UNINITIALIZED,
    PTE_ONCE_RUNNING,
    PTE_ONCE_COMPLETE
};

struct pte_once_cleanup {
    pte_pthread_once_t *control;
    int active;
};

static struct pte_wait_queue pte_once_waiters;

static int pte_once_lock(void)
{
    int result = pte_runtime_ensure();

    if (result != 0)
        return result;
    result = pte_os_mutex_lock(pte_runtime_once_mutex(), 1, NULL);
    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_once_unlock(void)
{
    (void)pte_os_mutex_unlock(pte_runtime_once_mutex(), 1);
}

static int pte_once_wake_locked(pte_pthread_once_t *control)
{
    struct pte_waiter *waiter = pte_once_waiters.head;
    int first_error = 0;

    while (waiter != NULL) {
        struct pte_waiter *next = waiter->next;

        if (waiter->owner == control) {
            int error;

            pte_wait_queue_remove(&pte_once_waiters, waiter);
            if (control->numSemaphoreUsers > 0)
                --control->numSemaphoreUsers;
            error = pte_park_wake(waiter, 0);
            if (error != 0)
                error = pte_park_wake(waiter, 0);
            if (first_error == 0 && error != 0)
                first_error = error;
        }
        waiter = next;
    }
    return first_error;
}

static void pte_once_cleanup_run(void *value)
{
    struct pte_once_cleanup *cleanup = value;

    if (cleanup == NULL || cleanup->active == 0)
        return;
    if (pte_once_lock() == 0) {
        if (__atomic_load_n(&cleanup->control->state,
                            __ATOMIC_ACQUIRE) == PTE_ONCE_RUNNING) {
            __atomic_store_n(&cleanup->control->done, 0, __ATOMIC_RELAXED);
            __atomic_store_n(&cleanup->control->state,
                             PTE_ONCE_UNINITIALIZED, __ATOMIC_RELEASE);
            (void)pte_once_wake_locked(cleanup->control);
        }
        pte_once_unlock();
    }
    cleanup->active = 0;
}

static int pte_once_run_initializer(pte_pthread_once_t *control,
                                    void (*init_routine)(void))
{
    struct pte_cleanup cleanup_node;
    struct pte_once_cleanup cleanup;
    int error;
    int wake_error;

    cleanup.control = control;
    cleanup.active = 1;
    pte_push_cleanup(&cleanup_node, pte_once_cleanup_run, &cleanup);
    init_routine();

    error = pte_once_lock();
    if (error != 0) {
        (void)pte_pop_cleanup(1);
        return error;
    }
    __atomic_store_n(&control->done, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&control->state, PTE_ONCE_COMPLETE,
                     __ATOMIC_RELEASE);
    wake_error = pte_once_wake_locked(control);
    pte_once_unlock();

    cleanup.active = 0;
    (void)pte_pop_cleanup(0);
    return wake_error;
}

int PTE_API(pthread_once)(pte_pthread_once_t *control,
                          void (*init_routine)(void))
{
    struct pte_thread *current;
    int state;
    int error;

    if (control == NULL || init_routine == NULL)
        return EINVAL;
    state = __atomic_load_n(&control->state, __ATOMIC_ACQUIRE);
    if (state == PTE_ONCE_COMPLETE)
        return 0;
    if (state != PTE_ONCE_UNINITIALIZED && state != PTE_ONCE_RUNNING)
        return EINVAL;
    current = pte_thread_current_record();
    if (current == NULL)
        return EAGAIN;

    for (;;) {
        struct pte_waiter waiter;
        int wait_result;

        state = __atomic_load_n(&control->state, __ATOMIC_ACQUIRE);
        if (state == PTE_ONCE_COMPLETE)
            return 0;
        if (state != PTE_ONCE_UNINITIALIZED && state != PTE_ONCE_RUNNING)
            return EINVAL;

        error = pte_once_lock();
        if (error != 0)
            return error;
        state = __atomic_load_n(&control->state, __ATOMIC_ACQUIRE);
        if (state == PTE_ONCE_COMPLETE) {
            pte_once_unlock();
            return 0;
        }
        if (state == PTE_ONCE_UNINITIALIZED) {
            control->semaphore = NULL;
            control->numSemaphoreUsers = 0;
            __atomic_store_n(&control->done, 0, __ATOMIC_RELAXED);
            __atomic_store_n(&control->state, PTE_ONCE_RUNNING,
                             __ATOMIC_RELEASE);
            pte_once_unlock();
            return pte_once_run_initializer(control, init_routine);
        }
        if (state != PTE_ONCE_RUNNING) {
            pte_once_unlock();
            return EINVAL;
        }
        if (control->numSemaphoreUsers == INT_MAX) {
            pte_once_unlock();
            return EAGAIN;
        }
        error = pte_park_prepare(&waiter, current, control);
        if (error != 0) {
            pte_once_unlock();
            return error;
        }
        pte_wait_queue_append(&pte_once_waiters, &waiter);
        ++control->numSemaphoreUsers;
        pte_once_unlock();

        wait_result = pte_park_wait(&waiter, PTE_OS_CLOCK_MONOTONIC, NULL,
                                    PTE_PARK_CANCEL_IGNORE);
        error = pte_once_lock();
        if (error != 0)
            return error;
        if (waiter.state == PTE_WAITER_QUEUED) {
            pte_wait_queue_remove(&pte_once_waiters, &waiter);
            if (control->numSemaphoreUsers > 0)
                --control->numSemaphoreUsers;
        } else if (waiter.state == PTE_WAITER_GRANTED) {
            wait_result = waiter.result;
        }
        pte_once_unlock();
        if (wait_result != 0)
            return wait_result;
    }
}

size_t pte_once_waiter_count(pte_pthread_once_t *control)
{
    struct pte_waiter *waiter;
    size_t count = 0;

    if (control == NULL || pte_once_lock() != 0)
        return 0;
    waiter = pte_once_waiters.head;
    while (waiter != NULL) {
        if (waiter->owner == control)
            ++count;
        waiter = waiter->next;
    }
    pte_once_unlock();
    return count;
}
