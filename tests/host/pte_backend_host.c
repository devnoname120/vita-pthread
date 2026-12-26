#define _GNU_SOURCE
#define _DARWIN_C_SOURCE

#include "pte_backend.h"
#include "pte_backend_host_test.h"
#include "pte_internal.h"

#include <errno.h>
#include <fenv.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* A Vita program defines the unprefixed variable if it wants to. */
unsigned int v_pthread_stack_default_user;

enum host_object_kind {
    HOST_OBJECT_THREAD,
    HOST_OBJECT_MUTEX,
    HOST_OBJECT_EVENT,
    HOST_OBJECT_RWLOCK
};

struct host_object {
    pte_os_uid_t uid;
    enum host_object_kind kind;
    struct host_object *next;
};

struct host_thread {
    struct host_object object;
    pthread_mutex_t lock;
    pthread_cond_t condition;
    pthread_t native;
    pte_os_thread_entry_t entry;
    void *argument;
    size_t argument_size;
    size_t stack_size;
    void *stack_address;
    uintptr_t stack_base;
    int status;
    int priority;
    int affinity;
    int started;
    int done;
    int joined;
    int external;
    int self_delete;
};

struct host_mutex {
    struct host_object object;
    pthread_mutex_t lock;
    pthread_cond_t condition;
    pte_os_uid_t owner;
    int count;
    int recursive;
    unsigned waiters;
};

struct host_event {
    struct host_object object;
    pthread_mutex_t lock;
    pthread_cond_t condition;
    uint32_t pattern;
    unsigned waiters;
};

struct host_rwlock {
    struct host_object object;
    pthread_mutex_t lock;
    pthread_cond_t condition;
    unsigned readers;
    pte_os_uid_t writer;
    unsigned read_waiters;
    unsigned write_waiters;
};

static pthread_mutex_t host_objects_lock = PTHREAD_MUTEX_INITIALIZER;
static char host_last_thread_name[32];
static pthread_mutex_t host_event_wait_hook_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t host_event_wait_hook_condition = PTHREAD_COND_INITIALIZER;
static struct host_object *host_objects;
static atomic_int_least32_t host_next_uid = 1;
static atomic_int host_fail_thread_start;
static atomic_int host_fail_event_set;
static atomic_int host_sleepers;
static atomic_uint host_yield_count;
static int host_event_wait_hook_armed;
static int host_event_wait_hook_paused;
static int host_event_wait_hook_released;
static _Thread_local struct host_thread *host_current_thread;
static _Thread_local void *host_thread_cache;
static _Thread_local int host_exit_status;
/* Between moving to a provided stack and pte_os_stack_returned.  The console
 * ends a process whose thread gets this wrong. */
static _Thread_local int host_on_provided_stack;

static pte_os_uid_t host_allocate_uid(void)
{
    int_least32_t value = atomic_fetch_add_explicit(&host_next_uid, 1,
                                                    memory_order_relaxed);
    if (value <= 0 || value > INT32_MAX)
        return PTE_OS_ERROR_OVERFLOW;
    return (pte_os_uid_t)value;
}

static int host_register_object(struct host_object *object,
                                enum host_object_kind kind)
{
    pte_os_uid_t uid = host_allocate_uid();

    if (uid < 0)
        return uid;
    object->uid = uid;
    object->kind = kind;

    if (pthread_mutex_lock(&host_objects_lock) != 0)
        return PTE_OS_ERROR_GENERIC;
    object->next = host_objects;
    host_objects = object;
    pthread_mutex_unlock(&host_objects_lock);
    return PTE_OS_OK;
}

static struct host_object *host_find_object(pte_os_uid_t uid,
                                             enum host_object_kind kind)
{
    struct host_object *cursor;

    if (pthread_mutex_lock(&host_objects_lock) != 0)
        return NULL;
    cursor = host_objects;
    while (cursor != NULL && (cursor->uid != uid || cursor->kind != kind))
        cursor = cursor->next;
    pthread_mutex_unlock(&host_objects_lock);
    return cursor;
}

static int host_remove_object(struct host_object *object)
{
    struct host_object **cursor;

    if (pthread_mutex_lock(&host_objects_lock) != 0)
        return PTE_OS_ERROR_GENERIC;
    cursor = &host_objects;
    while (*cursor != NULL && *cursor != object)
        cursor = &(*cursor)->next;
    if (*cursor == NULL) {
        pthread_mutex_unlock(&host_objects_lock);
        return PTE_OS_ERROR_NOT_FOUND;
    }
    *cursor = object->next;
    pthread_mutex_unlock(&host_objects_lock);
    return PTE_OS_OK;
}

