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

static int pte_priority_to_os(int priority)
{
    return 319 - priority;
}

static void pte_thread_clear_join_claim(struct pte_thread *record)
{
    pte_tiny_lock(&record->lock);
    record->join_claimed = 0;
    pte_tiny_unlock(&record->lock);
}

static void pte_join_cleanup_run(void *value)
{
    struct pte_join_cleanup *cleanup = value;

    if (cleanup->active == 0)
        return;
    pte_tiny_lock(&cleanup->target->lock);
    pte_wait_queue_remove(&cleanup->target->join_waiters, cleanup->waiter);
    cleanup->target->join_claimed = 0;
    pte_tiny_unlock(&cleanup->target->lock);
    /* The thread may have ended just before this one was canceled. */
    if (pte_park_granted(cleanup->waiter) != 0)
        pte_park_settle(cleanup->waiter);
    cleanup->active = 0;
    pte_thread_record_release(cleanup->target);
}

static _Noreturn void pte_thread_finalize(struct pte_thread *record)
{
    struct pte_waiter *joiner;
    struct pte_wakes wakes;
    int detached;

    wakes.count = 0U;
    record->cancel_state = PTE_PTHREAD_CANCEL_DISABLE;
    if (record->unwind_reason == PTE_UNWIND_NORMAL)
        record->cleanup_stack = NULL;
    else
        pte_cleanup_run_all(record);
    pte_tsd_run_destructors(record);
    pte_emutls_discard(record);
    pte_tiny_lock(&record->lock);
    atomic_store_explicit(&record->lifecycle, PTE_THREAD_EXITED,
                          memory_order_release);
    detached = record->detached;
    joiner = pte_wait_queue_pop(&record->join_waiters);
    if (joiner != NULL)
        pte_park_grant(joiner, 0, &wakes);
    pte_tiny_unlock(&record->lock);
    pte_park_send(&wakes);

    pte_os_thread_cache_set(NULL);
    if (detached != 0) {
        pte_pthread_t token = record->token;

        (void)pte_registry_reap_token(token);
        pte_thread_record_release(record);
        pte_os_thread_exit(0, 1);
    }

    pte_thread_record_release(record);
    pte_os_thread_exit(0, 0);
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
    (void)pte_os_thread_cache_get();
    atomic_store_explicit(&record->lifecycle, PTE_THREAD_RUNNING,
                          memory_order_release);
    record->unwind_ready = 1;
    record->unwind_reason = PTE_UNWIND_NORMAL;
    pte_os_fpu_set(record->fpu_state);
    if (setjmp(record->unwind) == 0) {
        if (record->stack_address != NULL)
            record->result = pte_os_call_on_stack(
                record->start_routine, record->start_argument,
                record->stack_address, record->stack_size,
                &record->stack_limits);
        else
            record->result = record->start_routine(record->start_argument);
    }
    /* The routine may also have been left through pthread_exit or cancellation,
     * which jump back here. */
    if (record->stack_address != NULL)
        pte_os_stack_returned(&record->stack_limits);
    record->unwind_ready = 0;
    pte_thread_finalize(record);
}

