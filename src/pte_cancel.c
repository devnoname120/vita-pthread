#include "pte_internal.h"

#include <errno.h>
#include <setjmp.h>

/*
 * Asked at every cancellation point, always by the thread itself, so it takes
 * no lock.  pthread_cancel sets the flag before the event bit, so a thread that
 * misses the flag here is woken from the wait it enters next.
 */
int pte_cancel_pending_enabled(struct pte_thread *record)
{
    return record != NULL &&
           atomic_load_explicit(&record->cancel_state,
                                memory_order_relaxed) ==
               PTE_PTHREAD_CANCEL_ENABLE &&
           atomic_load_explicit(&record->cancel_pending,
                                memory_order_acquire) != 0;
}

void pte_push_cleanup(pte_cleanup_t *cleanup,
                      pte_cleanup_callback_t routine, void *arg)
{
    struct pte_thread *record = pte_thread_current_record();

    if (cleanup == NULL || routine == NULL || record == NULL)
        return;
    cleanup->routine = routine;
    cleanup->arg = arg;
    cleanup->prev = record->cleanup_stack;
    record->cleanup_stack = cleanup;
}

pte_cleanup_t *pte_pop_cleanup(int execute)
{
    struct pte_thread *record = pte_thread_current_record();
    pte_cleanup_t *cleanup;

    if (record == NULL)
        return NULL;
    cleanup = record->cleanup_stack;
    if (cleanup == NULL)
        return NULL;
    record->cleanup_stack = cleanup->prev;
    cleanup->prev = NULL;
    if (execute != 0)
        cleanup->routine(cleanup->arg);
    return cleanup;
}

void pte_cleanup_run_all(struct pte_thread *record)
{
    while (record->cleanup_stack != NULL) {
        pte_cleanup_t *cleanup = record->cleanup_stack;

        record->cleanup_stack = cleanup->prev;
        cleanup->prev = NULL;
        cleanup->routine(cleanup->arg);
    }
}

_Noreturn void pte_cancel_deliver(struct pte_thread *record)
{
    record->result = PTE_PTHREAD_CANCELED;
    record->unwind_reason = PTE_UNWIND_CANCEL;
    record->cancel_state = PTE_PTHREAD_CANCEL_DISABLE;
    pte_cleanup_run_all(record);
    if (record->adopted == 0 && record->unwind_ready != 0)
        longjmp(record->unwind, 1);

    pte_tsd_run_destructors(record);
    pte_emutls_discard(record);
    atomic_store_explicit(&record->lifecycle, PTE_THREAD_EXITED,
                          memory_order_release);
    pte_os_thread_cache_set(NULL);
    (void)pte_registry_reap_token(record->token);
    /* Only SCE functions can wait for this thread, and they get a number. */
    pte_os_thread_exit((int)(intptr_t)PTE_PTHREAD_CANCELED, 0);
}

int PTE_API(pthread_cancel)(pte_pthread_t thread)
{
    struct pte_thread *record;
    int result = pte_registry_lookup(thread, &record);

    if (result != 0)
        return result;
    atomic_store_explicit(&record->cancel_pending, 1, memory_order_release);
    result = pte_os_event_set(record->park_event, PTE_PARK_CANCEL);
    pte_thread_record_release(record);
    return result == PTE_OS_OK ? 0 : pte_map_wait_error(result);
}

/* Only the thread itself reads or changes its cancellation state and type. */
int PTE_API(pthread_setcancelstate)(int state, int *old_state)
{
    struct pte_thread *record;
    int previous;

    if (state != PTE_PTHREAD_CANCEL_ENABLE &&
        state != PTE_PTHREAD_CANCEL_DISABLE)
        return EINVAL;
    record = pte_thread_current_record();
    if (record == NULL)
        return EAGAIN;
    previous = atomic_exchange_explicit(&record->cancel_state, state,
                                        memory_order_relaxed);
    if (old_state != NULL)
        *old_state = previous;
    return 0;
}

int PTE_API(pthread_setcanceltype)(int type, int *old_type)
{
    struct pte_thread *record;

    if (type != PTE_PTHREAD_CANCEL_ASYNCHRONOUS &&
        type != PTE_PTHREAD_CANCEL_DEFERRED)
        return EINVAL;
    record = pte_thread_current_record();
    if (record == NULL)
        return EAGAIN;
    if (old_type != NULL)
        *old_type = record->cancel_type;
    if (type == PTE_PTHREAD_CANCEL_ASYNCHRONOUS)
        return ENOTSUP;
    record->cancel_type = type;
    return 0;
}

void PTE_API(pthread_testcancel)(void)
{
    struct pte_thread *record = pte_thread_current_record();
    int deliver;

    if (record == NULL)
        return;
    deliver = pte_cancel_pending_enabled(record);
    if (deliver != 0)
        pte_cancel_deliver(record);
}

/*
 * Sleeps in a way that pthread_cancel can end, for the C library's functions,
 * which POSIX makes cancellation points.  Returns zero without having slept if
 * the thread cannot be canceled because no pthread function knows it.
 */
int pte_cancel_sleep(uint64_t duration_us)
{
    struct timespec interval;

    if (pte_os_thread_cache_get() == NULL)
        return 0;
    interval.tv_sec = (time_t)(duration_us / UINT64_C(1000000));
    interval.tv_nsec = (long)(duration_us % UINT64_C(1000000)) * 1000L;
    return PTE_API(pthread_delay_np)(&interval) == 0;
}
