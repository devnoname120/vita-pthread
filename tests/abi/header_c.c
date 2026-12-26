#include <semaphore.h>
#include <sched.h>
#include <pthread.h>
#include <stdint.h>

_Static_assert(sizeof(pthread_t) == 4, "pthread_t ABI");
_Static_assert(sizeof(pthread_once_t) == 16, "pthread_once_t ABI");
_Static_assert(sizeof(cpu_set_t) == 4, "cpu_set_t ABI");
_Static_assert(sizeof(pte_cleanup_t) == 3 * sizeof(void *),
               "cleanup node ABI");
_Static_assert(__builtin_offsetof(pte_cleanup_t, routine) == 0,
               "cleanup callback ABI");
_Static_assert(__builtin_offsetof(pte_cleanup_t, arg) == sizeof(void *),
               "cleanup argument ABI");
_Static_assert(__builtin_offsetof(pte_cleanup_t, prev) == 2 * sizeof(void *),
               "cleanup link ABI");
_Static_assert(PTHREAD_CANCEL_ENABLE == 0, "cancel state ABI");
_Static_assert(PTHREAD_CANCEL_DISABLE == 1, "cancel state ABI");
_Static_assert(PTHREAD_CANCEL_ASYNCHRONOUS == 0, "cancel type ABI");
_Static_assert(PTHREAD_CANCEL_DEFERRED == 1, "cancel type ABI");
_Static_assert(PTHREAD_CREATE_DETACHED == 0, "detach state ABI");
_Static_assert(PTHREAD_CREATE_JOINABLE == 1, "detach state ABI");
_Static_assert(PTHREAD_BARRIER_SERIAL_THREAD == -1, "barrier ABI");
_Static_assert(PTHREAD_STACK_MIN == 32 * 1024, "stack ABI");
_Static_assert(CPU_SETSIZE == 32, "CPU set size");
_Static_assert(SEM_VALUE_MAX == 32767, "semaphore limit ABI");
_Static_assert(SCHED_OTHER == 0, "scheduler ABI");
_Static_assert(SCHED_FIFO == 1, "scheduler ABI");
_Static_assert(SCHED_RR == 2, "scheduler ABI");
_Static_assert(_GTHREAD_USE_MUTEX_INIT_FUNC == 1, "gthread integration ABI");
_Static_assert(PTHREAD_MUTEX_FAST_NP == PTHREAD_MUTEX_NORMAL,
               "GNU mutex alias ABI");
_Static_assert(PTHREAD_MUTEX_RECURSIVE_NP == PTHREAD_MUTEX_RECURSIVE,
               "GNU mutex alias ABI");
_Static_assert(PTHREAD_MUTEX_ERRORCHECK_NP == PTHREAD_MUTEX_ERRORCHECK,
               "GNU mutex alias ABI");

pthread_mutex_t pte_abi_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t pte_abi_recursive_mutex =
    PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
pthread_mutex_t pte_abi_errorcheck_mutex =
    PTHREAD_ERRORCHECK_MUTEX_INITIALIZER;
pthread_mutex_t pte_abi_recursive_mutex_np =
    PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
pthread_mutex_t pte_abi_errorcheck_mutex_np =
    PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;
pthread_cond_t pte_abi_cond = PTHREAD_COND_INITIALIZER;
pthread_rwlock_t pte_abi_rwlock = PTHREAD_RWLOCK_INITIALIZER;
pthread_spinlock_t pte_abi_spin = PTHREAD_SPINLOCK_INITIALIZER;
pthread_once_t pte_abi_once = PTHREAD_ONCE_INIT;

static void pte_abi_cleanup(void *value)
{
    (void)value;
}