static uint64_t host_clock_microseconds(clockid_t clock_id)
{
    struct timespec value;

    if (clock_gettime(clock_id, &value) != 0)
        return 0;
    return (uint64_t)value.tv_sec * UINT64_C(1000000) +
           (uint64_t)value.tv_nsec / UINT64_C(1000);
}

static struct timespec host_realtime_deadline(uint32_t timeout_us)
{
    struct timespec value;
    uint64_t nanoseconds;

    clock_gettime(CLOCK_REALTIME, &value);
    nanoseconds = (uint64_t)value.tv_nsec +
                  (uint64_t)timeout_us * UINT64_C(1000);
    value.tv_sec += (time_t)(nanoseconds / UINT64_C(1000000000));
    value.tv_nsec = (long)(nanoseconds % UINT64_C(1000000000));
    return value;
}

static int host_condition_wait(pthread_cond_t *condition,
                               pthread_mutex_t *mutex,
                               uint32_t *timeout_us)
{
    uint64_t start;
    uint64_t elapsed;
    int result;

    if (timeout_us == NULL)
        return pthread_cond_wait(condition, mutex) == 0 ? PTE_OS_OK
                                                        : PTE_OS_ERROR_GENERIC;
    if (*timeout_us == 0)
        return PTE_OS_ERROR_TIMEOUT;

    start = host_clock_microseconds(CLOCK_MONOTONIC);
    {
        struct timespec deadline = host_realtime_deadline(*timeout_us);
        result = pthread_cond_timedwait(condition, mutex, &deadline);
    }
    elapsed = host_clock_microseconds(CLOCK_MONOTONIC) - start;
    if (elapsed >= *timeout_us)
        *timeout_us = 0;
    else
        *timeout_us -= (uint32_t)elapsed;

    if (result == 0)
        return PTE_OS_OK;
    if (result == ETIMEDOUT)
        return PTE_OS_ERROR_TIMEOUT;
    return PTE_OS_ERROR_GENERIC;
}

static void host_thread_mark_done(struct host_thread *thread, int status)
{
    pthread_mutex_lock(&thread->lock);
    thread->status = status;
    thread->done = 1;
    pthread_cond_broadcast(&thread->condition);
    pthread_mutex_unlock(&thread->lock);
}

static void host_thread_destroy(struct host_thread *thread);
static void host_thread_finish(struct host_thread *thread, int status);

static void host_thread_cleanup(void *argument)
{
    struct host_thread *thread = argument;

    host_thread_finish(thread, host_exit_status);
}

/* The lowest address of the calling thread's stack. */
static void host_find_stack(uintptr_t *base, size_t *size)
{
#if defined(__APPLE__)
    *size = pthread_get_stacksize_np(pthread_self());
    *base = (uintptr_t)pthread_get_stackaddr_np(pthread_self()) - *size;
#else
    pthread_attr_t attributes;
    void *address = NULL;

    *size = 0U;
    if (pthread_getattr_np(pthread_self(), &attributes) == 0) {
        (void)pthread_attr_getstack(&attributes, &address, size);
        (void)pthread_attr_destroy(&attributes);
    }
    *base = (uintptr_t)address;
#endif
}

/* macOS gives a new thread the stack of a finished one, and ThreadSanitizer then
 * reports this frame as shared by the two.  Everything called from here is still
 * checked. */
#if defined(__APPLE__) && defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define HOST_OWN_STACK_ONLY __attribute__((no_sanitize("thread")))
#endif
#endif
#ifndef HOST_OWN_STACK_ONLY
#define HOST_OWN_STACK_ONLY
#endif

HOST_OWN_STACK_ONLY static void *host_thread_main(void *argument)
{
    struct host_thread *thread = argument;
    uintptr_t stack_base;
    size_t stack_size;
    int status;

    /* The host may round the size up; report the part that was asked for. */
    host_find_stack(&stack_base, &stack_size);
    pthread_mutex_lock(&thread->lock);
    if (stack_size > thread->stack_size)
        stack_base += stack_size - thread->stack_size;
    thread->stack_base = stack_base;
    pthread_mutex_unlock(&thread->lock);

    host_current_thread = thread;
    host_exit_status = 0;
    pthread_cleanup_push(host_thread_cleanup, thread);
    status = thread->entry(thread->argument_size, thread->argument);
    host_exit_status = status;
    pthread_cleanup_pop(0);
    host_thread_finish(thread, status);
    return NULL;
}

static void host_thread_destroy(struct host_thread *thread)
{
    free(thread->argument);
    pthread_cond_destroy(&thread->condition);
    pthread_mutex_destroy(&thread->lock);
    free(thread);
}

