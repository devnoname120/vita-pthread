#ifndef PTE_CONFORMANCE_REDIRECT_H
#define PTE_CONFORMANCE_REDIRECT_H

#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <time.h>
#include <unistd.h>

#ifdef __cplusplus
#ifndef _Noreturn
#define _Noreturn [[noreturn]]
#endif
extern "C" {
#endif
#include "pte_api.h"
#ifdef __cplusplus
}
#endif

#define pthread_t pte_pthread_t
#define pthread_attr_t pte_pthread_attr_t
#define pthread_mutex_t pte_pthread_mutex_t
#define pthread_mutexattr_t pte_pthread_mutexattr_t
#define pthread_cond_t pte_pthread_cond_t
#define pthread_condattr_t pte_pthread_condattr_t
#define pthread_rwlock_t pte_pthread_rwlock_t
#define pthread_rwlockattr_t pte_pthread_rwlockattr_t
#define pthread_barrier_t pte_pthread_barrier_t
#define pthread_barrierattr_t pte_pthread_barrierattr_t
#define pthread_spinlock_t pte_pthread_spinlock_t
#define pthread_key_t pte_pthread_key_t
#define pthread_once_t pte_pthread_once_t
#define sem_t pte_sem_t
#define cpu_set_t pte_cpu_set_t
#define sched_param pte_sched_param

