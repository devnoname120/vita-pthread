#ifndef PTE_SHIM_ZEPHYR_KERNEL_H
#define PTE_SHIM_ZEPHYR_KERNEL_H

#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define USEC_PER_MSEC 1000L
#define MSEC_PER_SEC 1000L
#define USEC_PER_SEC 1000000L
#define NSEC_PER_USEC 1000L
#define NSEC_PER_MSEC 1000000L
#define NSEC_PER_SEC 1000000000L
#ifndef ARRAY_SIZE
#define ARRAY_SIZE(array) (sizeof(array) / sizeof((array)[0]))
#endif
#define ARG_UNUSED(value) (void)(value)
#define BIT(position) (1UL << (position))
#define BIT_MASK(count) (BIT(count) - 1UL)
#define ARRAY_FOR_EACH(array, index)                                          \
    for (size_t index = 0; index < ARRAY_SIZE(array); ++index)
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
/* Every option the tests query is defined as 0 or 1 in ztest.h. */
#define IS_ENABLED(option) (option)
#define K_TICKS(count) (count)
#define k_sleep(ticks) k_msleep(ticks)
#define TC_PRINT printf
#define printk printf
#define LOG_MODULE_REGISTER(...)
#define LOG_DBG(...) ((void)0)
#define LOG_INF(...) ((void)0)
#define LOG_ERR(...) ((void)0)
#define __ASSERT_NO_MSG(value) ((void)(value))
#define BUILD_ASSERT(...)
#define k_malloc malloc
#define k_free free

#define POINTER_TO_INT(value) ((int)(intptr_t)(value))
#define POINTER_TO_UINT(value) ((unsigned int)(uintptr_t)(value))
#define INT_TO_POINTER(value) ((void *)(intptr_t)(value))
#define UINT_TO_POINTER(value) ((void *)(uintptr_t)(value))
#define PTHREAD_PROCESS_PUBLIC PTHREAD_PROCESS_SHARED
#define CONFIG_POSIX_PTHREAD_ATTR_GUARDSIZE_BITS 16
#define CONFIG_POSIX_PTHREAD_ATTR_STACKSIZE_BITS 23
#define CONFIG_POSIX_PTHREAD_ATTR_GUARDSIZE_DEFAULT 0

typedef long atomic_t;
typedef long atomic_val_t;
#define atomic_get(value) __atomic_load_n((value), __ATOMIC_SEQ_CST)
#define atomic_set(value, desired)                                            \
    __atomic_exchange_n((value), (desired), __ATOMIC_SEQ_CST)
#define atomic_inc(value) __atomic_fetch_add((value), 1L, __ATOMIC_SEQ_CST)

/* Threads can run on caller-provided stacks. */
#ifdef __vita__
/* vita-elf-create fails if a variable needs 64 KiB. */
#define K_THREAD_STACK_DEFINE(name, size)                                     \
    __attribute__((aligned(4096))) char name[size]
#else
#define K_THREAD_STACK_DEFINE(name, size)                                     \
    __attribute__((aligned(65536))) char name[size]
#endif

/* pthread_attr.c compares its own priority with the one of a thread. */
typedef int k_tid_t;
#define K_LOWEST_APPLICATION_THREAD_PRIO 63
#define k_current_get() 0
#define k_thread_priority_get(thread) 0

/* Waiting threads run on other cores. */
#define CONFIG_SMP 1
#define CONFIG_DYNAMIC_THREAD_ALLOC 0
#define CONFIG_MP_MAX_NUM_CPUS 3
#define CONFIG_THREAD_MAX_NAME_LEN 16
#define Z_TEST_SKIP_IFDEF(option)                                             \
    do {                                                                      \
        if (option)                                                           \
            ztest_test_skip();                                                \
    } while (0)
typedef char k_thread_stack_t;
#define k_thread_stack_alloc(size, flags) ((k_thread_stack_t *)malloc(size))

/* GNU extensions that are not provided. */
#define pthread_tryjoin_np(thread, value) ENOSYS
#define pthread_timedjoin_np(thread, value, deadline) ENOSYS

#define K_FOREVER 0
struct k_sem {
    sem_t sem;
};
#define k_sem_init(object, initial, limit)                                    \
    sem_init(&(object)->sem, 0, (initial))
#define k_sem_give(object) sem_post(&(object)->sem)
#define k_sem_take(object, timeout) sem_wait(&(object)->sem)

static inline void timespec_add(struct timespec *value,
                                const struct timespec *addend)
{
    value->tv_sec += addend->tv_sec;
    value->tv_nsec += addend->tv_nsec;
    if (value->tv_nsec >= NSEC_PER_SEC) {
        value->tv_nsec -= NSEC_PER_SEC;
        ++value->tv_sec;
    }
}

/* Only the default protocol exists. */
#define PTHREAD_PRIO_NONE 0
#define PTHREAD_PRIO_INHERIT 1
#define PTHREAD_PRIO_PROTECT 2
#undef pthread_mutexattr_getprotocol
#undef pthread_mutexattr_setprotocol
#define pthread_mutexattr_getprotocol(attributes, protocol)                   \
    ((const void *)(attributes) == NULL || (const void *)(protocol) == NULL   \
         ? EINVAL                                                             \
         : (memset((protocol), 0, sizeof(int)), 0))
#define pthread_mutexattr_setprotocol(attributes, protocol)                   \
    ((protocol) == PTHREAD_PRIO_NONE ? 0 : ENOTSUP)

static inline void k_msleep(int32_t milliseconds)
{
    struct timespec interval;

    interval.tv_sec = milliseconds / 1000;
    interval.tv_nsec = (long)(milliseconds % 1000) * 1000000L;
    (void)nanosleep(&interval, NULL);
}

#endif
