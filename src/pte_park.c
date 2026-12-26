#include "pte_internal.h"

#include <errno.h>
#include <stdint.h>

void pte_wait_queue_append(struct pte_wait_queue *queue,
                           struct pte_waiter *waiter)
{
    waiter->previous = queue->tail;
    waiter->next = NULL;
    if (queue->tail != NULL)
        queue->tail->next = waiter;
    else
        queue->head = waiter;
    queue->tail = waiter;
    waiter->queued = 1;
}

void pte_wait_queue_prepend(struct pte_wait_queue *queue,
                            struct pte_waiter *waiter)
{
    waiter->previous = NULL;
    waiter->next = queue->head;
    if (queue->head != NULL)
        queue->head->previous = waiter;
    else
        queue->tail = waiter;
    queue->head = waiter;
    waiter->queued = 1;
}

void pte_wait_queue_remove(struct pte_wait_queue *queue,
                           struct pte_waiter *waiter)
{
    if (waiter->queued == 0)
        return;
    if (waiter->previous != NULL)
        waiter->previous->next = waiter->next;
    else
        queue->head = waiter->next;
    if (waiter->next != NULL)
        waiter->next->previous = waiter->previous;
    else
        queue->tail = waiter->previous;
    waiter->previous = NULL;
    waiter->next = NULL;
    waiter->queued = 0;
}

struct pte_waiter *pte_wait_queue_pop(struct pte_wait_queue *queue)
{
    struct pte_waiter *waiter = queue->head;

    if (waiter != NULL)
        pte_wait_queue_remove(queue, waiter);
    return waiter;
}

enum {
    PTE_TINY_LOCK_SPINS = 256,
    PTE_TINY_LOCK_DELAY_US = 10,
    /* A thread that must be woken first takes about 25 us to answer. */
    PTE_PARK_SPIN_US = 40,
    PTE_PARK_SPIN_SKIPS = 15
};

void pte_tiny_lock_wait(struct pte_tiny_lock *lock)
{
    unsigned int spins = 0U;

    do {
        while (atomic_load_explicit(&lock->held, memory_order_relaxed) !=
               0U) {
            if (++spins < (unsigned int)PTE_TINY_LOCK_SPINS) {
                pte_cpu_relax();
            } else {
                spins = 0U;
                (void)pte_os_delay_us(PTE_TINY_LOCK_DELAY_US);
            }
        }
    } while (atomic_exchange_explicit(&lock->held, 1U,
                                      memory_order_acquire) != 0U);
}

/*
 * Parking.  A waiter queues itself under the lock of the object it waits for
 * and then sleeps on its own thread's event.  Whoever grants it does so under
 * the same lock, but signals the event after releasing it.
 *
 * A waiter that has not gone to sleep yet needs no wakeup, which saves both
 * sides a kernel call.  The phase decides that in one atomic step.  If the
 * waiter did sleep, the grant is matched by one wakeup that it consumes, even
 * if it gave up in the meantime.  So no stale wakeup is ever left behind, and
 * the event cannot be deleted while a signal to it is still on its way.
 */
int pte_park_prepare(struct pte_waiter *waiter, struct pte_thread *thread,
                     void *owner)
{
    if (waiter == NULL || thread == NULL)
        return EINVAL;
    waiter->previous = NULL;
    waiter->next = NULL;
    waiter->thread = thread;
    waiter->owner = owner;
    waiter->kind = PTE_WAITER_WRITE;
    waiter->queued = 0;
    waiter->moved = 0;
    waiter->slept = 0;
    waiter->woken = 0;
    waiter->result = 0;
    atomic_init(&waiter->phase, PTE_WAITER_AWAKE);
    return 0;
}

int pte_park_granted(struct pte_waiter *waiter)
{
    return atomic_load_explicit(&waiter->phase, memory_order_acquire) ==
           PTE_WAITER_GRANTED;
}

/*
 * Threads that answer each other within microseconds, such as the workers of
 * one parallel loop, are much faster if they never go to sleep.  In all other
 * cases spinning only wastes time.  So an object tries it once in a while, and
 * keeps doing it for as long as it works.
 */
int pte_park_may_spin(atomic_uint *skips)
{
    unsigned int left = atomic_load_explicit(skips, memory_order_relaxed);

    if (left == 0U)
        return 1;
    atomic_store_explicit(skips, left - 1U, memory_order_relaxed);
    return 0;
}

/* Returns zero once the spin took too long, and remembers that. */
int pte_park_keep_spinning(struct pte_spin *spin, atomic_uint *skips)
{
    pte_os_time_us_t now = 0U;

    pte_cpu_relax();
    if (++spin->rounds % 64U != 0U)
        return 1;
    if (pte_os_clock_get(PTE_OS_CLOCK_MONOTONIC, &now) == PTE_OS_OK) {
        if (spin->limit == 0U)
            spin->limit = now + (pte_os_time_us_t)PTE_PARK_SPIN_US;
        if (now < spin->limit)
            return 1;
    }
    atomic_store_explicit(skips, PTE_PARK_SPIN_SKIPS, memory_order_relaxed);
    return 0;
}

