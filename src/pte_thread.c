#include "pte_internal.h"

#include <errno.h>
#include <setjmp.h>
#include <stdint.h>
#include <string.h>

struct pte_thread_start_args {
    struct pte_thread *record;
};

struct pte_join_cleanup {
    struct pte_thread *target;
    struct pte_waiter *waiter;
    int active;
};

static int pte_thread_lock(struct pte_thread *record)
{
    int result = pte_os_mutex_lock(record->state_mutex, 1, NULL);

    return result == PTE_OS_OK ? 0 : pte_map_mutex_error(result, 0);
}

static void pte_thread_unlock(struct pte_thread *record)
{
    (void)pte_os_mutex_unlock(record->state_mutex, 1);
}

static int pte_priority_to_os(int priority)
{
    return 319 - priority;
}

static void pte_thread_clear_join_claim(struct pte_thread *record)
{
    if (pte_thread_lock(record) == 0) {
        record->join_claimed = 0;
        pte_thread_unlock(record);
    }
}

static void pte_join_cleanup_run(void *value)
{
    struct pte_join_cleanup *cleanup = value;

    if (cleanup->active == 0)
        return;
    if (pte_thread_lock(cleanup->target) == 0) {
        pte_wait_queue_remove(&cleanup->target->join_waiters,
                              cleanup->waiter);
        cleanup->target->join_claimed = 0;
        pte_thread_unlock(cleanup->target);
    }
    cleanup->active = 0;
    pte_thread_record_release(cleanup->target);
}

static int pte_thread_finalize(struct pte_thread *record)
{
    struct pte_waiter *joiner;
    int detached;

    if (pte_thread_lock(record) != 0)
        return EIO;
    record->cancel_state = PTE_PTHREAD_CANCEL_DISABLE;
    pte_thread_unlock(record);
    if (record->unwind_reason == PTE_UNWIND_NORMAL)
        record->cleanup_stack = NULL;
    else
        pte_cleanup_run_all(record);
    pte_tsd_run_destructors(record);
    if (pte_thread_lock(record) != 0)
        return EIO;
    atomic_store_explicit(&record->lifecycle, PTE_THREAD_EXITED,
                          memory_order_release);
    detached = record->detached;
    joiner = pte_wait_queue_pop(&record->join_waiters);
    if (joiner != NULL)
        (void)pte_park_wake(joiner, 0);
    pte_thread_unlock(record);

    pte_os_thread_cache_set(NULL);
    if (detached != 0) {
        pte_pthread_t token = record->token;

        (void)pte_registry_reap_token(token);
        pte_thread_record_release(record);
        pte_os_thread_exit(0, 1);
    }

    pte_thread_record_release(record);
    return 0;
}

static int pte_thread_trampoline(size_t size, void *data)
{
    struct pte_thread_start_args args;
    struct pte_thread *record;

    if (size != sizeof(args) || data == NULL)
        return EINVAL;
    memcpy(&args, data, sizeof(args));
    record = args.record;
    if (record == NULL)
        return EINVAL;

    pte_os_thread_cache_set(record);
    atomic_store_explicit(&record->lifecycle, PTE_THREAD_RUNNING,
                          memory_order_release);
    record->unwind_ready = 1;
    record->unwind_reason = PTE_UNWIND_NORMAL;
    if (setjmp(record->unwind) == 0)
        record->result = record->start_routine(record->start_argument);
    record->unwind_ready = 0;
    return pte_thread_finalize(record);
}

static int pte_thread_validate_creation_attr(struct pte_attr *attr)
{
    if (attr->detach_state != PTE_PTHREAD_CREATE_DETACHED &&
        attr->detach_state != PTE_PTHREAD_CREATE_JOINABLE)
        return EINVAL;
    if (attr->stack_address != NULL || attr->guard_size != 0U)
        return ENOTSUP;
    if (attr->stack_size != 0U &&
        attr->stack_size < (size_t)PTE_PTHREAD_STACK_MIN)
        return EINVAL;
    if (attr->sched_policy != PTE_SCHED_OTHER)
        return attr->sched_policy == PTE_SCHED_FIFO ||
                       attr->sched_policy == PTE_SCHED_RR
                   ? ENOTSUP
                   : EINVAL;
    if (attr->sched_param.sched_priority < PTE_PTHREAD_PRIORITY_MIN ||
        attr->sched_param.sched_priority > PTE_PTHREAD_PRIORITY_MAX)
        return EINVAL;
    if (attr->inherit_sched != PTE_PTHREAD_INHERIT_SCHED &&
        attr->inherit_sched != PTE_PTHREAD_EXPLICIT_SCHED)
        return EINVAL;
    if (attr->scope != PTE_PTHREAD_SCOPE_SYSTEM)
        return attr->scope == PTE_PTHREAD_SCOPE_PROCESS ? ENOTSUP : EINVAL;
    return 0;
}

