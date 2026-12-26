#ifndef VITA_PTHREAD_API_H
#define VITA_PTHREAD_API_H

#include <stddef.h>
#include <stdint.h>
#include <signal.h>
#include <sys/types.h>
#include <time.h>

#if defined(PTE_HOST_TEST)
#define PTE_API(name) v##name
#else
#define PTE_API(name) name
#endif

struct timeb;

typedef uint32_t pte_pthread_t;
typedef struct pte_attr *pte_pthread_attr_t;
typedef struct pte_mutex *pte_pthread_mutex_t;
typedef struct pte_mutex_attr *pte_pthread_mutexattr_t;
typedef struct pte_cond *pte_pthread_cond_t;
typedef struct pte_cond_attr *pte_pthread_condattr_t;
typedef struct pte_rwlock *pte_pthread_rwlock_t;
typedef struct pte_rwlock_attr *pte_pthread_rwlockattr_t;
typedef struct pte_barrier *pte_pthread_barrier_t;
typedef struct pte_barrier_attr *pte_pthread_barrierattr_t;
typedef struct pte_spin *pte_pthread_spinlock_t;
typedef struct pte_key *pte_pthread_key_t;
typedef struct pte_sem *pte_sem_t;
typedef struct pte_cleanup pte_cleanup_t;
typedef void (*pte_cleanup_callback_t)(void *);
typedef int pte_cpu_set_t;

typedef struct pte_pthread_once {
    int state;
    void *semaphore;
    int numSemaphoreUsers;
    int done;
} pte_pthread_once_t;

struct pte_cleanup {
    pte_cleanup_callback_t routine;
    void *arg;
    struct pte_cleanup *prev;
};

enum {
    PTE_PTHREAD_SCOPE_PROCESS = 0,
    PTE_PTHREAD_SCOPE_SYSTEM = 1,
    PTE_PTHREAD_INHERIT_SCHED = 1,
    PTE_PTHREAD_EXPLICIT_SCHED = 2,
    PTE_PTHREAD_CREATE_DETACHED = 0,
    PTE_PTHREAD_CREATE_JOINABLE = 1,
    PTE_PTHREAD_CANCEL_ASYNCHRONOUS = 0,
    PTE_PTHREAD_CANCEL_DEFERRED = 1,
    PTE_PTHREAD_CANCEL_ENABLE = 0,
    PTE_PTHREAD_CANCEL_DISABLE = 1,
    PTE_PTHREAD_PROCESS_PRIVATE = 0,
    PTE_PTHREAD_PROCESS_SHARED = 1,
    PTE_PTHREAD_MUTEX_NORMAL = 0,
    PTE_PTHREAD_MUTEX_RECURSIVE = 1,
    PTE_PTHREAD_MUTEX_ERRORCHECK = 2,
    PTE_PTHREAD_MUTEX_DEFAULT = PTE_PTHREAD_MUTEX_NORMAL,
    PTE_SCHED_OTHER = 0,
    PTE_SCHED_FIFO = 1,
    PTE_SCHED_RR = 2,
    PTE_PTHREAD_PRIORITY_MIN = 128,
    PTE_PTHREAD_PRIORITY_MAX = 191,
    PTE_PTHREAD_PRIORITY_DEFAULT = 160,
    PTE_PTHREAD_STACK_MIN = 32 * 1024,
    PTE_PTHREAD_BARRIER_SERIAL_THREAD = -1,
    PTE_PTHREAD_DESTRUCTOR_ITERATIONS = 4,
    PTE_PTHREAD_KEYS_MAX = 128,
    PTE_SEM_VALUE_MAX = 32767
};

#define PTE_SEM_FAILED ((pte_sem_t *)NULL)
#define PTE_PTHREAD_CANCELED ((void *)(intptr_t)-1)
#define PTE_PTHREAD_MUTEX_INITIALIZER \
    ((pte_pthread_mutex_t)(intptr_t)-1)
#define PTE_PTHREAD_RECURSIVE_MUTEX_INITIALIZER \
    ((pte_pthread_mutex_t)(intptr_t)-2)
#define PTE_PTHREAD_ERRORCHECK_MUTEX_INITIALIZER \
    ((pte_pthread_mutex_t)(intptr_t)-3)
#define PTE_PTHREAD_COND_INITIALIZER \
    ((pte_pthread_cond_t)(intptr_t)-1)
#define PTE_PTHREAD_RWLOCK_INITIALIZER \
    ((pte_pthread_rwlock_t)(intptr_t)-1)
#define PTE_PTHREAD_SPINLOCK_INITIALIZER \
    ((pte_pthread_spinlock_t)(intptr_t)-1)
