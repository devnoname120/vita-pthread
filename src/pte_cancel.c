#include "pte_internal.h"

#include <errno.h>
#include <setjmp.h>

static int pte_cancel_lock(struct pte_thread *record)
{
    int result = pte_os_mutex_lock(record->state_mutex, 1, NULL);

    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_cancel_unlock(struct pte_thread *record)
{
    (void)pte_os_mutex_unlock(record->state_mutex, 1);
}

int pte_cancel_pending_enabled(struct pte_thread *record)
{
    int pending;

    if (record == NULL || pte_cancel_lock(record) != 0)
        return 0;
    pending = record->cancel_state == PTE_PTHREAD_CANCEL_ENABLE &&
              record->cancel_pending != 0;
    pte_cancel_unlock(record);
    return pending;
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
    atomic_store_explicit(&record->lifecycle, PTE_THREAD_EXITED,
                          memory_order_release);
    pte_os_thread_cache_set(NULL);
    (void)pte_registry_reap_token(record->token);
    pte_os_thread_exit(0, 0);
}

int PTE_API(pthread_cancel)(pte_pthread_t thread)
{
    struct pte_thread *record;
    int result = pte_registry_lookup(thread, &record);

    if (result != 0)
        return result;
    result = pte_cancel_lock(record);
    if (result != 0) {
        pte_thread_record_release(record);
        return result;
    }
    record->cancel_pending = 1;
    result = pte_os_event_set(record->park_event, PTE_PARK_CANCEL);
    pte_cancel_unlock(record);
    pte_thread_record_release(record);
    return result == PTE_OS_OK ? 0 : pte_map_wait_error(result);
}

int PTE_API(pthread_setcancelstate)(int state, int *old_state)
{
    struct pte_thread *record;
    int result;

    if (state != PTE_PTHREAD_CANCEL_ENABLE &&
        state != PTE_PTHREAD_CANCEL_DISABLE)
        return EINVAL;
    record = pte_thread_current_record();
    if (record == NULL)
        return EAGAIN;
    result = pte_cancel_lock(record);
    if (result != 0)
        return result;
    if (old_state != NULL)
        *old_state = record->cancel_state;
    record->cancel_state = state;
    pte_cancel_unlock(record);
    return 0;
}

int PTE_API(pthread_setcanceltype)(int type, int *old_type)
{
    struct pte_thread *record;
    int result;

    if (type != PTE_PTHREAD_CANCEL_ASYNCHRONOUS &&
        type != PTE_PTHREAD_CANCEL_DEFERRED)
        return EINVAL;
    record = pte_thread_current_record();
    if (record == NULL)
        return EAGAIN;
    result = pte_cancel_lock(record);
    if (result != 0)
        return result;
    if (old_type != NULL)
        *old_type = record->cancel_type;
    if (type == PTE_PTHREAD_CANCEL_ASYNCHRONOUS) {
        pte_cancel_unlock(record);
        return ENOTSUP;
    }
    record->cancel_type = type;
    pte_cancel_unlock(record);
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