int PTE_API(pthread_init)(void)
{
    return pte_runtime_ensure();
}

int PTE_API(pthread_create)(pte_pthread_t *thread,
                            const pte_pthread_attr_t *attr,
                            void *(*start_routine)(void *), void *arg)
{
    struct pte_thread_start_args start_args;
    struct pte_thread *record;
    struct pte_attr attributes;
    pte_pthread_t token = 0;
    pte_os_uid_t os_thread;
    size_t stack_size;
    int priority;
    int result;

    if (thread == NULL || start_routine == NULL)
        return EINVAL;
    *thread = 0;
    result = pte_attr_copy(attr, &attributes);
    if (result != 0)
        return result;
    result = pte_thread_validate_creation_attr(&attributes);
    if (result != 0)
        return result;

    priority = attributes.sched_param.sched_priority;
    if (attributes.inherit_sched == PTE_PTHREAD_INHERIT_SCHED) {
        struct pte_thread *current = pte_thread_current_record();

        if (current == NULL)
            return EAGAIN;
        priority = current->sched_priority;
    }

    record = pte_thread_record_create(0, 0);
    if (record == NULL)
        return EAGAIN;
    record->detached =
        attributes.detach_state == PTE_PTHREAD_CREATE_DETACHED;
    record->sched_policy = PTE_SCHED_OTHER;
    record->sched_priority = priority;
    record->affinity = 0;
    record->start_routine = start_routine;
    record->start_argument = arg;

    result = pte_registry_publish(record, &token);
    if (result != 0) {
        pte_thread_record_release(record);
        return result;
    }

    stack_size = attributes.stack_size == 0U
                     ? (size_t)PTE_PTHREAD_STACK_MIN
                     : attributes.stack_size;
    os_thread = pte_os_thread_create("pthread", pte_thread_trampoline,
                                     pte_priority_to_os(priority), stack_size,
                                     0, record->affinity);
    if (os_thread < 0) {
        (void)pte_registry_reap_token(token);
        pte_thread_record_release(record);
        return pte_map_thread_error(os_thread);
    }
    record->os_thread = os_thread;
    start_args.record = record;
    result = pte_os_thread_start(os_thread, sizeof(start_args), &start_args);
    if (result != PTE_OS_OK) {
        (void)pte_os_thread_delete(os_thread);
        (void)pte_registry_reap_token(token);
        pte_thread_record_release(record);
        return pte_map_thread_error(result);
    }

    *thread = token;
    return 0;
}

