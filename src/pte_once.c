#include "pte_internal.h"

#include <errno.h>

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
    struct pte_cleanup node;
    pte_pthread_once_t *control;
    int active;
};

static struct pte_wait_queue pte_once_waiters;

static struct pte_tiny_lock pte_once_guard;

/* Called with the guard held. */
static void pte_once_release_locked(pte_pthread_once_t *control,
                                    struct pte_wakes *wakes)
{
    struct pte_waiter *waiter = pte_once_waiters.head;

    while (waiter != NULL) {
        struct pte_waiter *next = waiter->next;

        if (waiter->owner == control) {
            pte_wait_queue_remove(&pte_once_waiters, waiter);
            if (control->numSemaphoreUsers > 0)
                --control->numSemaphoreUsers;
            pte_park_grant(waiter, 0, wakes);
        }
        waiter = next;
    }
}

/* Ends a running initializer and wakes everybody who waited for it. */
static void pte_once_finish(pte_pthread_once_t *control, int state)
{
    struct pte_wakes wakes;

    wakes.count = 0U;
    pte_tiny_lock(&pte_once_guard);
    if (__atomic_load_n(&control->state, __ATOMIC_RELAXED) ==
        PTE_ONCE_RUNNING) {
        __atomic_store_n(&control->done, state == PTE_ONCE_COMPLETE,
                         __ATOMIC_RELAXED);
        __atomic_store_n(&control->state, state, __ATOMIC_RELEASE);
        pte_once_release_locked(control, &wakes);
    }
    pte_tiny_unlock(&pte_once_guard);
    pte_park_send(&wakes);
}

static void pte_once_cleanup_run(void *value)
{
    struct pte_once_cleanup *cleanup = value;

    if (cleanup == NULL || cleanup->active == 0)
        return;
    cleanup->active = 0;
    pte_once_finish(cleanup->control, PTE_ONCE_UNINITIALIZED);
}

/*
 * std::call_once lets the initializer throw.  This file is built with
 * -fexceptions, so the exception unwinds through pthread_once and runs this
 * handler, which also drops the now dangling node from the cleanup stack along
 * with any node the initializer pushed above it.
 */
static void pte_once_unwind(struct pte_once_cleanup *cleanup)
{
    struct pte_thread *current;

    if (cleanup->active == 0)
        return;
    current = pte_thread_current_record();
    if (current != NULL)
        current->cleanup_stack = cleanup->node.prev;
    pte_once_cleanup_run(cleanup);
}

static void pte_once_run_initializer(pte_pthread_once_t *control,
                                     void (*init_routine)(void))
{
    __attribute__((cleanup(pte_once_unwind)))
    struct pte_once_cleanup cleanup = {.active = 0};

    cleanup.control = control;
    cleanup.active = 1;
    pte_push_cleanup(&cleanup.node, pte_once_cleanup_run, &cleanup);
    init_routine();
    cleanup.active = 0;
    (void)pte_pop_cleanup(0);
    pte_once_finish(control, PTE_ONCE_COMPLETE);
}

int PTE_API(pthread_once)(pte_pthread_once_t *control,
                          void (*init_routine)(void))
{
    struct pte_thread *current;

    if (control == NULL || init_routine == NULL)
        return EINVAL;
    if (__atomic_load_n(&control->state, __ATOMIC_ACQUIRE) ==
        PTE_ONCE_COMPLETE)
        return 0;
    current = pte_thread_current_record();
    if (current == NULL)
        return EAGAIN;

    for (;;) {
        struct pte_waiter waiter;
        int result;
        int state;

        (void)pte_park_prepare(&waiter, current, control);
        pte_tiny_lock(&pte_once_guard);
        state = __atomic_load_n(&control->state, __ATOMIC_ACQUIRE);
        if (state == PTE_ONCE_UNINITIALIZED) {
            control->semaphore = NULL;
            control->numSemaphoreUsers = 0;
            __atomic_store_n(&control->done, 0, __ATOMIC_RELAXED);
            __atomic_store_n(&control->state, PTE_ONCE_RUNNING,
                             __ATOMIC_RELEASE);
            pte_tiny_unlock(&pte_once_guard);
            pte_once_run_initializer(control, init_routine);
            return 0;
        }
        if (state != PTE_ONCE_RUNNING) {
            pte_tiny_unlock(&pte_once_guard);
            return state == PTE_ONCE_COMPLETE ? 0 : EINVAL;
        }
        pte_wait_queue_append(&pte_once_waiters, &waiter);
        ++control->numSemaphoreUsers;
        pte_tiny_unlock(&pte_once_guard);

        result = pte_park_wait(&waiter, PTE_OS_CLOCK_MONOTONIC, NULL,
                               PTE_PARK_CANCEL_IGNORE);
        if (result != 0) {
            /* Only a failing kernel call can end the wait early. */
            pte_tiny_lock(&pte_once_guard);
            if (pte_park_granted(&waiter) == 0) {
                pte_wait_queue_remove(&pte_once_waiters, &waiter);
                --control->numSemaphoreUsers;
                pte_tiny_unlock(&pte_once_guard);
                return result;
            }
            pte_tiny_unlock(&pte_once_guard);
        }
    }
}

size_t pte_once_waiter_count(pte_pthread_once_t *control)
{
    struct pte_waiter *waiter;
    size_t count = 0;

    if (control == NULL)
        return 0;
    pte_tiny_lock(&pte_once_guard);
    for (waiter = pte_once_waiters.head; waiter != NULL;
         waiter = waiter->next) {
        if (waiter->owner == control)
            ++count;
    }
    pte_tiny_unlock(&pte_once_guard);
    return count;
}
