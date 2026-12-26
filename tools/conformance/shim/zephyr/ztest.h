/* Enough of Zephyr's ztest to run its POSIX tests as ordinary programs. */
#ifndef PTE_SHIM_ZTEST_H
#define PTE_SHIM_ZTEST_H

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <zephyr/kernel.h>

/* The pools these limits describe do not exist here; the values only size
 * arrays and loops. */
#define CONFIG_MAX_PTHREAD_COND_COUNT 5
#define CONFIG_MAX_PTHREAD_MUTEX_COUNT 5
#define CONFIG_MAX_PTHREAD_RWLOCK_COUNT 5
#define CONFIG_MAX_PTHREAD_SPINLOCK_COUNT 5
#define CONFIG_POSIX_THREAD_KEYS_MAX 128
#define CONFIG_POSIX_THREAD_THREADS_MAX 5
#define CONFIG_POSIX_SEM_VALUE_MAX 32767
#define CONFIG_POSIX_SEM_NAMELEN_MAX 255
#define CONFIG_TEST_SEM_N_LOOPS 999
#define CONFIG_NUM_COOP_PRIORITIES 0
#define CONFIG_NUM_PREEMPT_PRIORITIES 64
#define CONFIG_PTHREAD_RECYCLER_DELAY_MS 1
#define CONFIG_DYNAMIC_THREAD 1
#define CONFIG_DYNAMIC_THREAD_POOL_SIZE 0
#define CONFIG_TEST_EXTRA_STACK_SIZE 0

struct ztest_case {
    const char *suite;
    const char *name;
    void (*run)(void);
    struct ztest_case *next;
};
struct ztest_suite {
    const char *name;
    void (*before)(void *);
    void (*after)(void *);
    struct ztest_suite *next;
};
extern struct ztest_case *ztest_cases;
extern struct ztest_suite *ztest_suites;
extern jmp_buf ztest_skip_point;

#define ZTEST(suite_name, case_name)                                          \
    static void ztest_##suite_name##_##case_name(void);                       \
    __attribute__((constructor)) static void                                  \
        ztest_register_##suite_name##_##case_name(void)                       \
    {                                                                         \
        static struct ztest_case entry = {                                    \
            #suite_name, #case_name, ztest_##suite_name##_##case_name, NULL}; \
        entry.next = ztest_cases;                                             \
        ztest_cases = &entry;                                                 \
    }                                                                         \
    static void ztest_##suite_name##_##case_name(void)
#define ZTEST_USER ZTEST
#define ZTEST_SUITE(suite_name, predicate, setup, before_each, after_each,    \
                    teardown)                                                 \
    __attribute__((constructor)) static void                                  \
        ztest_register_suite_##suite_name(void)                               \
    {                                                                         \
        static struct ztest_suite entry = {#suite_name, before_each,          \
                                           after_each, NULL};                 \
        entry.next = ztest_suites;                                            \
        ztest_suites = &entry;                                                \
    }

#define ztest_test_skip() longjmp(ztest_skip_point, 1)

_Noreturn void ztest_failed(const char *file, int line, const char *text,
                            long long actual, long long expected);
#define ZTEST_COMPARE(actual, operation, expected, text)                      \
    do {                                                                      \
        long long ztest_actual_ = (long long)(intptr_t)(actual);              \
        long long ztest_expected_ = (long long)(intptr_t)(expected);          \
        if (!(ztest_actual_ operation ztest_expected_))                       \
            ztest_failed(__FILE__, __LINE__, text, ztest_actual_,             \
                         ztest_expected_);                                    \
    } while (0)
#define zassert_ok(value, ...) ZTEST_COMPARE(value, ==, 0, #value)
#define zassert_not_ok(value, ...) ZTEST_COMPARE(value, !=, 0, #value)
#define zassert_equal(a, b, ...) ZTEST_COMPARE(a, ==, b, #a " == " #b)
#define zassert_not_equal(a, b, ...) ZTEST_COMPARE(a, !=, b, #a " != " #b)
#define zassert_equal_ptr(a, b, ...) ZTEST_COMPARE(a, ==, b, #a " == " #b)
#define zassert_true(value, ...) ZTEST_COMPARE(!!(value), ==, 1, #value)
#define zassert_false(value, ...) ZTEST_COMPARE(!!(value), ==, 0, #value)
#define zassert_is_null(value, ...) ZTEST_COMPARE(value, ==, 0, #value)
#define zassert_not_null(value, ...) ZTEST_COMPARE(value, !=, 0, #value)
#define zassert_unreachable(...)                                              \
    ztest_failed(__FILE__, __LINE__, "unreachable", 0, 0)
#define zassert(value, ...) zassert_true(value)
#define zassume_ok zassert_ok
#define zexpect_ok zassert_ok
#define zexpect_equal zassert_equal
#define zexpect_true zassert_true
#define zexpect_false zassert_false
#define zexpect_not_equal zassert_not_equal

#endif