#define PTE_PTHREAD_ONCE_INIT {0, NULL, 0, 0}

struct pte_sched_param {
    int sched_priority;
};

int PTE_API(pthread_init)(void);
int PTE_API(pthread_attr_init)(pte_pthread_attr_t *attr);
int PTE_API(pthread_attr_destroy)(pte_pthread_attr_t *attr);
int PTE_API(pthread_attr_getdetachstate)(const pte_pthread_attr_t *attr,
                                         int *detachstate);
int PTE_API(pthread_attr_setdetachstate)(pte_pthread_attr_t *attr,
                                         int detachstate);
int PTE_API(pthread_attr_getstackaddr)(const pte_pthread_attr_t *attr,
                                       void **stackaddr);
int PTE_API(pthread_attr_setstackaddr)(pte_pthread_attr_t *attr,
                                       void *stackaddr);
int PTE_API(pthread_attr_getstacksize)(const pte_pthread_attr_t *attr,
                                       size_t *stacksize);
int PTE_API(pthread_attr_setstacksize)(pte_pthread_attr_t *attr,
                                       size_t stacksize);
int PTE_API(pthread_attr_getstack)(const pte_pthread_attr_t *attr,
                                   void **stackaddr, size_t *stacksize);
int PTE_API(pthread_attr_setstack)(pte_pthread_attr_t *attr,
                                   void *stackaddr, size_t stacksize);
int PTE_API(pthread_attr_getguardsize)(const pte_pthread_attr_t *attr,
                                       size_t *guardsize);
int PTE_API(pthread_attr_setguardsize)(pte_pthread_attr_t *attr,
                                       size_t guardsize);
int PTE_API(pthread_attr_getschedparam)(const pte_pthread_attr_t *attr,
                                        struct pte_sched_param *param);
int PTE_API(pthread_attr_setschedparam)(pte_pthread_attr_t *attr,
                                        const struct pte_sched_param *param);
int PTE_API(pthread_attr_getschedpolicy)(const pte_pthread_attr_t *attr,
                                         int *policy);
int PTE_API(pthread_attr_setschedpolicy)(pte_pthread_attr_t *attr,
                                         int policy);
int PTE_API(pthread_attr_getinheritsched)(const pte_pthread_attr_t *attr,
                                          int *inheritsched);
int PTE_API(pthread_attr_setinheritsched)(pte_pthread_attr_t *attr,
                                          int inheritsched);
int PTE_API(pthread_attr_getscope)(const pte_pthread_attr_t *attr,
                                   int *scope);
int PTE_API(pthread_attr_setscope)(pte_pthread_attr_t *attr, int scope);
int PTE_API(pthread_attr_getaffinity_np)(const pte_pthread_attr_t *attr,
                                         size_t cpusetsize,
                                         pte_cpu_set_t *cpuset);
int PTE_API(pthread_attr_setaffinity_np)(pte_pthread_attr_t *attr,
                                         size_t cpusetsize,
                                         const pte_cpu_set_t *cpuset);
int PTE_API(pthread_getattr_np)(pte_pthread_t thread,
                                pte_pthread_attr_t *attr);
int PTE_API(pthread_setname_np)(pte_pthread_t thread, const char *name);
int PTE_API(pthread_getname_np)(pte_pthread_t thread, char *name,
                                size_t size);

int PTE_API(pthread_create)(pte_pthread_t *thread,
                            const pte_pthread_attr_t *attr,
                            void *(*start_routine)(void *), void *arg);
int PTE_API(pthread_join)(pte_pthread_t thread, void **value_ptr);
int PTE_API(pthread_detach)(pte_pthread_t thread);
int PTE_API(pthread_equal)(pte_pthread_t first, pte_pthread_t second);
_Noreturn void PTE_API(pthread_exit)(void *value_ptr);
int PTE_API(pthread_cancel)(pte_pthread_t thread);
int PTE_API(pthread_setcancelstate)(int state, int *old_state);
int PTE_API(pthread_setcanceltype)(int type, int *old_type);
void PTE_API(pthread_testcancel)(void);
int PTE_API(pthread_once)(pte_pthread_once_t *once_control,
                          void (*init_routine)(void));
int PTE_API(pthread_setschedparam)(
    pte_pthread_t thread, int policy,
    const struct pte_sched_param *param);
int PTE_API(pthread_setschedprio)(pte_pthread_t thread, int priority);
int PTE_API(pthread_getschedparam)(pte_pthread_t thread, int *policy,
                                   struct pte_sched_param *param);
int PTE_API(pthread_setaffinity_np)(pte_pthread_t thread,
                                    size_t cpusetsize,
                                    const pte_cpu_set_t *cpuset);
