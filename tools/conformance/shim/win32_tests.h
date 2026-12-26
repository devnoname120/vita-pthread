/*
 * Replaces test.h of the pthreads4w and winpthreads suites, whose include guard
 * it takes over.  Those tests are plain POSIX apart from a few Win32 helpers.
 */
#ifndef _PTHREAD_TEST_H_
#define _PTHREAD_TEST_H_

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef unsigned long DWORD;
typedef int LONG;
typedef int *LPLONG;
typedef uint64_t UINT64;
typedef int BOOL;
typedef void *HANDLE;
typedef void *PVOID;
typedef unsigned int UINT;
typedef unsigned long DWORD_PTR;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#define WINAPI
#define __cdecl
#define __PTW32_CDECL
#define PTW32_CDECL
#define __int64 long long
#define SetErrorMode(mode) ((void)(mode))
#define wprintf(...) ((void)0)
#define SetLastError(value) ((void)(value))

#undef assert
#define assert(expression)                                                    \
    ((expression) ? (void)0                                                   \
                  : (printf("Assertion failed: (%s), %s:%d\n", #expression,   \
                            __FILE__, __LINE__),                              \
                     exit(1)))
static int assertE __attribute__((unused));
#define assert_e(expression, operation, expected)                             \
    (((assertE = (expression)) operation (expected))                          \
         ? (void)0                                                            \
         : (printf("Assertion failed: (%s %s %s) got %d, %s:%d\n",            \
                   #expression, #operation, #expected, assertE, __FILE__,     \
                   __LINE__),                                                 \
            exit(1)))

/* Unlike sleep(), this is no cancellation point.  See win32_threads.c. */
void Sleep(DWORD milliseconds);

#define InterlockedIncrement(value)                                           \
    __atomic_add_fetch((value), 1, __ATOMIC_SEQ_CST)
#define InterlockedDecrement(value)                                           \
    __atomic_sub_fetch((value), 1, __ATOMIC_SEQ_CST)
#define InterlockedExchange(value, desired)                                   \
    __atomic_exchange_n((value), (desired), __ATOMIC_SEQ_CST)
#define InterlockedExchangeAdd(value, addend)                                 \
    __atomic_fetch_add((value), (addend), __ATOMIC_SEQ_CST)

typedef pthread_mutex_t CRITICAL_SECTION;
static inline void InitializeCriticalSection(CRITICAL_SECTION *section)
{
    pthread_mutexattr_t attributes;

    (void)pthread_mutexattr_init(&attributes);
    (void)pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE);
    (void)pthread_mutex_init(section, &attributes);
    (void)pthread_mutexattr_destroy(&attributes);
}
#define EnterCriticalSection(section) ((void)pthread_mutex_lock(section))
#define LeaveCriticalSection(section) ((void)pthread_mutex_unlock(section))
#define DeleteCriticalSection(section) ((void)pthread_mutex_destroy(section))
#define TryEnterCriticalSection(section) (pthread_mutex_trylock(section) == 0)

/* newlib uses these as other names for its own. */
#undef _timeb
#undef _ftime
struct _timeb {
    time_t time;
    unsigned short millitm;
};
static inline void _ftime(struct _timeb *result)
{
    struct timespec now;

    (void)clock_gettime(CLOCK_REALTIME, &now);
    result->time = now.tv_sec;
    result->millitm = (unsigned short)(now.tv_nsec / 1000000L);
}
#define __timeb64 _timeb
#define _ftime64 _ftime
#define _ftime64_s _ftime
#define __PTW32_FTIME(value) _ftime(value)
#define __PTW32_STRUCT_TIMEB struct _timeb
#define PTW32_FTIME(value) _ftime(value)
#define PTW32_STRUCT_TIMEB struct _timeb

/* Absolute time a relative interval from now; NULL means now. */
static inline struct timespec *pthread_win32_getabstime_np(
    struct timespec *result, const struct timespec *relative)
{
    (void)clock_gettime(CLOCK_REALTIME, result);
    if (relative != NULL) {
        result->tv_sec += relative->tv_sec;
        result->tv_nsec += relative->tv_nsec;
        if (result->tv_nsec >= 1000000000L) {
            result->tv_nsec -= 1000000000L;
            ++result->tv_sec;
        }
    }
    return result;
}