int pte_abi_header_c(void)
{
    cpu_set_t first_cpu_set;
    cpu_set_t second_cpu_set;
    int (*f_pthread_init)(void) = pthread_init;
    int (*f_attr_init)(pthread_attr_t *) = pthread_attr_init;
    int (*f_attr_destroy)(pthread_attr_t *) = pthread_attr_destroy;
    int (*f_attr_getdetach)(const pthread_attr_t *, int *) =
        pthread_attr_getdetachstate;
    int (*f_attr_setdetach)(pthread_attr_t *, int) =
        pthread_attr_setdetachstate;
    int (*f_attr_getstackaddr)(const pthread_attr_t *, void **) =
        pthread_attr_getstackaddr;
    int (*f_attr_setstackaddr)(pthread_attr_t *, void *) =
        pthread_attr_setstackaddr;
    int (*f_attr_getstacksize)(const pthread_attr_t *, size_t *) =
        pthread_attr_getstacksize;
    int (*f_attr_setstacksize)(pthread_attr_t *, size_t) =
        pthread_attr_setstacksize;
    int (*f_attr_getstack)(const pthread_attr_t *, void **, size_t *) =
        pthread_attr_getstack;
    int (*f_attr_setstack)(pthread_attr_t *, void *, size_t) =
        pthread_attr_setstack;
    int (*f_attr_getguard)(const pthread_attr_t *, size_t *) =
        pthread_attr_getguardsize;
    int (*f_attr_setguard)(pthread_attr_t *, size_t) =
        pthread_attr_setguardsize;
    int (*f_attr_getschedparam)(const pthread_attr_t *, struct sched_param *) =
        pthread_attr_getschedparam;
    int (*f_attr_setschedparam)(pthread_attr_t *, const struct sched_param *) =
        pthread_attr_setschedparam;
    int (*f_attr_getschedpolicy)(const pthread_attr_t *, int *) =
        pthread_attr_getschedpolicy;
    int (*f_attr_setschedpolicy)(pthread_attr_t *, int) =
        pthread_attr_setschedpolicy;
    int (*f_attr_getinheritsched)(const pthread_attr_t *, int *) =
        pthread_attr_getinheritsched;
    int (*f_attr_setinheritsched)(pthread_attr_t *, int) =
        pthread_attr_setinheritsched;
    int (*f_attr_getscope)(const pthread_attr_t *, int *) =
        pthread_attr_getscope;
    int (*f_attr_setscope)(pthread_attr_t *, int) = pthread_attr_setscope;
    int (*f_create)(pthread_t *, const pthread_attr_t *,
                    void *(*)(void *), void *) = pthread_create;
    int (*f_join)(pthread_t, void **) = pthread_join;
    int (*f_detach)(pthread_t) = pthread_detach;
    int (*f_equal)(pthread_t, pthread_t) = pthread_equal;
    void (*f_exit)(void *) = pthread_exit;
    pthread_t (*f_self)(void) = pthread_self;
    int (*f_cancel)(pthread_t) = pthread_cancel;
    int (*f_cancelstate)(int, int *) = pthread_setcancelstate;
    int (*f_canceltype)(int, int *) = pthread_setcanceltype;
    void (*f_testcancel)(void) = pthread_testcancel;
    int (*f_once)(pthread_once_t *, void (*)(void)) = pthread_once;
    int (*f_setsched)(pthread_t, int, const struct sched_param *) =
        pthread_setschedparam;
    int (*f_setprio)(pthread_t, int) = pthread_setschedprio;
    int (*f_getsched)(pthread_t, int *, struct sched_param *) =
        pthread_getschedparam;
    int (*f_attr_setaffinity)(pthread_attr_t *, size_t, const cpu_set_t *) =
        pthread_attr_setaffinity_np;
    int (*f_attr_getaffinity)(const pthread_attr_t *, size_t, cpu_set_t *) =
        pthread_attr_getaffinity_np;
    int (*f_getattr)(pthread_t, pthread_attr_t *) = pthread_getattr_np;
    int (*f_setname)(pthread_t, const char *) = pthread_setname_np;
    int (*f_getname)(pthread_t, char *, size_t) = pthread_getname_np;
    int (*f_cond_clockwait)(pthread_cond_t *, pthread_mutex_t *, clockid_t,
                            const struct timespec *) = pthread_cond_clockwait;
    int (*f_setaffinity)(pthread_t, size_t, const cpu_set_t *) =
        pthread_setaffinity_np;
    int (*f_getaffinity)(pthread_t, size_t, cpu_set_t *) =
        pthread_getaffinity_np;
    int (*f_setconcurrency)(int) = pthread_setconcurrency;
    int (*f_getconcurrency)(void) = pthread_getconcurrency;
    int (*f_delay)(const struct timespec *) = pthread_delay_np;
    int (*f_processors)(void) = pthread_num_processors_np;
    int (*f_kill)(pthread_t, int) = pthread_kill;
    int (*f_sigmask)(int, const sigset_t *, sigset_t *) = pthread_sigmask;
    int (*f_atfork)(void (*)(void), void (*)(void), void (*)(void)) =
        pthread_atfork;
    int (*f_key_create)(pthread_key_t *, void (*)(void *)) =
        pthread_key_create;
    int (*f_key_delete)(pthread_key_t) = pthread_key_delete;
    int (*f_setspecific)(pthread_key_t, const void *) = pthread_setspecific;
    void *(*f_getspecific)(pthread_key_t) = pthread_getspecific;
    void (*f_cleanup_push)(pte_cleanup_t *, pte_cleanup_callback_t, void *) =
        pte_push_cleanup;
    pte_cleanup_t *(*f_cleanup_pop)(int) = pte_pop_cleanup;
    int (*f_mutexattr_init)(pthread_mutexattr_t *) = pthread_mutexattr_init;
    int (*f_mutexattr_destroy)(pthread_mutexattr_t *) =
        pthread_mutexattr_destroy;
    int (*f_mutexattr_getpshared)(const pthread_mutexattr_t *, int *) =
        pthread_mutexattr_getpshared;
    int (*f_mutexattr_setpshared)(pthread_mutexattr_t *, int) =
        pthread_mutexattr_setpshared;
    int (*f_mutexattr_gettype)(const pthread_mutexattr_t *, int *) =
        pthread_mutexattr_gettype;
    int (*f_mutexattr_settype)(pthread_mutexattr_t *, int) =
        pthread_mutexattr_settype;
    int (*f_mutexattr_getkind)(const pthread_mutexattr_t *, int *) =
        pthread_mutexattr_getkind_np;
    int (*f_mutexattr_setkind)(pthread_mutexattr_t *, int) =
        pthread_mutexattr_setkind_np;
    int (*f_mutex_init)(pthread_mutex_t *, const pthread_mutexattr_t *) =
        pthread_mutex_init;
    int (*f_mutex_destroy)(pthread_mutex_t *) = pthread_mutex_destroy;
    int (*f_mutex_lock)(pthread_mutex_t *) = pthread_mutex_lock;
    int (*f_mutex_trylock)(pthread_mutex_t *) = pthread_mutex_trylock;
    int (*f_mutex_timedlock)(pthread_mutex_t *, const struct timespec *) =
        pthread_mutex_timedlock;
    int (*f_mutex_unlock)(pthread_mutex_t *) = pthread_mutex_unlock;
    int (*f_condattr_init)(pthread_condattr_t *) = pthread_condattr_init;
    int (*f_condattr_destroy)(pthread_condattr_t *) = pthread_condattr_destroy;
    int (*f_condattr_getpshared)(const pthread_condattr_t *, int *) =
        pthread_condattr_getpshared;
    int (*f_condattr_setpshared)(pthread_condattr_t *, int) =
        pthread_condattr_setpshared;
    int (*f_condattr_getclock)(const pthread_condattr_t *, clockid_t *) =
        pthread_condattr_getclock;
    int (*f_condattr_setclock)(pthread_condattr_t *, clockid_t) =
        pthread_condattr_setclock;
    int (*f_cond_init)(pthread_cond_t *, const pthread_condattr_t *) =
        pthread_cond_init;
    int (*f_cond_destroy)(pthread_cond_t *) = pthread_cond_destroy;
    int (*f_cond_wait)(pthread_cond_t *, pthread_mutex_t *) =
        pthread_cond_wait;
    int (*f_cond_timedwait)(pthread_cond_t *, pthread_mutex_t *,
                            const struct timespec *) = pthread_cond_timedwait;
    int (*f_cond_signal)(pthread_cond_t *) = pthread_cond_signal;
    int (*f_cond_broadcast)(pthread_cond_t *) = pthread_cond_broadcast;
    int (*f_rwattr_init)(pthread_rwlockattr_t *) = pthread_rwlockattr_init;
    int (*f_rwattr_destroy)(pthread_rwlockattr_t *) =
        pthread_rwlockattr_destroy;
    int (*f_rwattr_getpshared)(const pthread_rwlockattr_t *, int *) =
        pthread_rwlockattr_getpshared;
    int (*f_rwattr_setpshared)(pthread_rwlockattr_t *, int) =
        pthread_rwlockattr_setpshared;
    int (*f_rw_init)(pthread_rwlock_t *, const pthread_rwlockattr_t *) =
        pthread_rwlock_init;
    int (*f_rw_destroy)(pthread_rwlock_t *) = pthread_rwlock_destroy;
    int (*f_rw_rdlock)(pthread_rwlock_t *) = pthread_rwlock_rdlock;
    int (*f_rw_tryrdlock)(pthread_rwlock_t *) = pthread_rwlock_tryrdlock;
    int (*f_rw_timedrdlock)(pthread_rwlock_t *, const struct timespec *) =
        pthread_rwlock_timedrdlock;
    int (*f_rw_wrlock)(pthread_rwlock_t *) = pthread_rwlock_wrlock;
    int (*f_rw_trywrlock)(pthread_rwlock_t *) = pthread_rwlock_trywrlock;
    int (*f_rw_timedwrlock)(pthread_rwlock_t *, const struct timespec *) =
        pthread_rwlock_timedwrlock;
    int (*f_rw_unlock)(pthread_rwlock_t *) = pthread_rwlock_unlock;
    int (*f_spin_init)(pthread_spinlock_t *, int) = pthread_spin_init;
    int (*f_spin_destroy)(pthread_spinlock_t *) = pthread_spin_destroy;
    int (*f_spin_lock)(pthread_spinlock_t *) = pthread_spin_lock;
    int (*f_spin_trylock)(pthread_spinlock_t *) = pthread_spin_trylock;
    int (*f_spin_unlock)(pthread_spinlock_t *) = pthread_spin_unlock;
    int (*f_barrierattr_init)(pthread_barrierattr_t *) =
        pthread_barrierattr_init;
    int (*f_barrierattr_destroy)(pthread_barrierattr_t *) =
        pthread_barrierattr_destroy;
    int (*f_barrierattr_getpshared)(const pthread_barrierattr_t *, int *) =
        pthread_barrierattr_getpshared;
    int (*f_barrierattr_setpshared)(pthread_barrierattr_t *, int) =
        pthread_barrierattr_setpshared;
    int (*f_barrier_init)(pthread_barrier_t *, const pthread_barrierattr_t *,
                          unsigned int) = pthread_barrier_init;
    int (*f_barrier_destroy)(pthread_barrier_t *) = pthread_barrier_destroy;
    int (*f_barrier_wait)(pthread_barrier_t *) = pthread_barrier_wait;
    int (*f_sem_init)(sem_t *, int, unsigned int) = sem_init;
    int (*f_sem_destroy)(sem_t *) = sem_destroy;
    int (*f_sem_trywait)(sem_t *) = sem_trywait;
    int (*f_sem_wait)(sem_t *) = sem_wait;
    int (*f_sem_timedwait)(sem_t *, const struct timespec *) = sem_timedwait;
    int (*f_sem_post)(sem_t *) = sem_post;
    int (*f_sem_post_multiple)(sem_t *, int) = sem_post_multiple;
    sem_t *(*f_sem_open)(const char *, int, ...) = sem_open;
    int (*f_sem_close)(sem_t *) = sem_close;
    int (*f_sem_unlink)(const char *) = sem_unlink;
    int (*f_sem_getvalue)(sem_t *, int *) = sem_getvalue;
    int (*f_sched_yield)(void) = sched_yield;
    int (*f_sched_min)(int) = sched_get_priority_min;
    int (*f_sched_max)(int) = sched_get_priority_max;
    int (*f_sched_set)(pid_t, int) = sched_setscheduler;
    int (*f_sched_get)(pid_t) = sched_getscheduler;
    int (*f_sched_cpucount)(const cpu_set_t *) = __sched_cpucount;
    void (*f_terminate)(void) = pthread_terminate;
    void *(*f_timechange)(void *) = pthread_timechange_handler_np;
    /* Programs get these from the SDK's pthread.h without asking. */
    jmp_buf from_setjmp;
    struct timeb from_timeb;
    int from_limits = INT_MAX;

#define PTE_ABI_USE(name) (void)(name)
    PTE_ABI_USE(f_pthread_init);
    PTE_ABI_USE(f_attr_init);
    PTE_ABI_USE(f_attr_destroy);
    PTE_ABI_USE(f_attr_getdetach);
    PTE_ABI_USE(f_attr_setdetach);
    PTE_ABI_USE(f_attr_getstackaddr);
    PTE_ABI_USE(f_attr_setstackaddr);
    PTE_ABI_USE(f_attr_getstacksize);
    PTE_ABI_USE(f_attr_setstacksize);
    PTE_ABI_USE(f_attr_getstack);
    PTE_ABI_USE(f_attr_setstack);
    PTE_ABI_USE(f_attr_getguard);
    PTE_ABI_USE(f_attr_setguard);
    PTE_ABI_USE(f_attr_getschedparam);
    PTE_ABI_USE(f_attr_setschedparam);
    PTE_ABI_USE(f_attr_getschedpolicy);
    PTE_ABI_USE(f_attr_setschedpolicy);
    PTE_ABI_USE(f_attr_getinheritsched);
    PTE_ABI_USE(f_attr_setinheritsched);
    PTE_ABI_USE(f_attr_getscope);
    PTE_ABI_USE(f_attr_setscope);
    PTE_ABI_USE(f_create);
    PTE_ABI_USE(f_join);
    PTE_ABI_USE(f_detach);
    PTE_ABI_USE(f_equal);
    PTE_ABI_USE(f_exit);
    PTE_ABI_USE(f_self);
    PTE_ABI_USE(f_cancel);
    PTE_ABI_USE(f_cancelstate);
    PTE_ABI_USE(f_canceltype);
    PTE_ABI_USE(f_testcancel);
    PTE_ABI_USE(f_once);
    PTE_ABI_USE(f_setsched);
    PTE_ABI_USE(f_setprio);
    PTE_ABI_USE(f_getsched);
    PTE_ABI_USE(f_attr_setaffinity);
    PTE_ABI_USE(f_attr_getaffinity);
    PTE_ABI_USE(f_getattr);
    PTE_ABI_USE(f_setname);
    PTE_ABI_USE(f_getname);
    PTE_ABI_USE(f_cond_clockwait);
    PTE_ABI_USE(f_setaffinity);
    PTE_ABI_USE(f_getaffinity);
    PTE_ABI_USE(f_setconcurrency);
    PTE_ABI_USE(f_getconcurrency);
    PTE_ABI_USE(f_delay);
    PTE_ABI_USE(f_processors);
    PTE_ABI_USE(f_kill);
    PTE_ABI_USE(f_sigmask);
    PTE_ABI_USE(f_atfork);
    PTE_ABI_USE(f_key_create);
    PTE_ABI_USE(f_key_delete);
    PTE_ABI_USE(f_setspecific);
    PTE_ABI_USE(f_getspecific);
    PTE_ABI_USE(f_cleanup_push);
    PTE_ABI_USE(f_cleanup_pop);
    PTE_ABI_USE(f_mutexattr_init);
    PTE_ABI_USE(f_mutexattr_destroy);
    PTE_ABI_USE(f_mutexattr_getpshared);
    PTE_ABI_USE(f_mutexattr_setpshared);
    PTE_ABI_USE(f_mutexattr_gettype);
    PTE_ABI_USE(f_mutexattr_settype);
    PTE_ABI_USE(f_mutexattr_getkind);
    PTE_ABI_USE(f_mutexattr_setkind);
    PTE_ABI_USE(f_mutex_init);
    PTE_ABI_USE(f_mutex_destroy);
    PTE_ABI_USE(f_mutex_lock);
    PTE_ABI_USE(f_mutex_trylock);
    PTE_ABI_USE(f_mutex_timedlock);
    PTE_ABI_USE(f_mutex_unlock);
    PTE_ABI_USE(f_condattr_init);
    PTE_ABI_USE(f_condattr_destroy);
    PTE_ABI_USE(f_condattr_getpshared);
    PTE_ABI_USE(f_condattr_setpshared);
    PTE_ABI_USE(f_condattr_getclock);
    PTE_ABI_USE(f_condattr_setclock);
    PTE_ABI_USE(f_cond_init);
    PTE_ABI_USE(f_cond_destroy);
    PTE_ABI_USE(f_cond_wait);
    PTE_ABI_USE(f_cond_timedwait);
    PTE_ABI_USE(f_cond_signal);
    PTE_ABI_USE(f_cond_broadcast);
    PTE_ABI_USE(f_rwattr_init);
    PTE_ABI_USE(f_rwattr_destroy);
    PTE_ABI_USE(f_rwattr_getpshared);
    PTE_ABI_USE(f_rwattr_setpshared);
    PTE_ABI_USE(f_rw_init);
    PTE_ABI_USE(f_rw_destroy);
    PTE_ABI_USE(f_rw_rdlock);
    PTE_ABI_USE(f_rw_tryrdlock);
    PTE_ABI_USE(f_rw_timedrdlock);
    PTE_ABI_USE(f_rw_wrlock);
    PTE_ABI_USE(f_rw_trywrlock);
    PTE_ABI_USE(f_rw_timedwrlock);
    PTE_ABI_USE(f_rw_unlock);
    PTE_ABI_USE(f_spin_init);
    PTE_ABI_USE(f_spin_destroy);
    PTE_ABI_USE(f_spin_lock);
    PTE_ABI_USE(f_spin_trylock);
    PTE_ABI_USE(f_spin_unlock);
    PTE_ABI_USE(f_barrierattr_init);
    PTE_ABI_USE(f_barrierattr_destroy);
    PTE_ABI_USE(f_barrierattr_getpshared);
    PTE_ABI_USE(f_barrierattr_setpshared);
    PTE_ABI_USE(f_barrier_init);
    PTE_ABI_USE(f_barrier_destroy);
    PTE_ABI_USE(f_barrier_wait);
    PTE_ABI_USE(f_sem_init);
    PTE_ABI_USE(f_sem_destroy);
    PTE_ABI_USE(f_sem_trywait);
    PTE_ABI_USE(f_sem_wait);
    PTE_ABI_USE(f_sem_timedwait);
    PTE_ABI_USE(f_sem_post);
    PTE_ABI_USE(f_sem_post_multiple);
    PTE_ABI_USE(f_sem_open);
    PTE_ABI_USE(f_sem_close);
    PTE_ABI_USE(f_sem_unlink);
    PTE_ABI_USE(f_sem_getvalue);
    PTE_ABI_USE(f_sched_yield);
    PTE_ABI_USE(f_sched_min);
    PTE_ABI_USE(f_sched_max);
    PTE_ABI_USE(f_sched_set);
    PTE_ABI_USE(f_sched_get);
    PTE_ABI_USE(f_sched_cpucount);
    PTE_ABI_USE(f_terminate);
    PTE_ABI_USE(f_timechange);
    PTE_ABI_USE(from_setjmp);
    PTE_ABI_USE(from_timeb);
    PTE_ABI_USE(from_limits);
#undef PTE_ABI_USE

    CPU_ZERO(&first_cpu_set);
    CPU_SET(0, &first_cpu_set);
    CPU_SET(2, &first_cpu_set);
    second_cpu_set = first_cpu_set;
    if (CPU_COUNT(&first_cpu_set) != 2 ||
        !CPU_ISSET(0, &first_cpu_set) ||
        !CPU_EQUAL(&first_cpu_set, &second_cpu_set))
        return 1;
    CPU_SET(3, &first_cpu_set);
    if (CPU_COUNT(&first_cpu_set) != 3 || !CPU_ISSET(3, &first_cpu_set))
        return 1;
    CPU_CLR(3, &first_cpu_set);
    CPU_SET(1, &second_cpu_set);
    CPU_AND(&second_cpu_set, &first_cpu_set, &second_cpu_set);
    if (!CPU_EQUAL(&first_cpu_set, &second_cpu_set))
        return 1;
    CPU_XOR(&second_cpu_set, &first_cpu_set, &second_cpu_set);
    CPU_OR(&second_cpu_set, &second_cpu_set, &first_cpu_set);
    if (!CPU_EQUAL(&first_cpu_set, &second_cpu_set))
        return 1;
    CPU_CLR(2, &first_cpu_set);
    if (CPU_COUNT(&first_cpu_set) != 1)
        return 1;
    if ((intptr_t)pte_abi_mutex != -1 ||
        (intptr_t)pte_abi_recursive_mutex != -2 ||
        (intptr_t)pte_abi_errorcheck_mutex != -3 ||
        (intptr_t)pte_abi_recursive_mutex_np != -2 ||
        (intptr_t)pte_abi_errorcheck_mutex_np != -3 ||
        (intptr_t)pte_abi_cond != -1 ||
        (intptr_t)pte_abi_rwlock != -1 ||
        (intptr_t)pte_abi_spin != -1)
        return 1;
    if (0 != 0) {
        struct timespec interval = {0, 0};

        (void)pthread_yield();
        (void)sched_rr_get_interval(0, &interval);
    }
    pthread_cleanup_push(pte_abi_cleanup, NULL);
    pthread_cleanup_pop(0);
    return 0;
}