static void host_thread_finish(struct host_thread *thread, int status)
{
    host_thread_mark_done(thread, status);
    if (!thread->self_delete)
        return;
    if (host_remove_object(&thread->object) != PTE_OS_OK)
        return;
    (void)pthread_detach(pthread_self());
    if (host_current_thread == thread)
        host_current_thread = NULL;
    host_thread_destroy(thread);
}

static struct host_thread *host_current_thread_get(void)
{
    struct host_thread *thread;

    if (host_current_thread != NULL)
        return host_current_thread;

    thread = calloc(1, sizeof(*thread));
    if (thread == NULL)
        return NULL;
    if (pthread_mutex_init(&thread->lock, NULL) != 0 ||
        pthread_cond_init(&thread->condition, NULL) != 0) {
        free(thread);
        return NULL;
    }
    thread->native = pthread_self();
    thread->started = 1;
    thread->external = 1;
    thread->priority = 160;
    thread->affinity = 7;
    host_find_stack(&thread->stack_base, &thread->stack_size);
    if (host_register_object(&thread->object, HOST_OBJECT_THREAD) != PTE_OS_OK) {
        host_thread_destroy(thread);
        return NULL;
    }
    host_current_thread = thread;
    return thread;
}

/* Like the kernel, which refuses core 3 to games unless a plugin steps in. */
static atomic_int host_system_core_allowed;

void pte_host_allow_system_core(int allowed)
{
    atomic_store(&host_system_core_allowed, allowed);
}

static int host_affinity_allowed(int affinity)
{
    return (affinity & ~(atomic_load(&host_system_core_allowed) != 0
                             ? PTE_OS_AFFINITY_ALL
                             : PTE_OS_AFFINITY_USER)) == 0;
}

pte_os_uid_t pte_os_thread_create(const char *name,
                                  pte_os_thread_entry_t entry,
                                  int priority,
                                  size_t stack_size,
                                  unsigned attr,
                                  int affinity)
{
    struct host_thread *thread;
    int result;

    (void)attr;
    if (entry == NULL || name == NULL)
        return PTE_OS_ERROR_INVALID;
    pthread_mutex_lock(&host_objects_lock);
    snprintf(host_last_thread_name, sizeof(host_last_thread_name), "%s", name);
    pthread_mutex_unlock(&host_objects_lock);
    if (priority < 64 || priority > 191)
        return PTE_OS_ERROR_INVALID_PRIORITY;
    if (stack_size < 4096)
        return PTE_OS_ERROR_INVALID_STACK;
    if (affinity < 0 || !host_affinity_allowed(affinity))
        return PTE_OS_ERROR_INVALID_AFFINITY;

    thread = calloc(1, sizeof(*thread));
    if (thread == NULL)
        return PTE_OS_ERROR_NO_MEMORY;
    if (pthread_mutex_init(&thread->lock, NULL) != 0) {
        free(thread);
        return PTE_OS_ERROR_NO_MEMORY;
    }
    if (pthread_cond_init(&thread->condition, NULL) != 0) {
        pthread_mutex_destroy(&thread->lock);
        free(thread);
        return PTE_OS_ERROR_NO_MEMORY;
    }
    thread->entry = entry;
    thread->priority = priority;
    thread->affinity = affinity;
    /* The kernel rounds up to whole pages of 4 KiB. */
    thread->stack_size = (stack_size + 4095U) & ~(size_t)4095U;
    result = host_register_object(&thread->object, HOST_OBJECT_THREAD);
    if (result != PTE_OS_OK) {
        host_thread_destroy(thread);
        return result;
    }
    return thread->object.uid;
}