/* Raw system threads, which this library did not create.  See win32_threads.c. */
typedef unsigned int *LPDWORD;
typedef unsigned long *PDWORD_PTR;
#define __stdcall
#define INFINITE 0xffffffffUL
#define WAIT_OBJECT_0 0UL
#define WAIT_TIMEOUT 258UL
uintptr_t _beginthreadex(void *security, unsigned int stack_size,
                         unsigned int (*start)(void *), void *argument,
                         unsigned int flags, unsigned int *identifier);
DWORD WaitForSingleObject(HANDLE thread, DWORD milliseconds);
BOOL GetExitCodeThread(HANDLE thread, LPDWORD code);
BOOL CloseHandle(HANDLE thread);

typedef union {
    long long QuadPart;
} LARGE_INTEGER;
static inline BOOL QueryPerformanceFrequency(LARGE_INTEGER *result)
{
    result->QuadPart = 1000000000LL;
    return TRUE;
}
static inline BOOL QueryPerformanceCounter(LARGE_INTEGER *result)
{
    struct timespec now;

    (void)clock_gettime(CLOCK_MONOTONIC, &now);
    result->QuadPart = (long long)now.tv_sec * 1000000000LL + now.tv_nsec;
    return TRUE;
}

typedef struct timespec FILETIME;
#define GetSystemTimeAsFileTime(result)                                       \
    ((void)clock_gettime(CLOCK_REALTIME, (result)))

/* The names that the Windows libraries have for the mutex kinds. */
#ifndef PTHREAD_MUTEX_FAST_NP
#define PTHREAD_MUTEX_FAST_NP PTHREAD_MUTEX_NORMAL
#define PTHREAD_MUTEX_TIMED_NP PTHREAD_MUTEX_NORMAL
#define PTHREAD_MUTEX_ADAPTIVE_NP PTHREAD_MUTEX_NORMAL
#define PTHREAD_MUTEX_RECURSIVE_NP PTHREAD_MUTEX_RECURSIVE
#define PTHREAD_MUTEX_ERRORCHECK_NP PTHREAD_MUTEX_ERRORCHECK
#endif
#define __PTW32_THREAD_NULL_ID ((pthread_t)0)
#define _PTHREAD_NULL_THREAD ((pthread_t)0)

/* once4.c prints and changes priorities, but tests cancellation. */
#define REALTIME_PRIORITY_CLASS 0
#define GetCurrentProcess() NULL
#define GetCurrentThread() NULL
#define SetPriorityClass(process, value) ((void)(value))
#define SetThreadPriority(thread, value) ((void)(value))
#define GetThreadPriority(thread) 0
#define pthread_getw32threadhandle_np(thread) NULL
#define BELOW_NORMAL_PRIORITY_CLASS 0
#define pthread_set_num_processors_np(count) ((void)(count))

static const char *const error_string[256] __attribute__((unused));
#define SEM_NOGPFAULTERRORBOX 0
#define YieldProcessor() ((void)sched_yield())
/* Names the tests define themselves and some C libraries already declare. */
#define setkey pte_test_setkey
#define sync pte_test_sync

/* pthread_t is a number here, not a structure around a Win32 handle. */
#define pthread_gethandle(thread) ((void *)(uintptr_t)(thread))
#define PTHREAD_NORMAL_MUTEX_INITIALIZER PTHREAD_MUTEX_INITIALIZER

/* Robust mutexes are not provided: the attribute stays "stalled", and the
 * tests that iterate over both settings run twice with the same one. */
#define PTHREAD_MUTEX_STALLED 0
#define PTHREAD_MUTEX_ROBUST 1
static inline int pthread_mutexattr_setrobust(pthread_mutexattr_t *attributes,
                                              int robust)
{
    (void)attributes;
    return robust == PTHREAD_MUTEX_STALLED ? 0 : ENOTSUP;
}
static inline int pthread_mutexattr_getrobust(
    const pthread_mutexattr_t *attributes, int *robust)
{
    (void)attributes;
    *robust = PTHREAD_MUTEX_STALLED;
    return 0;
}
static inline int pthread_mutex_consistent(pthread_mutex_t *mutex)
{
    (void)mutex;
    return EINVAL;
}

#endif