int PTE_API(pthread_getaffinity_np)(pte_pthread_t thread,
                                    size_t cpusetsize,
                                    pte_cpu_set_t *cpuset);
int PTE_API(pthread_setconcurrency)(int level);
int PTE_API(pthread_getconcurrency)(void);
int PTE_API(pthread_delay_np)(const struct timespec *interval);
int PTE_API(pthread_num_processors_np)(void);
int PTE_API(pthread_kill)(pte_pthread_t thread, int signal_number);
int PTE_API(pthread_sigmask)(int how, const sigset_t *set,
                             sigset_t *old_set);
int PTE_API(pthread_atfork)(void (*prepare)(void), void (*parent)(void),
                            void (*child)(void));
int PTE_API(pthread_key_create)(pte_pthread_key_t *key,
                                void (*destructor)(void *));
int PTE_API(pthread_key_delete)(pte_pthread_key_t key);
int PTE_API(pthread_setspecific)(pte_pthread_key_t key,
                                 const void *value);
void *PTE_API(pthread_getspecific)(pte_pthread_key_t key);

void pte_push_cleanup(pte_cleanup_t *cleanup,
                      pte_cleanup_callback_t routine, void *arg);
pte_cleanup_t *pte_pop_cleanup(int execute);

int PTE_API(pthread_mutexattr_init)(pte_pthread_mutexattr_t *attr);
int PTE_API(pthread_mutexattr_destroy)(pte_pthread_mutexattr_t *attr);
int PTE_API(pthread_mutexattr_getpshared)(
    const pte_pthread_mutexattr_t *attr, int *pshared);
int PTE_API(pthread_mutexattr_setpshared)(pte_pthread_mutexattr_t *attr,
                                          int pshared);
int PTE_API(pthread_mutexattr_gettype)(const pte_pthread_mutexattr_t *attr,
                                       int *type);
int PTE_API(pthread_mutexattr_settype)(pte_pthread_mutexattr_t *attr,
                                       int type);
int PTE_API(pthread_mutexattr_getkind_np)(
    const pte_pthread_mutexattr_t *attr, int *kind);
int PTE_API(pthread_mutexattr_setkind_np)(pte_pthread_mutexattr_t *attr,
                                          int kind);

int PTE_API(pthread_mutex_init)(pte_pthread_mutex_t *mutex,
                                const pte_pthread_mutexattr_t *attr);
int PTE_API(pthread_mutex_destroy)(pte_pthread_mutex_t *mutex);
int PTE_API(pthread_mutex_lock)(pte_pthread_mutex_t *mutex);
int PTE_API(pthread_mutex_trylock)(pte_pthread_mutex_t *mutex);
int PTE_API(pthread_mutex_timedlock)(pte_pthread_mutex_t *mutex,
                                     const struct timespec *absolute);
int PTE_API(pthread_mutex_unlock)(pte_pthread_mutex_t *mutex);

int PTE_API(pthread_condattr_init)(pte_pthread_condattr_t *attr);
int PTE_API(pthread_condattr_destroy)(pte_pthread_condattr_t *attr);
int PTE_API(pthread_condattr_getpshared)(
    const pte_pthread_condattr_t *attr, int *pshared);
int PTE_API(pthread_condattr_setpshared)(pte_pthread_condattr_t *attr,
                                         int pshared);
int PTE_API(pthread_condattr_getclock)(const pte_pthread_condattr_t *attr,
                                       clockid_t *clock_id);
int PTE_API(pthread_condattr_setclock)(pte_pthread_condattr_t *attr,
                                       clockid_t clock_id);

int PTE_API(pthread_cond_init)(pte_pthread_cond_t *cond,
                               const pte_pthread_condattr_t *attr);
int PTE_API(pthread_cond_destroy)(pte_pthread_cond_t *cond);
int PTE_API(pthread_cond_wait)(pte_pthread_cond_t *cond,
                               pte_pthread_mutex_t *mutex);
int PTE_API(pthread_cond_timedwait)(pte_pthread_cond_t *cond,
                                    pte_pthread_mutex_t *mutex,
                                    const struct timespec *absolute);
int PTE_API(pthread_cond_clockwait)(pte_pthread_cond_t *cond,
                                    pte_pthread_mutex_t *mutex,
                                    clockid_t clock_id,
                                    const struct timespec *absolute);
int PTE_API(pthread_cond_signal)(pte_pthread_cond_t *cond);
int PTE_API(pthread_cond_broadcast)(pte_pthread_cond_t *cond);