static int pte_thread_validate_creation_attr(struct pte_attr *attr)
{
    if (attr->detach_state != PTE_PTHREAD_CREATE_DETACHED &&
        attr->detach_state != PTE_PTHREAD_CREATE_JOINABLE)
        return EINVAL;
    if (attr->stack_address != NULL && attr->stack_provided == 0)
        return ENOTSUP;
    /* A program that brings its own stack takes care of the guard as well. */
    if (attr->stack_address == NULL && attr->guard_size > PTE_OS_GUARD_SIZE)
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

/* POSIX has one error for a thread that the system would not create, and the
 * kernel has several, among them one for its limit on threads per process. */
static int pte_thread_creation_error(int os_error)
{
    int error = pte_map_thread_error(os_error);

    return error == EIO ? EAGAIN : error;
}

/* The stack size for threads created without attributes, std::thread included.
 * A VitaSDK program sets it by defining _pthread_stack_default_user. */
static size_t pte_thread_default_stack_size(void)
{
    size_t size;

    if (&PTE_API(_pthread_stack_default_user) == NULL)
        return 0U;
    size = PTE_API(_pthread_stack_default_user);
    return size != 0U && size < (size_t)PTE_PTHREAD_STACK_MIN
               ? (size_t)PTE_PTHREAD_STACK_MIN
               : size;
}

/* Names the thread after its start routine, for crash dumps.  Bit 0 of the
 * address only tells that the routine is Thumb code. */
static void pte_thread_describe(char *name, void *(*start_routine)(void *))
{
    static const char digits[] = "0123456789abcdef";
    uint32_t address = (uint32_t)(uintptr_t)start_routine & ~UINT32_C(1);
    int index;

    memcpy(name, "pthread_0x", 10U);
    for (index = 0; index < 8; ++index)
        name[10 + index] = digits[(address >> (28 - 4 * index)) & 0xfU];
    name[18] = '\0';
}

int PTE_API(pthread_create)(pte_pthread_t *thread,
                            const pte_pthread_attr_t *attr,
                            void *(*start_routine)(void *), void *arg)
{
    struct pte_thread_start_args start_args;
    const struct pte_thread *creator;
    struct pte_thread *record;
    struct pte_attr attributes;
    char name[19];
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
        const struct pte_thread *current = pte_thread_current_record();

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
    record->affinity = attributes.affinity;
    record->start_routine = start_routine;
    record->start_argument = arg;
    record->stack_address = attributes.stack_address;
    record->stack_size = attributes.stack_size;
    record->guard_size = attributes.guard_size;
    memcpy(record->name, "pthread", sizeof("pthread"));
    /* A thread without a record has never set a mask. */
    creator = pte_os_thread_cache_get();
    if (creator != NULL)
        record->signal_mask = creator->signal_mask;
    record->fpu_state = pte_os_fpu_get();

    result = pte_registry_publish(record, &token);
    if (result != 0) {
        pte_thread_record_release(record);
        return result;
    }

    stack_size = attr == NULL ? pte_thread_default_stack_size()
                              : attributes.stack_size;
    /* On this stack, a thread with another one only starts and ends. */
    if (stack_size == 0U || attributes.stack_address != NULL)
        stack_size = (size_t)PTE_PTHREAD_STACK_MIN;
    pte_thread_describe(name, start_routine);
    os_thread = pte_os_thread_create(name, pte_thread_trampoline,
                                     pte_priority_to_os(priority), stack_size,
                                     0, record->affinity);
    if (os_thread < 0) {
        (void)pte_registry_reap_token(token);
        pte_thread_record_release(record);
        return pte_thread_creation_error(os_thread);
    }
    record->os_thread = os_thread;
    start_args.record = record;
    /* Ported code often reads this variable from the new thread. */
    *thread = token;
    result = attributes.stack_address == NULL
                 ? PTE_OS_OK
                 : pte_os_thread_provide_stack(os_thread,
                                               attributes.stack_address,
                                               attributes.stack_size);
    if (result == PTE_OS_OK)
        result = pte_os_thread_start(os_thread, sizeof(start_args),
                                     &start_args);
    if (result != PTE_OS_OK) {
        *thread = 0;
        (void)pte_os_thread_delete(os_thread);
        (void)pte_registry_reap_token(token);
        pte_thread_record_release(record);
        return pte_thread_creation_error(result);
    }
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
    pte_tiny_lock(&record->lock);
    if (record->adopted != 0 || record->detached != 0 ||
        record->join_claimed != 0) {
        pte_tiny_unlock(&record->lock);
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
    pte_tiny_unlock(&record->lock);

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

    result_value = record->result;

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
    pte_tiny_lock(&record->lock);
    if (record->adopted != 0 || record->detached != 0 ||
        record->join_claimed != 0) {
        pte_tiny_unlock(&record->lock);
        pte_thread_record_release(record);
        return EINVAL;
    }
    record->detached = 1;
    exited = atomic_load_explicit(&record->lifecycle,
                                  memory_order_acquire) == PTE_THREAD_EXITED;
    pte_tiny_unlock(&record->lock);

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
        pte_emutls_discard(record);
        atomic_store_explicit(&record->lifecycle, PTE_THREAD_EXITED,
                              memory_order_release);
        pte_os_thread_cache_set(NULL);
        (void)pte_registry_reap_token(token);
    }
    /* Only SCE functions can wait for this thread, and they get a number. */
    pte_os_thread_exit((int)(intptr_t)value_ptr, 0);
}
