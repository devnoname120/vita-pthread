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
    waiter->state = PTE_WAITER_QUEUED;
}

void pte_wait_queue_remove(struct pte_wait_queue *queue,
                           struct pte_waiter *waiter)
{
    if (waiter->state != PTE_WAITER_QUEUED)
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
    waiter->state = PTE_WAITER_IDLE;
}

struct pte_waiter *pte_wait_queue_pop(struct pte_wait_queue *queue)
{
    struct pte_waiter *waiter = queue->head;

    if (waiter != NULL)
        pte_wait_queue_remove(queue, waiter);
    return waiter;
}

int pte_park_prepare(struct pte_waiter *waiter, struct pte_thread *thread,
                     void *owner)
{
    int result;

    if (waiter == NULL || thread == NULL)
        return EINVAL;
    waiter->previous = NULL;
    waiter->next = NULL;
    waiter->thread = thread;
    waiter->owner = owner;
    waiter->state = PTE_WAITER_IDLE;
    waiter->result = 0;
    result = pte_os_event_clear(thread->park_event,
                                ~(uint32_t)PTE_PARK_WAKE);
    return result == PTE_OS_OK ? 0 : pte_map_wait_error(result);
}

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
        if ((event_result & PTE_PARK_CANCEL) != 0U &&
            cancel_mode != PTE_PARK_CANCEL_IGNORE) {
            if (cancel_mode == PTE_PARK_CANCEL_DELIVER)
                PTE_API(pthread_testcancel)();
            else if (pte_cancel_pending_enabled(waiter->thread) != 0)
                return ECANCELED;
        }
        if ((event_result & PTE_PARK_WAKE) != 0U &&
            waiter->state == PTE_WAITER_GRANTED)
            return waiter->result;
    }
}

int pte_park_wake(struct pte_waiter *waiter, int result)
{
    int os_result;

    if (waiter == NULL || waiter->thread == NULL)
        return EINVAL;
    waiter->result = result;
    waiter->state = PTE_WAITER_GRANTED;
    os_result = pte_os_event_set(waiter->thread->park_event, PTE_PARK_WAKE);
    return os_result == PTE_OS_OK ? 0 : pte_map_wait_error(os_result);
}