void pte_park_spin(struct pte_waiter *waiter, atomic_uint *skips)
{
    struct pte_spin spin = {0U, 0U};

    if (pte_park_may_spin(skips) == 0)
        return;
    while (atomic_load_explicit(&waiter->phase, memory_order_relaxed) !=
               PTE_WAITER_GRANTED &&
           pte_park_keep_spinning(&spin, skips) != 0)
        continue;
}

/* Zero means granted; the caller then need not take the object's lock again.
 * After any other result it must, to learn whether a grant came first. */
int pte_park_wait(struct pte_waiter *waiter, enum pte_os_clock clock_id,
                  const struct timespec *absolute, int cancel_mode)
{
    uint32_t event_result;

    if (waiter == NULL || waiter->thread == NULL)
        return EINVAL;
    for (;;) {
        uint32_t timeout_value;
        uint32_t *timeout = NULL;
        int result;

        if (waiter->woken != 0 && pte_park_granted(waiter) != 0)
            return waiter->result;
        if (cancel_mode == PTE_PARK_CANCEL_DELIVER)
            PTE_API(pthread_testcancel)();
        else if (cancel_mode == PTE_PARK_CANCEL_RETURN &&
                 pte_cancel_pending_enabled(waiter->thread) != 0)
            return ECANCELED;
        if (absolute != NULL) {
            uint64_t remaining;

            result = pte_deadline_remaining(clock_id, absolute, &remaining);
            if (result != 0)
                return result;
            timeout_value = pte_wait_chunk(remaining);
            timeout = &timeout_value;
        }

        if (waiter->slept == 0) {
            int phase = PTE_WAITER_AWAKE;

            if (!atomic_compare_exchange_strong_explicit(
                    &waiter->phase, &phase, PTE_WAITER_ASLEEP,
                    memory_order_acq_rel, memory_order_acquire))
                return waiter->result;
            waiter->slept = 1;
        }
        event_result = 0;
        result = pte_os_event_wait(
            waiter->thread->park_event, PTE_PARK_WAKE | PTE_PARK_CANCEL,
            PTE_OS_WAIT_OR | PTE_OS_WAIT_CLEAR_PATTERN, &event_result,
            timeout);
        if (result == PTE_OS_ERROR_TIMEOUT) {
            if (absolute == NULL)
                return ETIMEDOUT;
            continue;
        }
        if (result != PTE_OS_OK)
            return pte_map_wait_error(result);
        if ((event_result & PTE_PARK_WAKE) != 0U)
            waiter->woken = 1;
        if ((event_result & PTE_PARK_CANCEL) != 0U &&
            cancel_mode != PTE_PARK_CANCEL_IGNORE) {
            if (cancel_mode == PTE_PARK_CANCEL_DELIVER)
                PTE_API(pthread_testcancel)();
            else if (pte_cancel_pending_enabled(waiter->thread) != 0)
                return ECANCELED;
        }
    }
}

/* Called under the object's lock with a waiter that has left the queue. */
void pte_park_grant(struct pte_waiter *waiter, int result,
                    struct pte_wakes *wakes)
{
    pte_os_uid_t event = waiter->thread->park_event;

    waiter->result = result;
    /* The waiter may be gone right after this, unless it is asleep. */
    if (atomic_exchange_explicit(&waiter->phase, PTE_WAITER_GRANTED,
                                 memory_order_acq_rel) != PTE_WAITER_ASLEEP)
        return;
    if (wakes->count < (unsigned int)PTE_WAKES_MAX)
        wakes->events[wakes->count++] = event;
    else
        (void)pte_os_event_set(event, PTE_PARK_WAKE);
}

/* Called after the object's lock is released. */
void pte_park_send(const struct pte_wakes *wakes)
{
    unsigned int index;

    for (index = 0U; index < wakes->count; ++index) {
        if (pte_os_event_set(wakes->events[index], PTE_PARK_WAKE) !=
            PTE_OS_OK)
            (void)pte_os_event_set(wakes->events[index], PTE_PARK_WAKE);
    }
}

/* Consumes the wakeup of a grant that arrived although the wait had ended for
 * another reason.  The granting thread is about to send it, if it has not. */
void pte_park_settle(struct pte_waiter *waiter)
{
    while (waiter->slept != 0 && waiter->woken == 0) {
        uint32_t bits = 0U;

        if (pte_os_event_wait(waiter->thread->park_event, PTE_PARK_WAKE,
                              PTE_OS_WAIT_OR | PTE_OS_WAIT_CLEAR_PATTERN,
                              &bits, NULL) != PTE_OS_OK)
            return;
        if ((bits & PTE_PARK_WAKE) != 0U)
            waiter->woken = 1;
    }
}