#define pthread_init vpthread_init
#define pthread_attr_init vpthread_attr_init
#define pthread_attr_destroy vpthread_attr_destroy
#define pthread_attr_getdetachstate vpthread_attr_getdetachstate
#define pthread_attr_setdetachstate vpthread_attr_setdetachstate
#define pthread_attr_getstackaddr vpthread_attr_getstackaddr
#define pthread_attr_setstackaddr vpthread_attr_setstackaddr
#define pthread_attr_getstacksize vpthread_attr_getstacksize
#define pthread_attr_setstacksize vpthread_attr_setstacksize
#define pthread_attr_getstack vpthread_attr_getstack
#define pthread_attr_setstack vpthread_attr_setstack
#define pthread_attr_getguardsize vpthread_attr_getguardsize
#define pthread_attr_setguardsize vpthread_attr_setguardsize
#define pthread_attr_getschedparam vpthread_attr_getschedparam
#define pthread_attr_setschedparam vpthread_attr_setschedparam
#define pthread_attr_getschedpolicy vpthread_attr_getschedpolicy
#define pthread_attr_setschedpolicy vpthread_attr_setschedpolicy
#define pthread_attr_getinheritsched vpthread_attr_getinheritsched
#define pthread_attr_setinheritsched vpthread_attr_setinheritsched
#define pthread_attr_getscope vpthread_attr_getscope
#define pthread_attr_setscope vpthread_attr_setscope
#define pthread_create vpthread_create
#define pthread_join vpthread_join
#define pthread_detach vpthread_detach
#define pthread_equal vpthread_equal
#define pthread_exit vpthread_exit
#define pthread_self vpthread_self
#define pthread_cancel vpthread_cancel
#define pthread_setcancelstate vpthread_setcancelstate
#define pthread_setcanceltype vpthread_setcanceltype
#define pthread_testcancel vpthread_testcancel
#define pthread_once vpthread_once
#define pthread_setschedparam vpthread_setschedparam
#define pthread_setschedprio vpthread_setschedprio
#define pthread_getschedparam vpthread_getschedparam
#define pthread_setaffinity_np vpthread_setaffinity_np
#define pthread_getaffinity_np vpthread_getaffinity_np
#define pthread_attr_setaffinity_np vpthread_attr_setaffinity_np
#define pthread_attr_getaffinity_np vpthread_attr_getaffinity_np
#define pthread_setname_np vpthread_setname_np
#define pthread_getname_np vpthread_getname_np
#define pthread_timechange_handler_np vpthread_timechange_handler_np
#define pthread_terminate vpthread_terminate
#define sched_setaffinity vsched_setaffinity
#define sched_getaffinity vsched_getaffinity
#define pthread_setconcurrency vpthread_setconcurrency
#define pthread_getconcurrency vpthread_getconcurrency
#define pthread_delay_np vpthread_delay_np
#define pthread_num_processors_np vpthread_num_processors_np
#define pthread_kill vpthread_kill
#define pthread_sigmask vpthread_sigmask
#define pthread_atfork vpthread_atfork
#define pthread_key_create vpthread_key_create
#define pthread_key_delete vpthread_key_delete
#define pthread_setspecific vpthread_setspecific
#define pthread_getspecific vpthread_getspecific
#define pthread_mutexattr_init vpthread_mutexattr_init
#define pthread_mutexattr_destroy vpthread_mutexattr_destroy
#define pthread_mutexattr_getpshared vpthread_mutexattr_getpshared
#define pthread_mutexattr_setpshared vpthread_mutexattr_setpshared
#define pthread_mutexattr_gettype vpthread_mutexattr_gettype
#define pthread_mutexattr_settype vpthread_mutexattr_settype
#define pthread_mutexattr_getkind_np vpthread_mutexattr_getkind_np
#define pthread_mutexattr_setkind_np vpthread_mutexattr_setkind_np
#define pthread_mutex_init vpthread_mutex_init
#define pthread_mutex_destroy vpthread_mutex_destroy
#define pthread_mutex_lock vpthread_mutex_lock
#define pthread_mutex_trylock vpthread_mutex_trylock
#define pthread_mutex_timedlock vpthread_mutex_timedlock
#define pthread_mutex_unlock vpthread_mutex_unlock
#define pthread_condattr_init vpthread_condattr_init
#define pthread_condattr_destroy vpthread_condattr_destroy
#define pthread_condattr_getpshared vpthread_condattr_getpshared
#define pthread_condattr_setpshared vpthread_condattr_setpshared
#define pthread_condattr_getclock vpthread_condattr_getclock
#define pthread_condattr_setclock vpthread_condattr_setclock
#define pthread_cond_init vpthread_cond_init
#define pthread_cond_destroy vpthread_cond_destroy
#define pthread_cond_wait vpthread_cond_wait
#define pthread_cond_timedwait vpthread_cond_timedwait
#define pthread_cond_clockwait vpthread_cond_clockwait
#define pthread_cond_signal vpthread_cond_signal
#define pthread_cond_broadcast vpthread_cond_broadcast
#define pthread_rwlockattr_init vpthread_rwlockattr_init
#define pthread_rwlockattr_destroy vpthread_rwlockattr_destroy
#define pthread_rwlockattr_getpshared vpthread_rwlockattr_getpshared
#define pthread_rwlockattr_setpshared vpthread_rwlockattr_setpshared
#define pthread_rwlock_init vpthread_rwlock_init
#define pthread_rwlock_destroy vpthread_rwlock_destroy
#define pthread_rwlock_rdlock vpthread_rwlock_rdlock
#define pthread_rwlock_tryrdlock vpthread_rwlock_tryrdlock
#define pthread_rwlock_timedrdlock vpthread_rwlock_timedrdlock
#define pthread_rwlock_wrlock vpthread_rwlock_wrlock
#define pthread_rwlock_trywrlock vpthread_rwlock_trywrlock
#define pthread_rwlock_timedwrlock vpthread_rwlock_timedwrlock
#define pthread_rwlock_unlock vpthread_rwlock_unlock
#define pthread_spin_init vpthread_spin_init
#define pthread_spin_destroy vpthread_spin_destroy
#define pthread_spin_lock vpthread_spin_lock
#define pthread_spin_trylock vpthread_spin_trylock
#define pthread_spin_unlock vpthread_spin_unlock
#define pthread_barrierattr_init vpthread_barrierattr_init
#define pthread_barrierattr_destroy vpthread_barrierattr_destroy
#define pthread_barrierattr_getpshared vpthread_barrierattr_getpshared
#define pthread_barrierattr_setpshared vpthread_barrierattr_setpshared
#define pthread_barrier_init vpthread_barrier_init
#define pthread_barrier_destroy vpthread_barrier_destroy
#define pthread_barrier_wait vpthread_barrier_wait
#define sem_init vsem_init
#define sem_destroy vsem_destroy
#define sem_trywait vsem_trywait
#define sem_wait vsem_wait
#define sem_timedwait vsem_timedwait
#define sem_post vsem_post
#define sem_post_multiple vsem_post_multiple
#define sem_open vsem_open
#define sem_close vsem_close
#define sem_unlink vsem_unlink
#define sem_getvalue vsem_getvalue
#define sched_yield vsched_yield
#define sched_get_priority_min vsched_get_priority_min
#define sched_get_priority_max vsched_get_priority_max
#define sched_setscheduler vsched_setscheduler
#define sched_getscheduler vsched_getscheduler