int PTE_API(pthread_rwlockattr_init)(pte_pthread_rwlockattr_t *attr);
int PTE_API(pthread_rwlockattr_destroy)(pte_pthread_rwlockattr_t *attr);
int PTE_API(pthread_rwlockattr_getpshared)(
    const pte_pthread_rwlockattr_t *attr, int *pshared);
int PTE_API(pthread_rwlockattr_setpshared)(
    pte_pthread_rwlockattr_t *attr, int pshared);
int PTE_API(pthread_rwlock_init)(pte_pthread_rwlock_t *rwlock,
                                 const pte_pthread_rwlockattr_t *attr);
int PTE_API(pthread_rwlock_destroy)(pte_pthread_rwlock_t *rwlock);
int PTE_API(pthread_rwlock_rdlock)(pte_pthread_rwlock_t *rwlock);
int PTE_API(pthread_rwlock_tryrdlock)(pte_pthread_rwlock_t *rwlock);
int PTE_API(pthread_rwlock_timedrdlock)(
    pte_pthread_rwlock_t *rwlock, const struct timespec *absolute);
int PTE_API(pthread_rwlock_wrlock)(pte_pthread_rwlock_t *rwlock);
int PTE_API(pthread_rwlock_trywrlock)(pte_pthread_rwlock_t *rwlock);
int PTE_API(pthread_rwlock_timedwrlock)(
    pte_pthread_rwlock_t *rwlock, const struct timespec *absolute);
int PTE_API(pthread_rwlock_unlock)(pte_pthread_rwlock_t *rwlock);

int PTE_API(pthread_spin_init)(pte_pthread_spinlock_t *spin, int pshared);
int PTE_API(pthread_spin_destroy)(pte_pthread_spinlock_t *spin);
int PTE_API(pthread_spin_lock)(pte_pthread_spinlock_t *spin);
int PTE_API(pthread_spin_trylock)(pte_pthread_spinlock_t *spin);
int PTE_API(pthread_spin_unlock)(pte_pthread_spinlock_t *spin);

int PTE_API(pthread_barrierattr_init)(pte_pthread_barrierattr_t *attr);
int PTE_API(pthread_barrierattr_destroy)(pte_pthread_barrierattr_t *attr);
int PTE_API(pthread_barrierattr_getpshared)(
    const pte_pthread_barrierattr_t *attr, int *pshared);
int PTE_API(pthread_barrierattr_setpshared)(
    pte_pthread_barrierattr_t *attr, int pshared);
int PTE_API(pthread_barrier_init)(pte_pthread_barrier_t *barrier,
                                  const pte_pthread_barrierattr_t *attr,
                                  unsigned int count);
int PTE_API(pthread_barrier_destroy)(pte_pthread_barrier_t *barrier);
int PTE_API(pthread_barrier_wait)(pte_pthread_barrier_t *barrier);

int PTE_API(sem_init)(pte_sem_t *sem, int pshared, unsigned int value);
int PTE_API(sem_destroy)(pte_sem_t *sem);
int PTE_API(sem_trywait)(pte_sem_t *sem);
int PTE_API(sem_wait)(pte_sem_t *sem);
int PTE_API(sem_timedwait)(pte_sem_t *sem,
                           const struct timespec *absolute);
int PTE_API(sem_post)(pte_sem_t *sem);
int PTE_API(sem_post_multiple)(pte_sem_t *sem, int count);
pte_sem_t *PTE_API(sem_open)(const char *name, int oflag, ...);
int PTE_API(sem_close)(pte_sem_t *sem);
int PTE_API(sem_unlink)(const char *name);
int PTE_API(sem_wait_nocancel)(pte_sem_t *sem);
int PTE_API(sem_getvalue)(pte_sem_t *sem, int *value);

pte_pthread_t PTE_API(pthread_self)(void);

int PTE_API(sched_yield)(void);
int PTE_API(sched_get_priority_min)(int policy);
int PTE_API(sched_get_priority_max)(int policy);
int PTE_API(sched_setscheduler)(pid_t pid, int policy);
int PTE_API(sched_getscheduler)(pid_t pid);
int PTE_API(sched_setaffinity)(pid_t pid, size_t cpusetsize,
                               const pte_cpu_set_t *cpuset);
int PTE_API(sched_getaffinity)(pid_t pid, size_t cpusetsize,
                               pte_cpu_set_t *cpuset);

/* From the VitaSDK library. */
extern unsigned int PTE_API(_pthread_stack_default_user)
    __attribute__((weak));
int PTE_API(__sched_cpucount)(const pte_cpu_set_t *set);
int PTE_API(ftime)(struct timeb *result);
void PTE_API(pthread_terminate)(void);
void *PTE_API(pthread_timechange_handler_np)(void *arg);

#endif