/* Native threads can be given a stack, so there is nothing to switch. */
int pte_os_thread_provide_stack(pte_os_uid_t thread_id, void *address,
                                size_t size)
{
    struct host_thread *thread = (struct host_thread *)host_find_object(
        thread_id, HOST_OBJECT_THREAD);

    if (thread == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    pthread_mutex_lock(&thread->lock);
    thread->stack_address = address;
    thread->stack_size = size;
    pthread_mutex_unlock(&thread->lock);
    return PTE_OS_OK;
}

/* The rounding mode stands in for the whole state. */
uint32_t pte_os_fpu_get(void)
{
    return (uint32_t)fegetround();
}

void pte_os_fpu_set(uint32_t state)
{
    (void)fesetround((int)state);
}

#if defined(__aarch64__) && !defined(__SANITIZE_ADDRESS__)
#define HOST_CAN_SWITCH_STACK 1
static void *host_switch_stack(void *(*function)(void *), void *argument,
                               void *top)
{
    register void *result __asm__("x0") = argument;

    __asm__ volatile("mov x19, sp\n"
                     "mov sp, %1\n"
                     "blr %2\n"
                     "mov sp, x19\n"
                     : "+r"(result)
                     : "r"(top), "r"(function)
                     : "x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9",
                       "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17",
                       "x19", "x30", "v0", "v1", "v2", "v3", "v4", "v5", "v6",
                       "v7", "v16", "v17", "v18", "v19", "v20", "v21", "v22",
                       "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30",
                       "v31", "cc", "memory");
    return result;
}
#endif

/* Mostly the thread already runs on that memory; see pte_os_thread_start. */
void *pte_os_call_on_stack(void *(*function)(void *), void *argument,
                           void *address, size_t size,
                           struct pte_os_stack_limits *previous)
{
#if defined(HOST_CAN_SWITCH_STACK)
    uintptr_t here = (uintptr_t)__builtin_frame_address(0);
#endif

    memset(previous, 0, sizeof(*previous));
    host_on_provided_stack = 1;
#if defined(HOST_CAN_SWITCH_STACK)
    if (here - (uintptr_t)address >= size)
        return host_switch_stack(
            function, argument,
            (void *)(((uintptr_t)address + size) & ~(uintptr_t)15U));
#else
    (void)address;
    (void)size;
#endif
    return function(argument);
}

void pte_os_stack_returned(const struct pte_os_stack_limits *previous)
{
    (void)previous;
    host_on_provided_stack = 0;
}

/* The C library's functions, as pte_sleep_vita.c provides them. */
static void host_sleep(uint64_t duration_us)
{
    if (pte_cancel_sleep(duration_us) == 0)
        (void)pte_os_delay_us((uint32_t)duration_us);
}

unsigned int vsleep(unsigned int seconds)
{
    host_sleep((uint64_t)seconds * UINT64_C(1000000));
    return 0U;
}

int vusleep(unsigned int microseconds)
{
    host_sleep((uint64_t)microseconds);
    return 0;
}

void pte_host_last_thread_name(char *name, size_t size)
{
    pthread_mutex_lock(&host_objects_lock);
    snprintf(name, size, "%s", host_last_thread_name);
    pthread_mutex_unlock(&host_objects_lock);
}

int pte_os_thread_start(pte_os_uid_t thread_id, size_t args, const void *argp)
{
    struct host_thread *thread = (struct host_thread *)host_find_object(
        thread_id, HOST_OBJECT_THREAD);
    pthread_attr_t attributes;
    int result;
    int injected_error = atomic_exchange_explicit(&host_fail_thread_start, 0,
                                                   memory_order_acq_rel);

    if (thread == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    if (injected_error != 0)
        return injected_error;
    if (args > 0 && argp == NULL)
        return PTE_OS_ERROR_INVALID;
    if (pthread_mutex_lock(&thread->lock) != 0)
        return PTE_OS_ERROR_GENERIC;
    if (thread->started) {
        pthread_mutex_unlock(&thread->lock);
        return PTE_OS_ERROR_NOT_DORMANT;
    }
    if (args > 0) {
        thread->argument = malloc(args);
        if (thread->argument == NULL) {
            pthread_mutex_unlock(&thread->lock);
            return PTE_OS_ERROR_NO_MEMORY;
        }
        memcpy(thread->argument, argp, args);
    }
    thread->argument_size = args;
    thread->started = 1;
    pthread_mutex_unlock(&thread->lock);

    pthread_attr_init(&attributes);
    result = 0;
    if (thread->stack_address != NULL) {
        /* Hosts are stricter than the Vita.  Use the whole pages, or another
         * stack if that is too little for this system. */
        size_t page = (size_t)sysconf(_SC_PAGESIZE);
        uintptr_t start = ((uintptr_t)thread->stack_address + page - 1U) &
                          ~(uintptr_t)(page - 1U);
        uintptr_t end = ((uintptr_t)thread->stack_address +
                         thread->stack_size) & ~(uintptr_t)(page - 1U);

        if (end >= start + (size_t)PTHREAD_STACK_MIN)
            result = pthread_attr_setstack(&attributes, (void *)start,
                                           end - start);
    } else if (thread->stack_size >= (size_t)PTHREAD_STACK_MIN)
        pthread_attr_setstacksize(&attributes, thread->stack_size);
    if (result == 0)
        result = pthread_create(&thread->native, &attributes, host_thread_main, thread);
    pthread_attr_destroy(&attributes);
    if (result != 0) {
        pthread_mutex_lock(&thread->lock);
        thread->started = 0;
        free(thread->argument);
        thread->argument = NULL;
        thread->argument_size = 0;
        pthread_mutex_unlock(&thread->lock);
        return PTE_OS_ERROR_NO_MEMORY;
    }
    return PTE_OS_OK;
}

int pte_os_thread_wait(pte_os_uid_t thread_id, int *status, uint32_t *timeout_us)
{
    struct host_thread *thread = (struct host_thread *)host_find_object(
        thread_id, HOST_OBJECT_THREAD);
    int result = PTE_OS_OK;

    if (thread == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    if (pthread_mutex_lock(&thread->lock) != 0)
        return PTE_OS_ERROR_GENERIC;
    if (!thread->started) {
        pthread_mutex_unlock(&thread->lock);
        return PTE_OS_ERROR_DORMANT;
    }
    while (!thread->done) {
        result = host_condition_wait(&thread->condition, &thread->lock,
                                     timeout_us);
        if (result != PTE_OS_OK)
            break;
    }
    if (result == PTE_OS_OK && status != NULL)
        *status = thread->status;
    pthread_mutex_unlock(&thread->lock);
    return result;
}

int pte_os_thread_delete(pte_os_uid_t thread_id)
{
    struct host_thread *thread = (struct host_thread *)host_find_object(
        thread_id, HOST_OBJECT_THREAD);
    int started;
    int done;

    if (thread == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    pthread_mutex_lock(&thread->lock);
    started = thread->started;
    done = thread->done;
    pthread_mutex_unlock(&thread->lock);
    if (started && !done)
        return PTE_OS_ERROR_NOT_DORMANT;
    if (host_remove_object(&thread->object) != PTE_OS_OK)
        return PTE_OS_ERROR_NOT_FOUND;
    if (started && !thread->joined && !pthread_equal(thread->native, pthread_self())) {
        pthread_join(thread->native, NULL);
        thread->joined = 1;
    }
    if (host_current_thread == thread)
        host_current_thread = NULL;
    host_thread_destroy(thread);
    return PTE_OS_OK;
}

_Noreturn void pte_os_thread_exit(int status, int delete_self)
{
    struct host_thread *thread = host_current_thread_get();

    if (host_on_provided_stack != 0) {
        (void)fputs("thread ended without pte_os_stack_returned\n", stderr);
        abort();
    }
    host_exit_status = status;
    if (thread != NULL)
        thread->self_delete = delete_self != 0;
    pthread_exit(NULL);
}

pte_os_uid_t pte_os_thread_current(void)
{
    struct host_thread *thread = host_current_thread_get();

    return thread == NULL ? PTE_OS_ERROR_NO_MEMORY : thread->object.uid;
}

int pte_os_thread_get_info(pte_os_uid_t thread_id, struct pte_os_thread_info *info)
{
    struct host_thread *thread = (struct host_thread *)host_find_object(
        thread_id, HOST_OBJECT_THREAD);
    uintptr_t entry_value = 0;
    size_t copy_size;

    if (thread == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    if (info == NULL)
        return PTE_OS_ERROR_INVALID;
    copy_size = sizeof(thread->entry) < sizeof(entry_value)
                    ? sizeof(thread->entry)
                    : sizeof(entry_value);
    memcpy(&entry_value, &thread->entry, copy_size);
    pthread_mutex_lock(&thread->lock);
    info->uid = thread->object.uid;
    info->entry = entry_value;
    info->stack_base = thread->stack_base;
    info->stack_size = thread->stack_size;
    info->priority = thread->priority;
    info->affinity = thread->affinity;
    info->dormant = thread->done;
    pthread_mutex_unlock(&thread->lock);
    return PTE_OS_OK;
}

int pte_os_thread_change_priority(pte_os_uid_t thread_id, int priority)
{
    struct host_thread *thread = (struct host_thread *)host_find_object(
        thread_id, HOST_OBJECT_THREAD);

    if (thread == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    if (priority < 64 || priority > 191)
        return PTE_OS_ERROR_INVALID_PRIORITY;
    pthread_mutex_lock(&thread->lock);
    thread->priority = priority;
    pthread_mutex_unlock(&thread->lock);
    return PTE_OS_OK;
}

int pte_os_thread_current_priority(void)
{
    struct host_thread *thread = host_current_thread_get();
    int priority;

    if (thread == NULL)
        return PTE_OS_ERROR_NO_MEMORY;
    pthread_mutex_lock(&thread->lock);
    priority = thread->priority;
    pthread_mutex_unlock(&thread->lock);
    return priority;
}

int pte_os_thread_change_affinity(pte_os_uid_t thread_id, int affinity)
{
    struct host_thread *thread = (struct host_thread *)host_find_object(
        thread_id, HOST_OBJECT_THREAD);

    if (thread == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    if (affinity <= 0 || !host_affinity_allowed(affinity))
        return PTE_OS_ERROR_INVALID_AFFINITY;
    pthread_mutex_lock(&thread->lock);
    thread->affinity = affinity;
    pthread_mutex_unlock(&thread->lock);
    return PTE_OS_OK;
}

int pte_os_thread_get_affinity(pte_os_uid_t thread_id)
{
    struct host_thread *thread = (struct host_thread *)host_find_object(
        thread_id, HOST_OBJECT_THREAD);
    int affinity;

    if (thread == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    pthread_mutex_lock(&thread->lock);
    affinity = thread->affinity;
    pthread_mutex_unlock(&thread->lock);
    return affinity;
}

void *pte_os_thread_cache_get(void)
{
    return host_thread_cache;
}

void pte_os_thread_cache_set(void *value)
{
    host_thread_cache = value;
}

pte_os_uid_t pte_os_mutex_create(const char *name, unsigned attr, int initial_count)
{
    struct host_mutex *mutex;
    int result;

    (void)name;
    if (initial_count < 0 || initial_count > 1)
        return PTE_OS_ERROR_INVALID;
    mutex = calloc(1, sizeof(*mutex));
    if (mutex == NULL)
        return PTE_OS_ERROR_NO_MEMORY;
    if (pthread_mutex_init(&mutex->lock, NULL) != 0 ||
        pthread_cond_init(&mutex->condition, NULL) != 0) {
        free(mutex);
        return PTE_OS_ERROR_NO_MEMORY;
    }
    mutex->recursive = (attr & PTE_OS_MUTEX_RECURSIVE) != 0;
    if (initial_count != 0) {
        mutex->owner = pte_os_thread_current();
        mutex->count = initial_count;
    }
    result = host_register_object(&mutex->object, HOST_OBJECT_MUTEX);
    if (result != PTE_OS_OK) {
        pthread_cond_destroy(&mutex->condition);
        pthread_mutex_destroy(&mutex->lock);
        free(mutex);
        return result;
    }
    return mutex->object.uid;
}

int pte_os_mutex_delete(pte_os_uid_t mutex_id)
{
    struct host_mutex *mutex = (struct host_mutex *)host_find_object(
        mutex_id, HOST_OBJECT_MUTEX);

    if (mutex == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    pthread_mutex_lock(&mutex->lock);
    if (mutex->count != 0 || mutex->waiters != 0) {
        pthread_mutex_unlock(&mutex->lock);
        return PTE_OS_ERROR_BUSY;
    }
    pthread_mutex_unlock(&mutex->lock);
    host_remove_object(&mutex->object);
    pthread_cond_destroy(&mutex->condition);
    pthread_mutex_destroy(&mutex->lock);
    free(mutex);
    return PTE_OS_OK;
}

int pte_os_mutex_lock(pte_os_uid_t mutex_id, int count, uint32_t *timeout_us)
{
    struct host_mutex *mutex = (struct host_mutex *)host_find_object(
        mutex_id, HOST_OBJECT_MUTEX);
    pte_os_uid_t self;
    int result = PTE_OS_OK;

    if (mutex == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    if (count <= 0)
        return PTE_OS_ERROR_INVALID;
    self = pte_os_thread_current();
    pthread_mutex_lock(&mutex->lock);
    if (mutex->owner == self) {
        if (!mutex->recursive) {
            pthread_mutex_unlock(&mutex->lock);
            return PTE_OS_ERROR_RECURSIVE;
        }
        if (mutex->count > INT_MAX - count) {
            pthread_mutex_unlock(&mutex->lock);
            return PTE_OS_ERROR_OVERFLOW;
        }
        mutex->count += count;
        pthread_mutex_unlock(&mutex->lock);
        return PTE_OS_OK;
    }
    ++mutex->waiters;
    while (mutex->count != 0) {
        result = host_condition_wait(&mutex->condition, &mutex->lock, timeout_us);
        if (result != PTE_OS_OK)
            break;
    }
    --mutex->waiters;
    if (result == PTE_OS_OK) {
        mutex->owner = self;
        mutex->count = count;
    }
    pthread_mutex_unlock(&mutex->lock);
    return result;
}

int pte_os_mutex_unlock(pte_os_uid_t mutex_id, int count)
{
    struct host_mutex *mutex = (struct host_mutex *)host_find_object(
        mutex_id, HOST_OBJECT_MUTEX);
    pte_os_uid_t self;

    if (mutex == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    if (count <= 0)
        return PTE_OS_ERROR_INVALID;
    self = pte_os_thread_current();
    pthread_mutex_lock(&mutex->lock);
    if (mutex->owner != self || mutex->count < count) {
        pthread_mutex_unlock(&mutex->lock);
        return PTE_OS_ERROR_NOT_OWNER;
    }
    mutex->count -= count;
    if (mutex->count == 0) {
        mutex->owner = 0;
        pthread_cond_broadcast(&mutex->condition);
    }
    pthread_mutex_unlock(&mutex->lock);
    return PTE_OS_OK;
}

pte_os_uid_t pte_os_event_create(const char *name, uint32_t initial_pattern)
{
    struct host_event *event;
    int result;

    (void)name;
    event = calloc(1, sizeof(*event));
    if (event == NULL)
        return PTE_OS_ERROR_NO_MEMORY;
    if (pthread_mutex_init(&event->lock, NULL) != 0 ||
        pthread_cond_init(&event->condition, NULL) != 0) {
        free(event);
        return PTE_OS_ERROR_NO_MEMORY;
    }
    event->pattern = initial_pattern;
    result = host_register_object(&event->object, HOST_OBJECT_EVENT);
    if (result != PTE_OS_OK) {
        pthread_cond_destroy(&event->condition);
        pthread_mutex_destroy(&event->lock);
        free(event);
        return result;
    }
    return event->object.uid;
}

int pte_os_event_delete(pte_os_uid_t event_id)
{
    struct host_event *event = (struct host_event *)host_find_object(
        event_id, HOST_OBJECT_EVENT);

    if (event == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    pthread_mutex_lock(&event->lock);
    if (event->waiters != 0) {
        pthread_mutex_unlock(&event->lock);
        return PTE_OS_ERROR_BUSY;
    }
    pthread_mutex_unlock(&event->lock);
    host_remove_object(&event->object);
    pthread_cond_destroy(&event->condition);
    pthread_mutex_destroy(&event->lock);
    free(event);
    return PTE_OS_OK;
}

int pte_os_event_set(pte_os_uid_t event_id, uint32_t bits)
{
    struct host_event *event = (struct host_event *)host_find_object(
        event_id, HOST_OBJECT_EVENT);
    int injected_error = atomic_exchange_explicit(&host_fail_event_set, 0,
                                                  memory_order_acq_rel);

    if (event == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    if (injected_error != 0)
        return injected_error;
    pthread_mutex_lock(&event->lock);
    event->pattern |= bits;
    pthread_cond_broadcast(&event->condition);
    pthread_mutex_unlock(&event->lock);
    return PTE_OS_OK;
}

int pte_os_event_clear(pte_os_uid_t event_id, uint32_t mask)
{
    struct host_event *event = (struct host_event *)host_find_object(
        event_id, HOST_OBJECT_EVENT);

    if (event == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    pthread_mutex_lock(&event->lock);
    event->pattern &= mask;
    pthread_mutex_unlock(&event->lock);
    return PTE_OS_OK;
}

static int host_event_matches(const struct host_event *event,
                              uint32_t bits, unsigned mode)
{
    if ((mode & PTE_OS_WAIT_OR) != 0)
        return (event->pattern & bits) != 0;
    return (event->pattern & bits) == bits;
}

static int host_event_finish_wait(struct host_event *event, uint32_t bits,
                                  unsigned mode, uint32_t *result)
{
    if (result != NULL)
        *result = event->pattern;
    if ((mode & PTE_OS_WAIT_CLEAR_PATTERN) != 0)
        event->pattern &= ~bits;
    return PTE_OS_OK;
}

int pte_os_event_poll(pte_os_uid_t event_id, uint32_t bits, unsigned mode,
                      uint32_t *result)
{
    struct host_event *event = (struct host_event *)host_find_object(
        event_id, HOST_OBJECT_EVENT);
    int status;

    if (event == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    pthread_mutex_lock(&event->lock);
    if (!host_event_matches(event, bits, mode)) {
        pthread_mutex_unlock(&event->lock);
        return PTE_OS_ERROR_BUSY;
    }
    status = host_event_finish_wait(event, bits, mode, result);
    pthread_mutex_unlock(&event->lock);
    return status;
}

int pte_os_event_wait(pte_os_uid_t event_id, uint32_t bits, unsigned mode,
                      uint32_t *result, uint32_t *timeout_us)
{
    struct host_event *event = (struct host_event *)host_find_object(
        event_id, HOST_OBJECT_EVENT);
    int status = PTE_OS_OK;

    if (event == NULL)
        return PTE_OS_ERROR_NOT_FOUND;
    pthread_mutex_lock(&host_event_wait_hook_lock);
    if (host_event_wait_hook_armed != 0) {
        host_event_wait_hook_armed = 0;
        host_event_wait_hook_paused = 1;
        pthread_cond_broadcast(&host_event_wait_hook_condition);
        while (host_event_wait_hook_released == 0)
            pthread_cond_wait(&host_event_wait_hook_condition,
                              &host_event_wait_hook_lock);
        host_event_wait_hook_paused = 0;
        host_event_wait_hook_released = 0;
    }
    pthread_mutex_unlock(&host_event_wait_hook_lock);
    pthread_mutex_lock(&event->lock);
    ++event->waiters;
    atomic_fetch_add_explicit(&host_sleepers, 1, memory_order_release);
    while (!host_event_matches(event, bits, mode)) {
        status = host_condition_wait(&event->condition, &event->lock, timeout_us);
        if (status != PTE_OS_OK)
            break;
    }
    atomic_fetch_sub_explicit(&host_sleepers, 1, memory_order_release);
    --event->waiters;
    if (status == PTE_OS_OK)
        status = host_event_finish_wait(event, bits, mode, result);
    pthread_mutex_unlock(&event->lock);
    return status;
}

int pte_os_clock_get(enum pte_os_clock clock_id, pte_os_time_us_t *time_us)
{
    clockid_t host_clock;

    if (time_us == NULL)
        return PTE_OS_ERROR_INVALID;
    if (clock_id == PTE_OS_CLOCK_REALTIME)
        host_clock = CLOCK_REALTIME;
    else if (clock_id == PTE_OS_CLOCK_MONOTONIC)
        host_clock = CLOCK_MONOTONIC;
    else
        return PTE_OS_ERROR_INVALID;
    *time_us = host_clock_microseconds(host_clock);
    return *time_us == 0 ? PTE_OS_ERROR_GENERIC : PTE_OS_OK;
}

int pte_os_delay_us(uint32_t delay_us)
{
    struct timespec request;
    struct timespec remaining;

    /* A delay lets lower-priority threads run, as a yield does. */
    (void)atomic_fetch_add_explicit(&host_yield_count, 1U,
                                    memory_order_relaxed);
    request.tv_sec = (time_t)(delay_us / UINT32_C(1000000));
    request.tv_nsec = (long)(delay_us % UINT32_C(1000000)) * 1000L;
    while (nanosleep(&request, &remaining) != 0) {
        if (errno != EINTR)
            return PTE_OS_ERROR_GENERIC;
        request = remaining;
    }
    return PTE_OS_OK;
}

int pte_os_yield(void)
{
    (void)atomic_fetch_add_explicit(&host_yield_count, 1U,
                                    memory_order_relaxed);
    return sched_yield() == 0 ? PTE_OS_OK : PTE_OS_ERROR_GENERIC;
}

void pte_host_fail_next_thread_start(int error)
{
    atomic_store_explicit(&host_fail_thread_start, error, memory_order_release);
}

void pte_host_fail_next_event_set(int error)
{
    atomic_store_explicit(&host_fail_event_set, error, memory_order_release);
}

int pte_host_event_set_failure_is_armed(void)
{
    return atomic_load_explicit(&host_fail_event_set, memory_order_acquire) !=
           0;
}

/* A queued thread may still be spinning, and then it is granted without an
 * event.  Tests that want the event wait for this first. */
int pte_host_wait_for_sleepers(int count)
{
    int attempt;

    for (attempt = 0; attempt < 10000; ++attempt) {
        if (atomic_load_explicit(&host_sleepers, memory_order_acquire) ==
            count)
            return 0;
        if (pte_os_delay_us(1000U) != PTE_OS_OK)
            return EIO;
    }
    return ETIMEDOUT;
}

void pte_host_reset_yield_count(void)
{
    atomic_store_explicit(&host_yield_count, 0U, memory_order_release);
}

unsigned pte_host_yield_count(void)
{
    return atomic_load_explicit(&host_yield_count, memory_order_acquire);
}

size_t pte_host_object_count(void)
{
    struct host_object *cursor;
    size_t count = 0;

    if (pthread_mutex_lock(&host_objects_lock) != 0)
        return 0;
    for (cursor = host_objects; cursor != NULL; cursor = cursor->next)
        ++count;
    pthread_mutex_unlock(&host_objects_lock);
    return count;
}

void pte_host_pause_next_event_wait(void)
{
    pthread_mutex_lock(&host_event_wait_hook_lock);
    host_event_wait_hook_armed = 1;
    host_event_wait_hook_paused = 0;
    host_event_wait_hook_released = 0;
    pthread_mutex_unlock(&host_event_wait_hook_lock);
}

int pte_host_event_wait_is_paused(void)
{
    int paused;

    pthread_mutex_lock(&host_event_wait_hook_lock);
    paused = host_event_wait_hook_paused;
    pthread_mutex_unlock(&host_event_wait_hook_lock);
    return paused;
}

void pte_host_release_event_wait(void)
{
    pthread_mutex_lock(&host_event_wait_hook_lock);
    host_event_wait_hook_released = 1;
    pthread_cond_broadcast(&host_event_wait_hook_condition);
    pthread_mutex_unlock(&host_event_wait_hook_lock);
}