#define pthread_getcpuclockid vpthread_getcpuclockid
#define pthread_setschedprio vpthread_setschedprio
#define pthread_mutex_getprioceiling vpthread_mutex_getprioceiling
#define pthread_mutex_setprioceiling vpthread_mutex_setprioceiling
#define pthread_mutexattr_getprioceiling vpthread_mutexattr_getprioceiling
#define pthread_mutexattr_setprioceiling vpthread_mutexattr_setprioceiling
#define pthread_mutexattr_getprotocol vpthread_mutexattr_getprotocol
#define pthread_mutexattr_setprotocol vpthread_mutexattr_setprotocol
#define pthread_getattr_np vpthread_getattr_np
#define pthread_rwlockattr_setkind_np vpthread_rwlockattr_setkind_np
#define sched_getparam vsched_getparam
#define sched_setparam vsched_setparam
#define sched_rr_get_interval vsched_rr_get_interval
#define sysconf pte_conformance_sysconf

long pte_conformance_sysconf(int name);

#ifdef PTE_CONFORMANCE_DEFERRED
int pte_conformance_setcanceltype(int type, int *old_type);
#undef pthread_setcanceltype
#define pthread_setcanceltype pte_conformance_setcanceltype
#endif

/* The library provides these as cancellation points. */
#ifdef __cplusplus
extern "C" {
#endif
unsigned int vsleep(unsigned int seconds);
int vusleep(unsigned int microseconds);
#ifdef __cplusplus
}
#endif
#define sleep vsleep
#define usleep vusleep

#undef PTHREAD_SCOPE_PROCESS
#undef PTHREAD_SCOPE_SYSTEM
#undef PTHREAD_INHERIT_SCHED
#undef PTHREAD_EXPLICIT_SCHED
#undef PTHREAD_CREATE_DETACHED
#undef PTHREAD_CREATE_JOINABLE
#undef PTHREAD_PROCESS_PRIVATE
#undef PTHREAD_PROCESS_SHARED
#undef PTHREAD_MUTEX_NORMAL
#undef PTHREAD_MUTEX_RECURSIVE
#undef PTHREAD_MUTEX_ERRORCHECK
#undef PTHREAD_MUTEX_DEFAULT
#undef PTHREAD_CANCEL_ASYNCHRONOUS
#undef PTHREAD_CANCEL_DEFERRED
#undef PTHREAD_CANCEL_ENABLE
#undef PTHREAD_CANCEL_DISABLE
#undef PTHREAD_CANCELED
#undef PTHREAD_MUTEX_INITIALIZER
#undef PTHREAD_RECURSIVE_MUTEX_INITIALIZER
#undef PTHREAD_ERRORCHECK_MUTEX_INITIALIZER
#undef PTHREAD_COND_INITIALIZER
#undef PTHREAD_RWLOCK_INITIALIZER
#undef PTHREAD_SPINLOCK_INITIALIZER
#undef PTHREAD_ONCE_INIT
#undef PTHREAD_BARRIER_SERIAL_THREAD
#undef PTHREAD_DESTRUCTOR_ITERATIONS
#undef PTHREAD_KEYS_MAX
#undef PTHREAD_STACK_MIN
#undef PTHREAD_THREADS_MAX
#undef SEM_NSEMS_MAX
#undef SEM_VALUE_MAX
#undef SEM_FAILED
#undef SCHED_OTHER
#undef SCHED_FIFO
#undef SCHED_RR
#undef CPU_SETSIZE
#undef CPU_ZERO
#undef CPU_SET
#undef CPU_CLR
#undef CPU_ISSET
#undef CPU_COUNT
#undef CPU_EQUAL
#undef CPU_AND
#undef CPU_OR
#undef CPU_XOR
#undef pthread_cleanup_push
#undef pthread_cleanup_pop

