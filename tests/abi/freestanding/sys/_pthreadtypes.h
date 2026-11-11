#ifndef PTE_ABI_SYS_PTHREADTYPES_H
#define PTE_ABI_SYS_PTHREADTYPES_H

#include <stdint.h>

#if defined(_POSIX_THREADS)
typedef uint32_t pthread_t;
typedef struct pthread_attr_t_ *pthread_attr_t;
typedef struct pthread_mutex_t_ *pthread_mutex_t;
typedef struct pthread_mutexattr_t_ *pthread_mutexattr_t;
typedef struct pthread_cond_t_ *pthread_cond_t;
typedef struct pthread_condattr_t_ *pthread_condattr_t;
typedef struct pthread_key_t_ *pthread_key_t;

typedef struct pthread_once_t_ {
    int state;
    uint32_t semaphore;
    int numSemaphoreUsers;
    int done;
} pthread_once_t;

#define PTHREAD_SCOPE_PROCESS 0
#define PTHREAD_SCOPE_SYSTEM 1
#define PTHREAD_INHERIT_SCHED 1
#define PTHREAD_EXPLICIT_SCHED 2
#define PTHREAD_CREATE_DETACHED 0
#define PTHREAD_CREATE_JOINABLE 1
#define PTHREAD_PROCESS_PRIVATE 0
#define PTHREAD_PROCESS_SHARED 1

enum {
    PTHREAD_MUTEX_FAST_NP = 0,
    PTHREAD_MUTEX_RECURSIVE_NP = 1,
    PTHREAD_MUTEX_ERRORCHECK_NP = 2,
    PTHREAD_MUTEX_TIMED_NP = PTHREAD_MUTEX_FAST_NP,
    PTHREAD_MUTEX_ADAPTIVE_NP = PTHREAD_MUTEX_FAST_NP,
    PTHREAD_MUTEX_NORMAL = PTHREAD_MUTEX_FAST_NP,
    PTHREAD_MUTEX_RECURSIVE = PTHREAD_MUTEX_RECURSIVE_NP,
    PTHREAD_MUTEX_ERRORCHECK = PTHREAD_MUTEX_ERRORCHECK_NP,
    PTHREAD_MUTEX_DEFAULT = PTHREAD_MUTEX_NORMAL
};

#define _PTHREAD_MUTEX_INITIALIZER ((pthread_mutex_t)(intptr_t)-1)
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER \
    ((pthread_mutex_t)(intptr_t)-2)
#define PTHREAD_ERRORCHECK_MUTEX_INITIALIZER \
    ((pthread_mutex_t)(intptr_t)-3)
#define _PTHREAD_COND_INITIALIZER ((pthread_cond_t)(intptr_t)-1)
#define _PTHREAD_ONCE_INIT {0, 0, 0, 0}
#endif

#if defined(_POSIX_BARRIERS)
typedef struct pthread_barrier_t_ *pthread_barrier_t;
typedef struct pthread_barrierattr_t_ *pthread_barrierattr_t;
#endif

#if defined(_POSIX_SPIN_LOCKS)
typedef struct pthread_spinlock_t_ *pthread_spinlock_t;
#define PTHREAD_SPINLOCK_INITIALIZER \
    ((pthread_spinlock_t)(intptr_t)-1)
#endif

#if defined(_POSIX_READER_WRITER_LOCKS)
typedef struct pthread_rwlock_t_ *pthread_rwlock_t;
typedef struct pthread_rwlockattr_t_ *pthread_rwlockattr_t;
#define _PTHREAD_RWLOCK_INITIALIZER ((pthread_rwlock_t)(intptr_t)-1)
#endif

#endif