int PTE_API(pthread_join)(pte_pthread_t thread, void **value_ptr)
{
    struct pte_cleanup cleanup_node;
    struct pte_join_cleanup cleanup;
    struct pte_thread *current;
    struct pte_thread *record;
    struct pte_waiter waiter;
    void *result_value;
    int exited;
    int result;

    if (thread != 0U && thread == PTE_API(pthread_self)())
        return EDEADLK;
    result = pte_registry_lookup(thread, &record);
    if (result != 0)
        return result;
    current = pte_thread_current_record();
    if (current == NULL) {
        pte_thread_record_release(record);
        return EAGAIN;
    }
    result = pte_park_prepare(&waiter, current, record);
    if (result != 0) {
        pte_thread_record_release(record);
        return result;
    }
    result = pte_thread_lock(record);
    if (result != 0) {
        pte_thread_record_release(record);
        return result;
    }
    if (record->adopted != 0 || record->detached != 0 ||
        record->join_claimed != 0) {
        pte_thread_unlock(record);
        pte_thread_record_release(record);
        return EINVAL;
    }
    record->join_claimed = 1;
    exited = atomic_load_explicit(&record->lifecycle,
                                  memory_order_acquire) == PTE_THREAD_EXITED;
    if (exited == 0)
        pte_wait_queue_append(&record->join_waiters, &waiter);
    cleanup.target = record;
    cleanup.waiter = &waiter;
    cleanup.active = 1;
    pte_push_cleanup(&cleanup_node, pte_join_cleanup_run, &cleanup);
    pte_thread_unlock(record);

    if (exited == 0)
        result = pte_park_wait(&waiter, PTE_OS_CLOCK_MONOTONIC, NULL, 1);
    else {
        PTE_API(pthread_testcancel)();
        result = 0;
    }
    (void)pte_pop_cleanup(0);
    if (result != 0) {
        pte_join_cleanup_run(&cleanup);
        return result;
    }
    cleanup.active = 0;

    result = pte_thread_lock(record);
    if (result != 0) {
        pte_thread_clear_join_claim(record);
        pte_thread_record_release(record);
        return result;
    }
    result_value = record->result;
    pte_thread_unlock(record);

    result = pte_os_thread_wait(record->os_thread, NULL, NULL);
    if (result != PTE_OS_OK) {
        pte_thread_clear_join_claim(record);
        pte_thread_record_release(record);
        return pte_map_thread_error(result);
    }
    result = pte_os_thread_delete(record->os_thread);
    if (result != PTE_OS_OK) {
        pte_thread_clear_join_claim(record);
        pte_thread_record_release(record);
        return pte_map_thread_error(result);
    }
    result = pte_registry_reap_token(thread);
    if (result == 0 && value_ptr != NULL)
        *value_ptr = result_value;
    pte_thread_record_release(record);
    return result;
}

int PTE_API(pthread_detach)(pte_pthread_t thread)
{
    struct pte_thread *record;
    int exited;
    int result = pte_registry_lookup(thread, &record);

    if (result != 0)
        return result;
    result = pte_thread_lock(record);
    if (result != 0) {
        pte_thread_record_release(record);
        return result;
    }
    if (record->adopted != 0 || record->detached != 0 ||
        record->join_claimed != 0) {
        pte_thread_unlock(record);
        pte_thread_record_release(record);
        return EINVAL;
    }
    record->detached = 1;
    exited = atomic_load_explicit(&record->lifecycle,
                                  memory_order_acquire) == PTE_THREAD_EXITED;
    pte_thread_unlock(record);

    if (exited != 0) {
        result = pte_os_thread_wait(record->os_thread, NULL, NULL);
        if (result == PTE_OS_OK)
            result = pte_os_thread_delete(record->os_thread);
        if (result == PTE_OS_OK)
            result = pte_registry_reap_token(thread);
        else
            result = pte_map_thread_error(result);
    } else {
        result = 0;
    }
    pte_thread_record_release(record);
    return result;
}

int PTE_API(pthread_equal)(pte_pthread_t first, pte_pthread_t second)
{
    return first == second;
}

_Noreturn void PTE_API(pthread_exit)(void *value_ptr)
{
    struct pte_thread *record = pte_thread_current_record();

    if (record != NULL && record->adopted == 0 &&
        record->unwind_ready != 0) {
        record->result = value_ptr;
        record->unwind_reason = PTE_UNWIND_EXIT;
        record->cancel_state = PTE_PTHREAD_CANCEL_DISABLE;
        pte_cleanup_run_all(record);
        longjmp(record->unwind, 1);
    }
    if (record != NULL) {
        pte_pthread_t token = record->token;

        record->result = value_ptr;
        record->unwind_reason = PTE_UNWIND_EXIT;
        record->cancel_state = PTE_PTHREAD_CANCEL_DISABLE;
        pte_cleanup_run_all(record);
        pte_tsd_run_destructors(record);
        atomic_store_explicit(&record->lifecycle, PTE_THREAD_EXITED,
                              memory_order_release);
        pte_os_thread_cache_set(NULL);
        (void)pte_registry_reap_token(token);
    }
    pte_os_thread_exit(0, 0);
}