#define PTHREAD_SCOPE_PROCESS PTE_PTHREAD_SCOPE_PROCESS
#define PTHREAD_SCOPE_SYSTEM PTE_PTHREAD_SCOPE_SYSTEM
#define PTHREAD_INHERIT_SCHED PTE_PTHREAD_INHERIT_SCHED
#define PTHREAD_EXPLICIT_SCHED PTE_PTHREAD_EXPLICIT_SCHED
#define PTHREAD_CREATE_DETACHED PTE_PTHREAD_CREATE_DETACHED
#define PTHREAD_CREATE_JOINABLE PTE_PTHREAD_CREATE_JOINABLE
#define PTHREAD_PROCESS_PRIVATE PTE_PTHREAD_PROCESS_PRIVATE
#define PTHREAD_PROCESS_SHARED PTE_PTHREAD_PROCESS_SHARED
#define PTHREAD_MUTEX_NORMAL PTE_PTHREAD_MUTEX_NORMAL
#define PTHREAD_MUTEX_RECURSIVE PTE_PTHREAD_MUTEX_RECURSIVE
#define PTHREAD_MUTEX_ERRORCHECK PTE_PTHREAD_MUTEX_ERRORCHECK
#define PTHREAD_MUTEX_DEFAULT PTE_PTHREAD_MUTEX_DEFAULT
#define PTHREAD_CANCEL_ASYNCHRONOUS PTE_PTHREAD_CANCEL_ASYNCHRONOUS
#define PTHREAD_CANCEL_DEFERRED PTE_PTHREAD_CANCEL_DEFERRED
#define PTHREAD_CANCEL_ENABLE PTE_PTHREAD_CANCEL_ENABLE
#define PTHREAD_CANCEL_DISABLE PTE_PTHREAD_CANCEL_DISABLE
#define PTHREAD_CANCELED PTE_PTHREAD_CANCELED
#define PTHREAD_MUTEX_INITIALIZER PTE_PTHREAD_MUTEX_INITIALIZER
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER PTE_PTHREAD_RECURSIVE_MUTEX_INITIALIZER
#define PTHREAD_ERRORCHECK_MUTEX_INITIALIZER PTE_PTHREAD_ERRORCHECK_MUTEX_INITIALIZER
#define PTHREAD_COND_INITIALIZER PTE_PTHREAD_COND_INITIALIZER
#define PTHREAD_RWLOCK_INITIALIZER PTE_PTHREAD_RWLOCK_INITIALIZER
#define PTHREAD_SPINLOCK_INITIALIZER PTE_PTHREAD_SPINLOCK_INITIALIZER
#define PTHREAD_ONCE_INIT PTE_PTHREAD_ONCE_INIT
#define PTHREAD_BARRIER_SERIAL_THREAD PTE_PTHREAD_BARRIER_SERIAL_THREAD
#define PTHREAD_DESTRUCTOR_ITERATIONS PTE_PTHREAD_DESTRUCTOR_ITERATIONS
#define PTHREAD_KEYS_MAX PTE_PTHREAD_KEYS_MAX
#define PTHREAD_STACK_MIN PTE_PTHREAD_STACK_MIN
#define PTHREAD_THREADS_MAX 2019
#define SEM_NSEMS_MAX 1024
#define SEM_VALUE_MAX PTE_SEM_VALUE_MAX
#define SEM_FAILED PTE_SEM_FAILED
#define SCHED_OTHER PTE_SCHED_OTHER
#ifdef PTE_CONFORMANCE_ANY_POLICY
#define SCHED_FIFO PTE_SCHED_OTHER
#define SCHED_RR PTE_SCHED_OTHER
#else
#define SCHED_FIFO PTE_SCHED_FIFO
#define SCHED_RR PTE_SCHED_RR
#endif
#define CPU_SETSIZE 32
#define CPU_ZERO(set) ((void)(*(set) = 0))
#define CPU_SET(cpu, set) \
    ((void)((unsigned int)(cpu) < CPU_SETSIZE \
                ? (*(set) |= (int)(1U << (unsigned int)(cpu))) \
                : 0))
#define CPU_CLR(cpu, set) \
    ((void)((unsigned int)(cpu) < CPU_SETSIZE \
                ? (*(set) &= (int)~(1U << (unsigned int)(cpu))) \
                : 0))
#define CPU_ISSET(cpu, set) \
    ((unsigned int)(cpu) < CPU_SETSIZE && \
     ((*(set) & (int)(1U << (unsigned int)(cpu))) != 0))
#define CPU_COUNT(set) __builtin_popcount((unsigned int)*(set))
#define CPU_EQUAL(first, second) (*(first) == *(second))
#define CPU_AND(result, first, second) \
    ((void)(*(result) = *(first) & *(second)))
#define CPU_OR(result, first, second) \
    ((void)(*(result) = *(first) | *(second)))
#define CPU_XOR(result, first, second) \
    ((void)(*(result) = *(first) ^ *(second)))

#define PTE_CONFORMANCE_JOIN_INNER(first, second) first##second
#define PTE_CONFORMANCE_JOIN(first, second) \
    PTE_CONFORMANCE_JOIN_INNER(first, second)
#define pthread_cleanup_push(routine, argument) \
    do { \
        pte_cleanup_t PTE_CONFORMANCE_JOIN(_pte_cleanup_, __LINE__); \
        pte_push_cleanup(&PTE_CONFORMANCE_JOIN(_pte_cleanup_, __LINE__), \
                         (pte_cleanup_callback_t)(routine), (argument));
#define pthread_cleanup_pop(execute) \
        (void)pte_pop_cleanup((execute)); \
    } while (0)

#endif
